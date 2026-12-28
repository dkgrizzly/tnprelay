#include "des.h"
#include "keymap.h"
#include "rfb.h"

#include "tnp/protocol.h"
#include "tnp/session.h"
#include "tnp/usb.h"
#include "tnp/video.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

typedef struct {
    const char *pano_ip;
    uint16_t    tnp_port;
    const char *mac;
    const char *vnc_host_raw;
    uint16_t    vnc_port;
    bool        vnc_port_explicit;
    const char *user;
    const char *passwd_file;
    const char *ca_file;
    const char *encodings;
    const char *geometry;
    bool        tls_insecure;
    bool        exclusive;
    bool        view_only;
    bool        no_usb;
    bool        no_hw_cursor;
    bool        no_hardware;
    bool        verbose;
    int         reconnect_sec;
    int         duration_sec;
    uint64_t    max_frames;
} cli_opts_t;

typedef struct {
    cli_opts_t         opts;
    tnp_session_t      tnp;
    bool               tnp_open;
    tnp_usb_t          usb;
    bool               usb_active;
    bool               hw_cursor_active;
    bool               irq_exit;

    uint16_t           disp_w;
    uint16_t           disp_h;
    tnp_video_timing_t timing;
    uint32_t          *disp_fb; /* used when letterboxing/offsetting */
    int                off_x;
    int                off_y;

    bool               have_dirty;
    uint16_t           d_x0, d_y0, d_x1, d_y1;

    bool               tried_remote_resize;
    bool               waiting_resize;
    uint64_t           resize_req_ms;

    rfb_client_t       rfb;
    vnc_kbd_state_t    kbd;
    int                cursor_x;
    int                cursor_y;
    int                hot_x;
    int                hot_y;
    uint8_t            btn_mask;
    bool               cursor_visible;
    uint64_t           vdc_flushes;
    uint64_t           vdc_copyrects;
    uint64_t           vdc_errors;
} app_t;

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s --host <vnc-host> [options]\n"
        "Options:\n"
        "  --ip <addr>            Pano Logic G1 IP (default: $PANO_IP)\n"
        "  --tnp-port <port>      Pano TNP UDP port (default: $PANO_TNP_PORT or 8321)\n"
        "  --mac <mac>            Unit MAC (informational, for panod)\n"
        "  --host <host>          VNC server host (supports host:disp or host::port)\n"
        "  --port <port>          VNC TCP port (default: 5900)\n"
        "  --user <name>          Username for VeNCrypt Plain auth (default: $PANO_VNC_USER)\n"
        "  --passwd-file <path>   Plaintext or vncpasswd file (default env: $PANO_VNC_PASSWORD)\n"
        "  --ca-file <path>       Extra CA bundle for VeNCrypt X509 verification\n"
        "  --tls-insecure         Skip X509 certificate verification (self-signed certs)\n"
        "  --exclusive            Request non-shared VNC session\n"
        "  --view-only            Do not forward keyboard/pointer input\n"
        "  --geometry <WxH>       Force G1 display mode (default: EDID or 1024x768)\n"
        "  --encodings <list>     Comma-separated RFB encodings override\n"
        "  --no-usb               Disable G1 ISP1760 USB HID input\n"
        "  --no-hw-cursor         Disable G1 EP5 hardware cursor\n"
        "  --no-hardware          Connect to VNC without Pano hardware (smoke test)\n"
        "  --reconnect <sec>      Reconnect on VNC disconnect after N seconds (default: 0=exit)\n"
        "  --duration <sec>       Exit cleanly after N seconds (testing)\n"
        "  --max-frames <n>       Exit cleanly after N decoded frames (testing)\n"
        "  --verbose              Log protocol, resize, and flush details\n"
        "  --help                 Show this help\n",
        prog);
}

static bool parse_geom(const char *s, uint16_t *w, uint16_t *h) {
    unsigned uw = 0, uh = 0;
    char tr = '\0';
    if (!s || sscanf(s, "%ux%u%c", &uw, &uh, &tr) != 2) {
        return false;
    }
    if (uw < 320u || uw > 1920u || uh < 200u || uh > 1200u) {
        return false;
    }
    *w = (uint16_t)uw;
    *h = (uint16_t)uh;
    return true;
}

static void on_tnp_irq(uint32_t mask, void *ctx) {
    app_t *app = (app_t *)ctx;
    if (mask & TNP_IRQ_BUTTON) {
        app->irq_exit = true;
    }
}

static void update_layout(app_t *app) {
    app->off_x = ((int)app->disp_w - (int)app->rfb.fb_w) / 2;
    app->off_y = ((int)app->disp_h - (int)app->rfb.fb_h) / 2;
    if (app->disp_fb) {
        memset(app->disp_fb, 0, (size_t)app->disp_w * (size_t)app->disp_h * sizeof(uint32_t));
    }
    if (app->cursor_x >= (int)app->rfb.fb_w) app->cursor_x = (int)app->rfb.fb_w - 1;
    if (app->cursor_y >= (int)app->rfb.fb_h) app->cursor_y = (int)app->rfb.fb_h - 1;
    if (app->cursor_x < 0) app->cursor_x = 0;
    if (app->cursor_y < 0) app->cursor_y = 0;
}

static void flush_dirty(app_t *app) {
    if (!app->have_dirty) {
        return;
    }
    app->have_dirty = false;
    if (!app->tnp_open || !app->rfb.fb) {
        return;
    }
    uint16_t x = app->d_x0;
    uint16_t y = app->d_y0;
    uint16_t w = (uint16_t)(app->d_x1 - app->d_x0);
    uint16_t h = (uint16_t)(app->d_y1 - app->d_y0);
    if (w == 0 || h == 0) {
        return;
    }

    int rc = 0;
    if (app->off_x == 0 && app->off_y == 0) {
        rc = tnp_vdc_send_rect_xrgb32(&app->tnp, app->rfb.fb,
                                      app->rfb.fb_w, app->rfb.fb_w, app->rfb.fb_h,
                                      x, y, w, h, 1000);
    } else if (app->disp_fb) {
        int dst_x0 = (int)x + app->off_x;
        int dst_y0 = (int)y + app->off_y;
        int dst_x1 = dst_x0 + (int)w;
        int dst_y1 = dst_y0 + (int)h;
        if (dst_x0 < 0) dst_x0 = 0;
        if (dst_y0 < 0) dst_y0 = 0;
        if (dst_x1 > (int)app->disp_w) dst_x1 = (int)app->disp_w;
        if (dst_y1 > (int)app->disp_h) dst_y1 = (int)app->disp_h;
        if (dst_x1 <= dst_x0 || dst_y1 <= dst_y0) {
            return;
        }
        for (int dy = dst_y0; dy < dst_y1; dy++) {
            int sy = dy - app->off_y;
            uint32_t *dst = app->disp_fb + (size_t)dy * app->disp_w + (size_t)dst_x0;
            const uint32_t *src = app->rfb.fb + (size_t)sy * app->rfb.fb_w + (size_t)(dst_x0 - app->off_x);
            memcpy(dst, src, (size_t)(dst_x1 - dst_x0) * sizeof(uint32_t));
        }
        rc = tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb,
                                      app->disp_w, app->disp_w, app->disp_h,
                                      (uint16_t)dst_x0, (uint16_t)dst_y0,
                                      (uint16_t)(dst_x1 - dst_x0),
                                      (uint16_t)(dst_y1 - dst_y0), 1000);
    }
    if (rc < 0) {
        app->vdc_errors++;
    } else {
        app->vdc_flushes++;
    }
}

static void on_rfb_dirty(rfb_client_t *c, uint16_t x, uint16_t y,
                         uint16_t w, uint16_t h, void *ctx) {
    app_t *app = (app_t *)ctx;
    if (w == 0 || h == 0 || x >= c->fb_w || y >= c->fb_h) {
        return;
    }
    uint32_t x1 = (uint32_t)x + w;
    uint32_t y1 = (uint32_t)y + h;
    if (x1 > c->fb_w) x1 = c->fb_w;
    if (y1 > c->fb_h) y1 = c->fb_h;
    if (!app->have_dirty) {
        app->d_x0 = x;
        app->d_y0 = y;
        app->d_x1 = (uint16_t)x1;
        app->d_y1 = (uint16_t)y1;
        app->have_dirty = true;
    } else {
        if (x < app->d_x0) app->d_x0 = x;
        if (y < app->d_y0) app->d_y0 = y;
        if (x1 > app->d_x1) app->d_x1 = (uint16_t)x1;
        if (y1 > app->d_y1) app->d_y1 = (uint16_t)y1;
    }
}

static void on_rfb_copyrect(rfb_client_t *c, uint16_t sx, uint16_t sy,
                            uint16_t dx, uint16_t dy, uint16_t w, uint16_t h,
                            void *ctx) {
    app_t *app = (app_t *)ctx;
    if (!app->tnp_open) {
        return;
    }
    if (app->off_x == 0 && app->off_y == 0) {
        flush_dirty(app);
        uint8_t cmd[16];
        int n = tnp_vdc_mem_blit(cmd, sizeof(cmd), 0u, 2048u, sx, sy, w, h, dx, dy);
        if (n > 0 && tnp_session_ep_send(&app->tnp, TNP_EP_VIDEO, cmd, (size_t)n, 1000) == 0) {
            app->vdc_copyrects++;
            return;
        }
    }
    on_rfb_dirty(c, dx, dy, w, h, ctx);
}

static void on_rfb_cursor(rfb_client_t *c, const uint32_t *argb,
                          uint16_t w, uint16_t h, uint16_t hot_x, uint16_t hot_y,
                          void *ctx) {
    app_t *app = (app_t *)ctx;
    (void)c;
    if (!app->hw_cursor_active || !app->tnp_open) {
        return;
    }
    if (!argb || w == 0 || h == 0) {
        (void)tnp_cursor_hide(&app->tnp, 500);
        app->cursor_visible = false;
        return;
    }
    app->hot_x = (int)hot_x;
    app->hot_y = (int)hot_y;
    uint16_t cw = (w > 32u) ? 32u : w;
    uint16_t ch = (h > 32u) ? 32u : h;
    uint32_t scaled[32 * 32];
    memset(scaled, 0, sizeof(scaled));
    for (uint16_t y = 0; y < ch; y++) {
        memcpy(scaled + (size_t)y * cw, argb + (size_t)y * w, (size_t)cw * sizeof(uint32_t));
    }
    if (tnp_cursor_set_argb32(&app->tnp, scaled, cw, ch, app->hot_x, app->hot_y, 500) == 0) {
        app->cursor_visible = true;
        (void)tnp_cursor_move(&app->tnp, app->cursor_x + app->off_x,
                              app->cursor_y + app->off_y, app->hot_x, app->hot_y, 500);
    }
}

static void clear_g1_screen(app_t *app) {
    if (!app->tnp_open) {
        return;
    }
    uint8_t cmd[12];
    int n = tnp_vdc_fill_rect(cmd, sizeof(cmd), 0, 0, app->disp_w, app->disp_h, 0, 0, 0);
    if (n > 0) {
        (void)tnp_session_ep_send(&app->tnp, TNP_EP_VIDEO, cmd, (size_t)n, 1000);
    }
}

static void switch_g1_timing(app_t *app, const tnp_video_timing_t *t) {
    if (!app->tnp_open || !t) {
        return;
    }
    if (tnp_video_init_g1(&app->tnp, t, 3000) == 0) {
        app->timing = *t;
        app->disp_w = t->hactive;
        app->disp_h = t->vactive;
        free(app->disp_fb);
        app->disp_fb = calloc((size_t)app->disp_w * (size_t)app->disp_h, sizeof(uint32_t));
        clear_g1_screen(app);
        if (app->opts.verbose) {
            fprintf(stderr, "panovnc: switched G1 video mode to %ux%u\n",
                    (unsigned)app->disp_w, (unsigned)app->disp_h);
        }
    }
}

static void negotiate_resolution(app_t *app, bool server_resized) {
    if (app->opts.no_hardware) {
        return;
    }
    if (app->rfb.fb_w == app->disp_w && app->rfb.fb_h == app->disp_h) {
        app->waiting_resize = false;
        update_layout(app);
        return;
    }
    if (!app->tried_remote_resize && app->rfb.ext_desktop_size && !server_resized) {
        app->tried_remote_resize = true;
        app->waiting_resize = true;
        app->resize_req_ms = tnp_monotonic_ms();
        if (app->opts.verbose) {
            fprintf(stderr, "panovnc: requesting remote resize %ux%u -> %ux%u\n",
                    (unsigned)app->rfb.fb_w, (unsigned)app->rfb.fb_h,
                    (unsigned)app->disp_w, (unsigned)app->disp_h);
        }
        (void)rfb_send_set_desktop_size(&app->rfb, app->disp_w, app->disp_h);
        return;
    }
    if (!app->opts.geometry) {
        tnp_video_timing_t preset;
        if (tnp_video_preset_timing(app->rfb.fb_w, app->rfb.fb_h, &preset)) {
            switch_g1_timing(app, &preset);
        }
    }
    app->waiting_resize = false;
    update_layout(app);
    clear_g1_screen(app);
}

static void on_rfb_resize(rfb_client_t *c, uint16_t w, uint16_t h,
                          bool extended, void *ctx) {
    app_t *app = (app_t *)ctx;
    (void)c;
    if (app->opts.verbose) {
        fprintf(stderr, "panovnc: desktop resized to %ux%u (ext=%d)\n",
                (unsigned)w, (unsigned)h, extended ? 1 : 0);
    }
    app->have_dirty = false;
    app->waiting_resize = false;
    negotiate_resolution(app, true);
}

static void on_rfb_frame_done(rfb_client_t *c, void *ctx) {
    app_t *app = (app_t *)ctx;
    (void)c;
    flush_dirty(app);
}

static void on_usb_input(const pano_input_ev_t *ev, void *ctx) {
    app_t *app = (app_t *)ctx;
    if (app->opts.view_only || app->rfb.fd < 0) {
        return;
    }
    switch (ev->type) {
    case PANO_EV_KEY: {
        bool down = (ev->value != 0u);
        bool leds_changed = false;
        uint8_t leds = vnc_kbd_state_update(&app->kbd, ev->code, down, &leds_changed);
        uint32_t keysym = vnc_evdev_to_keysym(ev->code, &app->kbd);
        if (app->rfb.qemu_ext_key) {
            uint32_t xt = vnc_evdev_to_xt_keycode(ev->code);
            if (xt != 0u) {
                (void)rfb_send_qemu_key_event(&app->rfb, keysym, xt, down);
            } else if (keysym != 0u) {
                (void)rfb_send_key_event(&app->rfb, keysym, down);
            }
        } else if (keysym != 0u) {
            (void)rfb_send_key_event(&app->rfb, keysym, down);
        }
        if (leds_changed && app->usb_active) {
            (void)tnp_usb_set_kbd_leds(&app->usb, leds, 250);
        }
        break;
    }
    case PANO_EV_REL_MOTION: {
        app->cursor_x += ev->dx;
        app->cursor_y += ev->dy;
        if (app->cursor_x < 0) app->cursor_x = 0;
        if (app->cursor_y < 0) app->cursor_y = 0;
        if (app->cursor_x >= (int)app->rfb.fb_w) app->cursor_x = (int)app->rfb.fb_w - 1;
        if (app->cursor_y >= (int)app->rfb.fb_h) app->cursor_y = (int)app->rfb.fb_h - 1;
        if (app->hw_cursor_active && app->cursor_visible && app->tnp_open) {
            (void)tnp_cursor_move(&app->tnp, app->cursor_x + app->off_x,
                                  app->cursor_y + app->off_y, app->hot_x, app->hot_y, 200);
        }
        (void)rfb_send_pointer_event(&app->rfb, (uint16_t)app->cursor_x,
                                     (uint16_t)app->cursor_y, app->btn_mask);
        break;
    }
    case PANO_EV_BUTTON: {
        uint8_t bit = 0u;
        if (ev->code == 1u) bit = 0x01u;      /* Left */
        else if (ev->code == 2u) bit = 0x02u; /* Middle */
        else if (ev->code == 3u) bit = 0x04u; /* Right */
        if (bit != 0u) {
            if (ev->value) app->btn_mask |= bit;
            else app->btn_mask &= (uint8_t)~bit;
            (void)rfb_send_pointer_event(&app->rfb, (uint16_t)app->cursor_x,
                                         (uint16_t)app->cursor_y, app->btn_mask);
        }
        break;
    }
    case PANO_EV_SCROLL: {
        if (ev->dy != 0) {
            uint8_t bit = (ev->dy > 0) ? 0x08u : 0x10u; /* Up=bit3, Down=bit4 */
            int steps = (ev->dy > 0) ? ev->dy : -ev->dy;
            if (steps > 8) steps = 8;
            for (int i = 0; i < steps; i++) {
                (void)rfb_send_pointer_event(&app->rfb, (uint16_t)app->cursor_x,
                                             (uint16_t)app->cursor_y,
                                             (uint8_t)(app->btn_mask | bit));
                (void)rfb_send_pointer_event(&app->rfb, (uint16_t)app->cursor_x,
                                             (uint16_t)app->cursor_y, app->btn_mask);
            }
        }
        if (ev->dx != 0) {
            uint8_t bit = (ev->dx > 0) ? 0x40u : 0x20u; /* Right=bit6, Left=bit5 */
            int steps = (ev->dx > 0) ? ev->dx : -ev->dx;
            if (steps > 8) steps = 8;
            for (int i = 0; i < steps; i++) {
                (void)rfb_send_pointer_event(&app->rfb, (uint16_t)app->cursor_x,
                                             (uint16_t)app->cursor_y,
                                             (uint8_t)(app->btn_mask | bit));
                (void)rfb_send_pointer_event(&app->rfb, (uint16_t)app->cursor_x,
                                             (uint16_t)app->cursor_y, app->btn_mask);
            }
        }
        break;
    }
    default:
        break;
    }
}

static int init_hardware(app_t *app) {
    if (app->opts.no_hardware) {
        app->disp_w = 1024u;
        app->disp_h = 768u;
        return 0;
    }
    if (!app->opts.pano_ip || !*app->opts.pano_ip) {
        fprintf(stderr, "panovnc: --ip (or $PANO_IP) is required unless --no-hardware is set\n");
        return -1;
    }

    tnp_session_init(&app->tnp);
    if (tnp_session_connect(&app->tnp, app->opts.pano_ip, app->opts.tnp_port, 3000) < 0) {
        fprintf(stderr, "panovnc: TNP connect to %s:%u failed: %s\n",
                app->opts.pano_ip, (unsigned)app->opts.tnp_port, strerror(errno));
        return -1;
    }
    app->tnp_open = true;

    uint32_t board_id = 0, fpga_rev = 0;
    if (tnp_session_cfg_read(&app->tnp, TNP_CFG_BOARD_ID, &board_id, 1500) < 0 ||
        tnp_session_cfg_read(&app->tnp, TNP_CFG_FPGA_REV, &fpga_rev, 1500) < 0) {
        fprintf(stderr, "panovnc: failed reading board identity\n");
        return -1;
    }
    if (board_id != TNP_BOARD_G1) {
        fprintf(stderr, "panovnc: board 0x%08x (%s) is not currently supported (G1 only)\n",
                (unsigned)board_id, tnp_board_name(board_id));
        return -1;
    }
    if (app->opts.verbose) {
        fprintf(stderr, "panovnc: G1 connected at %s:%u (fpga=%s rev=%u.%u)\n",
                app->opts.pano_ip, (unsigned)app->opts.tnp_port,
                tnp_board_fpga(board_id),
                (unsigned)(fpga_rev >> 16), (unsigned)(fpga_rev & 0xFFFFu));
    }

    /* Choose display timing: --geometry override > EDID preferred > 1024x768 */
    bool have_timing = false;
    if (app->opts.geometry) {
        uint16_t gw = 0, gh = 0;
        if (!parse_geom(app->opts.geometry, &gw, &gh) ||
            !tnp_video_preset_timing(gw, gh, &app->timing)) {
            fprintf(stderr, "panovnc: unsupported --geometry '%s'\n", app->opts.geometry);
            return -1;
        }
        have_timing = true;
    } else {
        uint8_t edid[128];
        if (tnp_edid_read(&app->tnp, edid, 1500) == 0 &&
            tnp_edid_validate(edid) &&
            tnp_edid_parse_preferred(edid, &app->timing) &&
            app->timing.hactive >= 640u && app->timing.vactive >= 480u) {
            have_timing = true;
            if (app->opts.verbose) {
                fprintf(stderr, "panovnc: EDID preferred %ux%u (%.1f MHz)\n",
                        (unsigned)app->timing.hactive, (unsigned)app->timing.vactive,
                        (double)app->timing.pixclk_khz / 1000.0);
            }
        }
    }
    if (!have_timing) {
        (void)tnp_video_preset_timing(1024u, 768u, &app->timing);
    }

    if (tnp_ddr_init_g1(&app->tnp, 3000) < 0 ||
        tnp_video_init_g1(&app->tnp, &app->timing, 3000) < 0) {
        fprintf(stderr, "panovnc: G1 DDR/video init failed: %s\n", strerror(errno));
        return -1;
    }
    app->disp_w = app->timing.hactive;
    app->disp_h = app->timing.vactive;
    app->disp_fb = calloc((size_t)app->disp_w * (size_t)app->disp_h, sizeof(uint32_t));
    clear_g1_screen(app);
    (void)tnp_led_set_blue(&app->tnp, TNP_LED_STATE_CONNECTED, 1000);
    (void)tnp_cursor_hide(&app->tnp, 1000);
    tnp_session_set_irq_cb(&app->tnp, on_tnp_irq, app);

    if (!app->opts.no_hw_cursor) {
        app->hw_cursor_active = true;
    }

    if (!app->opts.no_usb && !app->opts.view_only) {
        if (tnp_usb_init_g1(&app->usb, &app->tnp, 1500) == 0) {
            app->usb_active = true;
            if (app->opts.verbose) {
                fprintf(stderr, "panovnc: USB ISP1760 ready CHIP_ID=0x%08x PORTSC1=0x%08x\n",
                        (unsigned)app->usb.chip_id, (unsigned)app->usb.portsc1);
            }
        } else {
            fprintf(stderr, "panovnc: USB init failed (%s); continuing view-only\n",
                    strerror(errno));
        }
    }
    return 0;
}

static void shutdown_hardware(app_t *app) {
    if (app->usb_active) {
        tnp_usb_shutdown(&app->usb);
        app->usb_active = false;
    }
    if (app->tnp_open) {
        (void)tnp_cursor_hide(&app->tnp, 500);
        (void)tnp_session_mem_write(&app->tnp, TNP_MEM_VGA_CTRL, 0u, 500);
        tnp_session_close(&app->tnp);
        app->tnp_open = false;
    }
    free(app->disp_fb);
    app->disp_fb = NULL;
}

static int run_vnc_session(app_t *app, const char *password) {
    char host[256];
    uint16_t port = app->opts.vnc_port;
    if (rfb_parse_host_spec(app->opts.vnc_host_raw, host, sizeof(host),
                            &port, app->opts.vnc_port_explicit) < 0) {
        fprintf(stderr, "panovnc: invalid VNC host '%s'\n", app->opts.vnc_host_raw);
        return -1;
    }

    rfb_init(&app->rfb);
    app->rfb.on_dirty      = on_rfb_dirty;
    app->rfb.on_copyrect   = on_rfb_copyrect;
    app->rfb.on_cursor     = on_rfb_cursor;
    app->rfb.on_resize     = on_rfb_resize;
    app->rfb.on_frame_done = on_rfb_frame_done;
    app->rfb.cb_ctx        = app;

    rfb_connect_opts_t ropts = {
        .host          = host,
        .port          = port,
        .user          = app->opts.user,
        .password      = password,
        .ca_file       = app->opts.ca_file,
        .tls_insecure  = app->opts.tls_insecure,
        .shared        = !app->opts.exclusive,
        .verbose       = app->opts.verbose,
        .timeout_ms    = 10000,
        .encodings_csv = app->opts.encodings,
    };

    if (rfb_connect(&app->rfb, &ropts) < 0) {
        fprintf(stderr, "panovnc: %s\n", app->rfb.err[0] ? app->rfb.err : "connect failed");
        rfb_close(&app->rfb);
        return -1;
    }

    app->have_dirty = false;
    app->tried_remote_resize = false;
    app->waiting_resize = false;
    app->cursor_x = (int)app->rfb.fb_w / 2;
    app->cursor_y = (int)app->rfb.fb_h / 2;
    update_layout(app);

    /* Initial non-incremental update (also discovers ExtendedDesktopSize / QEMU ext key) */
    if (rfb_send_fb_update_req(&app->rfb, 0, 0, app->rfb.fb_w, app->rfb.fb_h, false) < 0) {
        rfb_close(&app->rfb);
        return -1;
    }

    uint64_t start_ms = tnp_monotonic_ms();
    uint64_t last_usb_ms = 0;
    int rc = 0;
    bool did_initial_negotiate = false;

    while (!g_stop && !app->irq_exit) {
        uint64_t now = tnp_monotonic_ms();
        if (app->opts.duration_sec > 0 &&
            (now - start_ms) >= (uint64_t)app->opts.duration_sec * 1000u) {
            break;
        }
        if (app->opts.max_frames > 0 && app->rfb.frames_rx >= app->opts.max_frames) {
            break;
        }

        if (app->waiting_resize && (now - app->resize_req_ms) > 1500u) {
            negotiate_resolution(app, true);
        }

        /* Drain already-buffered RFB/TLS bytes before polling */
        while (rfb_has_pending_rx(&app->rfb) && !g_stop && !app->irq_exit) {
            if (rfb_process_server_msg(&app->rfb) < 0) {
                fprintf(stderr, "panovnc: %s\n", app->rfb.err);
                rc = -1;
                goto done;
            }
            if (!did_initial_negotiate && app->rfb.frames_rx >= 1u) {
                did_initial_negotiate = true;
                negotiate_resolution(app, false);
            }
            if (!app->rfb.update_in_flight) {
                if (rfb_send_fb_update_req(&app->rfb, 0, 0,
                                           app->rfb.fb_w, app->rfb.fb_h, true) < 0) {
                    rc = -1;
                    goto done;
                }
            }
        }

        struct pollfd pfds[2];
        nfds_t nfds = 0;
        int rfb_idx = -1, tnp_idx = -1;
        if (app->rfb.fd >= 0) {
            rfb_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = app->rfb.fd, .events = POLLIN, .revents = 0 };
        }
        if (app->tnp_open && tnp_session_fd(&app->tnp) >= 0) {
            tnp_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = tnp_session_fd(&app->tnp), .events = POLLIN, .revents = 0 };
        }

        int wait_ms = app->usb_active ? 4 : 50;
        int pr = poll(pfds, nfds, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            rc = -1;
            break;
        }

        if (rfb_idx >= 0 && (pfds[rfb_idx].revents & (POLLIN | POLLERR | POLLHUP))) {
            if (rfb_process_server_msg(&app->rfb) < 0) {
                fprintf(stderr, "panovnc: %s\n", app->rfb.err);
                rc = -1;
                break;
            }
            if (!did_initial_negotiate && app->rfb.frames_rx >= 1u) {
                did_initial_negotiate = true;
                negotiate_resolution(app, false);
            }
            if (!app->rfb.update_in_flight) {
                if (rfb_send_fb_update_req(&app->rfb, 0, 0,
                                           app->rfb.fb_w, app->rfb.fb_h, true) < 0) {
                    rc = -1;
                    break;
                }
            }
        }

        if (tnp_idx >= 0 && (pfds[tnp_idx].revents & POLLIN)) {
            if (tnp_session_poll(&app->tnp, 0) < 0) {
                fprintf(stderr, "panovnc: TNP session reset by peer\n");
                rc = 0;
                app->irq_exit = true;
                break;
            }
        }

        now = tnp_monotonic_ms();
        if (app->usb_active && (now - last_usb_ms) >= 4u) {
            last_usb_ms = now;
            (void)tnp_usb_poll_hid(&app->usb, on_usb_input, app, 200);
        }
    }

done:
    if (app->opts.verbose) {
        fprintf(stderr,
                "panovnc: session ended frames=%lu rects=%lu vdc_flushes=%lu copyrects=%lu vdc_err=%lu\n",
                (unsigned long)app->rfb.frames_rx,
                (unsigned long)app->rfb.rects_rx,
                (unsigned long)app->vdc_flushes,
                (unsigned long)app->vdc_copyrects,
                (unsigned long)app->vdc_errors);
    }
    rfb_close(&app->rfb);
    return rc;
}

int main(int argc, char **argv) {
    app_t app;
    memset(&app, 0, sizeof(app));
    app.opts.pano_ip = getenv("PANO_IP");
    const char *env_tp = getenv("PANO_TNP_PORT");
    app.opts.tnp_port = (env_tp && *env_tp) ? (uint16_t)atoi(env_tp) : TNP_STREAM_PORT;
    app.opts.vnc_port = 5900u;
    app.opts.user = getenv("PANO_VNC_USER");

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--ip") == 0 && i + 1 < argc) {
            app.opts.pano_ip = argv[++i];
        } else if (strcmp(argv[i], "--tnp-port") == 0 && i + 1 < argc) {
            app.opts.tnp_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--mac") == 0 && i + 1 < argc) {
            app.opts.mac = argv[++i];
        } else if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            app.opts.vnc_host_raw = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            app.opts.vnc_port = (uint16_t)atoi(argv[++i]);
            app.opts.vnc_port_explicit = true;
        } else if (strcmp(argv[i], "--user") == 0 && i + 1 < argc) {
            app.opts.user = argv[++i];
        } else if (strcmp(argv[i], "--passwd-file") == 0 && i + 1 < argc) {
            app.opts.passwd_file = argv[++i];
        } else if (strcmp(argv[i], "--ca-file") == 0 && i + 1 < argc) {
            app.opts.ca_file = argv[++i];
        } else if (strcmp(argv[i], "--encodings") == 0 && i + 1 < argc) {
            app.opts.encodings = argv[++i];
        } else if (strcmp(argv[i], "--geometry") == 0 && i + 1 < argc) {
            app.opts.geometry = argv[++i];
        } else if (strcmp(argv[i], "--tls-insecure") == 0) {
            app.opts.tls_insecure = true;
        } else if (strcmp(argv[i], "--exclusive") == 0) {
            app.opts.exclusive = true;
        } else if (strcmp(argv[i], "--view-only") == 0) {
            app.opts.view_only = true;
        } else if (strcmp(argv[i], "--no-usb") == 0) {
            app.opts.no_usb = true;
        } else if (strcmp(argv[i], "--no-hw-cursor") == 0) {
            app.opts.no_hw_cursor = true;
        } else if (strcmp(argv[i], "--no-hardware") == 0) {
            app.opts.no_hardware = true;
        } else if (strcmp(argv[i], "--reconnect") == 0 && i + 1 < argc) {
            app.opts.reconnect_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            app.opts.duration_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) {
            app.opts.max_frames = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--verbose") == 0 || strcmp(argv[i], "-v") == 0) {
            app.opts.verbose = true;
        } else {
            fprintf(stderr, "panovnc: unknown option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    if (!app.opts.vnc_host_raw || !*app.opts.vnc_host_raw) {
        fprintf(stderr, "panovnc: --host is required\n");
        usage(argv[0]);
        return 2;
    }

    char password[256];
    password[0] = '\0';
    if (app.opts.passwd_file) {
        if (vnc_load_password_file(app.opts.passwd_file, password, sizeof(password)) < 0) {
            fprintf(stderr, "panovnc: failed reading password file '%s'\n", app.opts.passwd_file);
            return 1;
        }
    } else {
        const char *env_pw = getenv("PANO_VNC_PASSWORD");
        if (env_pw) {
            snprintf(password, sizeof(password), "%s", env_pw);
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    if (init_hardware(&app) < 0) {
        shutdown_hardware(&app);
        memset(password, 0, sizeof(password));
        return 1;
    }

    int exit_code = 0;
    for (;;) {
        int rc = run_vnc_session(&app, password);
        if (rc < 0 && app.opts.reconnect_sec <= 0) {
            exit_code = 1;
            break;
        }
        if (g_stop || app.irq_exit || app.opts.reconnect_sec <= 0) {
            break;
        }
        if (app.opts.duration_sec > 0 || app.opts.max_frames > 0) {
            break;
        }
        if (app.opts.verbose) {
            fprintf(stderr, "panovnc: reconnecting in %d s...\n", app.opts.reconnect_sec);
        }
        for (int s = 0; s < app.opts.reconnect_sec && !g_stop && !app.irq_exit; s++) {
            struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
            nanosleep(&ts, NULL);
        }
    }

    shutdown_hardware(&app);
    memset(password, 0, sizeof(password));
    return exit_code;
}
