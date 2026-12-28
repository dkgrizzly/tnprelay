#include "tnp/discover.h"
#include "tnp/protocol.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

int tnp_build_dgram_cfg_read(uint8_t *buf, size_t cap, uint16_t seq,
                             uint32_t reg, uint16_t tid) {
    return tnp_build_dgram_cfg_reads(buf, cap, seq, &reg, &tid, 1);
}

int tnp_build_discover_probe(uint8_t *buf, size_t cap, uint16_t seq, uint16_t tid) {
    return tnp_build_dgram_cfg_read(buf, cap, seq, TNP_CFG_BOARD_ID, tid);
}

int tnp_build_dgram_cfg_reads(uint8_t *buf, size_t cap, uint16_t seq,
                              const uint32_t *regs, const uint16_t *tids, size_t count) {
    if (!buf || !regs || !tids || count == 0 || cap < TNP_HDR_SIZE) {
        return -1;
    }
    tnp_hdr_t h = {
        .version = TNP_VERSION,
        .flags = TNP_FLAG_DGRAM,
        .seq = seq,
        .ack = 0,
        .security_param = 0,
    };
    int hlen = tnp_pack_hdr(buf, cap, &h);
    if (hlen < 0) {
        return -1;
    }
    size_t pos = (size_t)hlen;
    for (size_t i = 0; i < count; i++) {
        tnp_ep0_msg_t msg = {
            .op = TNP_EP0_OP_CFG_READ,
            .nwords = 1,
            .addr = regs[i],
            .tid = tids[i],
        };
        uint8_t ep0[TNP_EP0_MIN_SIZE];
        int elen = tnp_ep0_pack(ep0, sizeof(ep0), &msg);
        if (elen < 0) {
            return -1;
        }
        int mlen = tnp_pack_ep_msg(buf + pos, cap - pos, TNP_EP_EP0, ep0, (size_t)elen);
        if (mlen < 0) {
            return -1;
        }
        pos += (size_t)mlen;
    }
    return (int)pos;
}

int tnp_build_dgram_mem_read(uint8_t *buf, size_t cap, uint16_t seq,
                             uint32_t addr, uint16_t tid) {
    if (!buf || cap < TNP_HDR_SIZE) {
        return -1;
    }
    tnp_hdr_t h = {
        .version = TNP_VERSION,
        .flags = TNP_FLAG_DGRAM,
        .seq = seq,
        .ack = 0,
        .security_param = 0,
    };
    int hlen = tnp_pack_hdr(buf, cap, &h);
    if (hlen < 0) {
        return -1;
    }
    tnp_ep0_msg_t msg = {
        .op = TNP_EP0_OP_MEM_READ,
        .nwords = 1,
        .addr = addr,
        .tid = tid,
    };
    uint8_t ep0[TNP_EP0_MIN_SIZE];
    int elen = tnp_ep0_pack(ep0, sizeof(ep0), &msg);
    if (elen < 0) {
        return -1;
    }
    int mlen = tnp_pack_ep_msg(buf + hlen, cap - (size_t)hlen, TNP_EP_EP0, ep0, (size_t)elen);
    if (mlen < 0) {
        return -1;
    }
    return hlen + mlen;
}

int tnp_parse_dgram_ep0(const uint8_t *pkt, size_t len, tnp_ep0_msg_t *out) {
    tnp_hdr_t h;
    const uint8_t *payload = NULL;
    size_t pay_len = 0;
    if (tnp_unpack_hdr(pkt, len, &h, &payload, &pay_len) < 0) {
        return -1;
    }
    if (!(h.flags & TNP_FLAG_DGRAM)) {
        return -1;
    }
    size_t off = 0;
    uint8_t ep = 0;
    const uint8_t *ep_pay = NULL;
    size_t ep_len = 0;
    while (tnp_iter_ep_msgs(payload, pay_len, &off, &ep, &ep_pay, &ep_len)) {
        if (ep == TNP_EP_EP0) {
            return tnp_ep0_unpack(ep_pay, ep_len, out);
        }
    }
    return -1;
}

bool tnp_decode_serial_words(const uint32_t words[4], char out[17]) {
    if (!words || !out) {
        return false;
    }
    char raw[17];
    memset(raw, 0, sizeof(raw));
    for (int i = 0; i < 4; i++) {
        uint32_t w = words[i];
        /* Bytes reversed within each 32-bit big-endian word */
        raw[i * 4 + 0] = (char)(w & 0xFFu);
        raw[i * 4 + 1] = (char)((w >> 8) & 0xFFu);
        raw[i * 4 + 2] = (char)((w >> 16) & 0xFFu);
        raw[i * 4 + 3] = (char)((w >> 24) & 0xFFu);
    }

    size_t len = 0;
    for (size_t i = 0; i < 16; i++) {
        unsigned char c = (unsigned char)raw[i];
        if (c == 0) {
            break;
        }
        if (c == 0xFFu || c < 0x20u || c > 0x7Eu) {
            out[0] = '\0';
            return false;
        }
        if (isalnum(c) || c == '-' || c == '_' || c == '.') {
            out[len++] = (char)c;
        }
    }
    while (len > 0 && out[len - 1] == ' ') {
        len--;
    }
    out[len] = '\0';
    return len > 0;
}

void tnp_format_mac_regs(uint32_t mac_hi, uint32_t mac_lo, char out[18]) {
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
             (unsigned)((mac_hi >> 8) & 0xFFu),
             (unsigned)(mac_hi & 0xFFu),
             (unsigned)((mac_lo >> 24) & 0xFFu),
             (unsigned)((mac_lo >> 16) & 0xFFu),
             (unsigned)((mac_lo >> 8) & 0xFFu),
             (unsigned)(mac_lo & 0xFFu));
}

void tnp_format_ip(uint32_t ip_host, char out[16]) {
    snprintf(out, 16, "%u.%u.%u.%u",
             (unsigned)((ip_host >> 24) & 0xFFu),
             (unsigned)((ip_host >> 16) & 0xFFu),
             (unsigned)((ip_host >> 8) & 0xFFu),
             (unsigned)(ip_host & 0xFFu));
}
