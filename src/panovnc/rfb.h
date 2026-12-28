#ifndef PANOVNC_RFB_H
#define PANOVNC_RFB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef HAVE_ZLIB
#include <zlib.h>
#endif

#ifdef HAVE_OPENSSL
#include <openssl/ssl.h>
#endif

/* RFB encodings */
#define RFB_ENC_RAW             0
#define RFB_ENC_COPYRECT        1
#define RFB_ENC_RRE             2
#define RFB_ENC_HEXTILE         5
#define RFB_ENC_TIGHT           7
#define RFB_ENC_ZRLE            16

/* RFB pseudo-encodings */
#define RFB_ENC_COMPRESS_LVL_0  (-256)
#define RFB_ENC_QUALITY_LVL_0   (-32)
#define RFB_ENC_CURSOR          (-239)
#define RFB_ENC_DESKTOP_SIZE    (-223)
#define RFB_ENC_EXT_DESKTOP_SZ  (-308)
#define RFB_ENC_LAST_RECT       (-224)
#define RFB_ENC_QEMU_EXT_KEY    (-258)
#define RFB_ENC_QEMU_AUDIO      (-259)
#define RFB_ENC_CONTINUOUS_UPD  (-313)
#define RFB_ENC_FENCE           (-312)

/* RFB security types */
#define RFB_SEC_INVALID         0
#define RFB_SEC_NONE            1
#define RFB_SEC_VNCAUTH         2
#define RFB_SEC_TIGHT           16
#define RFB_SEC_VENCRYPT        19
#define RFB_SEC_ARD             30

/* VeNCrypt sub-types */
#define VENCRYPT_SUB_PLAIN      256u
#define VENCRYPT_SUB_TLS_NONE   257u
#define VENCRYPT_SUB_TLS_VNC    258u
#define VENCRYPT_SUB_TLS_PLAIN  259u
#define VENCRYPT_SUB_X509_NONE  260u
#define VENCRYPT_SUB_X509_VNC   261u
#define VENCRYPT_SUB_X509_PLAIN 262u

/* RFB server->client message types */
#define RFB_S2C_FB_UPDATE       0u
#define RFB_S2C_SET_COLOUR_MAP  1u
#define RFB_S2C_BELL            2u
#define RFB_S2C_CUT_TEXT        3u
#define RFB_S2C_FENCE           248u
#define RFB_S2C_QEMU            255u

/* RFB client->server message types */
#define RFB_C2S_SET_PIXFMT      0u
#define RFB_C2S_SET_ENCODINGS   2u
#define RFB_C2S_FB_UPDATE_REQ   3u
#define RFB_C2S_KEY_EVENT       4u
#define RFB_C2S_POINTER_EVENT   5u
#define RFB_C2S_CUT_TEXT        6u
#define RFB_C2S_FENCE           248u
#define RFB_C2S_SET_DESKTOP_SZ  251u
#define RFB_C2S_QEMU            255u

/* Fence flags */
#define RFB_FENCE_REQUEST       (1u << 31)

typedef struct {
    uint32_t id;
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
    uint32_t flags;
} rfb_screen_t;

typedef struct rfb_client rfb_client_t;

typedef void (*rfb_dirty_cb_t)(rfb_client_t *c, uint16_t x, uint16_t y,
                               uint16_t w, uint16_t h, void *ctx);
typedef void (*rfb_copyrect_cb_t)(rfb_client_t *c, uint16_t src_x, uint16_t src_y,
                                  uint16_t dst_x, uint16_t dst_y,
                                  uint16_t w, uint16_t h, void *ctx);
typedef void (*rfb_cursor_cb_t)(rfb_client_t *c, const uint32_t *argb,
                                uint16_t w, uint16_t h, uint16_t hot_x, uint16_t hot_y,
                                void *ctx);
typedef void (*rfb_resize_cb_t)(rfb_client_t *c, uint16_t w, uint16_t h,
                                bool extended, void *ctx);
typedef void (*rfb_frame_done_cb_t)(rfb_client_t *c, void *ctx);
typedef void (*rfb_qemu_audio_ready_cb_t)(rfb_client_t *c, void *ctx);
typedef void (*rfb_qemu_audio_ctl_cb_t)(rfb_client_t *c, bool active, void *ctx);
typedef void (*rfb_qemu_audio_data_cb_t)(rfb_client_t *c, const uint8_t *pcm,
                                         size_t len, void *ctx);

/* Custom reader hook for unit tests without a TCP socket */
typedef int (*rfb_read_fn_t)(void *io_ctx, uint8_t *buf, size_t len);
typedef int (*rfb_write_fn_t)(void *io_ctx, const uint8_t *buf, size_t len);

typedef struct {
    const char *host;
    uint16_t    port;
    const char *user;
    const char *password;
    const char *ca_file;
    bool        tls_insecure;
    bool        shared;
    bool        verbose;
    bool        enable_qemu_audio;
    int         timeout_ms;
    const char *encodings_csv; /* optional override, e.g. "raw,hextile" */
} rfb_connect_opts_t;

struct rfb_client {
    int             fd;
    char            host[256];
    uint16_t        port;
    int             timeout_ms;
    bool            verbose;

    uint8_t         major;
    uint8_t         minor;
    char            desktop_name[256];
    uint32_t        auth_type;
    uint32_t        vencrypt_sub;

    uint16_t        fb_w;
    uint16_t        fb_h;
    uint32_t       *fb; /* XRGB8888, stride = fb_w */

    bool            ext_desktop_size;
    bool            qemu_ext_key;
    bool            enable_qemu_audio;
    bool            qemu_audio_supported;
    bool            have_screen;
    rfb_screen_t    primary_screen;
    uint32_t        last_resize_status;

    bool            update_in_flight;
    uint64_t        frames_rx;
    uint64_t        rects_rx;

    /* Read buffer */
    uint8_t         rxbuf[16384];
    size_t          rx_pos;
    size_t          rx_len;

    /* Optional custom I/O (unit tests) */
    rfb_read_fn_t   read_fn;
    rfb_write_fn_t  write_fn;
    void           *io_ctx;

#ifdef HAVE_OPENSSL
    SSL_CTX        *ssl_ctx;
    SSL            *ssl;
#endif

#ifdef HAVE_ZLIB
    z_stream        zrle_zs;
    bool            zrle_init;
    z_stream        tight_zs[4];
    bool            tight_init[4];
#endif

    /* Callbacks */
    rfb_dirty_cb_t      on_dirty;
    rfb_copyrect_cb_t   on_copyrect;
    rfb_cursor_cb_t     on_cursor;
    rfb_resize_cb_t           on_resize;
    rfb_frame_done_cb_t       on_frame_done;
    rfb_qemu_audio_ready_cb_t on_qemu_audio_ready;
    rfb_qemu_audio_ctl_cb_t   on_qemu_audio_ctl;
    rfb_qemu_audio_data_cb_t  on_qemu_audio_data;
    void                     *cb_ctx;

    char            err[256];
    char            auth_err[160];
};

/* rfb_connect() return codes */
enum {
    RFB_RC_OK             =  0,
    RFB_RC_ERROR          = -1,
    RFB_RC_NEED_PASSWORD  = -2, /* password-only auth (VncAuth / TLSVnc / X509Vnc) */
    RFB_RC_NEED_USER_PASS = -3, /* username + password auth (VeNCrypt Plain / ARD) */
    RFB_RC_AUTH_FAILED    = -4, /* server rejected credentials */
};

/* Lifecycle & connection (rfb_io.c) */
void rfb_init(rfb_client_t *c);
int  rfb_connect(rfb_client_t *c, const rfb_connect_opts_t *opts);
void rfb_close(rfb_client_t *c);
int  rfb_fd(const rfb_client_t *c);
bool rfb_has_pending_rx(const rfb_client_t *c);

/* Low-level exact I/O (shared between rfb_io.c and rfb_decode.c) */
int  rfb_read_exact(rfb_client_t *c, uint8_t *buf, size_t len);
int  rfb_skip_bytes(rfb_client_t *c, size_t len);
int  rfb_write_all(rfb_client_t *c, const uint8_t *buf, size_t len);

/* Client -> Server RFB messages (rfb_io.c) */
int  rfb_send_pixel_format_xrgb32(rfb_client_t *c);
int  rfb_send_encodings(rfb_client_t *c, const char *encodings_csv);
int  rfb_send_fb_update_req(rfb_client_t *c, uint16_t x, uint16_t y,
                            uint16_t w, uint16_t h, bool incremental);
int  rfb_send_key_event(rfb_client_t *c, uint32_t keysym, bool down);
int  rfb_send_qemu_key_event(rfb_client_t *c, uint32_t keysym, uint32_t xt_code, bool down);
int  rfb_send_qemu_audio_set_fmt(rfb_client_t *c, uint8_t sample_fmt,
                                 uint8_t channels, uint32_t freq);
int  rfb_send_qemu_audio_enable(rfb_client_t *c, bool enable);
int  rfb_send_pointer_event(rfb_client_t *c, uint16_t x, uint16_t y, uint8_t btn_mask);
int  rfb_send_set_desktop_size(rfb_client_t *c, uint16_t w, uint16_t h);
int  rfb_send_fence(rfb_client_t *c, uint32_t flags, const uint8_t *data, uint8_t len);

#ifdef HAVE_OPENSSL
/* Apple Remote Desktop (RFB security type 30) DH + MD5 + AES-128-ECB helper */
int  vnc_ard_compute_response(const uint8_t *prime, const uint8_t *server_pub,
                              uint16_t generator, uint16_t key_len,
                              const char *user, const char *password,
                              uint8_t cipher_out[128], uint8_t *client_pub_out);
#endif

/* Server -> Client message pump & rectangle decoders (rfb_decode.c) */
int  rfb_fb_alloc(rfb_client_t *c, uint16_t w, uint16_t h);
int  rfb_process_server_msg(rfb_client_t *c);
int  rfb_decode_rect(rfb_client_t *c, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                     int32_t enc, bool *last_rect_out);

/* Parse host[:display|::port] helper */
int  rfb_parse_host_spec(const char *spec, char *host_out, size_t host_cap,
                         uint16_t *port_out, bool port_explicit);

/* Big-endian helpers */
static inline uint16_t rfb_get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static inline uint32_t rfb_get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}
static inline int32_t rfb_get_be32s(const uint8_t *p) {
    return (int32_t)rfb_get_be32(p);
}
static inline void rfb_put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}
static inline void rfb_put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

#endif /* PANOVNC_RFB_H */
