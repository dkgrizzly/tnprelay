#include "audio.h"
#include "keymap.h"
#include "tnp/login_ui.h"
#include "util.h"

#include "tnp/audio.h"
#include "tnp/audio_ipc.h"
#include "tnp/protocol.h"
#include "tnp/session.h"
#include "tnp/usb.h"
#include "tnp/video.h"

#include <freerdp/addin.h>
#include <freerdp/channels/disp.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/client.h>
#include <freerdp/client/audin.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/client/disp.h>
#include <freerdp/client/rdpsnd.h>
#include <freerdp/codec/audio.h>
#include <freerdp/codec/color.h>
#include <freerdp/error.h>
#include <freerdp/event.h>
#include <freerdp/freerdp.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/gdi/gfx.h>
#include <freerdp/graphics.h>
#include <freerdp/input.h>
#include <freerdp/settings.h>
#include <freerdp/settings_keys.h>
#include <winpr/synch.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define AUDIO_TX_RING_CAP 16384u

typedef enum {
    PANO_AUD_MODE_AUTO     = 0,
    PANO_AUD_MODE_RDP      = 1,
    PANO_AUD_MODE_PIPEWIRE = 2,
    PANO_AUD_MODE_NONE     = 3,
} pano_audio_mode_t;

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

typedef struct {
    const char *pano_ip;
    uint16_t    tnp_port;
    const char *mac;
    const char *rdp_host_raw;
    uint16_t    rdp_port;
    bool        rdp_port_explicit;
    const char *user;
    const char *domain;
    const char *passwd_file;
    const char *geometry;
    bool        cert_ignore;
    bool        cert_tofu;
    bool        no_nla;
    bool        no_gfx;
    bool        view_only;
    bool        no_usb;
    bool        no_hw_cursor;
    bool        no_hardware;
    bool        no_mic;
    bool        verbose;
    pano_audio_mode_t audio_mode;
    uint32_t    audio_rate;
    const char *audio_socket;
    const char *audio_bin;
    login_gravity_t login_gravity;
    int         login_margin_x;
    int         login_margin_y;
    const char *login_background;
    bool        no_hostname;
    uint32_t    login_timeout_sec;
    int         reconnect_sec;
    int         duration_sec;
    uint64_t    max_frames;
} cli_opts_t;

typedef struct {
    rdpPointer pointer;
    uint32_t   pixels[32u * 32u];
    int        hot_x;
    int        hot_y;
    bool       valid;
} pano_rdp_pointer_t;

typedef struct {
    cli_opts_t           opts;
    pthread_mutex_t      tnp_mu;
    tnp_session_t        tnp;
    bool                 tnp_open;
    tnp_usb_t            usb;
    bool                 usb_active;
    tnp_audio_t          audio;
    bool                 audio_active;
    pthread_mutex_t      audio_mu;
    int8_t               audio_tx_ring[AUDIO_TX_RING_CAP];
    size_t               audio_tx_head;
    size_t               audio_tx_tail;
    size_t               audio_tx_count;
    rdp_audio_resampler_t tx_rs;
    rdp_audio_resampler_t rx_rs;
    bool                 rdpsnd_loaded;
    bool                 rdpsnd_open;
    AUDIO_FORMAT         rdpsnd_fmt;
    uint8_t              rdpsnd_vol_pct;
    bool                 rdpsnd_muted;
    uint64_t             rdpsnd_pkts;
    bool                 audin_loaded;
    bool                 audin_open;
    AUDIO_FORMAT         audin_fmt;
    UINT32               audin_frames_per_pkt;
    AudinReceive         audin_receive;
    void                *audin_userdata;
    int16_t              audin_stage[4096];
    size_t               audin_stage_samples;
    uint64_t             audin_pkts;
    bool                 audio_pw_started;
    char                 audio_sock_path[128];
    int                  audio_listen_fd;
    int                  audio_client_fd;
    pid_t                audio_pid;
    bool                 pw_tx_active;
    bool                 pw_rx_active;
    bool                 hw_cursor_active;
    bool                 irq_exit;

    uint16_t             disp_w;
    uint16_t             disp_h;
    tnp_video_timing_t   timing;
    uint32_t            *disp_fb;
    size_t               disp_fb_cap_px;
    int                  off_x;
    int                  off_y;
    uint16_t             fb_w;
    uint16_t             fb_h;

    rdp_kbd_state_t      kbd;
    int                  cursor_x;
    int                  cursor_y;
    int                  hot_x;
    int                  hot_y;
    bool                 cursor_visible;

    uint64_t             frames_rx;
    uint64_t             rects_flushed;
    uint64_t             vdc_flushes;
    uint64_t             vdc_errors;
    uint64_t             pointer_updates;
    bool                 disp_sent_layout;

    bool                 auth_prompt_needed;
    bool                 using_ui_creds;
    char                 ui_domain[128];
    char                 ui_user[128];
    char                 ui_pass[128];
    const char          *cli_password;

    pEndPaint            orig_end_paint;
    pDesktopResize       orig_desktop_resize;
    RdpgfxClientContext *gfx_ctx;
    DispClientContext   *disp_ctx;
    rdpContext          *rdp_ctx;
} app_t;

typedef struct {
    rdpContext ctx;
    app_t     *app;
} pano_rdp_ctx_t;

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s --host <rdp-host> [options]\n"
        "Options:\n"
        "  --ip <addr>            Pano Logic G1 IP (default: $PANO_IP)\n"
        "  --tnp-port <port>      Pano TNP UDP port (default: $PANO_TNP_PORT or 8321)\n"
        "  --mac <mac>            Unit MAC (informational, for panod)\n"
        "  --host <host>          RDP server host (supports host:port or [ipv6]:port)\n"
        "  --port <port>          RDP TCP port (default: 3389)\n"
        "  --user <name>          Username (default: $PANO_RDP_USER)\n"
        "  --domain <domain>      Domain/workgroup (default: $PANO_RDP_DOMAIN)\n"
        "  --passwd-file <path>   Plaintext password file (default env: $PANO_RDP_PASSWORD)\n"
        "  --cert-ignore          Ignore TLS certificate verification (self-signed certs)\n"
        "  --cert-tofu            Trust-on-first-use (store unknown certs, reject changes)\n"
        "  --no-nla               Disable NLA/CredSSP (fall back to TLS/RDP security)\n"
        "  --no-gfx               Disable RDPGFX pipeline (use GDI/RFX updates)\n"
        "  --geometry <WxH>       Force display mode (default: EDID or 1024x768)\n"
        "  --view-only            Do not forward keyboard/mouse input\n"
        "  --no-usb               Disable G1 ISP1760 USB HID input\n"
        "  --no-hw-cursor         Disable G1 EP5 hardware cursor\n"
        "  --no-hardware          Connect to RDP without Pano hardware (smoke test)\n"
        "  --audio <mode>         Audio mode: auto | rdp | pipewire | none (default: auto)\n"
        "  --no-audio             Disable audio (alias for --audio none)\n"
        "  --no-mic               Disable AUDIN microphone capture\n"
        "  --audio-rate <hz>      Audio sample rate: 48000|44100|22050|8000 (default: 48000)\n"
        "  --audio-socket <path>  AF_UNIX SOCK_SEQPACKET path for pano-audio\n"
        "  --audio-bin <path>     Path to pano-audio binary\n"
        "  --login-gravity <g>    Login window position: nw|n|ne|e|se|s|sw|w|c (default: c)\n"
        "  --login-margin <N|X,Y> Login window edge margin in pixels (default: 32,32)\n"
        "  --login-background <f> Optional .png or .jpg background for login screen\n"
        "  --no-hostname          Suppress hostname / IP display in login window\n"
        "  --login-timeout <n>    Exit login screen after <n>[s|m] of inactivity\n"
        "  --reconnect <sec>      Reconnect on RDP disconnect after N seconds (default: 0=exit)\n"
        "  --duration <sec>       Exit cleanly after N seconds (testing)\n"
        "  --max-frames <n>       Exit cleanly after N painted frames (testing)\n"
        "  --verbose              Log protocol, resize, pointer, and flush details\n"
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

static void clear_g1_screen(app_t *app) {
    pthread_mutex_lock(&app->tnp_mu);
    if (app->tnp_open) {
        uint8_t cmd[12];
        int n = tnp_vdc_fill_rect(cmd, sizeof(cmd), 0, 0, app->disp_w, app->disp_h, 0, 0, 0);
        if (n > 0) {
            (void)tnp_session_ep_send(&app->tnp, TNP_EP_VIDEO, cmd, (size_t)n, 1000);
        }
    }
    pthread_mutex_unlock(&app->tnp_mu);
}

static void update_layout(app_t *app, uint16_t fb_w, uint16_t fb_h) {
    pthread_mutex_lock(&app->tnp_mu);
    app->fb_w = fb_w;
    app->fb_h = fb_h;
    app->off_x = ((int)app->disp_w - (int)fb_w) / 2;
    app->off_y = ((int)app->disp_h - (int)fb_h) / 2;

    if (!app->opts.no_hardware && (app->off_x != 0 || app->off_y != 0)) {
        size_t need = (size_t)app->disp_w * (size_t)app->disp_h;
        if (need > app->disp_fb_cap_px) {
            uint32_t *nb = (uint32_t *)realloc(app->disp_fb, need * sizeof(uint32_t));
            if (nb) {
                app->disp_fb = nb;
                app->disp_fb_cap_px = need;
            }
        }
        if (app->disp_fb) {
            memset(app->disp_fb, 0, need * sizeof(uint32_t));
        }
    }

    if (fb_w > 0u && app->cursor_x >= (int)fb_w) app->cursor_x = (int)fb_w - 1;
    if (fb_h > 0u && app->cursor_y >= (int)fb_h) app->cursor_y = (int)fb_h - 1;
    if (app->cursor_x < 0) app->cursor_x = 0;
    if (app->cursor_y < 0) app->cursor_y = 0;
    pthread_mutex_unlock(&app->tnp_mu);
}

static void flush_rect_to_vdc(app_t *app, rdpGdi *gdi, int rx, int ry, int rw, int rh) {
    if (!gdi || !gdi->primary_buffer || rw <= 0 || rh <= 0) {
        return;
    }
    if (rx < 0) { rw += rx; rx = 0; }
    if (ry < 0) { rh += ry; ry = 0; }
    if (rx + rw > gdi->width)  rw = gdi->width - rx;
    if (ry + rh > gdi->height) rh = gdi->height - ry;
    if (rw <= 0 || rh <= 0) {
        return;
    }

    app->rects_flushed++;
    const uint32_t *fb = (const uint32_t *)gdi->primary_buffer;
    uint32_t stride_px = gdi->stride / 4u;
    if (stride_px < (uint32_t)gdi->width) {
        return;
    }

    pthread_mutex_lock(&app->tnp_mu);
    if (!app->tnp_open) {
        pthread_mutex_unlock(&app->tnp_mu);
        return;
    }

    int rc = 0;
    if (app->off_x == 0 && app->off_y == 0) {
        rc = tnp_vdc_send_rect_xrgb32(&app->tnp, fb, stride_px,
                                      (uint16_t)gdi->width, (uint16_t)gdi->height,
                                      (uint16_t)rx, (uint16_t)ry,
                                      (uint16_t)rw, (uint16_t)rh, 1000);
    } else if (app->disp_fb) {
        int dst_x0 = rx + app->off_x;
        int dst_y0 = ry + app->off_y;
        int dst_x1 = dst_x0 + rw;
        int dst_y1 = dst_y0 + rh;
        if (dst_x0 < 0) dst_x0 = 0;
        if (dst_y0 < 0) dst_y0 = 0;
        if (dst_x1 > (int)app->disp_w) dst_x1 = (int)app->disp_w;
        if (dst_y1 > (int)app->disp_h) dst_y1 = (int)app->disp_h;
        if (dst_x1 <= dst_x0 || dst_y1 <= dst_y0) {
            pthread_mutex_unlock(&app->tnp_mu);
            return;
        }
        for (int dy = dst_y0; dy < dst_y1; dy++) {
            int sy = dy - app->off_y;
            uint32_t *dst = app->disp_fb + (size_t)dy * app->disp_w + (size_t)dst_x0;
            const uint32_t *src = fb + (size_t)sy * stride_px + (size_t)(dst_x0 - app->off_x);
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
    pthread_mutex_unlock(&app->tnp_mu);
}

static BOOL on_end_paint(rdpContext *context) {
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;
    rdpGdi *gdi = context->gdi;
    bool painted = false;

    if (gdi && gdi->primary && gdi->primary->hdc && gdi->primary->hdc->hwnd) {
        HGDI_WND hwnd = gdi->primary->hdc->hwnd;
        if (hwnd->ninvalid > 0 && hwnd->cinvalid) {
            for (INT32 i = 0; i < hwnd->ninvalid; i++) {
                GDI_RGN *r = &hwnd->cinvalid[i];
                if (!r->null && r->w > 0 && r->h > 0) {
                    flush_rect_to_vdc(app, gdi, r->x, r->y, r->w, r->h);
                    painted = true;
                }
            }
        } else if (hwnd->invalid && !hwnd->invalid->null &&
                   hwnd->invalid->w > 0 && hwnd->invalid->h > 0) {
            flush_rect_to_vdc(app, gdi, hwnd->invalid->x, hwnd->invalid->y,
                              hwnd->invalid->w, hwnd->invalid->h);
            painted = true;
        }
    }

    if (painted) {
        app->frames_rx++;
        if (app->opts.verbose && (app->frames_rx == 1u || (app->frames_rx % 30u) == 0u)) {
            fprintf(stderr,
                    "panordp: frame=%lu rects=%lu vdc_flushes=%lu vdc_err=%lu size=%dx%d\n",
                    (unsigned long)app->frames_rx,
                    (unsigned long)app->rects_flushed,
                    (unsigned long)app->vdc_flushes,
                    (unsigned long)app->vdc_errors,
                    gdi ? gdi->width : 0,
                    gdi ? gdi->height : 0);
        }
    }

    if (app->orig_end_paint) {
        return app->orig_end_paint(context);
    }
    return TRUE;
}

static BOOL on_desktop_resize(rdpContext *context) {
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;
    UINT32 w = freerdp_settings_get_uint32(context->settings, FreeRDP_DesktopWidth);
    UINT32 h = freerdp_settings_get_uint32(context->settings, FreeRDP_DesktopHeight);

    if (app->opts.verbose) {
        fprintf(stderr, "panordp: DesktopResize -> %ux%u\n", (unsigned)w, (unsigned)h);
    }
    if (!context->gdi || w == 0u || h == 0u) {
        return TRUE;
    }
    if ((int)w == context->gdi->width && (int)h == context->gdi->height) {
        return TRUE;
    }
    if (!gdi_resize(context->gdi, w, h)) {
        fprintf(stderr, "panordp: gdi_resize(%u, %u) failed\n", (unsigned)w, (unsigned)h);
        return FALSE;
    }
    update_layout(app, (uint16_t)w, (uint16_t)h);
    clear_g1_screen(app);
    if (app->orig_desktop_resize) {
        return app->orig_desktop_resize(context);
    }
    return TRUE;
}

static BOOL on_pointer_new(rdpContext *context, rdpPointer *pointer) {
    (void)context;
    pano_rdp_pointer_t *pp = (pano_rdp_pointer_t *)pointer;
    pp->valid = false;

    if (!pointer || pointer->width == 0u || pointer->height == 0u ||
        pointer->width > 512u || pointer->height > 512u) {
        return TRUE;
    }

    size_t npx = (size_t)pointer->width * (size_t)pointer->height;
    uint32_t *tmp = (uint32_t *)calloc(npx, sizeof(uint32_t));
    if (!tmp) {
        return FALSE;
    }

    BOOL ok = freerdp_image_copy_from_pointer_data(
        (BYTE *)tmp, PIXEL_FORMAT_BGRA32,
        pointer->width * 4u, 0, 0,
        pointer->width, pointer->height,
        pointer->xorMaskData, pointer->lengthXorMask,
        pointer->andMaskData, pointer->lengthAndMask,
        pointer->xorBpp, NULL);
    if (ok) {
        rdp_pointer_crop_32x32(tmp, pointer->width, pointer->height,
                               (int)pointer->xPos, (int)pointer->yPos,
                               pp->pixels, &pp->hot_x, &pp->hot_y);
        pp->valid = true;
    }
    free(tmp);
    return TRUE;
}

static void on_pointer_free(rdpContext *context, rdpPointer *pointer) {
    (void)context;
    (void)pointer;
}

static BOOL on_pointer_set(rdpContext *context, rdpPointer *pointer) {
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;
    pano_rdp_pointer_t *pp = (pano_rdp_pointer_t *)pointer;
    if (!app->hw_cursor_active || !pp || !pp->valid) {
        return TRUE;
    }
    pthread_mutex_lock(&app->tnp_mu);
    if (app->tnp_open) {
        app->hot_x = pp->hot_x;
        app->hot_y = pp->hot_y;
        app->cursor_visible = true;
        app->pointer_updates++;
        (void)tnp_cursor_set_argb32(&app->tnp, pp->pixels, 32u, 32u,
                                    app->hot_x, app->hot_y, 500);
        (void)tnp_cursor_move(&app->tnp,
                              app->cursor_x + app->off_x,
                              app->cursor_y + app->off_y,
                              app->hot_x, app->hot_y, 500);
    }
    pthread_mutex_unlock(&app->tnp_mu);
    return TRUE;
}

static BOOL on_pointer_set_null(rdpContext *context) {
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;
    if (app->hw_cursor_active) {
        pthread_mutex_lock(&app->tnp_mu);
        if (app->tnp_open) {
            app->cursor_visible = false;
            (void)tnp_cursor_hide(&app->tnp, 500);
        }
        pthread_mutex_unlock(&app->tnp_mu);
    }
    return TRUE;
}

static BOOL on_pointer_set_default(rdpContext *context) {
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;
    if (app->hw_cursor_active) {
        pthread_mutex_lock(&app->tnp_mu);
        if (app->tnp_open) {
            app->cursor_visible = false;
            (void)tnp_cursor_hide(&app->tnp, 500);
        }
        pthread_mutex_unlock(&app->tnp_mu);
    }
    return TRUE;
}

static BOOL on_pointer_set_pos(rdpContext *context, UINT32 x, UINT32 y) {
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;
    pthread_mutex_lock(&app->tnp_mu);
    app->cursor_x = (int)x;
    app->cursor_y = (int)y;
    if (app->hw_cursor_active && app->tnp_open && app->cursor_visible) {
        (void)tnp_cursor_move(&app->tnp,
                              app->cursor_x + app->off_x,
                              app->cursor_y + app->off_y,
                              app->hot_x, app->hot_y, 500);
    }
    pthread_mutex_unlock(&app->tnp_mu);
    return TRUE;
}

static UINT on_disp_caps(DispClientContext *disp, UINT32 max_monitors,
                         UINT32 factor_a, UINT32 factor_b) {
    (void)max_monitors;
    (void)factor_a;
    (void)factor_b;
    app_t *app = (app_t *)disp->custom;
    if (!app || app->disp_sent_layout || !disp->SendMonitorLayout) {
        return CHANNEL_RC_OK;
    }
    if (app->opts.verbose) {
        fprintf(stderr, "panordp: DISP channel ready (target=%ux%u, current=%ux%u)\n",
                (unsigned)app->disp_w, (unsigned)app->disp_h,
                (unsigned)app->fb_w, (unsigned)app->fb_h);
    }
    if (!app->opts.no_hardware &&
        (app->disp_w != app->fb_w || app->disp_h != app->fb_h) &&
        app->disp_w >= DISPLAY_CONTROL_MIN_MONITOR_WIDTH &&
        app->disp_h >= DISPLAY_CONTROL_MIN_MONITOR_HEIGHT) {
        DISPLAY_CONTROL_MONITOR_LAYOUT layout;
        memset(&layout, 0, sizeof(layout));
        layout.Flags = DISPLAY_CONTROL_MONITOR_PRIMARY;
        layout.Width = app->disp_w;
        layout.Height = app->disp_h;
        layout.DesktopScaleFactor = 100u;
        layout.DeviceScaleFactor = 100u;
        app->disp_sent_layout = true;
        if (app->opts.verbose) {
            fprintf(stderr, "panordp: requesting DISP layout %ux%u\n",
                    (unsigned)app->disp_w, (unsigned)app->disp_h);
        }
        return disp->SendMonitorLayout(disp, 1u, &layout);
    }
    return CHANNEL_RC_OK;
}

static void on_channel_connected(void *context, const ChannelConnectedEventArgs *e) {
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;
    if (!e || !e->name) {
        return;
    }
    if (strcmp(e->name, RDPGFX_DVC_CHANNEL_NAME) == 0 && e->pInterface) {
        app->gfx_ctx = (RdpgfxClientContext *)e->pInterface;
        if (pctx->ctx.gdi) {
            (void)gdi_graphics_pipeline_init(pctx->ctx.gdi, app->gfx_ctx);
        }
        if (app->opts.verbose) {
            fprintf(stderr, "panordp: RDPGFX channel connected\n");
        }
    } else if (strcmp(e->name, DISP_DVC_CHANNEL_NAME) == 0 && e->pInterface) {
        app->disp_ctx = (DispClientContext *)e->pInterface;
        app->disp_ctx->custom = app;
        app->disp_ctx->DisplayControlCaps = on_disp_caps;
        if (app->opts.verbose) {
            fprintf(stderr, "panordp: DISP channel connected\n");
        }
    }
}

static void on_channel_disconnected(void *context, const ChannelDisconnectedEventArgs *e) {
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;
    if (!e || !e->name) {
        return;
    }
    if (strcmp(e->name, RDPGFX_DVC_CHANNEL_NAME) == 0 && e->pInterface) {
        if (pctx->ctx.gdi) {
            gdi_graphics_pipeline_uninit(pctx->ctx.gdi, (RdpgfxClientContext *)e->pInterface);
        }
        app->gfx_ctx = NULL;
    } else if (strcmp(e->name, DISP_DVC_CHANNEL_NAME) == 0) {
        app->disp_ctx = NULL;
    }
}

static BOOL on_load_channels(freerdp *instance) {
    if (!instance || !instance->context) {
        return FALSE;
    }
    return freerdp_client_load_addins(instance->context->channels, instance->context->settings);
}

static BOOL on_pre_connect(freerdp *instance) {
    rdpContext *context = instance->context;
    if (!context || !context->pubSub) {
        return FALSE;
    }
    PubSub_SubscribeChannelConnected(context->pubSub, on_channel_connected);
    PubSub_SubscribeChannelDisconnected(context->pubSub, on_channel_disconnected);
    return TRUE;
}

static BOOL on_post_connect(freerdp *instance) {
    rdpContext *context = instance->context;
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)context;
    app_t *app = pctx->app;

    if (!gdi_init(instance, PIXEL_FORMAT_BGRX32)) {
        fprintf(stderr, "panordp: gdi_init(BGRX32) failed\n");
        return FALSE;
    }

    if (app->gfx_ctx && context->gdi) {
        (void)gdi_graphics_pipeline_init(context->gdi, app->gfx_ctx);
    }

    app->orig_end_paint = context->update->EndPaint;
    context->update->EndPaint = on_end_paint;
    app->orig_desktop_resize = context->update->DesktopResize;
    context->update->DesktopResize = on_desktop_resize;

    if (app->hw_cursor_active && context->graphics) {
        rdpPointer *proto = Pointer_Alloc(context);
        if (proto) {
            proto->size = sizeof(pano_rdp_pointer_t);
            proto->New = on_pointer_new;
            proto->Free = on_pointer_free;
            proto->Set = on_pointer_set;
            proto->SetNull = on_pointer_set_null;
            proto->SetDefault = on_pointer_set_default;
            proto->SetPosition = on_pointer_set_pos;
            graphics_register_pointer(context->graphics, proto);
            free(proto);
        }
    }

    update_layout(app, (uint16_t)context->gdi->width, (uint16_t)context->gdi->height);
    if (app->opts.verbose) {
        fprintf(stderr, "panordp: connected desktop=%dx%d display=%ux%u offset=(%d,%d)\n",
                context->gdi->width, context->gdi->height,
                (unsigned)app->disp_w, (unsigned)app->disp_h,
                app->off_x, app->off_y);
    }
    return TRUE;
}

static void on_post_disconnect(freerdp *instance) {
    rdpContext *context = instance->context;
    if (!context) {
        return;
    }
    if (context->pubSub) {
        PubSub_UnsubscribeChannelConnected(context->pubSub, on_channel_connected);
        PubSub_UnsubscribeChannelDisconnected(context->pubSub, on_channel_disconnected);
    }
    gdi_free(instance);
}

static DWORD on_verify_cert_ex(freerdp *instance, const char *host, UINT16 port,
                                const char *common_name, const char *subject,
                                const char *issuer, const char *fingerprint, DWORD flags) {
    (void)common_name;
    (void)subject;
    (void)issuer;
    (void)flags;
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)instance->context;
    app_t *app = pctx->app;

    if (app->opts.cert_ignore) {
        if (app->opts.verbose) {
            fprintf(stderr, "panordp: accepting untrusted cert for %s:%u (--cert-ignore)\n",
                    host ? host : "", (unsigned)port);
        }
        return 2u; /* accept for this session */
    }
    if (app->opts.cert_tofu) {
        fprintf(stderr, "panordp: trusting new cert for %s:%u via TOFU (%s)\n",
                host ? host : "", (unsigned)port, fingerprint ? fingerprint : "");
        return 1u; /* accept and store */
    }
    fprintf(stderr,
            "panordp: TLS certificate verification failed for %s:%u (use --cert-tofu or --cert-ignore)\n",
            host ? host : "", (unsigned)port);
    return 0u; /* deny */
}

static DWORD on_verify_changed_cert_ex(freerdp *instance, const char *host, UINT16 port,
                                        const char *common_name, const char *subject,
                                        const char *issuer, const char *new_fp,
                                        const char *old_subject, const char *old_issuer,
                                        const char *old_fp, DWORD flags) {
    (void)common_name;
    (void)subject;
    (void)issuer;
    (void)new_fp;
    (void)old_subject;
    (void)old_issuer;
    (void)old_fp;
    (void)flags;
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)instance->context;
    app_t *app = pctx->app;

    if (app->opts.cert_ignore) {
        return 2u;
    }
    fprintf(stderr, "panordp: TLS certificate CHANGED for %s:%u - rejecting!\n",
            host ? host : "", (unsigned)port);
    return 0u;
}

static void on_usb_input(const pano_input_ev_t *ev, void *ctx) {
    app_t *app = (app_t *)ctx;
    if (!ev || app->opts.view_only || !app->rdp_ctx || !app->rdp_ctx->input) {
        return;
    }
    rdpInput *input = app->rdp_ctx->input;

    switch (ev->type) {
    case PANO_EV_KEY: {
        bool down = (ev->value != 0);
        bool repeat = (ev->value == 2);
        bool leds_changed = false;
        uint8_t leds = rdp_kbd_state_update(&app->kbd, ev->code, down, &leds_changed);
        if (leds_changed) {
            if (app->usb_active) {
                pthread_mutex_lock(&app->tnp_mu);
                (void)tnp_usb_set_kbd_leds(&app->usb, leds, 200);
                pthread_mutex_unlock(&app->tnp_mu);
            }
            (void)freerdp_input_send_synchronize_event(input, rdp_kbd_sync_flags(&app->kbd));
        }
        uint32_t sc = rdp_evdev_to_scancode(ev->code);
        if (sc != 0u) {
            (void)freerdp_input_send_keyboard_event_ex(input, down, repeat, sc);
        }
        break;
    }
    case PANO_EV_REL_MOTION:
        if (app->fb_w > 0u && app->fb_h > 0u) {
            pthread_mutex_lock(&app->tnp_mu);
            app->cursor_x += ev->dx;
            app->cursor_y += ev->dy;
            if (app->cursor_x < 0) app->cursor_x = 0;
            if (app->cursor_y < 0) app->cursor_y = 0;
            if (app->cursor_x >= (int)app->fb_w) app->cursor_x = (int)app->fb_w - 1;
            if (app->cursor_y >= (int)app->fb_h) app->cursor_y = (int)app->fb_h - 1;
            int cx = app->cursor_x;
            int cy = app->cursor_y;
            if (app->hw_cursor_active && app->tnp_open && app->cursor_visible) {
                (void)tnp_cursor_move(&app->tnp,
                                      cx + app->off_x,
                                      cy + app->off_y,
                                      app->hot_x, app->hot_y, 200);
            }
            pthread_mutex_unlock(&app->tnp_mu);
            (void)freerdp_input_send_mouse_event(input, PTR_FLAGS_MOVE,
                                                 (UINT16)cx, (UINT16)cy);
        }
        break;
    case PANO_EV_BUTTON: {
        UINT16 flags = 0u;
        if (ev->code == 1u)      flags = PTR_FLAGS_BUTTON1; /* Left */
        else if (ev->code == 2u) flags = PTR_FLAGS_BUTTON3; /* Middle */
        else if (ev->code == 3u) flags = PTR_FLAGS_BUTTON2; /* Right */
        if (flags != 0u) {
            if (ev->value != 0) flags |= PTR_FLAGS_DOWN;
            (void)freerdp_input_send_mouse_event(input, flags,
                                                 (UINT16)app->cursor_x, (UINT16)app->cursor_y);
        }
        break;
    }
    case PANO_EV_SCROLL:
        if (ev->dy != 0) {
            int ticks = ev->dy;
            int step = 0x78 * (ticks < 0 ? -ticks : ticks);
            if (step > 0xFF) step = 0xFF;
            UINT16 flags = PTR_FLAGS_WHEEL | (UINT16)step;
            if (ticks < 0) flags |= PTR_FLAGS_WHEEL_NEGATIVE;
            (void)freerdp_input_send_mouse_event(input, flags,
                                                 (UINT16)app->cursor_x, (UINT16)app->cursor_y);
        }
        if (ev->dx != 0) {
            int ticks = ev->dx;
            int step = 0x78 * (ticks < 0 ? -ticks : ticks);
            if (step > 0xFF) step = 0xFF;
            UINT16 flags = PTR_FLAGS_HWHEEL | (UINT16)step;
            if (ticks < 0) flags |= PTR_FLAGS_WHEEL_NEGATIVE;
            (void)freerdp_input_send_mouse_event(input, flags,
                                                 (UINT16)app->cursor_x, (UINT16)app->cursor_y);
        }
        break;
    default:
        break;
    }
}

static int init_hardware(app_t *app) {
    uint16_t req_w = 0u, req_h = 0u;
    bool have_geom = false;
    if (app->opts.geometry) {
        if (!parse_geom(app->opts.geometry, &req_w, &req_h)) {
            fprintf(stderr, "panordp: invalid --geometry '%s'\n", app->opts.geometry);
            return -1;
        }
        have_geom = true;
    }

    if (app->opts.no_hardware) {
        app->disp_w = have_geom ? req_w : 1024u;
        app->disp_h = have_geom ? req_h : 768u;
        app->hw_cursor_active = false;
        app->usb_active = false;
        return 0;
    }

    if (!app->opts.pano_ip || !*app->opts.pano_ip) {
        fprintf(stderr, "panordp: --ip (or $PANO_IP) is required unless --no-hardware is set\n");
        return -1;
    }

    tnp_session_init(&app->tnp);
    if (tnp_session_connect(&app->tnp, app->opts.pano_ip, app->opts.tnp_port, 3000) < 0) {
        fprintf(stderr, "panordp: TNP connect to %s:%u failed: %s\n",
                app->opts.pano_ip, (unsigned)app->opts.tnp_port, strerror(errno));
        return -1;
    }
    app->tnp_open = true;

    uint32_t board_id = 0, fpga_rev = 0;
    if (tnp_session_cfg_read(&app->tnp, TNP_CFG_BOARD_ID, &board_id, 1500) < 0 ||
        tnp_session_cfg_read(&app->tnp, TNP_CFG_FPGA_REV, &fpga_rev, 1500) < 0) {
        fprintf(stderr, "panordp: failed reading board identity\n");
        return -1;
    }
    if (board_id != TNP_BOARD_G1 && !tnp_board_is_g2(board_id)) {
        fprintf(stderr, "panordp: board 0x%08x (%s) is not currently supported\n",
                (unsigned)board_id, tnp_board_name(board_id));
        return -1;
    }
    bool is_g2 = tnp_board_is_g2(board_id);
    tnp_session_set_irq_cb(&app->tnp, on_tnp_irq, app);

    if (app->opts.verbose) {
        fprintf(stderr, "panordp: %s connected board=0x%08x fpga=%s rev=%u.%u\n",
                tnp_board_name(board_id),
                (unsigned)board_id, tnp_board_fpga(board_id),
                (unsigned)(fpga_rev >> 16), (unsigned)(fpga_rev & 0xFFFFu));
    }

    tnp_video_timing_t timing;
    memset(&timing, 0, sizeof(timing));
    bool got_timing = false;
    if (have_geom) {
        got_timing = tnp_video_preset_timing(req_w, req_h, &timing);
    } else {
        uint8_t edid[128];
        if (tnp_edid_read(&app->tnp, edid, 2000) == 0 && tnp_edid_validate(edid)) {
            got_timing = tnp_edid_parse_preferred(edid, &timing);
            if (got_timing && is_g2 && tnp_video_clamp_timing(&timing) && app->opts.verbose) {
                fprintf(stderr, "panordp: clamped EDID timing to %ux%u (%.1f MHz) for G2\n",
                        (unsigned)timing.hactive, (unsigned)timing.vactive,
                        (double)timing.pixclk_khz / 1000.0);
            }
        }
    }
    if (!got_timing) {
        if (!tnp_video_preset_timing(1024u, 768u, &timing)) {
            fprintf(stderr, "panordp: failed to select video timing\n");
            return -1;
        }
    }

    if (tnp_ddr_init(&app->tnp, 2000) < 0 || tnp_video_init(&app->tnp, &timing, 2000) < 0) {
        fprintf(stderr, "panordp: DDR/video initialization failed\n");
        return -1;
    }
    app->timing = timing;
    app->disp_w = timing.hactive;
    app->disp_h = timing.vactive;
    app->disp_fb_cap_px = (size_t)app->disp_w * (size_t)app->disp_h;
    app->disp_fb = (uint32_t *)calloc(app->disp_fb_cap_px, sizeof(uint32_t));
    clear_g1_screen(app);

    (void)tnp_led_set_blue(&app->tnp, TNP_LED_STATE_CONNECTED, 1000);
    if (is_g2) {
        app->opts.no_hw_cursor = true;
    }
    app->hw_cursor_active = !app->opts.no_hw_cursor;
    if (app->hw_cursor_active) {
        (void)tnp_cursor_hide(&app->tnp, 500);
    }

    if (!app->opts.no_usb && !app->opts.view_only && board_id == TNP_BOARD_G1) {
        if (tnp_usb_init_g1(&app->usb, &app->tnp, 2000) == 0) {
            app->usb_active = true;
            if (app->opts.verbose) {
                fprintf(stderr, "panordp: USB ISP1760 initialized (chip_id=0x%08x)\n",
                        app->usb.chip_id);
            }
        } else {
            fprintf(stderr, "panordp: warning: USB init failed, continuing without HID\n");
        }
    } else if (is_g2 && !app->opts.no_usb && !app->opts.view_only) {
        fprintf(stderr, "panordp: G2 USB HID (EP7) not yet implemented; continuing without HID\n");
    }

    if (app->opts.audio_mode != PANO_AUD_MODE_NONE) {
        if (tnp_audio_init(&app->audio, &app->tnp, app->opts.audio_rate, 1500) == 0) {
            app->audio_active = true;
            if (app->opts.audio_socket && *app->opts.audio_socket) {
                snprintf(app->audio_sock_path, sizeof(app->audio_sock_path),
                         "%s", app->opts.audio_socket);
            } else {
                snprintf(app->audio_sock_path, sizeof(app->audio_sock_path),
                         "/tmp/panordp-%ld-audio.sock", (long)getpid());
            }
            if (app->opts.verbose) {
                fprintf(stderr, "panordp: %s WM8750BL audio ready (%u Hz S8 mono EP3)\n",
                        tnp_board_name(board_id), (unsigned)app->opts.audio_rate);
            }
        } else {
            fprintf(stderr, "panordp: warning: audio init failed, continuing without audio\n");
        }
    }
    return 0;
}

static void audio_tx_push(app_t *app, const int8_t *samples, size_t n) {
    if (!samples || n == 0u) {
        return;
    }
    pthread_mutex_lock(&app->audio_mu);
    for (size_t i = 0u; i < n; i++) {
        if (app->audio_tx_count == AUDIO_TX_RING_CAP) {
            app->audio_tx_tail = (app->audio_tx_tail + 1u) % AUDIO_TX_RING_CAP;
            app->audio_tx_count--;
        }
        app->audio_tx_ring[app->audio_tx_head] = samples[i];
        app->audio_tx_head = (app->audio_tx_head + 1u) % AUDIO_TX_RING_CAP;
        app->audio_tx_count++;
    }
    pthread_mutex_unlock(&app->audio_mu);
}

static size_t audio_tx_pop(app_t *app, int8_t *out, size_t max_n) {
    size_t got = 0u;
    pthread_mutex_lock(&app->audio_mu);
    while (got < max_n && app->audio_tx_count > 0u) {
        out[got++] = app->audio_tx_ring[app->audio_tx_tail];
        app->audio_tx_tail = (app->audio_tx_tail + 1u) % AUDIO_TX_RING_CAP;
        app->audio_tx_count--;
    }
    pthread_mutex_unlock(&app->audio_mu);
    return got;
}

static void update_g1_audio_stream(app_t *app) {
    if (!app->audio_active) {
        return;
    }
    bool tx = false;
    bool rx = false;
    pthread_mutex_lock(&app->audio_mu);
    tx = app->rdpsnd_open || app->pw_tx_active;
    rx = app->audin_open || app->pw_rx_active;
    if (!tx) {
        app->audio_tx_head = app->audio_tx_tail = app->audio_tx_count = 0u;
    }
    pthread_mutex_unlock(&app->audio_mu);

    pthread_mutex_lock(&app->tnp_mu);
    (void)tnp_audio_set_stream(&app->audio, tx, rx, 500);
    pthread_mutex_unlock(&app->tnp_mu);
}

static bool detect_audio_bin(const char *argv0, char *out, size_t out_cap) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            if (strlen(exe) + 12u < PATH_MAX) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof(cand), "%s/pano-audio", exe);
                if (access(cand, X_OK) == 0) {
                    snprintf(out, out_cap, "%s", cand);
                    return true;
                }
            }
        }
    }
    if (argv0) {
        const char *slash = strrchr(argv0, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - argv0);
            if (dlen > 0u && dlen + 20u < PATH_MAX) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof(cand), "%.*s/pano-audio", (int)dlen, argv0);
                if (access(cand, X_OK) == 0) {
                    snprintf(out, out_cap, "%s", cand);
                    return true;
                }
            }
        }
    }
    if (access("/usr/local/bin/pano-audio", X_OK) == 0) {
        snprintf(out, out_cap, "/usr/local/bin/pano-audio");
        return true;
    }
    out[0] = '\0';
    return false;
}

static void stop_pipewire_bridge(app_t *app) {
    if (app->audio_client_fd >= 0) {
        close(app->audio_client_fd);
        app->audio_client_fd = -1;
    }
    if (app->audio_listen_fd >= 0) {
        close(app->audio_listen_fd);
        app->audio_listen_fd = -1;
    }
    if (app->audio_pid > 0) {
        kill(app->audio_pid, SIGTERM);
        int status = 0;
        (void)waitpid(app->audio_pid, &status, 0);
        app->audio_pid = -1;
    }
    if (app->audio_pw_started && app->audio_sock_path[0]) {
        unlink(app->audio_sock_path);
    }
    app->audio_pw_started = false;
    app->pw_tx_active = false;
    app->pw_rx_active = false;
}

static void start_pipewire_bridge(app_t *app, const char *argv0) {
    if (app->audio_pw_started || !app->audio_active || !app->audio_sock_path[0]) {
        return;
    }
    char bin_path[PATH_MAX];
    if (app->opts.audio_bin && *app->opts.audio_bin) {
        snprintf(bin_path, sizeof(bin_path), "%s", app->opts.audio_bin);
    } else if (!detect_audio_bin(argv0, bin_path, sizeof(bin_path))) {
        fprintf(stderr, "panordp: pano-audio binary not found; disabling PipeWire bridge\n");
        return;
    }

    int lfd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (lfd < 0) {
        return;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(app->audio_sock_path) >= sizeof(addr.sun_path)) {
        close(lfd);
        return;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", app->audio_sock_path);
    unlink(app->audio_sock_path);
    if (bind(lfd, (const struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(lfd, 2) < 0) {
        fprintf(stderr, "panordp: audio IPC bind %s failed: %s\n",
                app->audio_sock_path, strerror(errno));
        close(lfd);
        return;
    }
    int fl = fcntl(lfd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(lfd, F_SETFL, fl | O_NONBLOCK);
    }
    app->audio_listen_fd = lfd;
    app->audio_pw_started = true;

    char rate_s[16], name_s[96];
    snprintf(rate_s, sizeof(rate_s), "%u", (unsigned)app->opts.audio_rate);
    snprintf(name_s, sizeof(name_s), "pano-%s", app->opts.pano_ip ? app->opts.pano_ip : "g1");

    pid_t pid = fork();
    if (pid == 0) {
        char *args[] = { bin_path, "--socket", app->audio_sock_path,
                         "--rate", rate_s, "--name", name_s, NULL };
        execv(bin_path, args);
        _exit(127);
    } else if (pid > 0) {
        app->audio_pid = pid;
        if (app->opts.verbose) {
            fprintf(stderr, "panordp: started pano-audio (pid=%d, socket=%s, %u Hz)\n",
                    (int)pid, app->audio_sock_path, (unsigned)app->opts.audio_rate);
        }
    } else {
        stop_pipewire_bridge(app);
    }
}

static void handle_audio_accept(app_t *app) {
    int cfd = accept(app->audio_listen_fd, NULL, NULL);
    if (cfd < 0) {
        return;
    }
    int fl = fcntl(cfd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
    }
    if (app->audio_client_fd >= 0) {
        close(app->audio_client_fd);
    }
    app->audio_client_fd = cfd;

    pano_audio_hello_t hello = {
        .sample_rate = app->opts.audio_rate,
        .tx_channels = 2u,
        .rx_channels = 1u,
        .reserved = 0u,
    };
    uint8_t msg[sizeof(pano_audio_msg_hdr_t) + sizeof(hello)];
    size_t mlen = pano_audio_pack_msg(msg, sizeof(msg), PANO_AUD_MSG_HELLO,
                                      0u, 0u, 0u, &hello, (uint32_t)sizeof(hello));
    if (mlen > 0u) {
        (void)send(cfd, msg, mlen, MSG_DONTWAIT | MSG_NOSIGNAL);
    }
}

static void handle_audio_ipc_rx(app_t *app) {
    uint8_t buf[sizeof(pano_audio_msg_hdr_t) + PANO_AUDIO_IPC_MAX_PAYLOAD];
    for (;;) {
        ssize_t n = recv(app->audio_client_fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                break;
            }
            close(app->audio_client_fd);
            app->audio_client_fd = -1;
            break;
        }
        if (n == 0) {
            close(app->audio_client_fd);
            app->audio_client_fd = -1;
            break;
        }
        if ((size_t)n < sizeof(pano_audio_msg_hdr_t)) {
            continue;
        }
        pano_audio_msg_hdr_t hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        if (!pano_audio_hdr_valid(&hdr, (size_t)n)) {
            continue;
        }
        const uint8_t *pay = buf + sizeof(hdr);
        if (hdr.type == PANO_AUD_MSG_PLAYBACK) {
            unsigned ch = hdr.arg0 ? (unsigned)hdr.arg0 : 2u;
            size_t fbytes = ch * sizeof(int16_t);
            if (fbytes == 0u || hdr.payload_len < fbytes) continue;
            size_t nframes = hdr.payload_len / fbytes;
            if (nframes > 2048u) nframes = 2048u;
            int16_t pcm[4096];
            int8_t s8[2048];
            memcpy(pcm, pay, nframes * fbytes);
            pthread_mutex_lock(&app->audio_mu);
            size_t ns = tnp_audio_s16_to_s8(pcm, nframes, ch, s8, &app->audio.tx_err_state);
            pthread_mutex_unlock(&app->audio_mu);
            audio_tx_push(app, s8, ns);
        } else if (hdr.type == PANO_AUD_MSG_STREAM_CTL && app->audio_active) {
            pthread_mutex_lock(&app->audio_mu);
            app->pw_tx_active = (hdr.arg0 != 0u);
            app->pw_rx_active = (hdr.arg1 != 0u);
            pthread_mutex_unlock(&app->audio_mu);
            update_g1_audio_stream(app);
        } else if (hdr.type == PANO_AUD_MSG_VOL_CTL && app->audio_active) {
            uint8_t pct = (hdr.arg1 > 100u) ? 100u : hdr.arg1;
            bool muted = (hdr.flags != 0u);
            pthread_mutex_lock(&app->tnp_mu);
            if (hdr.arg0 == 0u) {
                (void)tnp_audio_set_playback_vol(&app->audio, pct, muted, 500);
            } else {
                (void)tnp_audio_set_capture_vol(&app->audio, pct, muted, 500);
            }
            pthread_mutex_unlock(&app->tnp_mu);
        }
    }
}

static void audio_tick(app_t *app) {
    if (!app->audio_active) {
        return;
    }

    bool tx_on = false;
    bool rx_on = false;
    size_t queued = 0u;
    pthread_mutex_lock(&app->audio_mu);
    tx_on = app->audio.tx_enabled;
    rx_on = app->audio.rx_enabled;
    queued = app->audio_tx_count;
    pthread_mutex_unlock(&app->audio_mu);

    if (tx_on || queued > 0u) {
        uint16_t consumed = 0u;
        bool underrun = false, overflow = false;
        pthread_mutex_lock(&app->tnp_mu);
        (void)tnp_audio_poll_status(&app->audio, &consumed, &underrun, &overflow, 200);
        int32_t est = app->audio.fifo_est_bytes;
        pthread_mutex_unlock(&app->tnp_mu);

        if (est < (int32_t)TNP_AUDIO_TX_TARGET_BYTES && queued > 0u) {
            size_t want = (size_t)((int32_t)TNP_AUDIO_TX_TARGET_BYTES - est);
            if (want > 2048u) want = 2048u;
            int8_t s8[2048];
            size_t got = audio_tx_pop(app, s8, want);
            if (got > 0u) {
                pthread_mutex_lock(&app->tnp_mu);
                (void)tnp_audio_send_s8(&app->audio, s8, got, 500);
                pthread_mutex_unlock(&app->tnp_mu);
            }
        }
    }

    if (rx_on) {
        int16_t cap_in[1024];
        pthread_mutex_lock(&app->tnp_mu);
        size_t got = tnp_audio_pop_rx(&app->audio, cap_in, 1024u);
        pthread_mutex_unlock(&app->tnp_mu);

        if (got > 0u) {
            AudinReceive recv_cb = NULL;
            void *recv_ud = NULL;
            AUDIO_FORMAT fmt;
            memset(&fmt, 0, sizeof(fmt));
            UINT32 fpp = 0u;
            bool do_audin = false;

            pthread_mutex_lock(&app->audio_mu);
            if (app->audin_open && app->audin_receive && app->audin_fmt.nSamplesPerSec > 0u) {
                do_audin = true;
                recv_cb = app->audin_receive;
                recv_ud = app->audin_userdata;
                fmt = app->audin_fmt;
                fpp = app->audin_frames_per_pkt;
                if (fpp == 0u) fpp = fmt.nSamplesPerSec / 50u;
                unsigned out_ch = (fmt.nChannels == 2u) ? 2u : 1u;
                int16_t resamp[4096];
                size_t cap_frames = sizeof(resamp) / (sizeof(int16_t) * out_ch);
                size_t out_frames = rdp_audio_resample_mono_to_pcm(
                    &app->rx_rs, cap_in, got, app->opts.audio_rate,
                    fmt.nSamplesPerSec, out_ch, resamp, cap_frames);
                size_t out_samples = out_frames * out_ch;
                if (app->audin_stage_samples + out_samples <= 4096u) {
                    memcpy(app->audin_stage + app->audin_stage_samples,
                           resamp, out_samples * sizeof(int16_t));
                    app->audin_stage_samples += out_samples;
                }
            }
            pthread_mutex_unlock(&app->audio_mu);

            if (do_audin) {
                unsigned out_ch = (fmt.nChannels == 2u) ? 2u : 1u;
                size_t pkt_samples = (size_t)fpp * out_ch;
                for (;;) {
                    int16_t pkt[4096];
                    bool have_pkt = false;
                    pthread_mutex_lock(&app->audio_mu);
                    if (app->audin_open && pkt_samples > 0u && pkt_samples <= 4096u &&
                        app->audin_stage_samples >= pkt_samples) {
                        memcpy(pkt, app->audin_stage, pkt_samples * sizeof(int16_t));
                        size_t rem = app->audin_stage_samples - pkt_samples;
                        if (rem > 0u) {
                            memmove(app->audin_stage, app->audin_stage + pkt_samples,
                                    rem * sizeof(int16_t));
                        }
                        app->audin_stage_samples = rem;
                        app->audin_pkts++;
                        have_pkt = true;
                    }
                    pthread_mutex_unlock(&app->audio_mu);
                    if (!have_pkt) {
                        break;
                    }
                    (void)recv_cb(&fmt, (const BYTE *)pkt, pkt_samples * sizeof(int16_t), recv_ud);
                }
            } else if (app->audio_client_fd >= 0 && app->pw_rx_active) {
                uint8_t msg[sizeof(pano_audio_msg_hdr_t) + 2048u];
                size_t bytes = got * sizeof(int16_t);
                if (bytes > 2048u) bytes = 2048u;
                size_t mlen = pano_audio_pack_msg(msg, sizeof(msg), PANO_AUD_MSG_CAPTURE,
                                                  1u, 0u, 0u, cap_in, (uint32_t)bytes);
                if (mlen > 0u) {
                    (void)send(app->audio_client_fd, msg, mlen, MSG_DONTWAIT | MSG_NOSIGNAL);
                }
            }
        }
    }
}

/* --- Custom FreeRDP 3 RDPSND & AUDIN device subsystems ("pano") --- */

typedef struct {
    rdpsndDevicePlugin iface;
    app_t             *app;
} pano_rdpsnd_device_t;

typedef struct {
    IAudinDevice iface;
    app_t       *app;
} pano_audin_device_t;

static BOOL pano_pcm_format_ok(const AUDIO_FORMAT *fmt) {
    if (!fmt) {
        return FALSE;
    }
    return (fmt->wFormatTag == WAVE_FORMAT_PCM &&
            fmt->wBitsPerSample == 16u &&
            (fmt->nChannels == 1u || fmt->nChannels == 2u) &&
            fmt->nSamplesPerSec >= 8000u &&
            fmt->nSamplesPerSec <= 48000u) ? TRUE : FALSE;
}

static BOOL rdpsnd_fmt_supported(rdpsndDevicePlugin *device, const AUDIO_FORMAT *format) {
    (void)device;
    return pano_pcm_format_ok(format);
}

static BOOL rdpsnd_default_format(rdpsndDevicePlugin *device, const AUDIO_FORMAT *desired,
                                  AUDIO_FORMAT *default_fmt) {
    pano_rdpsnd_device_t *dev = (pano_rdpsnd_device_t *)device;
    if (!default_fmt) {
        return FALSE;
    }
    memset(default_fmt, 0, sizeof(*default_fmt));
    UINT16 ch = (desired && desired->nChannels == 1u) ? 1u : 2u;
    UINT32 rate = (dev && dev->app && dev->app->opts.audio_rate > 0u)
                  ? dev->app->opts.audio_rate : TNP_AUDIO_DEFAULT_RATE;
    if (desired && desired->nSamplesPerSec >= 8000u && desired->nSamplesPerSec <= 48000u) {
        rate = desired->nSamplesPerSec;
    }
    default_fmt->wFormatTag = WAVE_FORMAT_PCM;
    default_fmt->nChannels = ch;
    default_fmt->nSamplesPerSec = rate;
    default_fmt->wBitsPerSample = 16u;
    default_fmt->nBlockAlign = (UINT16)(ch * 2u);
    default_fmt->nAvgBytesPerSec = rate * default_fmt->nBlockAlign;
    return TRUE;
}

static BOOL rdpsnd_open(rdpsndDevicePlugin *device, const AUDIO_FORMAT *format, UINT32 latency) {
    (void)latency;
    pano_rdpsnd_device_t *dev = (pano_rdpsnd_device_t *)device;
    if (!dev || !dev->app || !pano_pcm_format_ok(format)) {
        return FALSE;
    }
    app_t *app = dev->app;
    pthread_mutex_lock(&app->audio_mu);
    app->rdpsnd_fmt = *format;
    app->rdpsnd_open = true;
    rdp_audio_resampler_reset(&app->tx_rs);
    pthread_mutex_unlock(&app->audio_mu);
    update_g1_audio_stream(app);
    if (app->opts.verbose) {
        fprintf(stderr, "panordp: RDPSND opened (%u Hz, %u ch, %u-bit)\n",
                (unsigned)format->nSamplesPerSec, (unsigned)format->nChannels,
                (unsigned)format->wBitsPerSample);
    }
    return TRUE;
}

static UINT32 rdpsnd_get_volume(rdpsndDevicePlugin *device) {
    pano_rdpsnd_device_t *dev = (pano_rdpsnd_device_t *)device;
    if (!dev || !dev->app) {
        return 0xFFFFFFFFu;
    }
    pthread_mutex_lock(&dev->app->audio_mu);
    uint32_t v = rdp_audio_pct_to_vol(dev->app->rdpsnd_vol_pct, dev->app->rdpsnd_muted);
    pthread_mutex_unlock(&dev->app->audio_mu);
    return v;
}

static BOOL rdpsnd_set_volume(rdpsndDevicePlugin *device, UINT32 value) {
    pano_rdpsnd_device_t *dev = (pano_rdpsnd_device_t *)device;
    if (!dev || !dev->app) {
        return FALSE;
    }
    app_t *app = dev->app;
    bool muted = false;
    uint8_t pct = rdp_audio_vol_to_pct(value, &muted);
    pthread_mutex_lock(&app->audio_mu);
    app->rdpsnd_vol_pct = pct;
    app->rdpsnd_muted = muted;
    pthread_mutex_unlock(&app->audio_mu);

    if (app->audio_active) {
        pthread_mutex_lock(&app->tnp_mu);
        (void)tnp_audio_set_playback_vol(&app->audio, pct, muted, 500);
        pthread_mutex_unlock(&app->tnp_mu);
    }
    return TRUE;
}

static UINT rdpsnd_play_common(app_t *app, const AUDIO_FORMAT *fmt, const BYTE *data, size_t size) {
    if (!app || !data || size == 0u || !fmt) {
        return 0u;
    }
    unsigned ch = (fmt->nChannels == 2u) ? 2u : 1u;
    uint32_t rate = fmt->nSamplesPerSec;
    size_t fbytes = ch * sizeof(int16_t);
    if (rate == 0u || size < fbytes) {
        return 0u;
    }
    size_t total_frames = size / fbytes;

    pthread_mutex_lock(&app->audio_mu);
    app->rdpsnd_pkts++;
    bool active = app->audio_active;
    pthread_mutex_unlock(&app->audio_mu);

    if (!active) {
        return (UINT)((total_frames * 1000u) / rate);
    }

    size_t off = 0u;
    while (off < total_frames) {
        size_t chunk = total_frames - off;
        if (chunk > 1024u) chunk = 1024u;
        int16_t pcm_in[2048];
        int16_t mono_out[2048];
        int8_t s8[2048];
        memcpy(pcm_in, data + off * fbytes, chunk * fbytes);

        pthread_mutex_lock(&app->audio_mu);
        size_t n_mono = rdp_audio_resample_to_mono_s16(
            &app->tx_rs, pcm_in, chunk, ch, rate, app->opts.audio_rate,
            mono_out, 2048u);
        size_t n_s8 = tnp_audio_s16_to_s8(mono_out, n_mono, 1u, s8, &app->audio.tx_err_state);
        pthread_mutex_unlock(&app->audio_mu);

        audio_tx_push(app, s8, n_s8);
        off += chunk;
    }

    pthread_mutex_lock(&app->audio_mu);
    size_t q = app->audio_tx_count;
    pthread_mutex_unlock(&app->audio_mu);
    uint32_t out_rate = app->opts.audio_rate ? app->opts.audio_rate : TNP_AUDIO_DEFAULT_RATE;
    return (UINT)((q * 1000u) / out_rate);
}

static UINT rdpsnd_play(rdpsndDevicePlugin *device, const BYTE *data, size_t size) {
    pano_rdpsnd_device_t *dev = (pano_rdpsnd_device_t *)device;
    if (!dev || !dev->app) {
        return 0u;
    }
    pthread_mutex_lock(&dev->app->audio_mu);
    AUDIO_FORMAT fmt = dev->app->rdpsnd_fmt;
    pthread_mutex_unlock(&dev->app->audio_mu);
    return rdpsnd_play_common(dev->app, &fmt, data, size);
}

static UINT rdpsnd_play_ex(rdpsndDevicePlugin *device, const AUDIO_FORMAT *format,
                           const BYTE *data, size_t size) {
    pano_rdpsnd_device_t *dev = (pano_rdpsnd_device_t *)device;
    if (!dev || !dev->app) {
        return 0u;
    }
    if (format && pano_pcm_format_ok(format)) {
        return rdpsnd_play_common(dev->app, format, data, size);
    }
    return rdpsnd_play(device, data, size);
}

static void rdpsnd_close(rdpsndDevicePlugin *device) {
    pano_rdpsnd_device_t *dev = (pano_rdpsnd_device_t *)device;
    if (!dev || !dev->app) {
        return;
    }
    pthread_mutex_lock(&dev->app->audio_mu);
    dev->app->rdpsnd_open = false;
    pthread_mutex_unlock(&dev->app->audio_mu);
    update_g1_audio_stream(dev->app);
}

static void rdpsnd_free(rdpsndDevicePlugin *device) {
    free(device);
}

static UINT VCAPITYPE pano_rdpsnd_subsystem_entry(PFREERDP_RDPSND_DEVICE_ENTRY_POINTS pEntryPoints) {
    if (!pEntryPoints || !pEntryPoints->pRegisterRdpsndDevice) {
        return ERROR_INVALID_PARAMETER;
    }
    rdpContext *rctx = freerdp_rdpsnd_get_context(pEntryPoints->rdpsnd);
    app_t *app = rctx ? ((pano_rdp_ctx_t *)rctx)->app : NULL;
    pano_rdpsnd_device_t *dev = (pano_rdpsnd_device_t *)calloc(1u, sizeof(*dev));
    if (!dev) {
        return CHANNEL_RC_NO_MEMORY;
    }
    dev->app = app;
    dev->iface.FormatSupported = rdpsnd_fmt_supported;
    dev->iface.DefaultFormat = rdpsnd_default_format;
    dev->iface.Open = rdpsnd_open;
    dev->iface.GetVolume = rdpsnd_get_volume;
    dev->iface.SetVolume = rdpsnd_set_volume;
    dev->iface.Play = rdpsnd_play;
    dev->iface.PlayEx = rdpsnd_play_ex;
    dev->iface.Close = rdpsnd_close;
    dev->iface.Free = rdpsnd_free;

    if (app) {
        pthread_mutex_lock(&app->audio_mu);
        app->rdpsnd_loaded = true;
        pthread_mutex_unlock(&app->audio_mu);
        if (app->opts.verbose) {
            fprintf(stderr, "panordp: loaded custom RDPSND subsystem 'pano'\n");
        }
    }
    pEntryPoints->pRegisterRdpsndDevice(pEntryPoints->rdpsnd, &dev->iface);
    return CHANNEL_RC_OK;
}

static BOOL audin_fmt_supported(IAudinDevice *devplugin, const AUDIO_FORMAT *format) {
    (void)devplugin;
    return pano_pcm_format_ok(format);
}

static UINT audin_set_format(IAudinDevice *devplugin, const AUDIO_FORMAT *format,
                             UINT32 frames_per_packet) {
    pano_audin_device_t *dev = (pano_audin_device_t *)devplugin;
    if (!dev || !dev->app || !pano_pcm_format_ok(format)) {
        return ERROR_INVALID_PARAMETER;
    }
    pthread_mutex_lock(&dev->app->audio_mu);
    dev->app->audin_fmt = *format;
    dev->app->audin_frames_per_pkt = frames_per_packet ? frames_per_packet
                                                         : (format->nSamplesPerSec / 50u);
    pthread_mutex_unlock(&dev->app->audio_mu);
    return CHANNEL_RC_OK;
}

static UINT audin_open(IAudinDevice *devplugin, AudinReceive receive, void *user_data) {
    pano_audin_device_t *dev = (pano_audin_device_t *)devplugin;
    if (!dev || !dev->app) {
        return ERROR_INVALID_PARAMETER;
    }
    app_t *app = dev->app;
    pthread_mutex_lock(&app->audio_mu);
    app->audin_receive = receive;
    app->audin_userdata = user_data;
    app->audin_stage_samples = 0u;
    rdp_audio_resampler_reset(&app->rx_rs);
    app->audin_open = true;
    pthread_mutex_unlock(&app->audio_mu);
    update_g1_audio_stream(app);
    if (app->opts.verbose) {
        fprintf(stderr, "panordp: AUDIN opened\n");
    }
    return CHANNEL_RC_OK;
}

static UINT audin_close(IAudinDevice *devplugin) {
    pano_audin_device_t *dev = (pano_audin_device_t *)devplugin;
    if (!dev || !dev->app) {
        return CHANNEL_RC_OK;
    }
    app_t *app = dev->app;
    pthread_mutex_lock(&app->audio_mu);
    app->audin_open = false;
    app->audin_receive = NULL;
    app->audin_userdata = NULL;
    app->audin_stage_samples = 0u;
    pthread_mutex_unlock(&app->audio_mu);
    update_g1_audio_stream(app);
    return CHANNEL_RC_OK;
}

static UINT audin_free(IAudinDevice *devplugin) {
    free(devplugin);
    return CHANNEL_RC_OK;
}

static UINT VCAPITYPE pano_audin_subsystem_entry(PFREERDP_AUDIN_DEVICE_ENTRY_POINTS pEntryPoints) {
    if (!pEntryPoints || !pEntryPoints->pRegisterAudinDevice) {
        return ERROR_INVALID_PARAMETER;
    }
    rdpContext *rctx = pEntryPoints->rdpcontext;
    app_t *app = rctx ? ((pano_rdp_ctx_t *)rctx)->app : NULL;
    pano_audin_device_t *dev = (pano_audin_device_t *)calloc(1u, sizeof(*dev));
    if (!dev) {
        return CHANNEL_RC_NO_MEMORY;
    }
    dev->app = app;
    dev->iface.FormatSupported = audin_fmt_supported;
    dev->iface.SetFormat = audin_set_format;
    dev->iface.Open = audin_open;
    dev->iface.Close = audin_close;
    dev->iface.Free = audin_free;

    if (app) {
        pthread_mutex_lock(&app->audio_mu);
        app->audin_loaded = true;
        pthread_mutex_unlock(&app->audio_mu);
        if (app->opts.verbose) {
            fprintf(stderr, "panordp: loaded custom AUDIN subsystem 'pano'\n");
        }
    }
    return pEntryPoints->pRegisterAudinDevice(pEntryPoints->plugin, &dev->iface);
}

static PVIRTUALCHANNELENTRY pano_addin_provider(LPCSTR pszName, LPCSTR pszSubsystem,
                                                LPCSTR pszType, DWORD dwFlags) {
    if (pszName && pszSubsystem) {
        if (strcmp(pszName, "rdpsnd") == 0 && strcmp(pszSubsystem, "pano") == 0) {
            return (PVIRTUALCHANNELENTRY)(void *)pano_rdpsnd_subsystem_entry;
        }
        if (strcmp(pszName, "audin") == 0 && strcmp(pszSubsystem, "pano") == 0) {
            return (PVIRTUALCHANNELENTRY)(void *)pano_audin_subsystem_entry;
        }
    }
    return freerdp_channels_load_static_addin_entry(pszName, pszSubsystem, pszType, dwFlags);
}

static void shutdown_hardware(app_t *app) {
    stop_pipewire_bridge(app);
    if (app->audio_active) {
        pthread_mutex_lock(&app->tnp_mu);
        (void)tnp_audio_set_stream(&app->audio, false, false, 300);
        tnp_audio_shutdown(&app->audio);
        pthread_mutex_unlock(&app->tnp_mu);
        app->audio_active = false;
    }
    if (app->usb_active) {
        tnp_usb_shutdown(&app->usb);
        app->usb_active = false;
    }
    if (app->tnp_open) {
        if (app->hw_cursor_active) {
            (void)tnp_cursor_hide(&app->tnp, 300);
        }
        (void)tnp_session_mem_write(&app->tnp, TNP_MEM_VGA_CTRL, 0u, 300);
        tnp_session_close(&app->tnp);
        app->tnp_open = false;
    }
    free(app->disp_fb);
    app->disp_fb = NULL;
    app->disp_fb_cap_px = 0u;
}

enum {
    RDP_RC_ERROR       = -1,
    RDP_RC_OK          = 0,
    RDP_RC_NEED_LOGIN  = 1,
    RDP_RC_AUTH_FAILED = 2,
};

static BOOL on_authenticate_ex(freerdp *instance, char **username, char **password,
                               char **domain, rdp_auth_reason reason) {
    (void)reason;
    if (!instance || !instance->context) {
        return FALSE;
    }
    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)instance->context;
    app_t *app = pctx->app;

    const char *u = NULL;
    const char *p = NULL;
    const char *d = NULL;

    if (app->using_ui_creds) {
        u = app->ui_user;
        p = app->ui_pass;
        d = app->ui_domain;
    } else if (app->cli_password && app->cli_password[0] != '\0') {
        u = app->opts.user ? app->opts.user : "";
        p = app->cli_password;
        d = app->opts.domain ? app->opts.domain : "";
    } else {
        app->auth_prompt_needed = true;
        if (app->opts.verbose) {
            fprintf(stderr, "panordp: server demanded authentication (reason=%d); opening login UI\n",
                    (int)reason);
        }
        return FALSE;
    }

    if (username) {
        free(*username);
        *username = strdup(u ? u : "");
    }
    if (password) {
        free(*password);
        *password = strdup(p ? p : "");
    }
    if (domain) {
        free(*domain);
        *domain = strdup(d ? d : "");
    }
    return TRUE;
}

static bool classify_auth_error(UINT32 err, char *msg_out, size_t msg_cap) {
    const char *msg = NULL;
    switch (err) {
    case FREERDP_ERROR_CONNECT_LOGON_FAILURE:
    case FREERDP_ERROR_AUTHENTICATION_FAILED:
        msg = "Invalid username or password";
        break;
    case FREERDP_ERROR_CONNECT_PASSWORD_EXPIRED:
        msg = "Password expired";
        break;
    case FREERDP_ERROR_CONNECT_PASSWORD_MUST_CHANGE:
        msg = "Password must be changed";
        break;
    case FREERDP_ERROR_CONNECT_ACCOUNT_LOCKED_OUT:
        msg = "Account locked out";
        break;
    case FREERDP_ERROR_CONNECT_ACCOUNT_DISABLED:
        msg = "Account disabled";
        break;
    case FREERDP_ERROR_CONNECT_ACCOUNT_EXPIRED:
        msg = "Account expired";
        break;
    case FREERDP_ERROR_CONNECT_ACCOUNT_RESTRICTION:
        msg = "Account restriction";
        break;
    default:
        return false;
    }
    if (msg_out && msg_cap > 0u) {
        snprintf(msg_out, msg_cap, "%s", msg);
    }
    return true;
}

typedef struct {
    app_t         *app;
    login_ui_t    *ui;
    login_action_t action;
    bool           got_input;
} login_cb_ctx_t;

static void on_login_usb_input(const pano_input_ev_t *ev, void *ctx) {
    login_cb_ctx_t *lc = (login_cb_ctx_t *)ctx;
    app_t *app = lc->app;
    login_ui_t *ui = lc->ui;
    lc->got_input = true;

    bool leds_changed = false;
    uint8_t leds = 0u;
    login_action_t act = login_ui_handle_input(ui, ev, &leds_changed, &leds);

    if (ev->type == PANO_EV_REL_MOTION && app->hw_cursor_active && app->tnp_open) {
        (void)tnp_cursor_move(&app->tnp, ui->cursor_x, ui->cursor_y, 0, 0, 200);
    }
    if (leds_changed && app->usb_active) {
        (void)tnp_usb_set_kbd_leds(&app->usb, leds, 200);
    }
    if (act == LOGIN_ACT_SUBMIT) {
        lc->action = LOGIN_ACT_SUBMIT;
    } else if (act == LOGIN_ACT_REDRAW && lc->action == LOGIN_ACT_NONE) {
        lc->action = LOGIN_ACT_REDRAW;
    }
}

static void ensure_login_ui_init(app_t *app, login_ui_t *ui, bool *ui_initialized,
                                 const char *host_label) {
    if (*ui_initialized) {
        return;
    }
    login_ui_init(ui, app->disp_w, app->disp_h, host_label,
                  app->opts.domain, app->opts.user);
    login_ui_set_position(ui, app->opts.login_gravity,
                          app->opts.login_margin_x, app->opts.login_margin_y);
    login_ui_set_show_hostname(ui, !app->opts.no_hostname);
    if (app->opts.login_background) {
        if (login_ui_load_background(ui, app->opts.login_background) < 0) {
            fprintf(stderr, "panordp: warning: failed loading --login-background '%s'\n",
                    app->opts.login_background);
        }
    }
    *ui_initialized = true;
}

static bool run_login_ui(app_t *app, login_ui_t *ui) {
    if (!app->tnp_open || !app->disp_fb) {
        return false;
    }

    uint16_t bx = 0u, by = 0u, bw = 0u, bh = 0u;
    login_ui_card_bounds(ui, &bx, &by, &bw, &bh);

    login_ui_render(ui, app->disp_fb);
    pthread_mutex_lock(&app->tnp_mu);
    if (ui->bg_fb) {
        (void)tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb,
                                       app->disp_w, app->disp_w, app->disp_h,
                                       0u, 0u, app->disp_w, app->disp_h, 4000);
    } else {
        clear_g1_screen(app);
        (void)tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb,
                                       app->disp_w, app->disp_w, app->disp_h,
                                       bx, by, bw, bh, 2000);
    }
    if (app->hw_cursor_active) {
        uint32_t cur[32u * 32u];
        login_ui_build_cursor_argb32(cur);
        (void)tnp_cursor_set_argb32(&app->tnp, cur, 32u, 32u, 0, 0, 500);
        (void)tnp_cursor_move(&app->tnp, ui->cursor_x, ui->cursor_y, 0, 0, 500);
        app->cursor_x = ui->cursor_x;
        app->cursor_y = ui->cursor_y;
        app->hot_x = 0;
        app->hot_y = 0;
        app->cursor_visible = true;
    }
    pthread_mutex_unlock(&app->tnp_mu);
    app->vdc_flushes++;

    if (app->opts.verbose) {
        fprintf(stderr, "panordp: displaying login UI (%ux%u, card=%dx%d+%d+%d, bg=%d)\n",
                (unsigned)app->disp_w, (unsigned)app->disp_h,
                ui->card.w, ui->card.h, ui->card.x, ui->card.y,
                ui->bg_fb ? 1 : 0);
    }

    uint64_t start_ms = tnp_monotonic_ms();
    uint64_t last_activity_ms = start_ms;
    while (!g_stop && !app->irq_exit) {
        uint64_t now = tnp_monotonic_ms();
        if (app->opts.duration_sec > 0 &&
            (now - start_ms) >= (uint64_t)app->opts.duration_sec * 1000u) {
            return false;
        }
        if (app->opts.login_timeout_sec > 0u &&
            (now - last_activity_ms) >= (uint64_t)app->opts.login_timeout_sec * 1000u) {
            if (app->opts.verbose) {
                fprintf(stderr, "panordp: login screen timed out after %u s of inactivity\n",
                        (unsigned)app->opts.login_timeout_sec);
            }
            login_ui_zero_secrets(ui);
            return false;
        }

        pthread_mutex_lock(&app->tnp_mu);
        int prc = tnp_session_poll(&app->tnp, 0);
        pthread_mutex_unlock(&app->tnp_mu);
        if (prc < 0) {
            fprintf(stderr, "panordp: TNP session reset by peer\n");
            app->irq_exit = true;
            return false;
        }

        login_cb_ctx_t lc = { .app = app, .ui = ui, .action = LOGIN_ACT_NONE, .got_input = false };
        if (app->usb_active) {
            pthread_mutex_lock(&app->tnp_mu);
            (void)tnp_usb_poll_hid(&app->usb, on_login_usb_input, &lc, 200);
            pthread_mutex_unlock(&app->tnp_mu);
        }
        if (lc.got_input) {
            last_activity_ms = tnp_monotonic_ms();
        }

        if (lc.action == LOGIN_ACT_REDRAW) {
            login_ui_render(ui, app->disp_fb);
            pthread_mutex_lock(&app->tnp_mu);
            int vrc = tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb,
                                              app->disp_w, app->disp_w, app->disp_h,
                                              bx, by, bw, bh, 1000);
            pthread_mutex_unlock(&app->tnp_mu);
            if (vrc < 0) app->vdc_errors++;
            else app->vdc_flushes++;
        } else if (lc.action == LOGIN_ACT_SUBMIT) {
            login_ui_set_status(ui, "Connecting...", false);
            login_ui_render(ui, app->disp_fb);
            pthread_mutex_lock(&app->tnp_mu);
            (void)tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb,
                                           app->disp_w, app->disp_w, app->disp_h,
                                           bx, by, bw, bh, 1000);
            pthread_mutex_unlock(&app->tnp_mu);
            app->vdc_flushes++;

            login_ui_split_user(ui->username,
                                app->ui_domain, sizeof(app->ui_domain),
                                app->ui_user, sizeof(app->ui_user));
            snprintf(app->ui_pass, sizeof(app->ui_pass), "%s", ui->password);
            app->using_ui_creds = true;
            return true;
        }

        struct timespec ts = { .tv_sec = 0, .tv_nsec = 4000000L }; /* 4 ms */
        nanosleep(&ts, NULL);
    }
    return false;
}

static int run_rdp_session(app_t *app, const char *host, uint16_t port,
                           const char *password, const char *argv0,
                           char *err_msg, size_t err_cap) {
    if (err_msg && err_cap > 0u) err_msg[0] = '\0';
    app->auth_prompt_needed = false;
    app->cli_password = password;

    freerdp *instance = freerdp_new();
    if (!instance) {
        fprintf(stderr, "panordp: freerdp_new() failed\n");
        return RDP_RC_ERROR;
    }

    instance->ContextSize = sizeof(pano_rdp_ctx_t);
    instance->LoadChannels = on_load_channels;
    instance->PreConnect = on_pre_connect;
    instance->PostConnect = on_post_connect;
    instance->PostDisconnect = on_post_disconnect;
    instance->AuthenticateEx = on_authenticate_ex;
    instance->VerifyCertificateEx = on_verify_cert_ex;
    instance->VerifyChangedCertificateEx = on_verify_changed_cert_ex;

    if (!freerdp_context_new(instance)) {
        fprintf(stderr, "panordp: freerdp_context_new() failed\n");
        freerdp_free(instance);
        return -1;
    }

    pano_rdp_ctx_t *pctx = (pano_rdp_ctx_t *)instance->context;
    pctx->app = app;
    app->rdp_ctx = instance->context;
    app->gfx_ctx = NULL;
    app->disp_ctx = NULL;
    app->disp_sent_layout = false;
    app->orig_end_paint = NULL;
    app->orig_desktop_resize = NULL;

    bool use_rdp_audio = (app->opts.audio_mode == PANO_AUD_MODE_AUTO ||
                          app->opts.audio_mode == PANO_AUD_MODE_RDP);
    bool use_pw_audio = (app->opts.audio_mode == PANO_AUD_MODE_PIPEWIRE);
    bool use_audin = use_rdp_audio && !app->opts.no_mic;

    rdpSettings *s = instance->context->settings;
    if (!freerdp_settings_set_string(s, FreeRDP_ServerHostname, host) ||
        !freerdp_settings_set_uint32(s, FreeRDP_ServerPort, port) ||
        !freerdp_settings_set_uint32(s, FreeRDP_DesktopWidth, app->disp_w) ||
        !freerdp_settings_set_uint32(s, FreeRDP_DesktopHeight, app->disp_h) ||
        !freerdp_settings_set_uint32(s, FreeRDP_ColorDepth, 32u) ||
        !freerdp_settings_set_bool(s, FreeRDP_SoftwareGdi, TRUE) ||
        !freerdp_settings_set_bool(s, FreeRDP_SupportDynamicChannels, TRUE) ||
        !freerdp_settings_set_bool(s, FreeRDP_SupportDisplayControl, TRUE) ||
        !freerdp_settings_set_bool(s, FreeRDP_DynamicResolutionUpdate, TRUE) ||
        !freerdp_settings_set_bool(s, FreeRDP_SupportGraphicsPipeline, !app->opts.no_gfx) ||
        !freerdp_settings_set_bool(s, FreeRDP_RemoteFxCodec, TRUE) ||
        !freerdp_settings_set_bool(s, FreeRDP_GfxSmallCache, TRUE) ||
        !freerdp_settings_set_bool(s, FreeRDP_GfxProgressive, TRUE) ||
        !freerdp_settings_set_uint32(s, FreeRDP_LargePointerFlag, LARGE_POINTER_FLAG_96x96) ||
        !freerdp_settings_set_bool(s, FreeRDP_AudioPlayback, use_rdp_audio) ||
        !freerdp_settings_set_bool(s, FreeRDP_AudioCapture, use_audin) ||
        !freerdp_settings_set_bool(s, FreeRDP_NlaSecurity, !app->opts.no_nla) ||
        !freerdp_settings_set_bool(s, FreeRDP_TlsSecurity, TRUE) ||
        !freerdp_settings_set_bool(s, FreeRDP_RdpSecurity, TRUE) ||
        !freerdp_settings_set_bool(s, FreeRDP_IgnoreCertificate, app->opts.cert_ignore) ||
        !freerdp_settings_set_bool(s, FreeRDP_AutoAcceptCertificate, FALSE) ||
        !freerdp_settings_set_bool(s, FreeRDP_AutoDenyCertificate,
                                   !app->opts.cert_ignore && !app->opts.cert_tofu)) {
        fprintf(stderr, "panordp: failed configuring FreeRDP settings\n");
        freerdp_context_free(instance);
        freerdp_free(instance);
        app->rdp_ctx = NULL;
        return -1;
    }

    const char *eff_user = app->using_ui_creds ? app->ui_user : app->opts.user;
    const char *eff_domain = app->using_ui_creds ? app->ui_domain : app->opts.domain;
    const char *eff_pass = app->using_ui_creds ? app->ui_pass : password;

    if (eff_user && *eff_user) {
        (void)freerdp_settings_set_string(s, FreeRDP_Username, eff_user);
    }
    if (eff_domain && *eff_domain) {
        (void)freerdp_settings_set_string(s, FreeRDP_Domain, eff_domain);
    }
    if (eff_pass && *eff_pass) {
        (void)freerdp_settings_set_string(s, FreeRDP_Password, eff_pass);
    }

    if (use_rdp_audio) {
        const char *rdpsnd_args[2] = { "rdpsnd", "sys:pano" };
        (void)freerdp_client_add_static_channel(s, 2u, rdpsnd_args);
        if (use_audin) {
            const char *audin_args[2] = { "audin", "sys:pano" };
            (void)freerdp_client_add_dynamic_channel(s, 2u, audin_args);
        }
    } else {
        (void)freerdp_client_del_static_channel(s, "rdpsnd");
    }

    if (app->opts.verbose) {
        fprintf(stderr, "panordp: connecting to %s:%u (nla=%d gfx=%d cert_ignore=%d tofu=%d)...\n",
                host, (unsigned)port,
                !app->opts.no_nla, !app->opts.no_gfx,
                app->opts.cert_ignore, app->opts.cert_tofu);
    }

    if (!freerdp_connect(instance)) {
        UINT32 err = freerdp_get_last_error(instance->context);
        bool need_login = app->auth_prompt_needed;
        bool auth_failed = classify_auth_error(err, err_msg, err_cap);
        if (!need_login) {
            fprintf(stderr, "panordp: freerdp_connect(%s:%u) failed: %s (0x%08x)\n",
                    host, (unsigned)port, freerdp_get_last_error_string(err), (unsigned)err);
        }
        freerdp_context_free(instance);
        freerdp_free(instance);
        app->rdp_ctx = NULL;
        if (need_login) return RDP_RC_NEED_LOGIN;
        if (auth_failed) return RDP_RC_AUTH_FAILED;
        return RDP_RC_ERROR;
    }

    if (use_pw_audio && app->audio_active) {
        start_pipewire_bridge(app, argv0);
    }

    int rc = 0;
    uint64_t start_ms = tnp_monotonic_ms();
    uint64_t last_usb_ms = start_ms;
    uint64_t last_audio_ms = start_ms;

    while (!g_stop && !app->irq_exit && !freerdp_shall_disconnect_context(instance->context)) {
        uint64_t now = tnp_monotonic_ms();
        if (app->opts.duration_sec > 0 &&
            (now - start_ms) >= (uint64_t)app->opts.duration_sec * 1000u) {
            break;
        }
        if (app->opts.max_frames > 0 && app->frames_rx >= app->opts.max_frames) {
            break;
        }

        HANDLE handles[MAXIMUM_WAIT_OBJECTS];
        DWORD ncount = freerdp_get_event_handles(instance->context, handles, MAXIMUM_WAIT_OBJECTS);
        if (ncount == 0u) {
            fprintf(stderr, "panordp: freerdp_get_event_handles() returned 0\n");
            rc = -1;
            break;
        }

        DWORD wait_ms = app->usb_active ? 4u : 25u;
        DWORD status = WaitForMultipleObjects(ncount, handles, FALSE, wait_ms);
        if (status == WAIT_FAILED) {
            fprintf(stderr, "panordp: WaitForMultipleObjects() failed\n");
            rc = -1;
            break;
        }

        if (status != WAIT_TIMEOUT) {
            if (!freerdp_check_event_handles(instance->context)) {
                if (freerdp_get_last_error(instance->context) == FREERDP_ERROR_SUCCESS) {
                    if (app->opts.verbose) {
                        fprintf(stderr, "panordp: RDP connection closed by server\n");
                    }
                } else {
                    UINT32 err = freerdp_get_last_error(instance->context);
                    fprintf(stderr, "panordp: event error: %s (0x%08x)\n",
                            freerdp_get_last_error_string(err), (unsigned)err);
                    rc = -1;
                }
                break;
            }
        }

        if (app->tnp_open) {
            pthread_mutex_lock(&app->tnp_mu);
            int prc = tnp_session_poll(&app->tnp, 0);
            pthread_mutex_unlock(&app->tnp_mu);
            if (prc < 0) {
                fprintf(stderr, "panordp: TNP session reset by peer\n");
                app->irq_exit = true;
                break;
            }
        }

        if (app->audio_listen_fd >= 0 || app->audio_client_fd >= 0) {
            struct pollfd apfds[2];
            nfds_t anfds = 0u;
            int li = -1, ci = -1;
            if (app->audio_listen_fd >= 0) {
                li = (int)anfds;
                apfds[anfds++] = (struct pollfd){ .fd = app->audio_listen_fd, .events = POLLIN, .revents = 0 };
            }
            if (app->audio_client_fd >= 0) {
                ci = (int)anfds;
                apfds[anfds++] = (struct pollfd){ .fd = app->audio_client_fd, .events = POLLIN, .revents = 0 };
            }
            if (poll(apfds, anfds, 0) > 0) {
                if (li >= 0 && (apfds[li].revents & POLLIN)) {
                    handle_audio_accept(app);
                }
                if (ci >= 0 && (apfds[ci].revents & (POLLIN | POLLERR | POLLHUP))) {
                    handle_audio_ipc_rx(app);
                }
            }
        }

        now = tnp_monotonic_ms();
        if (app->usb_active && (now - last_usb_ms) >= 4u) {
            last_usb_ms = now;
            pthread_mutex_lock(&app->tnp_mu);
            (void)tnp_usb_poll_hid(&app->usb, on_usb_input, app, 200);
            pthread_mutex_unlock(&app->tnp_mu);
        }
        if (app->audio_active && (now - last_audio_ms) >= 10u) {
            last_audio_ms = now;
            audio_tick(app);
        }
    }

    if (app->audio_active) {
        pthread_mutex_lock(&app->audio_mu);
        app->rdpsnd_open = false;
        app->audin_open = false;
        app->audio_tx_head = app->audio_tx_tail = app->audio_tx_count = 0u;
        pthread_mutex_unlock(&app->audio_mu);
        update_g1_audio_stream(app);
    }

    if (app->opts.verbose) {
        fprintf(stderr,
                "panordp: session ended frames=%lu rects=%lu vdc_flushes=%lu vdc_err=%lu pointers=%lu "
                "aud_tx=%lu aud_rx=%lu aud_und=%lu aud_ovf=%lu rdpsnd_pkts=%lu audin_pkts=%lu "
                "rdpsnd_loaded=%d audin_loaded=%d\n",
                (unsigned long)app->frames_rx,
                (unsigned long)app->rects_flushed,
                (unsigned long)app->vdc_flushes,
                (unsigned long)app->vdc_errors,
                (unsigned long)app->pointer_updates,
                (unsigned long)app->audio.tx_packets,
                (unsigned long)app->audio.rx_packets,
                (unsigned long)app->audio.tx_underruns,
                (unsigned long)app->audio.tx_overflows,
                (unsigned long)app->rdpsnd_pkts,
                (unsigned long)app->audin_pkts,
                app->rdpsnd_loaded ? 1 : 0,
                app->audin_loaded ? 1 : 0);
    }

    freerdp_disconnect(instance);
    freerdp_context_free(instance);
    freerdp_free(instance);
    app->rdp_ctx = NULL;
    return rc;
}

int main(int argc, char **argv) {
    app_t app;
    memset(&app, 0, sizeof(app));
    app.audio_listen_fd = -1;
    app.audio_client_fd = -1;
    app.audio_pid = -1;
    app.rdpsnd_vol_pct = 100u;
    app.opts.audio_mode = PANO_AUD_MODE_AUTO;
    app.opts.audio_rate = TNP_AUDIO_DEFAULT_RATE;
    app.opts.login_gravity = LOGIN_GRAV_C;
    app.opts.login_margin_x = 32;
    app.opts.login_margin_y = 32;
    app.opts.pano_ip = getenv("PANO_IP");
    const char *env_tp = getenv("PANO_TNP_PORT");
    app.opts.tnp_port = (env_tp && *env_tp) ? (uint16_t)atoi(env_tp) : TNP_STREAM_PORT;
    app.opts.rdp_port = 3389u;
    app.opts.user = getenv("PANO_RDP_USER");
    app.opts.domain = getenv("PANO_RDP_DOMAIN");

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
            app.opts.rdp_host_raw = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            app.opts.rdp_port = (uint16_t)atoi(argv[++i]);
            app.opts.rdp_port_explicit = true;
        } else if (strcmp(argv[i], "--user") == 0 && i + 1 < argc) {
            app.opts.user = argv[++i];
        } else if (strcmp(argv[i], "--domain") == 0 && i + 1 < argc) {
            app.opts.domain = argv[++i];
        } else if (strcmp(argv[i], "--passwd-file") == 0 && i + 1 < argc) {
            app.opts.passwd_file = argv[++i];
        } else if (strcmp(argv[i], "--geometry") == 0 && i + 1 < argc) {
            app.opts.geometry = argv[++i];
        } else if (strcmp(argv[i], "--cert-ignore") == 0) {
            app.opts.cert_ignore = true;
        } else if (strcmp(argv[i], "--cert-tofu") == 0) {
            app.opts.cert_tofu = true;
        } else if (strcmp(argv[i], "--no-nla") == 0) {
            app.opts.no_nla = true;
        } else if (strcmp(argv[i], "--no-gfx") == 0) {
            app.opts.no_gfx = true;
        } else if (strcmp(argv[i], "--view-only") == 0) {
            app.opts.view_only = true;
        } else if (strcmp(argv[i], "--no-usb") == 0) {
            app.opts.no_usb = true;
        } else if (strcmp(argv[i], "--no-hw-cursor") == 0) {
            app.opts.no_hw_cursor = true;
        } else if (strcmp(argv[i], "--no-hardware") == 0) {
            app.opts.no_hardware = true;
        } else if (strcmp(argv[i], "--audio") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "auto") == 0)          app.opts.audio_mode = PANO_AUD_MODE_AUTO;
            else if (strcmp(m, "rdp") == 0)      app.opts.audio_mode = PANO_AUD_MODE_RDP;
            else if (strcmp(m, "pipewire") == 0) app.opts.audio_mode = PANO_AUD_MODE_PIPEWIRE;
            else if (strcmp(m, "none") == 0)     app.opts.audio_mode = PANO_AUD_MODE_NONE;
            else {
                fprintf(stderr, "panordp: invalid --audio mode '%s'\n", m);
                return 2;
            }
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            app.opts.audio_mode = PANO_AUD_MODE_NONE;
        } else if (strcmp(argv[i], "--no-mic") == 0) {
            app.opts.no_mic = true;
        } else if (strcmp(argv[i], "--audio-rate") == 0 && i + 1 < argc) {
            int r = atoi(argv[++i]);
            if (r > 0) app.opts.audio_rate = (uint32_t)r;
        } else if (strcmp(argv[i], "--audio-socket") == 0 && i + 1 < argc) {
            app.opts.audio_socket = argv[++i];
        } else if (strcmp(argv[i], "--audio-bin") == 0 && i + 1 < argc) {
            app.opts.audio_bin = argv[++i];
        } else if (strcmp(argv[i], "--login-gravity") == 0 && i + 1 < argc) {
            if (!login_parse_gravity(argv[++i], &app.opts.login_gravity)) {
                fprintf(stderr, "panordp: invalid --login-gravity (use nw|n|ne|e|se|s|sw|w|c)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--login-margin") == 0 && i + 1 < argc) {
            if (!login_parse_margin(argv[++i], &app.opts.login_margin_x, &app.opts.login_margin_y)) {
                fprintf(stderr, "panordp: invalid --login-margin (use N or X,Y)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--login-background") == 0 && i + 1 < argc) {
            app.opts.login_background = argv[++i];
        } else if (strcmp(argv[i], "--no-hostname") == 0) {
            app.opts.no_hostname = true;
        } else if (strcmp(argv[i], "--login-timeout") == 0 && i + 1 < argc) {
            if (!ui_parse_duration_sec(argv[++i], &app.opts.login_timeout_sec)) {
                fprintf(stderr, "panordp: invalid --login-timeout (use <n>, <n>s, or <n>m)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--reconnect") == 0 && i + 1 < argc) {
            app.opts.reconnect_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            app.opts.duration_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) {
            app.opts.max_frames = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--verbose") == 0 || strcmp(argv[i], "-v") == 0) {
            app.opts.verbose = true;
        } else {
            fprintf(stderr, "panordp: unknown option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    if (!app.opts.rdp_host_raw || !*app.opts.rdp_host_raw) {
        fprintf(stderr, "panordp: --host is required\n");
        usage(argv[0]);
        return 2;
    }

    char host[256];
    uint16_t port = app.opts.rdp_port;
    if (rdp_parse_host_spec(app.opts.rdp_host_raw, app.opts.rdp_port,
                            app.opts.rdp_port_explicit, host, sizeof(host), &port) < 0) {
        fprintf(stderr, "panordp: invalid --host '%s'\n", app.opts.rdp_host_raw);
        return 2;
    }

    char password[256];
    password[0] = '\0';
    if (app.opts.passwd_file) {
        if (rdp_load_password_file(app.opts.passwd_file, password, sizeof(password)) < 0) {
            fprintf(stderr, "panordp: failed reading password file '%s'\n", app.opts.passwd_file);
            return 1;
        }
    } else {
        const char *env_pw = getenv("PANO_RDP_PASSWORD");
        if (env_pw) {
            snprintf(password, sizeof(password), "%s", env_pw);
        }
    }

    freerdp_register_addin_provider(pano_addin_provider, 0);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    pthread_mutexattr_t mattr;
    pthread_mutexattr_init(&mattr);
    pthread_mutexattr_settype(&mattr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&app.tnp_mu, &mattr);
    pthread_mutexattr_destroy(&mattr);
    pthread_mutex_init(&app.audio_mu, NULL);

    if (init_hardware(&app) < 0) {
        shutdown_hardware(&app);
        pthread_mutex_destroy(&app.audio_mu);
        pthread_mutex_destroy(&app.tnp_mu);
        memset(password, 0, sizeof(password));
        return 1;
    }

    char host_label[270];
    if (port == 3389u) {
        snprintf(host_label, sizeof(host_label), "%s", host);
    } else {
        snprintf(host_label, sizeof(host_label), "%s:%u", host, (unsigned)port);
    }

    login_ui_t ui;
    bool ui_initialized = false;
    bool in_login_flow = false;
    int exit_code = 0;

    for (;;) {
        char err_msg[160];
        int rc = run_rdp_session(&app, host, port, password, argv[0],
                                 err_msg, sizeof(err_msg));
        if (rc == RDP_RC_NEED_LOGIN) {
            if (app.opts.no_hardware) {
                fprintf(stderr, "panordp: server requires NLA credentials (none provided)\n");
                exit_code = 1;
                break;
            }
            ensure_login_ui_init(&app, &ui, &ui_initialized, host_label);
            in_login_flow = true;
            login_ui_set_status(&ui, "", false);
            if (!run_login_ui(&app, &ui)) {
                break;
            }
            continue;
        }
        if (rc == RDP_RC_AUTH_FAILED) {
            if (app.opts.no_hardware) {
                fprintf(stderr, "panordp: authentication failed: %s\n",
                        err_msg[0] ? err_msg : "invalid credentials");
                exit_code = 1;
                break;
            }
            ensure_login_ui_init(&app, &ui, &ui_initialized, host_label);
            in_login_flow = true;
            login_ui_clear_password(&ui);
            login_ui_set_status(&ui, err_msg[0] ? err_msg : "Login failed", true);
            if (!run_login_ui(&app, &ui)) {
                break;
            }
            continue;
        }
        if (rc == RDP_RC_ERROR && in_login_flow && !app.opts.no_hardware && !g_stop && !app.irq_exit) {
            login_ui_set_status(&ui, "Connection failed - retry", true);
            if (!run_login_ui(&app, &ui)) {
                break;
            }
            continue;
        }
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
        if (in_login_flow) {
            app.using_ui_creds = false;
            login_ui_clear_password(&ui);
            memset(app.ui_pass, 0, sizeof(app.ui_pass));
        }
        if (app.opts.verbose) {
            fprintf(stderr, "panordp: reconnecting in %d s...\n", app.opts.reconnect_sec);
        }
        for (int s = 0; s < app.opts.reconnect_sec && !g_stop && !app.irq_exit; s++) {
            struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
            nanosleep(&ts, NULL);
        }
    }

    if (ui_initialized) {
        login_ui_free(&ui);
    }
    memset(app.ui_pass, 0, sizeof(app.ui_pass));
    if (app.opts.verbose && app.tnp_open) {
        fprintf(stderr, "panordp: exit summary vdc_flushes=%lu vdc_err=%lu\n",
                (unsigned long)app.vdc_flushes, (unsigned long)app.vdc_errors);
    }
    shutdown_hardware(&app);
    pthread_mutex_destroy(&app.audio_mu);
    pthread_mutex_destroy(&app.tnp_mu);
    memset(password, 0, sizeof(password));
    return exit_code;
}
