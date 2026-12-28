#include "keymap.h"
#include "util.h"

#include "tnp/protocol.h"
#include "tnp/session.h"
#include "tnp/usb.h"
#include "tnp/video.h"

#include <freerdp/addin.h>
#include <freerdp/channels/disp.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/client.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/client/disp.h>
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
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
    bool        verbose;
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
    if (board_id != TNP_BOARD_G1) {
        fprintf(stderr, "panordp: board 0x%08x (%s) is not currently supported (G1 only)\n",
                (unsigned)board_id, tnp_board_name(board_id));
        return -1;
    }
    tnp_session_set_irq_cb(&app->tnp, on_tnp_irq, app);

    if (app->opts.verbose) {
        fprintf(stderr, "panordp: G1 connected board=0x%08x fpga=%s rev=%u.%u\n",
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
        }
    }
    if (!got_timing) {
        if (!tnp_video_preset_timing(1024u, 768u, &timing)) {
            fprintf(stderr, "panordp: failed to select G1 video timing\n");
            return -1;
        }
    }

    if (tnp_ddr_init_g1(&app->tnp, 2000) < 0 || tnp_video_init_g1(&app->tnp, &timing, 2000) < 0) {
        fprintf(stderr, "panordp: G1 DDR/video initialization failed\n");
        return -1;
    }
    app->timing = timing;
    app->disp_w = timing.hactive;
    app->disp_h = timing.vactive;
    app->disp_fb_cap_px = (size_t)app->disp_w * (size_t)app->disp_h;
    app->disp_fb = (uint32_t *)calloc(app->disp_fb_cap_px, sizeof(uint32_t));
    clear_g1_screen(app);

    (void)tnp_led_set_blue(&app->tnp, TNP_LED_STATE_CONNECTED, 1000);
    app->hw_cursor_active = !app->opts.no_hw_cursor;
    if (app->hw_cursor_active) {
        (void)tnp_cursor_hide(&app->tnp, 500);
    }

    if (!app->opts.no_usb && !app->opts.view_only) {
        if (tnp_usb_init_g1(&app->usb, &app->tnp, 2000) == 0) {
            app->usb_active = true;
            if (app->opts.verbose) {
                fprintf(stderr, "panordp: USB ISP1760 initialized (chip_id=0x%08x)\n",
                        app->usb.chip_id);
            }
        } else {
            fprintf(stderr, "panordp: warning: USB init failed, continuing without HID\n");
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

static int run_rdp_session(app_t *app, const char *host, uint16_t port, const char *password) {
    freerdp *instance = freerdp_new();
    if (!instance) {
        fprintf(stderr, "panordp: freerdp_new() failed\n");
        return -1;
    }

    instance->ContextSize = sizeof(pano_rdp_ctx_t);
    instance->LoadChannels = on_load_channels;
    instance->PreConnect = on_pre_connect;
    instance->PostConnect = on_post_connect;
    instance->PostDisconnect = on_post_disconnect;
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
        !freerdp_settings_set_bool(s, FreeRDP_AudioPlayback, FALSE) ||
        !freerdp_settings_set_bool(s, FreeRDP_AudioCapture, FALSE) ||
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

    if (app->opts.user && *app->opts.user) {
        (void)freerdp_settings_set_string(s, FreeRDP_Username, app->opts.user);
    }
    if (app->opts.domain && *app->opts.domain) {
        (void)freerdp_settings_set_string(s, FreeRDP_Domain, app->opts.domain);
    }
    if (password && *password) {
        (void)freerdp_settings_set_string(s, FreeRDP_Password, password);
    }

    if (app->opts.verbose) {
        fprintf(stderr, "panordp: connecting to %s:%u (nla=%d gfx=%d cert_ignore=%d tofu=%d)...\n",
                host, (unsigned)port,
                !app->opts.no_nla, !app->opts.no_gfx,
                app->opts.cert_ignore, app->opts.cert_tofu);
    }

    if (!freerdp_connect(instance)) {
        UINT32 err = freerdp_get_last_error(instance->context);
        fprintf(stderr, "panordp: freerdp_connect(%s:%u) failed: %s (0x%08x)\n",
                host, (unsigned)port, freerdp_get_last_error_string(err), (unsigned)err);
        freerdp_context_free(instance);
        freerdp_free(instance);
        app->rdp_ctx = NULL;
        return -1;
    }

    int rc = 0;
    uint64_t start_ms = tnp_monotonic_ms();
    uint64_t last_usb_ms = start_ms;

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

        now = tnp_monotonic_ms();
        if (app->usb_active && (now - last_usb_ms) >= 4u) {
            last_usb_ms = now;
            pthread_mutex_lock(&app->tnp_mu);
            (void)tnp_usb_poll_hid(&app->usb, on_usb_input, app, 200);
            pthread_mutex_unlock(&app->tnp_mu);
        }
    }

    if (app->opts.verbose) {
        fprintf(stderr,
                "panordp: session ended frames=%lu rects=%lu vdc_flushes=%lu vdc_err=%lu pointers=%lu\n",
                (unsigned long)app->frames_rx,
                (unsigned long)app->rects_flushed,
                (unsigned long)app->vdc_flushes,
                (unsigned long)app->vdc_errors,
                (unsigned long)app->pointer_updates);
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

    freerdp_register_addin_provider(freerdp_channels_load_static_addin_entry, 0);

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

    if (init_hardware(&app) < 0) {
        shutdown_hardware(&app);
        pthread_mutex_destroy(&app.tnp_mu);
        memset(password, 0, sizeof(password));
        return 1;
    }

    int exit_code = 0;
    for (;;) {
        int rc = run_rdp_session(&app, host, port, password);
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
            fprintf(stderr, "panordp: reconnecting in %d s...\n", app.opts.reconnect_sec);
        }
        for (int s = 0; s < app.opts.reconnect_sec && !g_stop && !app.irq_exit; s++) {
            struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
            nanosleep(&ts, NULL);
        }
    }

    shutdown_hardware(&app);
    pthread_mutex_destroy(&app.tnp_mu);
    memset(password, 0, sizeof(password));
    return exit_code;
}
