#include "tnp/codec.h"
#include "tnp/protocol.h"

#include <string.h>

const char *tnp_board_name(uint32_t board_id) {
    switch (board_id) {
    case TNP_BOARD_G1:           return "Pano G1";
    case TNP_BOARD_G1_PLUS:      return "Pano G1+";
    case TNP_BOARD_G2_REV_B:     return "Pano G2 Rev B";
    case TNP_BOARD_G2_REV_C:     return "Pano G2 Rev C";
    case TNP_BOARD_FUJITSU_DZ22: return "Fujitsu DZ22-2";
    case 0xFFFFFFFFu:            return "Unprogrammed";
    default:                     return "Unknown";
    }
}

const char *tnp_board_fpga(uint32_t board_id) {
    switch (board_id) {
    case TNP_BOARD_G1:           return "XC3S1600E";
    case TNP_BOARD_G1_PLUS:      return "XC6SLX100";
    case TNP_BOARD_G2_REV_B:     return "XC6SLX150";
    case TNP_BOARD_G2_REV_C:     return "XC6SLX100";
    case TNP_BOARD_FUJITSU_DZ22: return "XC6SLX150";
    default:                     return "Unknown";
    }
}

bool tnp_board_is_g2(uint32_t board_id) {
    return board_id == TNP_BOARD_G2_REV_B ||
           board_id == TNP_BOARD_G2_REV_C ||
           board_id == TNP_BOARD_FUJITSU_DZ22;
}

int tnp_seq_sub(uint16_t a, uint16_t b) {
    int d = (int)((a - b) & TNP_SEQ_MASK);
    return (d > 0x7FF) ? (d - 0x1000) : d;
}

int tnp_pack_hdr(uint8_t *buf, size_t cap, const tnp_hdr_t *hdr) {
    if (!buf || !hdr || cap < TNP_HDR_SIZE) {
        return -1;
    }
    uint8_t ver = hdr->version ? hdr->version : TNP_VERSION;
    uint16_t seq = hdr->seq & TNP_SEQ_MASK;
    uint16_t ack = hdr->ack & TNP_SEQ_MASK;
    uint32_t param = hdr->security_param & 0x00FFFFFFu;

    uint16_t w1 = (uint16_t)((seq << 4) | ((ack >> 8) & 0x0Fu));
    uint16_t w2 = (uint16_t)(((ack & 0xFFu) << 8) | ((param >> 16) & 0xFFu));
    uint16_t w3 = (uint16_t)(param & 0xFFFFu);

    buf[0] = ver;
    buf[1] = hdr->flags;
    tnp_put_be16(buf + 2, w1);
    tnp_put_be16(buf + 4, w2);
    tnp_put_be16(buf + 6, w3);
    return (int)TNP_HDR_SIZE;
}

int tnp_unpack_hdr(const uint8_t *buf, size_t len, tnp_hdr_t *out,
                   const uint8_t **payload, size_t *payload_len) {
    if (!buf || !out || len < TNP_HDR_SIZE) {
        return -1;
    }
    if (buf[0] != TNP_VERSION) {
        return -1;
    }
    uint16_t w1 = tnp_get_be16(buf + 2);
    uint16_t w2 = tnp_get_be16(buf + 4);
    uint16_t w3 = tnp_get_be16(buf + 6);

    out->version = buf[0];
    out->flags = buf[1];
    out->seq = (uint16_t)((w1 >> 4) & TNP_SEQ_MASK);
    out->ack = (uint16_t)(((w1 & 0x0Fu) << 8) | ((w2 >> 8) & 0xFFu));
    out->security_param = ((uint32_t)(w2 & 0xFFu) << 16) | (uint32_t)w3;

    if (payload) {
        *payload = buf + TNP_HDR_SIZE;
    }
    if (payload_len) {
        *payload_len = len - TNP_HDR_SIZE;
    }
    return 0;
}

int tnp_pack_ep_msg(uint8_t *buf, size_t cap, uint8_t ep,
                    const uint8_t *payload, size_t payload_len) {
    if (!buf || ep > 0x1Fu || payload_len > 0x7FFu) {
        return -1;
    }
    if (payload_len > 0 && !payload) {
        return -1;
    }
    if (cap < TNP_EP_HDR_SIZE + payload_len) {
        return -1;
    }
    uint16_t hdr = (uint16_t)(((uint16_t)(ep & 0x1Fu) << 11) | (uint16_t)(payload_len & 0x7FFu));
    tnp_put_be16(buf, hdr);
    if (payload_len > 0) {
        memcpy(buf + TNP_EP_HDR_SIZE, payload, payload_len);
    }
    return (int)(TNP_EP_HDR_SIZE + payload_len);
}

bool tnp_iter_ep_msgs(const uint8_t *buf, size_t len, size_t *offset,
                      uint8_t *ep, const uint8_t **payload, size_t *payload_len) {
    if (!buf || !offset || !ep || !payload || !payload_len) {
        return false;
    }
    if (*offset + TNP_EP_HDR_SIZE > len) {
        return false;
    }
    uint16_t hdr = tnp_get_be16(buf + *offset);
    uint8_t msg_ep = (uint8_t)((hdr >> 11) & 0x1Fu);
    size_t msg_len = (size_t)(hdr & 0x7FFu);

    if (*offset + TNP_EP_HDR_SIZE + msg_len > len) {
        return false;
    }
    *ep = msg_ep;
    *payload = buf + *offset + TNP_EP_HDR_SIZE;
    *payload_len = msg_len;
    *offset += TNP_EP_HDR_SIZE + msg_len;
    return true;
}

static bool ep0_op_has_words(uint8_t op) {
    return op != TNP_EP0_OP_CFG_READ && op != TNP_EP0_OP_MEM_READ;
}

int tnp_ep0_pack(uint8_t *buf, size_t cap, const tnp_ep0_msg_t *msg) {
    if (!buf || !msg) {
        return -1;
    }
    if (msg->op > 0x0Fu || msg->nwords < 1 || msg->nwords > TNP_EP0_MAX_WORDS) {
        return -1;
    }
    bool has_words = ep0_op_has_words(msg->op);
    size_t needed = TNP_EP0_MIN_SIZE + (has_words ? (size_t)msg->nwords * 4u : 0u);
    if (cap < needed) {
        return -1;
    }
    buf[0] = (uint8_t)(((msg->op & 0x0Fu) << 4) | ((msg->nwords - 1u) & 0x0Fu));
    buf[1] = (uint8_t)((msg->addr >> 16) & 0xFFu);
    buf[2] = (uint8_t)((msg->addr >> 8) & 0xFFu);
    buf[3] = (uint8_t)(msg->addr & 0xFFu);
    tnp_put_be16(buf + 4, msg->tid);
    if (has_words) {
        for (uint8_t i = 0; i < msg->nwords; i++) {
            tnp_put_be32(buf + 6 + (size_t)i * 4u, msg->words[i]);
        }
    }
    return (int)needed;
}

int tnp_ep0_unpack(const uint8_t *buf, size_t len, tnp_ep0_msg_t *out) {
    if (!buf || !out || len < TNP_EP0_MIN_SIZE) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->op = (uint8_t)((buf[0] >> 4) & 0x0Fu);
    uint8_t declared_words = (uint8_t)((buf[0] & 0x0Fu) + 1u);
    out->addr = ((uint32_t)buf[1] << 16) | ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
    out->tid = tnp_get_be16(buf + 4);

    if (!ep0_op_has_words(out->op)) {
        out->nwords = declared_words;
        return 0;
    }
    size_t avail_words = (len - TNP_EP0_MIN_SIZE) / 4u;
    if (avail_words == 0) {
        return -1;
    }
    uint8_t count = (declared_words < avail_words) ? declared_words : (uint8_t)avail_words;
    if (count > TNP_EP0_MAX_WORDS) {
        count = TNP_EP0_MAX_WORDS;
    }
    out->nwords = count;
    for (uint8_t i = 0; i < count; i++) {
        out->words[i] = tnp_get_be32(buf + 6 + (size_t)i * 4u);
    }
    return 0;
}
