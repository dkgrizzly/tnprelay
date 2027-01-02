#include "des.h"
#include "keymap.h"
#include "rfb.h"

#include "tnp/audio.h"
#include "tnp/audio_ipc.h"
#include "tnp/login_ui.h"
#include "tnp/protocol.h"
#include "tnp/session.h"
#include "tnp/usb.h"
#include "tnp/video.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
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

typedef enum {
    AUDIO_MODE_AUTO     = 0,
    AUDIO_MODE_QEMU     = 1,
    AUDIO_MODE_PIPEWIRE = 2,
    AUDIO_MODE_NONE     = 3,
} audio_mode_t;

#define AUDIO_TX_RING_CAP 16384u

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
    audio_mode_t audio_mode;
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
    cli_opts_t         opts;
    tnp_session_t      tnp;
    bool               tnp_open;
    tnp_usb_t          usb;
    bool               usb_active;
    tnp_audio_t        audio;
    bool               audio_active;
    bool               audio_use_qemu;
    bool               audio_pw_started;
    char               audio_sock_path[128];
    int                audio_listen_fd;
    int                audio_client_fd;
    pid_t              audio_pid;
    int8_t             audio_tx_ring[AUDIO_TX_RING_CAP];
    size_t             audio_tx_head;
    size_t             audio_tx_tail;
    size_t             audio_tx_count;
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

    bool               using_ui_creds;
    char               ui_user[128];
    char               ui_pass[128];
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
        "  --audio <mode>         Audio mode: auto | qemu | pipewire | none (default: auto)\n"
        "  --no-audio             Disable audio (alias for --audio none)\n"
        "  --audio-rate <hz>      Audio sample rate: 48000|44100|22050|8000 (default: 48000)\n"
        "  --audio-socket <path>  AF_UNIX SOCK_SEQPACKET path for pano-audio\n"
        "  --audio-bin <path>     Path to pano-audio binary\n"
        "  --login-gravity <g>    Login window position: nw|n|ne|e|se|s|sw|w|c (default: c)\n"
        "  --login-margin <N|X,Y> Login window edge margin in pixels (default: 32,32)\n"
        "  --login-background <f> Optional .png or .jpg background for login screen\n"
        "  --no-hostname          Suppress hostname / IP display in login window\n"
        "  --login-timeout <n>    Exit login screen after <n>[s|m] of inactivity\n"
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
    if (tnp_video_init(&app->tnp, t, 3000) == 0) {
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

static void audio_tx_push(app_t *app, const int8_t *samples, size_t n) {
    for (size_t i = 0u; i < n; i++) {
        if (app->audio_tx_count >= AUDIO_TX_RING_CAP) {
            app->audio_tx_tail = (app->audio_tx_tail + 1u) % AUDIO_TX_RING_CAP;
            app->audio_tx_count--;
        }
        app->audio_tx_ring[app->audio_tx_head] = samples[i];
        app->audio_tx_head = (app->audio_tx_head + 1u) % AUDIO_TX_RING_CAP;
        app->audio_tx_count++;
    }
}

static size_t audio_tx_pop(app_t *app, int8_t *out, size_t max_n) {
    size_t n = (app->audio_tx_count < max_n) ? app->audio_tx_count : max_n;
    for (size_t i = 0u; i < n; i++) {
        out[i] = app->audio_tx_ring[app->audio_tx_tail];
        app->audio_tx_tail = (app->audio_tx_tail + 1u) % AUDIO_TX_RING_CAP;
        app->audio_tx_count--;
    }
    return n;
}

static bool detect_audio_bin(const char *argv0, char *out, size_t out_cap) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            if (strlen(exe) + 12 < PATH_MAX) {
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
            if (dlen > 0 && dlen + 20 < PATH_MAX) {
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
}

static void start_pipewire_bridge(app_t *app, const char *argv0) {
    if (app->audio_pw_started || !app->audio_active || !app->audio_sock_path[0]) {
        return;
    }
    char bin_path[PATH_MAX];
    if (app->opts.audio_bin && *app->opts.audio_bin) {
        snprintf(bin_path, sizeof(bin_path), "%s", app->opts.audio_bin);
    } else if (!detect_audio_bin(argv0, bin_path, sizeof(bin_path))) {
        fprintf(stderr, "panovnc: pano-audio binary not found; disabling PipeWire bridge\n");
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
        fprintf(stderr, "panovnc: audio IPC bind %s failed: %s\n",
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
            fprintf(stderr, "panovnc: started pano-audio (pid=%d, socket=%s, %u Hz)\n",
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
            size_t ns = tnp_audio_s16_to_s8(pcm, nframes, ch, s8, &app->audio.tx_err_state);
            audio_tx_push(app, s8, ns);
        } else if (hdr.type == PANO_AUD_MSG_STREAM_CTL && app->audio_active) {
            bool tx = (hdr.arg0 != 0u);
            bool rx = (hdr.arg1 != 0u);
            if (!tx) {
                app->audio_tx_head = app->audio_tx_tail = app->audio_tx_count = 0u;
            }
            (void)tnp_audio_set_stream(&app->audio, tx, rx, 500);
        } else if (hdr.type == PANO_AUD_MSG_VOL_CTL && app->audio_active) {
            uint8_t pct = (hdr.arg1 > 100u) ? 100u : hdr.arg1;
            bool muted = (hdr.flags != 0u);
            if (hdr.arg0 == 0u) {
                (void)tnp_audio_set_playback_vol(&app->audio, pct, muted, 500);
            } else {
                (void)tnp_audio_set_capture_vol(&app->audio, pct, muted, 500);
            }
        }
    }
}

static void audio_tick(app_t *app) {
    if (!app->audio_active || !app->tnp_open) {
        return;
    }
    if (app->audio.tx_enabled) {
        (void)tnp_audio_poll_status(&app->audio, NULL, NULL, NULL, 200);
        while (app->audio_tx_count > 0u &&
               app->audio.fifo_est_bytes < (int32_t)TNP_AUDIO_TX_TARGET_BYTES) {
            int32_t room = (int32_t)TNP_AUDIO_TX_TARGET_BYTES - app->audio.fifo_est_bytes;
            if (room > (int32_t)TNP_AUDIO_MAX_TX_PKT) {
                room = (int32_t)TNP_AUDIO_MAX_TX_PKT;
            }
            int8_t pkt[TNP_AUDIO_MAX_TX_PKT];
            size_t got = audio_tx_pop(app, pkt, (size_t)room);
            if (got == 0u) break;
            if (tnp_audio_send_s8(&app->audio, pkt, got, 250) < 0) {
                break;
            }
        }
    }
    if (app->audio.rx_enabled) {
        for (int i = 0; i < 16; i++) {
            if (tnp_session_poll(&app->tnp, 0) <= 0) {
                break;
            }
        }
        int16_t rx_buf[2048];
        size_t rx_n = tnp_audio_pop_rx(&app->audio, rx_buf, 2048u);
        if (rx_n > 0u && app->audio_client_fd >= 0) {
            size_t off = 0u;
            while (off < rx_n) {
                size_t chunk = rx_n - off;
                if (chunk > 1024u) chunk = 1024u;
                uint8_t msg[sizeof(pano_audio_msg_hdr_t) + 2048u];
                size_t mlen = pano_audio_pack_msg(msg, sizeof(msg), PANO_AUD_MSG_CAPTURE,
                                                  1u, 0u, 0u, rx_buf + off,
                                                  (uint32_t)(chunk * sizeof(int16_t)));
                if (mlen > 0u) {
                    (void)send(app->audio_client_fd, msg, mlen, MSG_DONTWAIT | MSG_NOSIGNAL);
                }
                off += chunk;
            }
        }
    }
}

static void on_qemu_audio_ready(rfb_client_t *c, void *ctx) {
    app_t *app = (app_t *)ctx;
    app->audio_use_qemu = true;
    if (app->opts.verbose) {
        fprintf(stderr, "panovnc: enabling QEMU Audio S16_LE 2ch %u Hz\n",
                (unsigned)app->opts.audio_rate);
    }
    (void)rfb_send_qemu_audio_set_fmt(c, 3u, 2u, app->opts.audio_rate);
    (void)rfb_send_qemu_audio_enable(c, true);
}

static void on_qemu_audio_ctl(rfb_client_t *c, bool active, void *ctx) {
    app_t *app = (app_t *)ctx;
    (void)c;
    if (app->opts.verbose) {
        fprintf(stderr, "panovnc: QEMU Audio stream %s\n", active ? "begin" : "end");
    }
    if (!active) {
        app->audio_tx_head = app->audio_tx_tail = app->audio_tx_count = 0u;
    }
    if (app->audio_active) {
        app->audio.tx_err_state = 0;
        (void)tnp_audio_set_stream(&app->audio, active, false, 500);
    }
}

static void on_qemu_audio_data(rfb_client_t *c, const uint8_t *pcm, size_t len, void *ctx) {
    app_t *app = (app_t *)ctx;
    (void)c;
    if (!app->audio_active || !pcm || len < 4u) {
        return;
    }
    size_t nframes = len / 4u;
    size_t off = 0u;
    int16_t tmp[1024 * 2];
    int8_t s8[1024];
    while (off < nframes) {
        size_t chunk = nframes - off;
        if (chunk > 1024u) chunk = 1024u;
        memcpy(tmp, pcm + off * 4u, chunk * 4u);
        size_t ns = tnp_audio_s16_to_s8(tmp, chunk, 2u, s8, &app->audio.tx_err_state);
        audio_tx_push(app, s8, ns);
        off += chunk;
    }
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
    if (board_id != TNP_BOARD_G1 && !tnp_board_is_g2(board_id)) {
        fprintf(stderr, "panovnc: board 0x%08x (%s) is not currently supported\n",
                (unsigned)board_id, tnp_board_name(board_id));
        return -1;
    }
    bool is_g2 = tnp_board_is_g2(board_id);
    if (app->opts.verbose) {
        fprintf(stderr, "panovnc: %s connected at %s:%u (fpga=%s rev=%u.%u)\n",
                tnp_board_name(board_id),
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
            if (is_g2 && tnp_video_clamp_timing(&app->timing) && app->opts.verbose) {
                fprintf(stderr, "panovnc: clamped EDID timing to %ux%u (%.1f MHz) for G2\n",
                        (unsigned)app->timing.hactive, (unsigned)app->timing.vactive,
                        (double)app->timing.pixclk_khz / 1000.0);
            } else if (app->opts.verbose) {
                fprintf(stderr, "panovnc: EDID preferred %ux%u (%.1f MHz)\n",
                        (unsigned)app->timing.hactive, (unsigned)app->timing.vactive,
                        (double)app->timing.pixclk_khz / 1000.0);
            }
        }
    }
    if (!have_timing) {
        (void)tnp_video_preset_timing(1024u, 768u, &app->timing);
    }

    if (tnp_ddr_init(&app->tnp, 3000) < 0 ||
        tnp_video_init(&app->tnp, &app->timing, 3000) < 0) {
        fprintf(stderr, "panovnc: video init failed: %s\n", strerror(errno));
        return -1;
    }
    app->disp_w = app->timing.hactive;
    app->disp_h = app->timing.vactive;
    app->disp_fb = calloc((size_t)app->disp_w * (size_t)app->disp_h, sizeof(uint32_t));
    clear_g1_screen(app);
    (void)tnp_led_set_blue(&app->tnp, TNP_LED_STATE_CONNECTED, 1000);
    if (!is_g2) {
        (void)tnp_cursor_hide(&app->tnp, 1000);
    }
    tnp_session_set_irq_cb(&app->tnp, on_tnp_irq, app);

    if (!app->opts.no_hw_cursor && !is_g2) {
        app->hw_cursor_active = true;
    } else if (is_g2) {
        app->opts.no_hw_cursor = true;
    }

    if (!app->opts.no_usb && board_id == TNP_BOARD_G1) {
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
    } else if (is_g2 && !app->opts.no_usb) {
        fprintf(stderr, "panovnc: G2 USB HID (EP7) not yet implemented; continuing view-only\n");
    }

    if (app->opts.audio_mode != AUDIO_MODE_NONE) {
        if (tnp_audio_init(&app->audio, &app->tnp, app->opts.audio_rate, 1500) == 0) {
            app->audio_active = true;
            if (app->opts.audio_socket && *app->opts.audio_socket) {
                snprintf(app->audio_sock_path, sizeof(app->audio_sock_path),
                         "%s", app->opts.audio_socket);
            } else {
                snprintf(app->audio_sock_path, sizeof(app->audio_sock_path),
                         "/tmp/panovnc-%ld-audio.sock", (long)getpid());
            }
            if (app->opts.verbose) {
                fprintf(stderr, "panovnc: %s WM8750BL audio ready (%u Hz S8 mono EP3)\n",
                        tnp_board_name(board_id), (unsigned)app->opts.audio_rate);
            }
        } else {
            fprintf(stderr, "panovnc: audio init failed (%s); continuing without audio\n",
                    strerror(errno));
        }
    }
    return 0;
}

static void shutdown_hardware(app_t *app) {
    stop_pipewire_bridge(app);
    if (app->audio_active) {
        tnp_audio_shutdown(&app->audio);
        app->audio_active = false;
    }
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
    login_ui_init(ui, app->disp_w, app->disp_h, host_label, NULL, app->opts.user);
    login_ui_set_position(ui, app->opts.login_gravity,
                          app->opts.login_margin_x, app->opts.login_margin_y);
    login_ui_set_show_hostname(ui, !app->opts.no_hostname);
    if (app->opts.login_background) {
        if (login_ui_load_background(ui, app->opts.login_background) < 0) {
            fprintf(stderr, "panovnc: warning: failed loading --login-background '%s'\n",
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
    app->vdc_flushes++;

    if (app->opts.verbose) {
        fprintf(stderr, "panovnc: displaying login UI (%ux%u, card=%dx%d+%d+%d, bg=%d, user=%d)\n",
                (unsigned)app->disp_w, (unsigned)app->disp_h,
                ui->card.w, ui->card.h, ui->card.x, ui->card.y,
                ui->bg_fb ? 1 : 0, ui->show_username ? 1 : 0);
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
                fprintf(stderr, "panovnc: login screen timed out after %u s of inactivity\n",
                        (unsigned)app->opts.login_timeout_sec);
            }
            login_ui_zero_secrets(ui);
            return false;
        }

        if (tnp_session_poll(&app->tnp, 0) < 0) {
            fprintf(stderr, "panovnc: TNP session reset by peer\n");
            app->irq_exit = true;
            return false;
        }

        login_cb_ctx_t lc = { .app = app, .ui = ui, .action = LOGIN_ACT_NONE, .got_input = false };
        if (app->usb_active) {
            (void)tnp_usb_poll_hid(&app->usb, on_login_usb_input, &lc, 200);
        }
        if (lc.got_input) {
            last_activity_ms = tnp_monotonic_ms();
        }

        if (lc.action == LOGIN_ACT_REDRAW) {
            login_ui_render(ui, app->disp_fb);
            int vrc = tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb,
                                              app->disp_w, app->disp_w, app->disp_h,
                                              bx, by, bw, bh, 1000);
            if (vrc < 0) app->vdc_errors++;
            else app->vdc_flushes++;
        } else if (lc.action == LOGIN_ACT_SUBMIT) {
            login_ui_set_status(ui, "Connecting...", false);
            login_ui_render(ui, app->disp_fb);
            (void)tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb,
                                           app->disp_w, app->disp_w, app->disp_h,
                                           bx, by, bw, bh, 1000);
            app->vdc_flushes++;

            if (ui->show_username) {
                snprintf(app->ui_user, sizeof(app->ui_user), "%s", ui->username);
            } else {
                app->ui_user[0] = '\0';
            }
            snprintf(app->ui_pass, sizeof(app->ui_pass), "%s", ui->password);
            app->using_ui_creds = true;
            return true;
        }

        struct timespec ts = { .tv_sec = 0, .tv_nsec = 4000000L }; /* 4 ms */
        nanosleep(&ts, NULL);
    }
    return false;
}

static bool rfb_auth_needs_username(const rfb_client_t *c) {
    if (c->auth_type == RFB_SEC_ARD) {
        return true;
    }
    if (c->auth_type == RFB_SEC_VENCRYPT) {
        return (c->vencrypt_sub == VENCRYPT_SUB_PLAIN ||
                c->vencrypt_sub == VENCRYPT_SUB_TLS_PLAIN ||
                c->vencrypt_sub == VENCRYPT_SUB_X509_PLAIN);
    }
    return false;
}

static int run_vnc_session(app_t *app, const char *host, uint16_t port,
                           const char *password, const char *argv0,
                           char *err_msg, size_t err_cap,
                           bool *auth_needs_user_out) {
    if (err_msg && err_cap > 0u) err_msg[0] = '\0';
    if (auth_needs_user_out) *auth_needs_user_out = false;

    rfb_init(&app->rfb);
    app->rfb.on_dirty            = on_rfb_dirty;
    app->rfb.on_copyrect         = on_rfb_copyrect;
    app->rfb.on_cursor           = on_rfb_cursor;
    app->rfb.on_resize           = on_rfb_resize;
    app->rfb.on_frame_done       = on_rfb_frame_done;
    app->rfb.on_qemu_audio_ready = on_qemu_audio_ready;
    app->rfb.on_qemu_audio_ctl   = on_qemu_audio_ctl;
    app->rfb.on_qemu_audio_data  = on_qemu_audio_data;
    app->rfb.cb_ctx              = app;

    bool want_qemu_audio = (app->opts.audio_mode == AUDIO_MODE_QEMU ||
                            app->opts.audio_mode == AUDIO_MODE_AUTO);
    app->audio_use_qemu = false;

    const char *eff_user = app->using_ui_creds ? app->ui_user : app->opts.user;
    const char *eff_pass = app->using_ui_creds ? app->ui_pass : password;

    rfb_connect_opts_t ropts = {
        .host              = host,
        .port              = port,
        .user              = eff_user,
        .password          = eff_pass,
        .ca_file           = app->opts.ca_file,
        .tls_insecure      = app->opts.tls_insecure,
        .shared            = !app->opts.exclusive,
        .verbose           = app->opts.verbose,
        .enable_qemu_audio = want_qemu_audio,
        .timeout_ms        = 10000,
        .encodings_csv     = app->opts.encodings,
    };

    int crc = rfb_connect(&app->rfb, &ropts);
    if (crc < 0) {
        if (err_msg && err_cap > 0u && app->rfb.auth_err[0] != '\0') {
            snprintf(err_msg, err_cap, "%s", app->rfb.auth_err);
        }
        if (auth_needs_user_out) {
            *auth_needs_user_out = rfb_auth_needs_username(&app->rfb);
        }
        if (crc != RFB_RC_NEED_PASSWORD && crc != RFB_RC_NEED_USER_PASS) {
            fprintf(stderr, "panovnc: %s\n", app->rfb.err[0] ? app->rfb.err : "connect failed");
        } else if (app->opts.verbose) {
            fprintf(stderr, "panovnc: server requires %s; opening login UI\n",
                    crc == RFB_RC_NEED_USER_PASS ? "username and password" : "password");
        }
        rfb_close(&app->rfb);
        return crc;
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
    uint64_t last_audio_ms = 0;
    int rc = 0;
    bool did_initial_negotiate = false;

    if (app->audio_active && app->opts.audio_mode == AUDIO_MODE_PIPEWIRE) {
        start_pipewire_bridge(app, argv0);
    }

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
                if (app->audio_active && app->opts.audio_mode == AUDIO_MODE_AUTO &&
                    !app->audio_use_qemu) {
                    start_pipewire_bridge(app, argv0);
                }
            }
            if (!app->rfb.update_in_flight) {
                if (rfb_send_fb_update_req(&app->rfb, 0, 0,
                                           app->rfb.fb_w, app->rfb.fb_h, true) < 0) {
                    rc = -1;
                    goto done;
                }
            }
        }

        struct pollfd pfds[4];
        nfds_t nfds = 0;
        int rfb_idx = -1, tnp_idx = -1, alisten_idx = -1, acli_idx = -1;
        if (app->rfb.fd >= 0) {
            rfb_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = app->rfb.fd, .events = POLLIN, .revents = 0 };
        }
        if (app->tnp_open && tnp_session_fd(&app->tnp) >= 0) {
            tnp_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = tnp_session_fd(&app->tnp), .events = POLLIN, .revents = 0 };
        }
        if (app->audio_listen_fd >= 0) {
            alisten_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = app->audio_listen_fd, .events = POLLIN, .revents = 0 };
        }
        if (app->audio_client_fd >= 0) {
            acli_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = app->audio_client_fd, .events = POLLIN, .revents = 0 };
        }

        int wait_ms = app->usb_active ? 4 : (app->audio_active ? 10 : 50);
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
                if (app->audio_active && app->opts.audio_mode == AUDIO_MODE_AUTO &&
                    !app->audio_use_qemu) {
                    start_pipewire_bridge(app, argv0);
                }
            }
            if (!app->rfb.update_in_flight) {
                if (rfb_send_fb_update_req(&app->rfb, 0, 0,
                                           app->rfb.fb_w, app->rfb.fb_h, true) < 0) {
                    rc = -1;
                    break;
                }
            }
        }

        if (alisten_idx >= 0 && (pfds[alisten_idx].revents & POLLIN)) {
            handle_audio_accept(app);
        }
        if (acli_idx >= 0 && (pfds[acli_idx].revents & (POLLIN | POLLERR | POLLHUP))) {
            handle_audio_ipc_rx(app);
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
        if (app->usb_active && !app->opts.view_only && (now - last_usb_ms) >= 4u) {
            last_usb_ms = now;
            (void)tnp_usb_poll_hid(&app->usb, on_usb_input, app, 200);
        }
        if (app->audio_active && (now - last_audio_ms) >= 10u) {
            last_audio_ms = now;
            audio_tick(app);
        }
    }

done:
    if (app->audio_active) {
        (void)tnp_audio_set_stream(&app->audio, false, false, 500);
        app->audio_tx_head = app->audio_tx_tail = app->audio_tx_count = 0u;
    }
    if (app->opts.verbose) {
        fprintf(stderr,
                "panovnc: session ended frames=%lu rects=%lu vdc_flushes=%lu copyrects=%lu vdc_err=%lu aud_tx=%lu aud_rx=%lu aud_und=%lu aud_ovf=%lu\n",
                (unsigned long)app->rfb.frames_rx,
                (unsigned long)app->rfb.rects_rx,
                (unsigned long)app->vdc_flushes,
                (unsigned long)app->vdc_copyrects,
                (unsigned long)app->vdc_errors,
                (unsigned long)app->audio.tx_packets,
                (unsigned long)app->audio.rx_packets,
                (unsigned long)app->audio.tx_underruns,
                (unsigned long)app->audio.tx_overflows);
    }
    rfb_close(&app->rfb);
    return rc;
}

int main(int argc, char **argv) {
    app_t app;
    memset(&app, 0, sizeof(app));
    app.audio_listen_fd = -1;
    app.audio_client_fd = -1;
    app.audio_pid = -1;
    app.opts.audio_mode = AUDIO_MODE_AUTO;
    app.opts.audio_rate = TNP_AUDIO_DEFAULT_RATE;
    app.opts.login_gravity = LOGIN_GRAV_C;
    app.opts.login_margin_x = 32;
    app.opts.login_margin_y = 32;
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
        } else if (strcmp(argv[i], "--audio") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "auto") == 0)          app.opts.audio_mode = AUDIO_MODE_AUTO;
            else if (strcmp(m, "qemu") == 0)     app.opts.audio_mode = AUDIO_MODE_QEMU;
            else if (strcmp(m, "pipewire") == 0) app.opts.audio_mode = AUDIO_MODE_PIPEWIRE;
            else if (strcmp(m, "none") == 0)     app.opts.audio_mode = AUDIO_MODE_NONE;
            else {
                fprintf(stderr, "panovnc: invalid --audio mode '%s'\n", m);
                return 2;
            }
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            app.opts.audio_mode = AUDIO_MODE_NONE;
        } else if (strcmp(argv[i], "--audio-rate") == 0 && i + 1 < argc) {
            int r = atoi(argv[++i]);
            if (r > 0) app.opts.audio_rate = (uint32_t)r;
        } else if (strcmp(argv[i], "--audio-socket") == 0 && i + 1 < argc) {
            app.opts.audio_socket = argv[++i];
        } else if (strcmp(argv[i], "--audio-bin") == 0 && i + 1 < argc) {
            app.opts.audio_bin = argv[++i];
        } else if (strcmp(argv[i], "--login-gravity") == 0 && i + 1 < argc) {
            if (!login_parse_gravity(argv[++i], &app.opts.login_gravity)) {
                fprintf(stderr, "panovnc: invalid --login-gravity (use nw|n|ne|e|se|s|sw|w|c)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--login-margin") == 0 && i + 1 < argc) {
            if (!login_parse_margin(argv[++i], &app.opts.login_margin_x, &app.opts.login_margin_y)) {
                fprintf(stderr, "panovnc: invalid --login-margin (use N or X,Y)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--login-background") == 0 && i + 1 < argc) {
            app.opts.login_background = argv[++i];
        } else if (strcmp(argv[i], "--no-hostname") == 0) {
            app.opts.no_hostname = true;
        } else if (strcmp(argv[i], "--login-timeout") == 0 && i + 1 < argc) {
            if (!ui_parse_duration_sec(argv[++i], &app.opts.login_timeout_sec)) {
                fprintf(stderr, "panovnc: invalid --login-timeout (use <n>, <n>s, or <n>m)\n");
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

    char host[256];
    uint16_t port = app.opts.vnc_port;
    if (rfb_parse_host_spec(app.opts.vnc_host_raw, host, sizeof(host),
                            &port, app.opts.vnc_port_explicit) < 0) {
        fprintf(stderr, "panovnc: invalid VNC host '%s'\n", app.opts.vnc_host_raw);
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

    char host_label[270];
    if (port == 5900u) {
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
        bool auth_needs_user = false;
        int rc = run_vnc_session(&app, host, port, password, argv[0],
                                 err_msg, sizeof(err_msg), &auth_needs_user);
        if (rc == RFB_RC_NEED_PASSWORD || rc == RFB_RC_NEED_USER_PASS) {
            if (app.opts.no_hardware || !app.usb_active) {
                fprintf(stderr, "panovnc: server requires %s (none provided)\n",
                        rc == RFB_RC_NEED_USER_PASS ? "username and password" : "password");
                exit_code = 1;
                break;
            }
            ensure_login_ui_init(&app, &ui, &ui_initialized, host_label);
            login_ui_set_show_username(&ui, rc == RFB_RC_NEED_USER_PASS);
            login_ui_set_status(&ui, "", false);
            in_login_flow = true;
            if (!run_login_ui(&app, &ui)) {
                break;
            }
            continue;
        }
        if (rc == RFB_RC_AUTH_FAILED) {
            if (app.opts.no_hardware || !app.usb_active) {
                fprintf(stderr, "panovnc: authentication failed: %s\n",
                        err_msg[0] ? err_msg : "invalid credentials");
                exit_code = 1;
                break;
            }
            ensure_login_ui_init(&app, &ui, &ui_initialized, host_label);
            login_ui_set_show_username(&ui, auth_needs_user);
            login_ui_clear_password(&ui);
            login_ui_set_status(&ui, err_msg[0] ? err_msg : "Authentication failed", true);
            in_login_flow = true;
            if (!run_login_ui(&app, &ui)) {
                break;
            }
            continue;
        }
        if (rc == RFB_RC_ERROR && in_login_flow && !app.opts.no_hardware &&
            app.usb_active && !g_stop && !app.irq_exit) {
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
            fprintf(stderr, "panovnc: reconnecting in %d s...\n", app.opts.reconnect_sec);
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
        fprintf(stderr, "panovnc: exit summary vdc_flushes=%lu vdc_err=%lu\n",
                (unsigned long)app.vdc_flushes, (unsigned long)app.vdc_errors);
    }
    shutdown_hardware(&app);
    memset(password, 0, sizeof(password));
    return exit_code;
}
