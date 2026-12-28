#ifndef TNP_AUDIO_IPC_H
#define TNP_AUDIO_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PANO_AUDIO_IPC_MAGIC       0x50415544u /* "PAUD" */
#define PANO_AUDIO_IPC_MAX_PAYLOAD 4096u

typedef enum {
    PANO_AUD_MSG_HELLO      = 1, /* payload: pano_audio_hello_t */
    PANO_AUD_MSG_PLAYBACK   = 2, /* payload: S16_LE PCM; arg0 = channels */
    PANO_AUD_MSG_CAPTURE    = 3, /* payload: S16_LE mono PCM */
    PANO_AUD_MSG_STREAM_CTL = 4, /* arg0 = tx_active (0/1), arg1 = rx_active (0/1) */
    PANO_AUD_MSG_VOL_CTL    = 5, /* arg0 = dir (0=out,1=in), arg1 = vol_pct (0..100), flags = muted (0/1) */
} pano_audio_msg_type_t;

typedef struct {
    uint32_t magic;
    uint8_t  type;
    uint8_t  arg0;
    uint8_t  arg1;
    uint8_t  flags;
    uint32_t payload_len;
} pano_audio_msg_hdr_t;

typedef struct {
    uint32_t sample_rate;
    uint8_t  tx_channels;
    uint8_t  rx_channels;
    uint16_t reserved;
} pano_audio_hello_t;

static inline bool pano_audio_hdr_valid(const pano_audio_msg_hdr_t *h, size_t pkt_len) {
    if (!h || pkt_len < sizeof(*h)) {
        return false;
    }
    if (h->magic != PANO_AUDIO_IPC_MAGIC) {
        return false;
    }
    if (h->payload_len > PANO_AUDIO_IPC_MAX_PAYLOAD) {
        return false;
    }
    if (sizeof(*h) + h->payload_len != pkt_len) {
        return false;
    }
    return true;
}

static inline size_t pano_audio_pack_msg(uint8_t *dst, size_t dst_cap,
                                         uint8_t type, uint8_t arg0, uint8_t arg1,
                                         uint8_t flags, const void *payload,
                                         uint32_t payload_len) {
    if (!dst || payload_len > PANO_AUDIO_IPC_MAX_PAYLOAD) {
        return 0u;
    }
    size_t total = sizeof(pano_audio_msg_hdr_t) + payload_len;
    if (total > dst_cap) {
        return 0u;
    }
    pano_audio_msg_hdr_t h = {
        .magic = PANO_AUDIO_IPC_MAGIC,
        .type = type,
        .arg0 = arg0,
        .arg1 = arg1,
        .flags = flags,
        .payload_len = payload_len,
    };
    memcpy(dst, &h, sizeof(h));
    if (payload_len > 0u && payload) {
        memcpy(dst + sizeof(h), payload, payload_len);
    }
    return total;
}

#endif /* TNP_AUDIO_IPC_H */
