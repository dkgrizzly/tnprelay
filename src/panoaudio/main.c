/*
 * main.c — Standalone PipeWire <-> Xpano/TNP audio bridge (pano-audio).
 *
 * Connects to Xpano's AF_UNIX SOCK_SEQPACKET audio socket and exposes:
 *   - Virtual PipeWire Audio/Sink   (<name>-sink)   : S16_LE stereo -> G1 EP3 TX (S8 mono)
 *   - Virtual PipeWire Audio/Source (<name>-source) : G1 EP3 RX (S8 mono) -> S16_LE mono
 *
 * Runs single-threaded on pw_main_loop (no PW_STREAM_FLAG_RT_PROCESS) so all
 * PipeWire callbacks and socket I/O serialize cleanly without locks.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>

#include "tnp/audio_ipc.h"

#define RX_RING_CAP 16384u

typedef struct {
    struct pw_main_loop *loop;
    struct pw_context   *context;
    struct pw_core      *core;
    struct pw_stream    *sink;
    struct pw_stream    *source;
    struct spa_hook      sink_hook;
    struct spa_hook      source_hook;
    struct spa_source   *sock_src;
    struct spa_source   *sig_int;
    struct spa_source   *sig_term;

    int                  sock_fd;
    uint32_t             sample_rate;
    char                 name_prefix[96];
    bool                 verbose;

    bool                 tx_active;
    bool                 rx_active;

    uint8_t              out_vol_pct;
    bool                 out_muted;
    uint8_t              in_vol_pct;
    bool                 in_muted;

    int16_t              rx_ring[RX_RING_CAP];
    size_t               rx_head;
    size_t               rx_tail;
    size_t               rx_count;
} pano_pw_app_t;

static void
usage(const char *prog)
{
    fprintf(stderr,
        "Usage: %s --socket <path> [--rate <hz>] [--name <prefix>] [--verbose]\n"
        "Options:\n"
        "  --socket <path>  AF_UNIX SOCK_SEQPACKET path served by Xpano\n"
        "  --rate <hz>      Audio sample rate (default 48000)\n"
        "  --name <prefix>  PipeWire node name prefix (default pano-g1)\n"
        "  --verbose        Log stream state and volume changes\n"
        "  --help           Show this help\n",
        prog);
}

static void
send_ipc(pano_pw_app_t *app, uint8_t type, uint8_t arg0, uint8_t arg1,
         uint8_t flags, const void *payload, uint32_t payload_len)
{
    if (!app || app->sock_fd < 0) {
        return;
    }
    uint8_t buf[sizeof(pano_audio_msg_hdr_t) + PANO_AUDIO_IPC_MAX_PAYLOAD];
    size_t n = pano_audio_pack_msg(buf, sizeof(buf), type, arg0, arg1, flags,
                                   payload, payload_len);
    if (n > 0u) {
        (void)send(app->sock_fd, buf, n, MSG_DONTWAIT | MSG_NOSIGNAL);
    }
}

static void
send_stream_ctl(pano_pw_app_t *app)
{
    if (app->verbose) {
        fprintf(stderr, "pano-audio: stream_ctl tx=%d rx=%d\n",
                app->tx_active ? 1 : 0, app->rx_active ? 1 : 0);
    }
    send_ipc(app, PANO_AUD_MSG_STREAM_CTL,
             app->tx_active ? 1u : 0u,
             app->rx_active ? 1u : 0u,
             0u, NULL, 0u);
}

static void
rx_ring_push(pano_pw_app_t *app, const int16_t *samples, size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        if (app->rx_count >= RX_RING_CAP) {
            app->rx_tail = (app->rx_tail + 1u) % RX_RING_CAP;
            app->rx_count--;
        }
        app->rx_ring[app->rx_head] = samples[i];
        app->rx_head = (app->rx_head + 1u) % RX_RING_CAP;
        app->rx_count++;
    }
}

static size_t
rx_ring_pop(pano_pw_app_t *app, int16_t *out, size_t max_n)
{
    size_t n = (app->rx_count < max_n) ? app->rx_count : max_n;
    for (size_t i = 0u; i < n; i++) {
        out[i] = app->rx_ring[app->rx_tail];
        app->rx_tail = (app->rx_tail + 1u) % RX_RING_CAP;
        app->rx_count--;
    }
    return n;
}

static void
handle_props_param(pano_pw_app_t *app, uint8_t dir, const struct spa_pod *param)
{
    if (!param || !spa_pod_is_object(param)) {
        return;
    }
    bool have_mute = false;
    bool mute = false;

    const struct spa_pod_prop *prop;
    SPA_POD_OBJECT_FOREACH((const struct spa_pod_object *)param, prop) {
        if (prop->key == SPA_PROP_mute) {
            if (spa_pod_get_bool(&prop->value, &mute) == 0) {
                have_mute = true;
            }
        }
    }

    if (!have_mute) {
        return;
    }
    /*
     * PipeWire's audioconvert adapter applies SPA_PROP_volume/channelVolumes
     * in software using its cubic curve, so keep the WM8750BL digital gain at
     * unity (100% / 0 dB) and forward only mute state to avoid double attenuation.
     */
    if (dir == 0u) {
        app->out_vol_pct = 100u;
        app->out_muted = mute;
        if (app->verbose) {
            fprintf(stderr, "pano-audio: out mute=%d\n", app->out_muted ? 1 : 0);
        }
        send_ipc(app, PANO_AUD_MSG_VOL_CTL, 0u, 100u,
                 app->out_muted ? 1u : 0u, NULL, 0u);
    } else {
        app->in_vol_pct = 100u;
        app->in_muted = mute;
        if (app->verbose) {
            fprintf(stderr, "pano-audio: in mute=%d\n", app->in_muted ? 1 : 0);
        }
        send_ipc(app, PANO_AUD_MSG_VOL_CTL, 1u, 100u,
                 app->in_muted ? 1u : 0u, NULL, 0u);
    }
}

static void
on_sink_state_changed(void *userdata, enum pw_stream_state old,
                      enum pw_stream_state state, const char *error)
{
    pano_pw_app_t *app = (pano_pw_app_t *)userdata;
    (void)old;
    if (app->verbose) {
        fprintf(stderr, "pano-audio: sink state -> %s%s%s\n",
                pw_stream_state_as_string(state),
                error ? " error=" : "", error ? error : "");
    }
    bool active = (state == PW_STREAM_STATE_STREAMING);
    if (active != app->tx_active) {
        app->tx_active = active;
        send_stream_ctl(app);
    }
}

static void
on_sink_param_changed(void *userdata, uint32_t id, const struct spa_pod *param)
{
    pano_pw_app_t *app = (pano_pw_app_t *)userdata;
    if (id == SPA_PARAM_Props && param) {
        handle_props_param(app, 0u, param);
    }
}

static void
on_sink_process(void *userdata)
{
    pano_pw_app_t *app = (pano_pw_app_t *)userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(app->sink);
    if (!b) {
        return;
    }
    struct spa_buffer *buf = b->buffer;
    if (buf->n_datas >= 1u && buf->datas[0].data && buf->datas[0].chunk) {
        const struct spa_chunk *ch = buf->datas[0].chunk;
        const uint8_t *src = (const uint8_t *)buf->datas[0].data + ch->offset;
        size_t size = ch->size;
        /* 2 channels * S16_LE = 4 bytes per frame */
        size -= (size % 4u);
        size_t off = 0u;
        while (off < size) {
            size_t chunk = size - off;
            if (chunk > 3840u) {
                chunk = 3840u; /* 960 stereo S16 frames */
            }
            send_ipc(app, PANO_AUD_MSG_PLAYBACK, 2u, 0u, 0u,
                     src + off, (uint32_t)chunk);
            off += chunk;
        }
    }
    pw_stream_queue_buffer(app->sink, b);
}

static const struct pw_stream_events g_sink_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_sink_state_changed,
    .param_changed = on_sink_param_changed,
    .process       = on_sink_process,
};

static void
on_source_state_changed(void *userdata, enum pw_stream_state old,
                        enum pw_stream_state state, const char *error)
{
    pano_pw_app_t *app = (pano_pw_app_t *)userdata;
    (void)old;
    if (app->verbose) {
        fprintf(stderr, "pano-audio: source state -> %s%s%s\n",
                pw_stream_state_as_string(state),
                error ? " error=" : "", error ? error : "");
    }
    bool active = (state == PW_STREAM_STATE_STREAMING);
    if (active != app->rx_active) {
        app->rx_active = active;
        if (!active) {
            app->rx_head = 0u;
            app->rx_tail = 0u;
            app->rx_count = 0u;
        }
        send_stream_ctl(app);
    }
}

static void
on_source_param_changed(void *userdata, uint32_t id, const struct spa_pod *param)
{
    pano_pw_app_t *app = (pano_pw_app_t *)userdata;
    if (id == SPA_PARAM_Props && param) {
        handle_props_param(app, 1u, param);
    }
}

static void
on_source_process(void *userdata)
{
    pano_pw_app_t *app = (pano_pw_app_t *)userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(app->source);
    if (!b) {
        return;
    }
    struct spa_buffer *buf = b->buffer;
    if (buf->n_datas >= 1u && buf->datas[0].data && buf->datas[0].chunk) {
        int16_t *dst = (int16_t *)buf->datas[0].data;
        size_t max_samples = buf->datas[0].maxsize / sizeof(int16_t);
        size_t want = b->requested ? (size_t)b->requested : 512u;
        if (want > max_samples) {
            want = max_samples;
        }
        size_t got = rx_ring_pop(app, dst, want);
        if (got < want) {
            memset(dst + got, 0, (want - got) * sizeof(int16_t));
        }
        buf->datas[0].chunk->offset = 0u;
        buf->datas[0].chunk->stride = sizeof(int16_t);
        buf->datas[0].chunk->size   = (uint32_t)(want * sizeof(int16_t));
    }
    pw_stream_queue_buffer(app->source, b);
}

static const struct pw_stream_events g_source_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_source_state_changed,
    .param_changed = on_source_param_changed,
    .process       = on_source_process,
};

static void
on_sock_io(void *userdata, int fd, uint32_t mask)
{
    pano_pw_app_t *app = (pano_pw_app_t *)userdata;
    if (mask & (SPA_IO_HUP | SPA_IO_ERR)) {
        pw_main_loop_quit(app->loop);
        return;
    }
    uint8_t buf[sizeof(pano_audio_msg_hdr_t) + PANO_AUDIO_IPC_MAX_PAYLOAD];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                break;
            }
            pw_main_loop_quit(app->loop);
            return;
        }
        if (n == 0) {
            pw_main_loop_quit(app->loop);
            return;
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
        if (hdr.type == PANO_AUD_MSG_HELLO && hdr.payload_len >= sizeof(pano_audio_hello_t)) {
            pano_audio_hello_t hello;
            memcpy(&hello, pay, sizeof(hello));
            if (app->verbose) {
                fprintf(stderr, "pano-audio: HELLO rate=%u tx_ch=%u rx_ch=%u\n",
                        (unsigned)hello.sample_rate,
                        (unsigned)hello.tx_channels,
                        (unsigned)hello.rx_channels);
            }
        } else if (hdr.type == PANO_AUD_MSG_CAPTURE && hdr.payload_len >= sizeof(int16_t)) {
            size_t ns = hdr.payload_len / sizeof(int16_t);
            if (ns > 2048u) ns = 2048u;
            int16_t tmp[2048];
            memcpy(tmp, pay, ns * sizeof(int16_t));
            rx_ring_push(app, tmp, ns);
        }
    }
}

static void
on_signal(void *userdata, int signal_number)
{
    pano_pw_app_t *app = (pano_pw_app_t *)userdata;
    (void)signal_number;
    pw_main_loop_quit(app->loop);
}

static int
connect_audio_socket(const char *path)
{
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (!path || strlen(path) >= sizeof(addr.sun_path)) {
        return -1;
    }
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

    for (int attempt = 0; attempt < 30; attempt++) {
        int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        if (fd < 0) {
            return -1;
        }
        if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) == 0) {
            int fl = fcntl(fd, F_GETFL, 0);
            if (fl >= 0) {
                (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            }
            return fd;
        }
        close(fd);
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 100000000L };
        nanosleep(&ts, NULL);
    }
    return -1;
}

int
main(int argc, char **argv)
{
    pano_pw_app_t app;
    memset(&app, 0, sizeof(app));
    app.sock_fd = -1;
    app.sample_rate = 48000u;
    app.out_vol_pct = 100u;
    app.in_vol_pct = 100u;
    snprintf(app.name_prefix, sizeof(app.name_prefix), "pano-g1");

    const char *sock_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
            int r = atoi(argv[++i]);
            if (r > 0) app.sample_rate = (uint32_t)r;
        } else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) {
            snprintf(app.name_prefix, sizeof(app.name_prefix), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--verbose") == 0) {
            app.verbose = true;
        } else {
            fprintf(stderr, "pano-audio: unknown option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    if (!sock_path || !*sock_path) {
        fprintf(stderr, "pano-audio: --socket is required\n");
        usage(argv[0]);
        return 2;
    }

    app.sock_fd = connect_audio_socket(sock_path);
    if (app.sock_fd < 0) {
        fprintf(stderr, "pano-audio: failed connecting to %s: %s\n",
                sock_path, strerror(errno));
        return 1;
    }

    pw_init(&argc, &argv);

    int rc = 1;
    app.loop = pw_main_loop_new(NULL);
    if (!app.loop) {
        fprintf(stderr, "pano-audio: pw_main_loop_new failed\n");
        goto cleanup;
    }
    struct pw_loop *l = pw_main_loop_get_loop(app.loop);
    app.sig_int  = pw_loop_add_signal(l, SIGINT,  on_signal, &app);
    app.sig_term = pw_loop_add_signal(l, SIGTERM, on_signal, &app);
    app.sock_src = pw_loop_add_io(l, app.sock_fd,
                                  SPA_IO_IN | SPA_IO_HUP | SPA_IO_ERR,
                                  false, on_sock_io, &app);

    app.context = pw_context_new(l, NULL, 0);
    if (!app.context) {
        fprintf(stderr, "pano-audio: pw_context_new failed\n");
        goto cleanup;
    }
    app.core = pw_context_connect(app.context, NULL, 0);
    if (!app.core) {
        fprintf(stderr, "pano-audio: failed connecting to PipeWire daemon\n");
        goto cleanup;
    }

    char sink_name[128], sink_desc[160];
    char src_name[128], src_desc[160];
    snprintf(sink_name, sizeof(sink_name), "%s-sink", app.name_prefix);
    snprintf(sink_desc, sizeof(sink_desc), "Pano Logic G1 Output (%s)", app.name_prefix);
    snprintf(src_name, sizeof(src_name), "%s-source", app.name_prefix);
    snprintf(src_desc, sizeof(src_desc), "Pano Logic G1 Microphone (%s)", app.name_prefix);

    struct pw_properties *sink_props = pw_properties_new(
        PW_KEY_MEDIA_TYPE,       "Audio",
        PW_KEY_MEDIA_CLASS,      "Audio/Sink",
        PW_KEY_NODE_NAME,        sink_name,
        PW_KEY_NODE_DESCRIPTION, sink_desc,
        PW_KEY_NODE_VIRTUAL,     "true",
        PW_KEY_AUDIO_CHANNELS,   "2",
        "audio.position",        "[ FL FR ]",
        NULL);
    app.sink = pw_stream_new(app.core, sink_name, sink_props);
    if (!app.sink) {
        fprintf(stderr, "pano-audio: failed creating sink stream\n");
        goto cleanup;
    }
    pw_stream_add_listener(app.sink, &app.sink_hook, &g_sink_events, &app);

    struct pw_properties *src_props = pw_properties_new(
        PW_KEY_MEDIA_TYPE,       "Audio",
        PW_KEY_MEDIA_CLASS,      "Audio/Source",
        PW_KEY_NODE_NAME,        src_name,
        PW_KEY_NODE_DESCRIPTION, src_desc,
        PW_KEY_NODE_VIRTUAL,     "true",
        PW_KEY_AUDIO_CHANNELS,   "1",
        "audio.position",        "[ MONO ]",
        NULL);
    app.source = pw_stream_new(app.core, src_name, src_props);
    if (!app.source) {
        fprintf(stderr, "pano-audio: failed creating source stream\n");
        goto cleanup;
    }
    pw_stream_add_listener(app.source, &app.source_hook, &g_source_events, &app);

    uint8_t sink_buf[1024], src_buf[1024];
    struct spa_pod_builder b_sink = SPA_POD_BUILDER_INIT(sink_buf, sizeof(sink_buf));
    struct spa_pod_builder b_src  = SPA_POD_BUILDER_INIT(src_buf, sizeof(src_buf));
    const struct spa_pod *sink_params[1];
    const struct spa_pod *src_params[1];

    struct spa_audio_info_raw sink_info = {
        .format   = SPA_AUDIO_FORMAT_S16_LE,
        .rate     = app.sample_rate,
        .channels = 2u,
        .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR },
    };
    struct spa_audio_info_raw src_info = {
        .format   = SPA_AUDIO_FORMAT_S16_LE,
        .rate     = app.sample_rate,
        .channels = 1u,
        .position = { SPA_AUDIO_CHANNEL_MONO },
    };
    sink_params[0] = spa_format_audio_raw_build(&b_sink, SPA_PARAM_EnumFormat, &sink_info);
    src_params[0]  = spa_format_audio_raw_build(&b_src,  SPA_PARAM_EnumFormat, &src_info);

    if (pw_stream_connect(app.sink, PW_DIRECTION_INPUT, PW_ID_ANY,
                          PW_STREAM_FLAG_MAP_BUFFERS, sink_params, 1) < 0 ||
        pw_stream_connect(app.source, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                          PW_STREAM_FLAG_MAP_BUFFERS, src_params, 1) < 0) {
        fprintf(stderr, "pano-audio: pw_stream_connect failed\n");
        goto cleanup;
    }

    if (app.verbose) {
        fprintf(stderr, "pano-audio: registered %s and %s (%u Hz)\n",
                sink_name, src_name, (unsigned)app.sample_rate);
    }

    rc = 0;
    pw_main_loop_run(app.loop);

cleanup:
    if (app.source) pw_stream_destroy(app.source);
    if (app.sink) pw_stream_destroy(app.sink);
    if (app.core) pw_core_disconnect(app.core);
    if (app.context) pw_context_destroy(app.context);
    if (app.loop) {
        struct pw_loop *ll = pw_main_loop_get_loop(app.loop);
        if (app.sock_src) pw_loop_destroy_source(ll, app.sock_src);
        if (app.sig_int)  pw_loop_destroy_source(ll, app.sig_int);
        if (app.sig_term) pw_loop_destroy_source(ll, app.sig_term);
        pw_main_loop_destroy(app.loop);
    }
    if (app.sock_fd >= 0) close(app.sock_fd);
    pw_deinit();
    return rc;
}
