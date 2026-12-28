#ifndef TNP_CODEC_H
#define TNP_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t  version;
    uint8_t  flags;
    uint16_t seq;
    uint16_t ack;
    uint32_t security_param;
} tnp_hdr_t;

typedef struct {
    uint8_t  op;
    uint8_t  nwords;   /* 1..16 */
    uint32_t addr;     /* 24-bit */
    uint16_t tid;
    uint32_t words[16];
} tnp_ep0_msg_t;

/* Signed 12-bit sequence difference (a - b) in [-2048, +2047] */
int tnp_seq_sub(uint16_t a, uint16_t b);

/* TNP 8-byte header encode/decode */
int tnp_pack_hdr(uint8_t *buf, size_t cap, const tnp_hdr_t *hdr);
int tnp_unpack_hdr(const uint8_t *buf, size_t len, tnp_hdr_t *out,
                   const uint8_t **payload, size_t *payload_len);

/* Endpoint message framing (2-byte big-endian header + payload) */
int tnp_pack_ep_msg(uint8_t *buf, size_t cap, uint8_t ep,
                    const uint8_t *payload, size_t payload_len);
bool tnp_iter_ep_msgs(const uint8_t *buf, size_t len, size_t *offset,
                      uint8_t *ep, const uint8_t **payload, size_t *payload_len);

/* EP0 message encode/decode (returns encoded byte count, or -1 on error) */
int tnp_ep0_pack(uint8_t *buf, size_t cap, const tnp_ep0_msg_t *msg);
int tnp_ep0_unpack(const uint8_t *buf, size_t len, tnp_ep0_msg_t *out);

/* Helpers for big-endian integers */
static inline uint16_t tnp_get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t tnp_get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline void tnp_put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static inline void tnp_put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

#endif /* TNP_CODEC_H */
