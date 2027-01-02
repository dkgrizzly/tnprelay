/*
 * panospice — SPICE protocol relay for stock Pano Logic G1 clients.
 *
 * Uses libspice-client-glib-2.0 for Main/Display/Inputs/Cursor/Playback/Record
 * on a single GLib main loop, reusing the shared login_ui and G1 audio/video
 * helpers. Milestone 2 adds the SPICE USBREDIR channel bridge on top of libtnp's
 * G1 ISP1760 USB host.
 */

#include "spice_util.h"
#include "usb_bridge.h"

#include "../panordp/audio.h"
#include "../panordp/keymap.h"
#include "../panordp/util.h"

#include "tnp/audio.h"
#include "tnp/audio_ipc.h"
#include "tnp/login_ui.h"
#include "tnp/protocol.h"
#include "tnp/session.h"
#include "tnp/usb.h"
#include "tnp/video.h"

#include <spice-client.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
    PANO_AUD_MODE_SPICE    = 1,
    PANO_AUD_MODE_PIPEWIRE = 2,
    PANO_AUD_MODE_NONE     = 3,
} pano_audio_mode_t;

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

typedef struct {
    const char        *pano_ip;
    uint16_t           tnp_port;
    const char        *mac;
    const char        *host_raw;
    uint16_t           port;
    bool               port_explicit;
    uint16_t           tls_port;
    const char        *unix_path;
    const char        *user;
    const char        *passwd_file;
    const char        *ca_file;
    const char        *host_subject;
    bool               tls_insecure;
    const char        *geometry;
    pano_audio_mode_t  audio_mode;
    bool               no_mic;
    uint32_t           audio_rate;
    const char        *audio_socket;
    const char        *audio_bin;
    spice_usb_mode_t   usb_mode;
    spice_usb_filter_t usb_filter;
    bool               no_usb;
    bool               view_only;
    bool               no_hw_cursor;
    bool               no_hardware;
    bool               verbose;
    login_gravity_t    login_gravity;
    int                login_margin_x;
    int                login_margin_y;
    const char        *login_background;
    bool               no_hostname;
    uint32_t           login_timeout_sec;
    int                reconnect_sec;
    int                duration_sec;
    uint64_t           max_frames;
} cli_opts_t;

typedef struct {
    cli_opts_t           opts;
    char                 target_host[256];
    uint16_t             target_port;
    char                 cred_user[128];
    char                 cred_pass[128];
    bool                 have_creds;
    const char          *argv0;

    tnp_session_t        tnp;
    bool                 tnp_open;
    tnp_usb_t            usb;
    bool                 usb_active;
    tnp_audio_t          audio;
    bool                 audio_active;
    bool                 hw_cursor_active;
    bool                 irq_exit;

    /* Audio state */
    int8_t               audio_tx_ring[AUDIO_TX_RING_CAP];
    size_t               audio_tx_head;
    size_t               audio_tx_tail;
    size_t               audio_tx_count;
    rdp_audio_resampler_t tx_rs;
    rdp_audio_resampler_t rx_rs;
    bool                 pb_active;
    unsigned             pb_channels;
    uint32_t             pb_freq;
    bool                 rec_active;
    unsigned             rec_channels;
    uint32_t             rec_freq;
    uint64_t             pb_pkts;
    uint64_t             rec_pkts;
    uint32_t             rec_time_ms;

    /* Optional PipeWire bridge */
    bool                 audio_pw_started;
    char                 audio_sock_path[128];
    int                  audio_listen_fd;
    int                  audio_client_fd;
    pid_t                audio_pid;
    bool                 pw_tx_active;
    bool                 pw_rx_active;

    /* Display state */
    uint16_t             disp_w;
    uint16_t             disp_h;
    tnp_video_timing_t   timing;
    uint32_t            *disp_fb;
    bool                 ddr_done;
    int                  off_x;
    int                  off_y;

    /* Primary SPICE surface */
    const uint8_t       *prim_data;
    int                  prim_w;
    int                  prim_h;
    int                  prim_stride;
    int                  prim_fmt;
    bool                 prim_valid;

    /* Dirty rect accumulator in disp_fb coordinates */
    bool                 dirty;
    int                  dirty_x0;
    int                  dirty_y0;
    int                  dirty_x1;
    int                  dirty_y1;
    uint64_t             frames_flushed;
    uint64_t             vdc_errors;

    /* Input & cursor state */
    rdp_kbd_state_t      kbd;
    int                  cursor_x;
    int                  cursor_y;
    int                  hot_x;
    int                  hot_y;
    int                  spice_btn_mask;
    int                  mouse_mode;
    bool                 agent_mon_sent;

    /* GLib / SPICE session state */
    GMainLoop           *loop;
    SpiceSession        *session;
    SpiceMainChannel    *main_ch;
    SpiceDisplayChannel *display_ch;
    SpiceInputsChannel  *inputs_ch;
    SpiceCursorChannel  *cursor_ch;
    SpicePlaybackChannel *pb_ch;
    SpiceRecordChannel  *rec_ch;
    int                  server_usbredir_count;

    /* Milestone 2: G1 USB redirection bridge & connection_id probe */
    usb_bridge_t         usb_bridge;
    bool                 use_open_fd;
    bool                 usb_conn_id_probed;
    bool                 have_conn_id;
    uint32_t             spice_conn_id;
    int                  probe_fd;
    uint8_t              probe_buf[20];
    size_t               probe_len;
    SpiceChannel        *probe_ch;
    uint8_t              usbredir_ids[USB_BRIDGE_MAX_SLOTS];
    size_t               usbredir_ids_count;
    bool                 usbredir_connected[USB_BRIDGE_MAX_SLOTS];

    bool                 main_opened;
    bool                 need_login;
    bool                 auth_need_user;
    bool                 auth_failed;
    char                 auth_msg[160];
    bool                 conn_error;
    bool                 conn_closed;
    guint                tick_id;
    uint64_t             start_ms;
    uint64_t             last_flush_ms;
} app_t;

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sleep_ms(uint32_t ms) {
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)(ms % 1000u) * 1000000L,
    };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR && !g_stop) {
    }
}

static void zero_buf(void *p, size_t n) {
    volatile uint8_t *vp = (volatile uint8_t *)p;
    while (n-- > 0u) {
        *vp++ = 0u;
    }
}

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [options]\n"
        "Options:\n"
        "  --ip <addr>              Pano Logic G1 IP (default: $PANO_IP)\n"
        "  --tnp-port <port>        Pano TNP UDP port (default: $PANO_TNP_PORT or 8321)\n"
        "  --mac <mac>              Unit MAC (informational)\n"
        "  --host <host[:port]>     SPICE server host (default port: 5900)\n"
        "  --port <port>            SPICE plaintext TCP port\n"
        "  --tls-port <port>        SPICE TLS TCP port\n"
        "  --unix-path <path>       SPICE UNIX domain socket path\n"
        "  --user <user>            SPICE SASL username\n"
        "  --passwd-file <path>     SPICE password file (or $PANO_SPICE_PASSWORD)\n"
        "  --ca-file <path>         TLS CA certificate file\n"
        "  --host-subject <subj>    Expected TLS certificate subject\n"
        "  --tls-insecure           Disable TLS certificate verification\n"
        "  --geometry <WxH>         Force display mode (default: EDID or 1024x768)\n"
        "  --audio <mode>           auto | spice | pipewire | none (default: auto)\n"
        "  --no-audio               Alias for --audio none\n"
        "  --no-mic                 Disable SPICE microphone capture\n"
        "  --audio-rate <hz>        G1 sample rate: 48000|44100|22050|8000 (default: 48000)\n"
        "  --audio-socket <path>    AF_UNIX SOCK_SEQPACKET path for pano-audio\n"
        "  --audio-bin <path>       Path to pano-audio binary\n"
        "  --usb-mode <mode>        all | non-hid | inputs (default: all)\n"
        "  --usb-allow <VID:PID>    Allow USB device (repeatable, accepts * wildcard)\n"
        "  --usb-deny <VID:PID>     Deny USB device (repeatable, wins over allow)\n"
        "  --no-usb                 Disable G1 USB controller\n"
        "  --view-only              Disable input forwarding (login UI still works)\n"
        "  --no-hw-cursor           Disable G1 EP5 hardware cursor\n"
        "  --login-gravity <g>      Login window position: nw|n|ne|e|se|s|sw|w|c (default: c)\n"
        "  --login-margin <N|X,Y>   Login window edge margin in pixels (default: 32,32)\n"
        "  --login-background <f>   Optional .png or .jpg background image\n"
        "  --no-hostname            Hide hostname/IP header on login window\n"
        "  --login-timeout <n>[s|m] Exit 0 after login inactivity timeout\n"
        "  --reconnect <sec>        Reconnect delay after disconnect (0 = exit)\n"
        "  --duration <sec>         Exit cleanly after N seconds (testing)\n"
        "  --max-frames <n>         Exit cleanly after flushing N frames (testing)\n"
        "  --no-hardware            Run headless without Pano hardware (smoke test)\n"
        "  --verbose                Log SPICE/G1 lifecycle details\n"
        "  --help                   Show this help\n",
        prog);
}

static bool parse_geom(const char *s, uint16_t *w, uint16_t *h) {
    unsigned uw = 0, uh = 0;
    char tr = '\0';
    if (!s || sscanf(s, "%ux%u%c", &uw, &uh, &tr) != 2) return false;
    if (uw < 640u || uw > 1920u || uh < 480u || uh > 1080u) return false;
    *w = (uint16_t)uw;
    *h = (uint16_t)uh;
    return true;
}

static bool parse_audio_rate(const char *s, uint32_t *out) {
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || *end != '\0') return false;
    if (v != 48000ul && v != 44100ul && v != 22050ul && v != 8000ul) return false;
    *out = (uint32_t)v;
    return true;
}

static void on_tnp_irq(uint32_t mask, void *ctx) {
    app_t *app = (app_t *)ctx;
    if (mask & TNP_IRQ_BUTTON) {
        app->irq_exit = true;
        if (app->loop && g_main_loop_is_running(app->loop)) {
            g_main_loop_quit(app->loop);
        }
    }
}

/* --- Audio TX ring & G1 WM8750BL/EP3 helpers --- */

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
    size_t got = 0u;
    while (got < max_n && app->audio_tx_count > 0u) {
        out[got++] = app->audio_tx_ring[app->audio_tx_tail];
        app->audio_tx_tail = (app->audio_tx_tail + 1u) % AUDIO_TX_RING_CAP;
        app->audio_tx_count--;
    }
    return got;
}

static void ensure_g1_audio_init(app_t *app) {
    if (app->audio_active || app->opts.no_hardware ||
        !app->tnp_open || app->opts.audio_mode == PANO_AUD_MODE_NONE) {
        return;
    }
    if (tnp_audio_init(&app->audio, &app->tnp, app->opts.audio_rate, 1000) == 0) {
        app->audio_active = true;
        if (app->opts.verbose) {
            fprintf(stderr, "panospice: G1 audio initialized at %u Hz\n",
                    (unsigned)app->opts.audio_rate);
        }
    } else if (app->opts.verbose) {
        fprintf(stderr, "panospice: G1 audio init failed: %s\n", strerror(errno));
    }
}

static void update_g1_audio_stream(app_t *app) {
    if (!app->audio_active) return;
    bool tx_en = app->pb_active || app->pw_tx_active;
    bool rx_en = (app->rec_active || app->pw_rx_active) && !app->opts.no_mic;
    if (tx_en != app->audio.tx_enabled || rx_en != app->audio.rx_enabled) {
        (void)tnp_audio_set_stream(&app->audio, tx_en, rx_en, 500);
    }
}

static void drain_g1_audio(app_t *app) {
    if (!app->audio_active) return;
    if (app->audio.tx_enabled || app->audio_tx_count > 0u) {
        (void)tnp_audio_poll_status(&app->audio, NULL, NULL, NULL, 100);
        int32_t room = (int32_t)TNP_AUDIO_TX_TARGET_BYTES - app->audio.fifo_est_bytes;
        if (room > 0 && app->audio_tx_count > 0u) {
            size_t want = (size_t)room;
            if (want > TNP_AUDIO_MAX_TX_PKT) want = TNP_AUDIO_MAX_TX_PKT;
            int8_t pkt[TNP_AUDIO_MAX_TX_PKT];
            size_t n = audio_tx_pop(app, pkt, want);
            if (n > 0u) {
                (void)tnp_audio_send_s8(&app->audio, pkt, n, 200);
            }
        }
    }

    if (app->audio.rx_enabled && (app->rec_active || app->pw_rx_active)) {
        int16_t rx_s16[1024];
        size_t got = tnp_audio_pop_rx(&app->audio, rx_s16, 1024u);
        if (got > 0u) {
            if (app->rec_active && app->rec_ch && app->rec_freq > 0u && app->rec_channels > 0u) {
                int16_t out[4096];
                size_t cap_frames = 4096u / app->rec_channels;
                size_t nf = rdp_audio_resample_mono_to_pcm(&app->rx_rs, rx_s16, got,
                                                           app->opts.audio_rate,
                                                           app->rec_freq,
                                                           app->rec_channels,
                                                           out, cap_frames);
                if (nf > 0u) {
                    gsize bytes = (gsize)(nf * app->rec_channels * sizeof(int16_t));
                    spice_record_channel_send_data(app->rec_ch, out, bytes, app->rec_time_ms);
                    app->rec_time_ms += (guint32)((nf * 1000u) / app->rec_freq);
                    app->rec_pkts++;
                }
            }
            if (app->pw_rx_active && app->audio_client_fd >= 0) {
                uint8_t msg[sizeof(pano_audio_msg_hdr_t) + PANO_AUDIO_IPC_MAX_PAYLOAD];
                size_t max_samp = PANO_AUDIO_IPC_MAX_PAYLOAD / sizeof(int16_t);
                size_t send_n = (got < max_samp) ? got : max_samp;
                size_t mlen = pano_audio_pack_msg(msg, sizeof(msg), PANO_AUD_MSG_CAPTURE,
                                                  1u, 0u, 0u, rx_s16,
                                                  (uint32_t)(send_n * sizeof(int16_t)));
                if (mlen > 0u) {
                    (void)send(app->audio_client_fd, msg, mlen, MSG_DONTWAIT | MSG_NOSIGNAL);
                }
            }
        }
    }
}

/* --- Optional PipeWire bridge (pano-audio) --- */

static bool detect_audio_bin(const char *argv0, char *out, size_t out_cap) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            if (strlen(exe) + 14u < PATH_MAX) {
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
            if (dlen > 0u && dlen + 14u < PATH_MAX) {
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
        for (int i = 0; i < 20; i++) {
            int status = 0;
            if (waitpid(app->audio_pid, &status, WNOHANG) == app->audio_pid) {
                app->audio_pid = -1;
                break;
            }
            sleep_ms(10u);
        }
        if (app->audio_pid > 0) {
            kill(app->audio_pid, SIGKILL);
            (void)waitpid(app->audio_pid, NULL, 0);
            app->audio_pid = -1;
        }
    }
    if (app->audio_pw_started && app->audio_sock_path[0]) {
        unlink(app->audio_sock_path);
    }
    app->audio_pw_started = false;
    app->pw_tx_active = false;
    app->pw_rx_active = false;
}

static void start_pipewire_bridge(app_t *app) {
    if (app->audio_pw_started || !app->audio_active || !app->audio_sock_path[0]) {
        return;
    }
    char bin_path[PATH_MAX];
    if (app->opts.audio_bin && *app->opts.audio_bin) {
        snprintf(bin_path, sizeof(bin_path), "%s", app->opts.audio_bin);
    } else if (!detect_audio_bin(app->argv0, bin_path, sizeof(bin_path))) {
        fprintf(stderr, "panospice: pano-audio binary not found; disabling PipeWire bridge\n");
        return;
    }
    int lfd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (lfd < 0) return;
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
        close(lfd);
        return;
    }
    int fl = fcntl(lfd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(lfd, F_SETFL, fl | O_NONBLOCK);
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
            fprintf(stderr, "panospice: started pano-audio (pid=%d, socket=%s, %u Hz)\n",
                    (int)pid, app->audio_sock_path, (unsigned)app->opts.audio_rate);
        }
    } else {
        stop_pipewire_bridge(app);
    }
}

static void poll_pipewire_ipc(app_t *app) {
    if (app->audio_listen_fd >= 0) {
        int cfd = accept(app->audio_listen_fd, NULL, NULL);
        if (cfd >= 0) {
            int fl = fcntl(cfd, F_GETFL, 0);
            if (fl >= 0) (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
            if (app->audio_client_fd >= 0) close(app->audio_client_fd);
            app->audio_client_fd = cfd;
            pano_audio_hello_t hello = {
                .sample_rate = app->opts.audio_rate,
                .tx_channels = 2u,
                .rx_channels = 1u,
                .reserved    = 0u,
            };
            uint8_t msg[sizeof(pano_audio_msg_hdr_t) + sizeof(hello)];
            size_t mlen = pano_audio_pack_msg(msg, sizeof(msg), PANO_AUD_MSG_HELLO,
                                              0u, 0u, 0u, &hello, (uint32_t)sizeof(hello));
            if (mlen > 0u) {
                (void)send(cfd, msg, mlen, MSG_DONTWAIT | MSG_NOSIGNAL);
            }
        }
    }
    if (app->audio_client_fd < 0) return;
    uint8_t buf[sizeof(pano_audio_msg_hdr_t) + PANO_AUDIO_IPC_MAX_PAYLOAD];
    for (;;) {
        ssize_t n = recv(app->audio_client_fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
            close(app->audio_client_fd);
            app->audio_client_fd = -1;
            break;
        }
        if (n == 0) {
            close(app->audio_client_fd);
            app->audio_client_fd = -1;
            break;
        }
        if ((size_t)n < sizeof(pano_audio_msg_hdr_t)) continue;
        pano_audio_msg_hdr_t hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        if (!pano_audio_hdr_valid(&hdr, (size_t)n)) continue;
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
            app->pw_tx_active = (hdr.arg0 != 0u);
            app->pw_rx_active = (hdr.arg1 != 0u);
            update_g1_audio_stream(app);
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

/* --- Display & dirty rect helpers --- */

static void mark_dirty(app_t *app, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0 || app->disp_w == 0u || app->disp_h == 0u) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w;
    int y1 = y + h;
    if (x1 > (int)app->disp_w) x1 = (int)app->disp_w;
    if (y1 > (int)app->disp_h) y1 = (int)app->disp_h;
    if (x0 >= x1 || y0 >= y1) return;
    if (!app->dirty) {
        app->dirty_x0 = x0;
        app->dirty_y0 = y0;
        app->dirty_x1 = x1;
        app->dirty_y1 = y1;
        app->dirty = true;
    } else {
        if (x0 < app->dirty_x0) app->dirty_x0 = x0;
        if (y0 < app->dirty_y0) app->dirty_y0 = y0;
        if (x1 > app->dirty_x1) app->dirty_x1 = x1;
        if (y1 > app->dirty_y1) app->dirty_y1 = y1;
    }
}

static void convert_primary_rect(app_t *app, int x, int y, int w, int h) {
    if (!app->prim_valid || !app->prim_data || !app->disp_fb || w <= 0 || h <= 0) {
        return;
    }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > app->prim_w) w = app->prim_w - x;
    if (y + h > app->prim_h) h = app->prim_h - y;
    if (w <= 0 || h <= 0) return;

    int dx = app->off_x + x;
    int dy = app->off_y + y;
    int dw = w;
    int dh = h;
    if (dx < 0) { x -= dx; dw += dx; dx = 0; }
    if (dy < 0) { y -= dy; dh += dy; dy = 0; }
    if (dx + dw > (int)app->disp_w) dw = (int)app->disp_w - dx;
    if (dy + dh > (int)app->disp_h) dh = (int)app->disp_h - dy;
    if (dw <= 0 || dh <= 0) return;

    uint32_t bpp = (app->prim_fmt == SPICE_SURFACE_FMT_16_565 ||
                    app->prim_fmt == SPICE_SURFACE_FMT_16_555) ? 2u : 4u;
    for (int row = 0; row < dh; row++) {
        const uint8_t *sr = spice_surface_row_ptr(app->prim_data, app->prim_stride,
                                                  app->prim_h, y + row);
        if (!sr) continue;
        uint32_t *dr = app->disp_fb + (size_t)(dy + row) * (size_t)app->disp_w + (size_t)dx;
        spice_pixel_convert_row(dr, sr + (size_t)x * bpp, (uint32_t)dw, app->prim_fmt);
    }
    mark_dirty(app, dx, dy, dw, dh);
}

static void flush_dirty(app_t *app) {
    if (!app->dirty || !app->disp_fb) return;
    int x = app->dirty_x0;
    int y = app->dirty_y0;
    int w = app->dirty_x1 - x;
    int h = app->dirty_y1 - y;
    app->dirty = false;
    if (w <= 0 || h <= 0) return;

    if (!app->opts.no_hardware && app->tnp_open) {
        if (tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb, app->disp_w,
                                     app->disp_w, app->disp_h,
                                     (uint16_t)x, (uint16_t)y,
                                     (uint16_t)w, (uint16_t)h, 500) < 0) {
            app->vdc_errors++;
        }
    }
    app->frames_flushed++;
    app->last_flush_ms = mono_ms();
}

static void maybe_send_monitor_config(app_t *app) {
    if (!app->main_ch || app->agent_mon_sent) return;
    gboolean connected = FALSE;
    g_object_get(app->main_ch, "agent-connected", &connected, NULL);
    if (!connected) return;
    spice_main_channel_update_display_enabled(app->main_ch, 0, TRUE, FALSE);
    spice_main_channel_update_display(app->main_ch, 0, 0, 0,
                                      (int)app->disp_w, (int)app->disp_h, TRUE);
    (void)spice_main_channel_send_monitor_config(app->main_ch);
    app->agent_mon_sent = true;
    if (app->opts.verbose) {
        fprintf(stderr, "panospice: sent vdagent monitor config %ux%u\n",
                (unsigned)app->disp_w, (unsigned)app->disp_h);
    }
}

/* --- SPICE signal handlers --- */

static void on_main_agent_update(SpiceChannel *ch, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    maybe_send_monitor_config(app);
}

static void on_main_mouse_update(SpiceChannel *ch, gpointer user_data) {
    app_t *app = (app_t *)user_data;
    gint mode = SPICE_MOUSE_MODE_SERVER;
    g_object_get(ch, "mouse-mode", &mode, NULL);
    app->mouse_mode = mode;
    if (app->opts.verbose) {
        fprintf(stderr, "panospice: mouse mode -> %s\n",
                mode == SPICE_MOUSE_MODE_CLIENT ? "client" : "server");
    }
}

static void on_display_primary_create(SpiceChannel *ch, gint format,
                                      gint width, gint height, gint stride,
                                      gint shmid, gpointer data, gpointer user_data) {
    (void)ch;
    (void)shmid;
    app_t *app = (app_t *)user_data;
    if (width <= 0 || height <= 0 || !data) return;

    if (!app->opts.geometry && !app->opts.no_hardware && app->tnp_open &&
        (width != (gint)app->disp_w || height != (gint)app->disp_h)) {
        tnp_video_timing_t preset;
        if (tnp_video_preset_timing((uint16_t)width, (uint16_t)height, &preset)) {
            if (tnp_video_init(&app->tnp, &preset, 2000) == 0) {
                uint32_t *nfb = (uint32_t *)calloc((size_t)width * (size_t)height, sizeof(uint32_t));
                if (nfb) {
                    free(app->disp_fb);
                    app->disp_fb = nfb;
                    app->disp_w = (uint16_t)width;
                    app->disp_h = (uint16_t)height;
                    app->timing = preset;
                }
            }
        }
    }

    app->prim_data   = (const uint8_t *)data;
    app->prim_w      = width;
    app->prim_h      = height;
    app->prim_stride = stride;
    app->prim_fmt    = format;
    app->prim_valid  = true;

    app->off_x = ((int)app->disp_w - width) / 2;
    app->off_y = ((int)app->disp_h - height) / 2;
    if (app->disp_fb) {
        memset(app->disp_fb, 0, (size_t)app->disp_w * (size_t)app->disp_h * sizeof(uint32_t));
    }
    convert_primary_rect(app, 0, 0, width, height);
    mark_dirty(app, 0, 0, (int)app->disp_w, (int)app->disp_h);
    if (app->opts.verbose) {
        fprintf(stderr, "panospice: primary surface %dx%d fmt=%d stride=%d (offset %d,%d)\n",
                width, height, format, stride, app->off_x, app->off_y);
    }
}

static void on_display_primary_destroy(SpiceChannel *ch, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    app->prim_valid = false;
    app->prim_data = NULL;
}

static void on_display_invalidate(SpiceChannel *ch, gint x, gint y, gint w, gint h,
                                  gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    convert_primary_rect(app, x, y, w, h);
}

static void on_display_mark(SpiceChannel *ch, gboolean mark, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    if (mark && app->prim_valid) {
        convert_primary_rect(app, 0, 0, app->prim_w, app->prim_h);
        mark_dirty(app, 0, 0, (int)app->disp_w, (int)app->disp_h);
    }
}

static void on_cursor_set(SpiceCursorChannel *ch, gint width, gint height,
                          gint hot_x, gint hot_y, gpointer rgba, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    if (app->opts.no_hw_cursor || app->opts.no_hardware || !app->tnp_open) return;
    if (!rgba || width <= 0 || height <= 0) {
        (void)tnp_cursor_hide(&app->tnp, 200);
        app->hw_cursor_active = false;
        return;
    }
    uint32_t cropped[32u * 32u];
    int ohx = 0, ohy = 0;
    rdp_pointer_crop_32x32((const uint32_t *)rgba, (uint32_t)width, (uint32_t)height,
                           hot_x, hot_y, cropped, &ohx, &ohy);
    if (tnp_cursor_set_argb32(&app->tnp, cropped, 32u, 32u, ohx, ohy, 500) == 0) {
        app->hot_x = ohx;
        app->hot_y = ohy;
        app->hw_cursor_active = true;
        (void)tnp_cursor_move(&app->tnp, app->cursor_x, app->cursor_y, ohx, ohy, 200);
    }
}

static void on_cursor_move(SpiceCursorChannel *ch, gint x, gint y, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    if (!app->hw_cursor_active || app->opts.no_hardware || !app->tnp_open) return;
    int px = app->off_x + x;
    int py = app->off_y + y;
    app->cursor_x = px;
    app->cursor_y = py;
    (void)tnp_cursor_move(&app->tnp, px, py, app->hot_x, app->hot_y, 200);
}

static void on_cursor_hide(SpiceCursorChannel *ch, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    if (app->hw_cursor_active && !app->opts.no_hardware && app->tnp_open) {
        (void)tnp_cursor_hide(&app->tnp, 200);
    }
    app->hw_cursor_active = false;
}

static void on_inputs_modifiers(SpiceChannel *ch, gpointer user_data) {
    app_t *app = (app_t *)user_data;
    gint mods = 0;
    g_object_get(ch, "key-modifiers", &mods, NULL);
    bool sl = (mods & SPICE_INPUTS_SCROLL_LOCK) != 0;
    bool nl = (mods & SPICE_INPUTS_NUM_LOCK) != 0;
    bool cl = (mods & SPICE_INPUTS_CAPS_LOCK) != 0;
    app->kbd.scroll_lock = sl;
    app->kbd.num_lock = nl;
    app->kbd.caps_lock = cl;
    if (app->usb_active) {
        uint8_t led_mask = (uint8_t)((nl ? 1u : 0u) | (cl ? 2u : 0u) | (sl ? 4u : 0u));
        (void)tnp_usb_set_kbd_leds(&app->usb, led_mask, 200);
    }
}

static void on_playback_start(SpicePlaybackChannel *ch, gint format,
                              gint channels, gint freq, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    if (format != SPICE_AUDIO_FMT_S16 || channels <= 0 || channels > 2 || freq <= 0) {
        return;
    }
    ensure_g1_audio_init(app);
    rdp_audio_resampler_reset(&app->tx_rs);
    app->pb_channels = (unsigned)channels;
    app->pb_freq = (uint32_t)freq;
    app->pb_active = app->audio_active;
    update_g1_audio_stream(app);
    if (app->opts.verbose) {
        fprintf(stderr, "panospice: playback started %dch %d Hz\n", channels, freq);
    }
}

static void on_playback_data(SpicePlaybackChannel *ch, gpointer *data,
                             gint size, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    if (!app->pb_active || !data || size <= 0 || app->pb_channels == 0u || app->pb_freq == 0u) {
        return;
    }
    size_t fbytes = app->pb_channels * sizeof(int16_t);
    size_t in_frames = (size_t)size / fbytes;
    if (in_frames == 0u) return;
    int16_t mono[2048];
    int8_t s8[2048];
    const int16_t *in_pcm = (const int16_t *)data;
    size_t off = 0u;
    while (off < in_frames) {
        size_t chunk = in_frames - off;
        if (chunk > 1024u) chunk = 1024u;
        size_t nf = rdp_audio_resample_to_mono_s16(&app->tx_rs,
                                                   in_pcm + off * app->pb_channels,
                                                   chunk, app->pb_channels,
                                                   app->pb_freq, app->opts.audio_rate,
                                                   mono, 2048u);
        if (nf > 0u) {
            size_t ns = tnp_audio_s16_to_s8(mono, nf, 1u, s8, &app->audio.tx_err_state);
            audio_tx_push(app, s8, ns);
        }
        off += chunk;
    }
    app->pb_pkts++;
}

static void on_playback_stop(SpicePlaybackChannel *ch, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    app->pb_active = false;
    update_g1_audio_stream(app);
}

static void on_playback_vol_notify(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)pspec;
    app_t *app = (app_t *)user_data;
    if (!app->audio_active) return;
    guint nch = 0u;
    gpointer vptr = NULL;
    gboolean mute = FALSE;
    g_object_get(obj, "nchannels", &nch, "volume", &vptr, "mute", &mute, NULL);
    bool muted = false;
    uint8_t pct = spice_vol_to_pct((const uint16_t *)vptr, nch, mute != FALSE, &muted);
    (void)tnp_audio_set_playback_vol(&app->audio, pct, muted, 500);
}

static void on_record_start(SpiceRecordChannel *ch, gint format,
                            gint channels, gint freq, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    if (app->opts.no_mic || format != SPICE_AUDIO_FMT_S16 ||
        channels <= 0 || channels > 2 || freq <= 0) {
        return;
    }
    ensure_g1_audio_init(app);
    rdp_audio_resampler_reset(&app->rx_rs);
    app->rec_channels = (unsigned)channels;
    app->rec_freq = (uint32_t)freq;
    app->rec_active = app->audio_active;
    update_g1_audio_stream(app);
    if (app->opts.verbose) {
        fprintf(stderr, "panospice: record started %dch %d Hz\n", channels, freq);
    }
}

static void on_record_stop(SpiceRecordChannel *ch, gpointer user_data) {
    (void)ch;
    app_t *app = (app_t *)user_data;
    app->rec_active = false;
    update_g1_audio_stream(app);
}

static void on_channel_event(SpiceChannel *ch, SpiceChannelEvent ev, gpointer user_data) {
    app_t *app = (app_t *)user_data;
    gint type = 0, id = 0;
    g_object_get(ch, "channel-type", &type, "channel-id", &id, NULL);

    if (app->opts.verbose) {
        fprintf(stderr, "panospice: channel %s#%d event=%d\n",
                spice_channel_type_to_string(type), id, (int)ev);
    }

    if (type != SPICE_CHANNEL_MAIN) return;

    switch (ev) {
    case SPICE_CHANNEL_OPENED:
        app->main_opened = true;
        break;
    case SPICE_CHANNEL_ERROR_AUTH: {
        const GError *err = spice_channel_get_error(ch);
        app->need_login = true;
        app->auth_need_user = false;
        if (err && err->domain == SPICE_CLIENT_ERROR) {
            if (err->code == SPICE_CLIENT_ERROR_AUTH_NEEDS_USERNAME ||
                err->code == SPICE_CLIENT_ERROR_AUTH_NEEDS_PASSWORD_AND_USERNAME) {
                app->auth_need_user = true;
            }
            if (app->have_creds) {
                app->auth_failed = true;
                snprintf(app->auth_msg, sizeof(app->auth_msg), "%s",
                         err->message ? err->message : "Authentication failed");
            }
        } else {
            app->auth_failed = true;
            snprintf(app->auth_msg, sizeof(app->auth_msg), "%s",
                     (err && err->message) ? err->message : "Authentication failed");
        }
        if (app->loop && g_main_loop_is_running(app->loop)) {
            g_main_loop_quit(app->loop);
        }
        break;
    }
    case SPICE_CHANNEL_CLOSED:
        app->conn_closed = true;
        if (app->loop && g_main_loop_is_running(app->loop)) {
            g_main_loop_quit(app->loop);
        }
        break;
    case SPICE_CHANNEL_ERROR_CONNECT:
    case SPICE_CHANNEL_ERROR_TLS:
    case SPICE_CHANNEL_ERROR_LINK:
    case SPICE_CHANNEL_ERROR_IO: {
        const GError *err = spice_channel_get_error(ch);
        fprintf(stderr, "panospice: main channel error: %s\n",
                (err && err->message) ? err->message : "connection failed");
        app->conn_error = true;
        if (app->loop && g_main_loop_is_running(app->loop)) {
            g_main_loop_quit(app->loop);
        }
        break;
    }
    default:
        break;
    }
}

static int tcp_dial(const char *host, uint16_t port, int timeout_ms) {
    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%u", (unsigned)port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    if (getaddrinfo(host, pstr, &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) break;
        if (errno == EINPROGRESS) {
            struct pollfd pfd = { .fd = fd, .events = POLLOUT };
            if (poll(&pfd, 1, timeout_ms > 0 ? timeout_ms : 3000) > 0) {
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) {
                    break;
                }
            }
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static void connect_pending_usbredir(app_t *app) {
    if (!app->have_conn_id || app->opts.usb_mode == SPICE_USB_MODE_INPUTS) return;
    if (app->opts.tls_port > 0u && !app->opts.port_explicit) return;
    for (size_t i = 0u; i < app->usbredir_ids_count; i++) {
        if (app->usbredir_connected[i]) continue;
        app->usbredir_connected[i] = true;
        uint8_t cid = app->usbredir_ids[i];
        int rc = usb_bridge_add_channel(&app->usb_bridge,
                                        app->target_host, app->target_port,
                                        false, app->opts.ca_file, app->opts.tls_insecure,
                                        app->spice_conn_id, cid,
                                        app->cred_pass, 3000);
        if (app->opts.verbose) {
            fprintf(stderr, "panospice: USBREDIR#%u bridge %s (conn_id=0x%08x)\n",
                    (unsigned)cid, rc == 0 ? "connected" : "failed",
                    (unsigned)app->spice_conn_id);
        }
    }
}

static void poll_usbredir_probe(app_t *app) {
    if (app->probe_fd < 0) return;
    while (app->probe_len < 20u) {
        ssize_t n = recv(app->probe_fd, app->probe_buf + app->probe_len,
                         20u - app->probe_len, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
            close(app->probe_fd);
            app->probe_fd = -1;
            return;
        }
        if (n == 0) {
            close(app->probe_fd);
            app->probe_fd = -1;
            return;
        }
        app->probe_len += (size_t)n;
    }
    const uint8_t *b = app->probe_buf;
    uint32_t magic = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                     ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    uint32_t cid = (uint32_t)b[16] | ((uint32_t)b[17] << 8) |
                   ((uint32_t)b[18] << 16) | ((uint32_t)b[19] << 24);
    close(app->probe_fd);
    app->probe_fd = -1;
    if (app->probe_ch) {
        spice_channel_disconnect(app->probe_ch, SPICE_CHANNEL_CLOSED);
        app->probe_ch = NULL;
    }
    if (magic == SPICE_LINK_MAGIC_VAL && cid != 0u) {
        app->spice_conn_id = cid;
        app->have_conn_id = true;
        if (app->opts.verbose) {
            fprintf(stderr, "panospice: acquired SPICE connection_id=0x%08x\n", (unsigned)cid);
        }
        connect_pending_usbredir(app);
    }
}

static void on_channel_open_fd(SpiceChannel *ch, int with_tls, gpointer user_data) {
    app_t *app = (app_t *)user_data;
    if (SPICE_IS_USBREDIR_CHANNEL(ch)) {
        if (!app->usb_conn_id_probed) {
            app->usb_conn_id_probed = true;
            if (with_tls) {
                if (app->opts.verbose) {
                    fprintf(stderr, "panospice: TLS-only USBREDIR requires plaintext port; falling back to SPICE Inputs\n");
                }
                return;
            }
            int sv[2];
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
                int fl = fcntl(sv[1], F_GETFL, 0);
                if (fl >= 0) (void)fcntl(sv[1], F_SETFL, fl | O_NONBLOCK);
                app->probe_fd = sv[1];
                app->probe_len = 0u;
                app->probe_ch = ch;
                (void)spice_channel_open_fd(ch, sv[0]);
            }
        }
        return;
    }

    uint16_t port = with_tls ? app->opts.tls_port : app->target_port;
    int fd = tcp_dial(app->target_host, port, 3000);
    if (fd >= 0) {
        (void)spice_channel_open_fd(ch, fd);
    }
}

static void on_channel_new(SpiceSession *session, SpiceChannel *ch, gpointer user_data) {
    (void)session;
    app_t *app = (app_t *)user_data;
    gint type = 0, id = 0;
    g_object_get(ch, "channel-type", &type, "channel-id", &id, NULL);

    if (app->use_open_fd) {
        g_signal_connect(ch, "open-fd", G_CALLBACK(on_channel_open_fd), app);
    }

    if (SPICE_IS_MAIN_CHANNEL(ch)) {
        app->main_ch = SPICE_MAIN_CHANNEL(ch);
        g_signal_connect(ch, "channel-event", G_CALLBACK(on_channel_event), app);
        g_signal_connect(ch, "main-mouse-update", G_CALLBACK(on_main_mouse_update), app);
        g_signal_connect(ch, "main-agent-update", G_CALLBACK(on_main_agent_update), app);
    } else if (SPICE_IS_DISPLAY_CHANNEL(ch) && id == 0) {
        app->display_ch = SPICE_DISPLAY_CHANNEL(ch);
        g_signal_connect(ch, "channel-event", G_CALLBACK(on_channel_event), app);
        g_signal_connect(ch, "display-primary-create", G_CALLBACK(on_display_primary_create), app);
        g_signal_connect(ch, "display-primary-destroy", G_CALLBACK(on_display_primary_destroy), app);
        g_signal_connect(ch, "display-invalidate", G_CALLBACK(on_display_invalidate), app);
        g_signal_connect(ch, "display-mark", G_CALLBACK(on_display_mark), app);
        spice_channel_connect(ch);
    } else if (SPICE_IS_INPUTS_CHANNEL(ch)) {
        app->inputs_ch = SPICE_INPUTS_CHANNEL(ch);
        g_signal_connect(ch, "channel-event", G_CALLBACK(on_channel_event), app);
        g_signal_connect(ch, "inputs-modifiers", G_CALLBACK(on_inputs_modifiers), app);
        spice_channel_connect(ch);
    } else if (SPICE_IS_CURSOR_CHANNEL(ch)) {
        app->cursor_ch = SPICE_CURSOR_CHANNEL(ch);
        g_signal_connect(ch, "channel-event", G_CALLBACK(on_channel_event), app);
        g_signal_connect(ch, "cursor-set", G_CALLBACK(on_cursor_set), app);
        g_signal_connect(ch, "cursor-move", G_CALLBACK(on_cursor_move), app);
        g_signal_connect(ch, "cursor-hide", G_CALLBACK(on_cursor_hide), app);
        g_signal_connect(ch, "cursor-reset", G_CALLBACK(on_cursor_hide), app);
        spice_channel_connect(ch);
    } else if (SPICE_IS_PLAYBACK_CHANNEL(ch) &&
               (app->opts.audio_mode == PANO_AUD_MODE_AUTO ||
                app->opts.audio_mode == PANO_AUD_MODE_SPICE)) {
        app->pb_ch = SPICE_PLAYBACK_CHANNEL(ch);
        g_signal_connect(ch, "channel-event", G_CALLBACK(on_channel_event), app);
        g_signal_connect(ch, "playback-start", G_CALLBACK(on_playback_start), app);
        g_signal_connect(ch, "playback-data", G_CALLBACK(on_playback_data), app);
        g_signal_connect(ch, "playback-stop", G_CALLBACK(on_playback_stop), app);
        g_signal_connect(ch, "notify::volume", G_CALLBACK(on_playback_vol_notify), app);
        g_signal_connect(ch, "notify::mute", G_CALLBACK(on_playback_vol_notify), app);
        spice_channel_connect(ch);
    } else if (SPICE_IS_RECORD_CHANNEL(ch) && !app->opts.no_mic &&
               (app->opts.audio_mode == PANO_AUD_MODE_AUTO ||
                app->opts.audio_mode == PANO_AUD_MODE_SPICE)) {
        app->rec_ch = SPICE_RECORD_CHANNEL(ch);
        g_signal_connect(ch, "channel-event", G_CALLBACK(on_channel_event), app);
        g_signal_connect(ch, "record-start", G_CALLBACK(on_record_start), app);
        g_signal_connect(ch, "record-stop", G_CALLBACK(on_record_stop), app);
        spice_channel_connect(ch);
    } else if (SPICE_IS_USBREDIR_CHANNEL(ch)) {
        app->server_usbredir_count++;
        if (app->opts.verbose) {
            fprintf(stderr, "panospice: server advertised USBREDIR#%d (total=%d)\n",
                    id, app->server_usbredir_count);
        }
        if (app->use_open_fd && app->usbredir_ids_count < USB_BRIDGE_MAX_SLOTS) {
            app->usbredir_ids[app->usbredir_ids_count++] = (uint8_t)id;
            if (!app->usb_conn_id_probed) {
                /* Trigger open-fd on first USBREDIR channel to capture connection_id */
                spice_channel_connect(ch);
            } else if (app->have_conn_id) {
                connect_pending_usbredir(app);
            }
        }
    }
}

/* --- HID input -> SPICE Inputs --- */

static void on_usb_input(const pano_input_ev_t *ev, void *ctx) {
    app_t *app = (app_t *)ctx;
    if (!ev || app->opts.view_only || !app->inputs_ch) return;

    if (ev->type == PANO_EV_KEY) {
        bool down = (ev->value != 0u);
        bool leds_changed = false;
        uint8_t leds = rdp_kbd_state_update(&app->kbd, ev->code, down, &leds_changed);
        if (leds_changed) {
            if (app->usb_active) {
                (void)tnp_usb_set_kbd_leds(&app->usb, leds, 200);
            }
            guint slocks = (guint)((app->kbd.scroll_lock ? SPICE_INPUTS_SCROLL_LOCK : 0) |
                                   (app->kbd.num_lock    ? SPICE_INPUTS_NUM_LOCK    : 0) |
                                   (app->kbd.caps_lock   ? SPICE_INPUTS_CAPS_LOCK   : 0));
            spice_inputs_channel_set_key_locks(app->inputs_ch, slocks);
        }
        uint32_t sc = rdp_evdev_to_scancode(ev->code);
        if (sc != 0u) {
            if (down) {
                spice_inputs_channel_key_press(app->inputs_ch, sc);
            } else {
                spice_inputs_channel_key_release(app->inputs_ch, sc);
            }
        }
    } else if (ev->type == PANO_EV_REL_MOTION) {
        if (app->mouse_mode == SPICE_MOUSE_MODE_CLIENT) {
            app->cursor_x += ev->dx;
            app->cursor_y += ev->dy;
            if (app->cursor_x < 0) app->cursor_x = 0;
            if (app->cursor_y < 0) app->cursor_y = 0;
            if (app->disp_w > 0u && app->cursor_x >= (int)app->disp_w) app->cursor_x = (int)app->disp_w - 1;
            if (app->disp_h > 0u && app->cursor_y >= (int)app->disp_h) app->cursor_y = (int)app->disp_h - 1;
            if (app->hw_cursor_active && app->tnp_open) {
                (void)tnp_cursor_move(&app->tnp, app->cursor_x, app->cursor_y,
                                      app->hot_x, app->hot_y, 200);
            }
            int sx = app->cursor_x - app->off_x;
            int sy = app->cursor_y - app->off_y;
            if (app->prim_valid) {
                if (sx < 0) sx = 0;
                if (sy < 0) sy = 0;
                if (sx >= app->prim_w) sx = app->prim_w - 1;
                if (sy >= app->prim_h) sy = app->prim_h - 1;
            }
            spice_inputs_channel_position(app->inputs_ch, sx, sy, 0, app->spice_btn_mask);
        } else {
            spice_inputs_channel_motion(app->inputs_ch, ev->dx, ev->dy, app->spice_btn_mask);
        }
    } else if (ev->type == PANO_EV_BUTTON) {
        int btn = 0, mask = 0;
        if (spice_button_from_evdev(ev->code, &btn, &mask)) {
            if (ev->value) {
                app->spice_btn_mask |= mask;
                spice_inputs_channel_button_press(app->inputs_ch, btn, app->spice_btn_mask);
            } else {
                app->spice_btn_mask &= ~mask;
                spice_inputs_channel_button_release(app->inputs_ch, btn, app->spice_btn_mask);
            }
        }
    } else if (ev->type == PANO_EV_SCROLL) {
        int btn = (ev->dy > 0) ? SPICE_MOUSE_BUTTON_UP : SPICE_MOUSE_BUTTON_DOWN;
        int steps = ev->dy > 0 ? ev->dy : -ev->dy;
        if (steps > 5) steps = 5;
        for (int i = 0; i < steps; i++) {
            spice_inputs_channel_button_press(app->inputs_ch, btn, app->spice_btn_mask);
            spice_inputs_channel_button_release(app->inputs_ch, btn, app->spice_btn_mask);
        }
    }
}

/* --- Periodic GLib timer tick (8 ms) --- */

static gboolean on_tick(gpointer user_data) {
    app_t *app = (app_t *)user_data;
    if (g_stop || app->irq_exit) {
        app->tick_id = 0u;
        if (app->loop) g_main_loop_quit(app->loop);
        return G_SOURCE_REMOVE;
    }

    if (app->tnp_open) {
        (void)tnp_session_poll(&app->tnp, 0);
    }
    if (app->probe_fd >= 0) {
        poll_usbredir_probe(app);
    }
    if (app->usb_active) {
        (void)tnp_usb_poll_hid(&app->usb, on_usb_input, app, 100);
    }
    if (usb_bridge_has_channels(&app->usb_bridge)) {
        usb_bridge_poll(&app->usb_bridge);
    }
    if (app->audio_pw_started) {
        poll_pipewire_ipc(app);
    }
    drain_g1_audio(app);
    flush_dirty(app);

    uint64_t now = mono_ms();
    if (app->opts.max_frames > 0u && app->frames_flushed >= app->opts.max_frames) {
        app->tick_id = 0u;
        if (app->loop) g_main_loop_quit(app->loop);
        return G_SOURCE_REMOVE;
    }
    if (app->opts.duration_sec > 0 &&
        (now - app->start_ms) >= (uint64_t)app->opts.duration_sec * 1000u) {
        app->tick_id = 0u;
        if (app->loop) g_main_loop_quit(app->loop);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

/* --- Interactive Login UI --- */

typedef struct {
    login_ui_t *ui;
    bool        submitted;
    bool        activity;
} login_cb_ctx_t;

static void on_login_usb_input(const pano_input_ev_t *ev, void *ctx) {
    login_cb_ctx_t *lctx = (login_cb_ctx_t *)ctx;
    lctx->activity = true;
    bool leds_changed = false;
    uint8_t leds = 0u;
    login_action_t act = login_ui_handle_input(lctx->ui, ev, &leds_changed, &leds);
    if (act == LOGIN_ACT_SUBMIT) {
        lctx->submitted = true;
    }
}

/* Returns 1 on submit, 0 on timeout/stop/button exit, -1 on fatal error. */
static int run_login_prompt(app_t *app) {
    if (app->opts.no_hardware || !app->tnp_open || !app->usb_active) {
        fprintf(stderr, "panospice: server requires credentials and interactive login is unavailable\n");
        return -1;
    }

    char host_label[272];
    if (app->opts.unix_path) {
        snprintf(host_label, sizeof(host_label), "%s", app->opts.unix_path);
    } else {
        snprintf(host_label, sizeof(host_label), "%s:%u",
                 app->target_host,
                 (unsigned)(app->opts.tls_port ? app->opts.tls_port : app->target_port));
    }

    login_ui_t ui;
    login_ui_init(&ui, app->disp_w, app->disp_h, host_label, NULL,
                  app->cred_user[0] ? app->cred_user : (app->opts.user ? app->opts.user : ""));
    login_ui_set_position(&ui, app->opts.login_gravity,
                          app->opts.login_margin_x, app->opts.login_margin_y);
    login_ui_set_show_hostname(&ui, !app->opts.no_hostname);
    login_ui_set_show_username(&ui, app->auth_need_user);
    if (app->opts.login_background) {
        (void)login_ui_load_background(&ui, app->opts.login_background);
    }
    if (app->auth_failed && app->auth_msg[0]) {
        login_ui_set_status(&ui, app->auth_msg, true);
    }

    if (!app->opts.no_hw_cursor) {
        uint32_t cur[32u * 32u];
        login_ui_build_cursor_argb32(cur);
        (void)tnp_cursor_set_argb32(&app->tnp, cur, 32u, 32u, 0, 0, 500);
        (void)tnp_cursor_move(&app->tnp, ui.cursor_x, ui.cursor_y, 0, 0, 200);
        app->hw_cursor_active = true;
    }

    login_ui_render(&ui, app->disp_fb);
    (void)tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb, app->disp_w,
                                   app->disp_w, app->disp_h,
                                   0u, 0u, app->disp_w, app->disp_h, 1000);

    uint64_t last_activity_ms = mono_ms();
    int rc = 0;
    login_cb_ctx_t lctx = { .ui = &ui, .submitted = false, .activity = false };

    while (!g_stop && !app->irq_exit) {
        lctx.activity = false;
        (void)tnp_session_poll(&app->tnp, 0);
        (void)tnp_usb_poll_hid(&app->usb, on_login_usb_input, &lctx, 100);
        if (lctx.activity) {
            last_activity_ms = mono_ms();
        }
        if (ui.dirty) {
            ui.dirty = false;
            login_ui_render(&ui, app->disp_fb);
            uint16_t cx = 0, cy = 0, cw = 0, ch = 0;
            login_ui_card_bounds(&ui, &cx, &cy, &cw, &ch);
            (void)tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb, app->disp_w,
                                           app->disp_w, app->disp_h,
                                           cx, cy, cw, ch, 500);
        }
        if (app->hw_cursor_active) {
            (void)tnp_cursor_move(&app->tnp, ui.cursor_x, ui.cursor_y, 0, 0, 200);
        }

        if (lctx.submitted) {
            snprintf(app->cred_user, sizeof(app->cred_user), "%s", ui.username);
            snprintf(app->cred_pass, sizeof(app->cred_pass), "%s", ui.password);
            app->have_creds = true;
            rc = 1;
            break;
        }
        if (app->opts.login_timeout_sec > 0u &&
            (mono_ms() - last_activity_ms) >= (uint64_t)app->opts.login_timeout_sec * 1000u) {
            if (app->opts.verbose) {
                fprintf(stderr, "panospice: login timeout reached (%us)\n",
                        (unsigned)app->opts.login_timeout_sec);
            }
            rc = 0;
            break;
        }
        sleep_ms(16u);
    }

    login_ui_free(&ui);
    return rc;
}

static int run_spice_once(app_t *app) {
    app->main_ch = NULL;
    app->display_ch = NULL;
    app->inputs_ch = NULL;
    app->cursor_ch = NULL;
    app->pb_ch = NULL;
    app->rec_ch = NULL;
    app->server_usbredir_count = 0;
    app->usb_conn_id_probed = false;
    app->have_conn_id = false;
    app->spice_conn_id = 0u;
    app->probe_fd = -1;
    app->probe_len = 0u;
    app->probe_ch = NULL;
    app->usbredir_ids_count = 0u;
    memset(app->usbredir_connected, 0, sizeof(app->usbredir_connected));
    app->use_open_fd = (app->opts.usb_mode != SPICE_USB_MODE_INPUTS &&
                        !app->opts.unix_path &&
                        app->target_port > 0u &&
                        !(app->opts.tls_port > 0u && !app->opts.port_explicit));
    usb_bridge_init(&app->usb_bridge, app->usb_active ? &app->usb : NULL,
                    app->opts.usb_mode, &app->opts.usb_filter, app->opts.verbose);
    app->main_opened = false;
    app->need_login = false;
    app->conn_error = false;
    app->conn_closed = false;
    app->agent_mon_sent = false;
    app->prim_valid = false;
    app->prim_data = NULL;
    app->dirty = false;
    app->mouse_mode = SPICE_MOUSE_MODE_SERVER;
    app->spice_btn_mask = 0;
    app->pb_active = false;
    app->rec_active = false;

    SpiceSession *session = spice_session_new();
    app->session = session;

    if (app->opts.unix_path) {
        g_object_set(session, "unix-path", app->opts.unix_path, NULL);
    } else {
        g_object_set(session, "host", app->target_host, NULL);
        if (app->opts.tls_port > 0u) {
            char tbuf[16];
            snprintf(tbuf, sizeof(tbuf), "%u", (unsigned)app->opts.tls_port);
            g_object_set(session, "tls-port", tbuf, NULL);
            if (app->opts.port_explicit && app->target_port > 0u) {
                char pbuf[16];
                snprintf(pbuf, sizeof(pbuf), "%u", (unsigned)app->target_port);
                g_object_set(session, "port", pbuf, NULL);
            }
        } else {
            char pbuf[16];
            snprintf(pbuf, sizeof(pbuf), "%u", (unsigned)app->target_port);
            g_object_set(session, "port", pbuf, NULL);
        }
    }

    if (app->cred_user[0]) {
        g_object_set(session, "username", app->cred_user, NULL);
    } else if (app->opts.user && app->opts.user[0]) {
        g_object_set(session, "username", app->opts.user, NULL);
    }
    if (app->cred_pass[0]) {
        g_object_set(session, "password", app->cred_pass, NULL);
    }

    if (app->opts.ca_file) {
        g_object_set(session, "ca-file", app->opts.ca_file, NULL);
    }
    if (app->opts.host_subject) {
        g_object_set(session, "cert-subject", app->opts.host_subject, NULL);
    }
    guint verify = 0u;
    if (!app->opts.tls_insecure) {
        verify = app->opts.host_subject ? SPICE_SESSION_VERIFY_SUBJECT
                                        : SPICE_SESSION_VERIFY_HOSTNAME;
    }
    g_object_set(session,
                 "verify", verify,
                 "enable-audio", (app->opts.audio_mode == PANO_AUD_MODE_AUTO ||
                                  app->opts.audio_mode == PANO_AUD_MODE_SPICE) ? TRUE : FALSE,
                 "enable-usbredir", (app->opts.usb_mode != SPICE_USB_MODE_INPUTS) ? TRUE : FALSE,
                 "read-only", app->opts.view_only ? TRUE : FALSE,
                 NULL);

    g_signal_connect(session, "channel-new", G_CALLBACK(on_channel_new), app);

    if (app->opts.audio_mode == PANO_AUD_MODE_PIPEWIRE && !app->opts.no_hardware) {
        ensure_g1_audio_init(app);
        start_pipewire_bridge(app);
    }

    app->loop = g_main_loop_new(NULL, FALSE);
    app->start_ms = mono_ms();
    app->tick_id = g_timeout_add(8, on_tick, app);

    gboolean ok = app->use_open_fd ? spice_session_open_fd(session, -1)
                                   : spice_session_connect(session);
    if (!ok) {
        fprintf(stderr, "panospice: spice session connect failed\n");
        if (app->tick_id != 0u) { g_source_remove(app->tick_id); app->tick_id = 0u; }
        g_main_loop_unref(app->loop);
        app->loop = NULL;
        g_object_unref(session);
        app->session = NULL;
        return -1;
    }

    g_main_loop_run(app->loop);

    if (app->tick_id != 0u) { g_source_remove(app->tick_id); app->tick_id = 0u; }
    if (app->probe_fd >= 0) { close(app->probe_fd); app->probe_fd = -1; }
    app->probe_ch = NULL;
    usb_bridge_close(&app->usb_bridge);
    spice_session_disconnect(session);
    g_main_loop_unref(app->loop);
    app->loop = NULL;
    g_object_unref(session);
    app->session = NULL;

    if (app->audio_pw_started) {
        stop_pipewire_bridge(app);
    }
    return 0;
}

static int init_g1_hardware(app_t *app) {
    if (app->opts.no_hardware) {
        app->disp_w = 1024u;
        app->disp_h = 768u;
        if (app->opts.geometry && !parse_geom(app->opts.geometry, &app->disp_w, &app->disp_h)) {
            fprintf(stderr, "panospice: invalid --geometry '%s'\n", app->opts.geometry);
            return -1;
        }
        app->disp_fb = (uint32_t *)calloc((size_t)app->disp_w * (size_t)app->disp_h, sizeof(uint32_t));
        return app->disp_fb ? 0 : -1;
    }

    if (!app->opts.pano_ip || !*app->opts.pano_ip) {
        fprintf(stderr, "panospice: --ip <addr> (or $PANO_IP) is required\n");
        return -1;
    }

    tnp_session_init(&app->tnp);
    if (tnp_session_connect(&app->tnp, app->opts.pano_ip, app->opts.tnp_port, 2000) < 0) {
        fprintf(stderr, "panospice: failed to connect to Pano %s:%u: %s\n",
                app->opts.pano_ip, (unsigned)app->opts.tnp_port, strerror(errno));
        return -1;
    }
    app->tnp_open = true;

    uint32_t board_id = 0u;
    if (tnp_session_cfg_read(&app->tnp, TNP_CFG_BOARD_ID, &board_id, 1000) < 0) {
        fprintf(stderr, "panospice: failed to read board ID from %s\n", app->opts.pano_ip);
        return -1;
    }
    if (board_id != TNP_BOARD_G1 && !tnp_board_is_g2(board_id)) {
        fprintf(stderr, "panospice: unsupported board ID 0x%08x\n", board_id);
        return -1;
    }
    bool is_g2 = tnp_board_is_g2(board_id);
    if (is_g2) {
        app->opts.no_hw_cursor = true;
    }

    tnp_session_set_irq_cb(&app->tnp, on_tnp_irq, app);

    /* Choose display timing: --geometry override > EDID preferred > 1024x768 */
    bool have_timing = false;
    if (app->opts.geometry) {
        uint16_t gw = 0, gh = 0;
        if (!parse_geom(app->opts.geometry, &gw, &gh)) {
            fprintf(stderr, "panospice: invalid --geometry '%s'\n", app->opts.geometry);
            return -1;
        }
        have_timing = tnp_video_preset_timing(gw, gh, &app->timing);
        if (!have_timing) {
            fprintf(stderr, "panospice: no preset timing for %ux%u\n", (unsigned)gw, (unsigned)gh);
            return -1;
        }
    } else {
        uint8_t edid[128];
        if (tnp_edid_read(&app->tnp, edid, 1500) == 0 && tnp_edid_validate(edid) &&
            tnp_edid_parse_preferred(edid, &app->timing)) {
            have_timing = true;
            if (is_g2 && tnp_video_clamp_timing(&app->timing) && app->opts.verbose) {
                fprintf(stderr, "panospice: clamped EDID timing to %ux%u (%.1f MHz) for G2\n",
                        (unsigned)app->timing.hactive, (unsigned)app->timing.vactive,
                        (double)app->timing.pixclk_khz / 1000.0);
            }
        }
        if (!have_timing) {
            (void)tnp_video_preset_timing(1024u, 768u, &app->timing);
        }
    }

    app->disp_w = app->timing.hactive;
    app->disp_h = app->timing.vactive;
    app->disp_fb = (uint32_t *)calloc((size_t)app->disp_w * (size_t)app->disp_h, sizeof(uint32_t));
    if (!app->disp_fb) return -1;

    if (tnp_ddr_init(&app->tnp, 3000) < 0) {
        fprintf(stderr, "panospice: memory init failed: %s\n", strerror(errno));
        return -1;
    }
    app->ddr_done = true;
    if (tnp_video_init(&app->tnp, &app->timing, 3000) < 0) {
        fprintf(stderr, "panospice: video init failed: %s\n", strerror(errno));
        return -1;
    }

    app->cursor_x = (int)app->disp_w / 2;
    app->cursor_y = (int)app->disp_h / 2;

    if (!app->opts.no_usb && board_id == TNP_BOARD_G1) {
        if (tnp_usb_init_g1(&app->usb, &app->tnp, 3000) == 0) {
            app->usb_active = true;
        } else if (app->opts.verbose) {
            fprintf(stderr, "panospice: G1 USB init failed: %s\n", strerror(errno));
        }
    } else if (is_g2 && !app->opts.no_usb) {
        fprintf(stderr, "panospice: G2 USB HID/redir (EP7) not yet implemented; continuing without USB\n");
    }
    if (app->opts.verbose) {
        fprintf(stderr, "panospice: G1 %s ready (%ux%u, usb=%s)\n",
                app->opts.pano_ip, (unsigned)app->disp_w, (unsigned)app->disp_h,
                app->usb_active ? "on" : "off");
    }
    return 0;
}

int main(int argc, char **argv) {
    app_t app;
    memset(&app, 0, sizeof(app));
    app.argv0 = argv[0];
    app.audio_listen_fd = -1;
    app.audio_client_fd = -1;
    app.audio_pid = -1;
    app.probe_fd = -1;
    app.opts.pano_ip = getenv("PANO_IP");
    const char *env_port = getenv("PANO_TNP_PORT");
    app.opts.tnp_port = (env_port && *env_port) ? (uint16_t)atoi(env_port) : TNP_STREAM_PORT;
    app.opts.audio_mode = PANO_AUD_MODE_AUTO;
    app.opts.audio_rate = TNP_AUDIO_DEFAULT_RATE;
    app.opts.usb_mode = SPICE_USB_MODE_ALL;
    app.opts.login_gravity = LOGIN_GRAV_C;
    app.opts.login_margin_x = 32;
    app.opts.login_margin_y = 32;
    app.opts.port = 5900u;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(a, "--ip") == 0 && i + 1 < argc) {
            app.opts.pano_ip = argv[++i];
        } else if (strcmp(a, "--tnp-port") == 0 && i + 1 < argc) {
            app.opts.tnp_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(a, "--mac") == 0 && i + 1 < argc) {
            app.opts.mac = argv[++i];
        } else if (strcmp(a, "--host") == 0 && i + 1 < argc) {
            app.opts.host_raw = argv[++i];
        } else if (strcmp(a, "--port") == 0 && i + 1 < argc) {
            app.opts.port = (uint16_t)atoi(argv[++i]);
            app.opts.port_explicit = true;
        } else if (strcmp(a, "--tls-port") == 0 && i + 1 < argc) {
            app.opts.tls_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(a, "--unix-path") == 0 && i + 1 < argc) {
            app.opts.unix_path = argv[++i];
        } else if (strcmp(a, "--user") == 0 && i + 1 < argc) {
            app.opts.user = argv[++i];
        } else if (strcmp(a, "--passwd-file") == 0 && i + 1 < argc) {
            app.opts.passwd_file = argv[++i];
        } else if (strcmp(a, "--ca-file") == 0 && i + 1 < argc) {
            app.opts.ca_file = argv[++i];
        } else if (strcmp(a, "--host-subject") == 0 && i + 1 < argc) {
            app.opts.host_subject = argv[++i];
        } else if (strcmp(a, "--tls-insecure") == 0) {
            app.opts.tls_insecure = true;
        } else if (strcmp(a, "--geometry") == 0 && i + 1 < argc) {
            app.opts.geometry = argv[++i];
        } else if (strcmp(a, "--audio") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if      (strcasecmp(m, "auto") == 0)     app.opts.audio_mode = PANO_AUD_MODE_AUTO;
            else if (strcasecmp(m, "spice") == 0)    app.opts.audio_mode = PANO_AUD_MODE_SPICE;
            else if (strcasecmp(m, "pipewire") == 0) app.opts.audio_mode = PANO_AUD_MODE_PIPEWIRE;
            else if (strcasecmp(m, "none") == 0)     app.opts.audio_mode = PANO_AUD_MODE_NONE;
            else { fprintf(stderr, "panospice: invalid --audio '%s'\n", m); return 2; }
        } else if (strcmp(a, "--no-audio") == 0) {
            app.opts.audio_mode = PANO_AUD_MODE_NONE;
        } else if (strcmp(a, "--no-mic") == 0) {
            app.opts.no_mic = true;
        } else if (strcmp(a, "--audio-rate") == 0 && i + 1 < argc) {
            if (!parse_audio_rate(argv[++i], &app.opts.audio_rate)) {
                fprintf(stderr, "panospice: invalid --audio-rate\n");
                return 2;
            }
        } else if (strcmp(a, "--audio-socket") == 0 && i + 1 < argc) {
            app.opts.audio_socket = argv[++i];
        } else if (strcmp(a, "--audio-bin") == 0 && i + 1 < argc) {
            app.opts.audio_bin = argv[++i];
        } else if (strcmp(a, "--usb-mode") == 0 && i + 1 < argc) {
            if (!spice_parse_usb_mode(argv[++i], &app.opts.usb_mode)) {
                fprintf(stderr, "panospice: invalid --usb-mode\n");
                return 2;
            }
        } else if (strcmp(a, "--usb-allow") == 0 && i + 1 < argc) {
            if (spice_usb_filter_add(&app.opts.usb_filter, argv[++i], true) < 0) {
                fprintf(stderr, "panospice: invalid --usb-allow rule\n");
                return 2;
            }
        } else if (strcmp(a, "--usb-deny") == 0 && i + 1 < argc) {
            if (spice_usb_filter_add(&app.opts.usb_filter, argv[++i], false) < 0) {
                fprintf(stderr, "panospice: invalid --usb-deny rule\n");
                return 2;
            }
        } else if (strcmp(a, "--no-usb") == 0) {
            app.opts.no_usb = true;
        } else if (strcmp(a, "--view-only") == 0) {
            app.opts.view_only = true;
        } else if (strcmp(a, "--no-hw-cursor") == 0) {
            app.opts.no_hw_cursor = true;
        } else if (strcmp(a, "--no-hardware") == 0) {
            app.opts.no_hardware = true;
        } else if (strcmp(a, "--login-gravity") == 0 && i + 1 < argc) {
            if (!login_parse_gravity(argv[++i], &app.opts.login_gravity)) {
                fprintf(stderr, "panospice: invalid --login-gravity\n");
                return 2;
            }
        } else if (strcmp(a, "--login-margin") == 0 && i + 1 < argc) {
            if (!login_parse_margin(argv[++i], &app.opts.login_margin_x, &app.opts.login_margin_y)) {
                fprintf(stderr, "panospice: invalid --login-margin\n");
                return 2;
            }
        } else if (strcmp(a, "--login-background") == 0 && i + 1 < argc) {
            app.opts.login_background = argv[++i];
        } else if (strcmp(a, "--no-hostname") == 0) {
            app.opts.no_hostname = true;
        } else if (strcmp(a, "--login-timeout") == 0 && i + 1 < argc) {
            if (!login_parse_duration_sec(argv[++i], &app.opts.login_timeout_sec)) {
                fprintf(stderr, "panospice: invalid --login-timeout\n");
                return 2;
            }
        } else if (strcmp(a, "--reconnect") == 0 && i + 1 < argc) {
            app.opts.reconnect_sec = atoi(argv[++i]);
        } else if (strcmp(a, "--duration") == 0 && i + 1 < argc) {
            app.opts.duration_sec = atoi(argv[++i]);
        } else if (strcmp(a, "--max-frames") == 0 && i + 1 < argc) {
            app.opts.max_frames = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(a, "--verbose") == 0) {
            app.opts.verbose = true;
        } else {
            fprintf(stderr, "panospice: unknown option '%s'\n", a);
            usage(argv[0]);
            return 2;
        }
    }

    if (!app.opts.unix_path) {
        if (!app.opts.host_raw || !*app.opts.host_raw) {
            fprintf(stderr, "panospice: --host <host[:port]> (or --unix-path) is required\n");
            return 2;
        }
        if (rdp_parse_host_spec(app.opts.host_raw, app.opts.port, app.opts.port_explicit,
                                app.target_host, sizeof(app.target_host), &app.target_port) < 0) {
            fprintf(stderr, "panospice: invalid --host '%s'\n", app.opts.host_raw);
            return 2;
        }
    }

    if (app.opts.passwd_file) {
        if (rdp_load_password_file(app.opts.passwd_file, app.cred_pass, sizeof(app.cred_pass)) < 0) {
            fprintf(stderr, "panospice: failed to read --passwd-file '%s'\n", app.opts.passwd_file);
            return 1;
        }
        app.have_creds = true;
    } else {
        const char *env_pw = getenv("PANO_SPICE_PASSWORD");
        if (env_pw && *env_pw) {
            snprintf(app.cred_pass, sizeof(app.cred_pass), "%s", env_pw);
            app.have_creds = true;
        }
    }
    if (app.opts.user) {
        snprintf(app.cred_user, sizeof(app.cred_user), "%s", app.opts.user);
    }

    if (app.opts.audio_socket) {
        snprintf(app.audio_sock_path, sizeof(app.audio_sock_path), "%s", app.opts.audio_socket);
    } else {
        snprintf(app.audio_sock_path, sizeof(app.audio_sock_path),
                 "/tmp/pano-spice-audio-%d.sock", (int)getpid());
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    int exit_rc = 0;
    if (init_g1_hardware(&app) < 0) {
        exit_rc = 1;
        goto cleanup;
    }

    while (!g_stop && !app.irq_exit) {
        if (run_spice_once(&app) < 0) {
            exit_rc = 1;
            break;
        }
        if (g_stop || app.irq_exit) {
            break;
        }
        if (app.need_login) {
            int lrc = run_login_prompt(&app);
            if (lrc == 1) {
                continue;
            }
            exit_rc = (lrc < 0) ? 1 : 0;
            break;
        }
        if (app.conn_error) {
            exit_rc = 1;
            break;
        }
        if (app.opts.max_frames > 0u || app.opts.duration_sec > 0 || app.opts.reconnect_sec <= 0) {
            break;
        }
        sleep_ms((uint32_t)app.opts.reconnect_sec * 1000u);
    }

    if (app.opts.verbose) {
        fprintf(stderr, "panospice: done frames=%llu vdc_err=%llu pb_pkts=%llu rec_pkts=%llu\n",
                (unsigned long long)app.frames_flushed,
                (unsigned long long)app.vdc_errors,
                (unsigned long long)app.pb_pkts,
                (unsigned long long)app.rec_pkts);
    }

cleanup:
    zero_buf(app.cred_pass, sizeof(app.cred_pass));
    stop_pipewire_bridge(&app);
    if (app.audio_active) {
        tnp_audio_shutdown(&app.audio);
    }
    if (app.hw_cursor_active && app.tnp_open) {
        (void)tnp_cursor_hide(&app.tnp, 200);
    }
    if (app.usb_active) {
        tnp_usb_shutdown(&app.usb);
    }
    if (app.tnp_open) {
        tnp_session_close(&app.tnp);
    }
    free(app.disp_fb);
    return exit_rc;
}
