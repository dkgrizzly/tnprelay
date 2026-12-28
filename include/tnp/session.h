#ifndef TNP_SESSION_H
#define TNP_SESSION_H

#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tnp/codec.h"
#include "tnp/protocol.h"

#define TNP_STASH_CAP 64

typedef void (*tnp_irq_cb_t)(uint32_t mask, void *ctx);
typedef void (*tnp_ep_cb_t)(uint8_t ep, const uint8_t *data, size_t len, void *ctx);

typedef struct {
    uint8_t  ep;
    uint16_t len;
    uint8_t  data[256];
} tnp_stash_item_t;

typedef struct {
    uint32_t addr;
    uint32_t value;
} tnp_reg_write_t;

typedef struct {
    int                fd;
    struct sockaddr_in peer;
    uint16_t           tx_seq;
    uint16_t           rx_seq;
    uint16_t           next_tid;
    bool               connected;
    bool               peer_reset;
    tnp_irq_cb_t       on_irq;
    void              *irq_ctx;
    tnp_ep_cb_t        on_ep_msg;
    void              *ep_ctx;
    tnp_stash_item_t   stash[TNP_STASH_CAP];
    size_t             stash_count;
} tnp_session_t;

void tnp_session_init(tnp_session_t *s);
int  tnp_session_fd(const tnp_session_t *s);
void tnp_session_set_irq_cb(tnp_session_t *s, tnp_irq_cb_t cb, void *ctx);
void tnp_session_set_ep_cb(tnp_session_t *s, tnp_ep_cb_t cb, void *ctx);

int  tnp_session_connect(tnp_session_t *s, const char *ip, uint16_t port, int timeout_ms);
void tnp_session_close(tnp_session_t *s);

/* EP0 register access (returns 0 on success, -1 on error/timeout) */
int  tnp_session_cfg_read(tnp_session_t *s, uint32_t reg, uint32_t *val, int timeout_ms);
int  tnp_session_cfg_write(tnp_session_t *s, uint32_t reg, uint32_t val, int timeout_ms);
int  tnp_session_mem_read(tnp_session_t *s, uint32_t addr, uint32_t *val, int timeout_ms);
int  tnp_session_mem_write(tnp_session_t *s, uint32_t addr, uint32_t val, int timeout_ms);
int  tnp_session_mem_write_batch(tnp_session_t *s, const tnp_reg_write_t *writes,
                                 size_t count, int timeout_ms);

/* Reliable single-packet send on arbitrary endpoint (EP1/EP3/EP4/EP5) */
int  tnp_session_ep_send(tnp_session_t *s, uint8_t ep, const uint8_t *payload,
                         size_t len, int timeout_ms);

/* Reliable batched send on an endpoint: each message gets its own 2-byte EP
 * header, packed into UDP payloads <= TNP_MAX_UDP_PAYLOAD (1400 bytes). */
int  tnp_session_ep_send_batch(tnp_session_t *s, uint8_t ep,
                               const uint8_t *const *msgs, const size_t *lens,
                               size_t count, int timeout_ms);

/* Poll for incoming packets (ACK/NACK, EP0 interrupts, EP callbacks).
 * Returns >0 if packets processed, 0 on timeout, -1 on RST/error. */
int  tnp_session_poll(tnp_session_t *s, int timeout_ms);

/* LED helpers (src/libtnp/led.c) */
int  tnp_led_set_state(tnp_session_t *s, uint8_t state, uint32_t pattern,
                       uint32_t off_rgb, uint32_t on_rgb, int timeout_ms);
int  tnp_led_set_blue(tnp_session_t *s, uint8_t state, int timeout_ms);
int  tnp_led_set_green(tnp_session_t *s, uint8_t state, int timeout_ms);
int  tnp_led_set_amber(tnp_session_t *s, uint8_t state, int timeout_ms);
int  tnp_led_set_red(tnp_session_t *s, uint8_t state, int timeout_ms);
int  tnp_led_set_green_blue_blink(tnp_session_t *s, uint8_t state, int timeout_ms);

/* Monotonic clock helper in milliseconds */
uint64_t tnp_monotonic_ms(void);

#endif /* TNP_SESSION_H */
