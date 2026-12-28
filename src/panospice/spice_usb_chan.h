#ifndef PANOSPICE_USB_CHAN_H
#define PANOSPICE_USB_CHAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef HAVE_OPENSSL
#include <openssl/ssl.h>
#endif

/* SPICE protocol v2 constants (little-endian wire format) */
#define SPICE_LINK_MAGIC_VAL       0x51444552u /* "REDQ" LE */
#define SPICE_PROTO_VER_MAJOR      2u
#define SPICE_PROTO_VER_MINOR      2u
#define SPICE_CHAN_TYPE_USBREDIR   9u
#define SPICE_PUBKEY_LEN           162u        /* 1024/8 + 34 */
#define SPICE_TICKET_LEN           128u        /* 1024/8 */

#define SPICE_CAP_AUTH_SELECTION   0u
#define SPICE_CAP_AUTH_SPICE       1u
#define SPICE_CAP_MINI_HEADER      3u

#define SPICE_MSG_BASE_SET_ACK     3u
#define SPICE_MSG_BASE_PING        4u
#define SPICE_MSG_BASE_WAIT_CHANS  5u
#define SPICE_MSG_BASE_DISCONN     6u
#define SPICE_MSG_BASE_NOTIFY      7u
#define SPICE_MSG_VMC_DATA         101u

#define SPICE_MSGC_BASE_ACK_SYNC   1u
#define SPICE_MSGC_BASE_ACK        2u
#define SPICE_MSGC_BASE_PONG       3u
#define SPICE_MSGC_VMC_DATA        101u

typedef void (*spice_usb_chan_data_cb_t)(const uint8_t *data, size_t len, void *ctx);

typedef struct {
    int      fd;
#ifdef HAVE_OPENSSL
    SSL_CTX *ssl_ctx;
    SSL     *ssl;
#endif
    bool     connected;
    uint8_t  channel_id;
    uint32_t ack_window;
    uint32_t ack_generation;
    uint32_t ack_pending;
    bool     have_ack;

    /* Streaming mini-header reassembly buffer */
    uint8_t *rx_buf;
    size_t   rx_len;
    size_t   rx_cap;
    size_t   rx_pos;
} spice_usb_chan_t;

/* Pure unit-testable wire codecs (no network required) */
size_t spice_usb_chan_pack_link(uint8_t *buf, size_t cap,
                                uint32_t connection_id, uint8_t channel_id);
int    spice_usb_chan_parse_reply(const uint8_t *buf, size_t len,
                                  uint32_t *err_out, uint8_t pub_key_out[SPICE_PUBKEY_LEN],
                                  uint32_t *server_common_caps_out);
int    spice_usb_chan_encrypt_ticket(const uint8_t pub_key[SPICE_PUBKEY_LEN],
                                     const char *password,
                                     uint8_t ticket_out[SPICE_TICKET_LEN]);
size_t spice_usb_chan_pack_mini(uint8_t *buf, size_t cap,
                                uint16_t type, const uint8_t *payload, uint32_t len);
int    spice_usb_chan_parse_mini_hdr(const uint8_t hdr[6],
                                     uint16_t *type_out, uint32_t *size_out);

/* Live connection lifecycle */
void   spice_usb_chan_init(spice_usb_chan_t *ch);
int    spice_usb_chan_connect(spice_usb_chan_t *ch, const char *host, uint16_t port,
                              bool use_tls, const char *ca_file, bool tls_insecure,
                              uint32_t connection_id, uint8_t channel_id,
                              const char *password, int timeout_ms);
int    spice_usb_chan_send_data(spice_usb_chan_t *ch, const uint8_t *data, size_t len);
/* Returns >=0 (number of VMC data frames dispatched), or -1 on EOF/error. */
int    spice_usb_chan_poll_read(spice_usb_chan_t *ch,
                                spice_usb_chan_data_cb_t on_data, void *ctx);
void   spice_usb_chan_close(spice_usb_chan_t *ch);

#endif /* PANOSPICE_USB_CHAN_H */
