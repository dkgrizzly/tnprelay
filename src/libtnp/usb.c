#include "tnp/usb.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "tnp/codec.h"
#include "tnp/protocol.h"

#define ISP_ATL_SLOT_0_PAYLOAD  0x1000u
#define ISP_INT_PAYLOAD_BASE    0x2000u
#define ISP_INT_PAYLOAD_STRIDE  0x40u

#define USB_REQ_GET_STATUS      0x00u
#define USB_REQ_CLEAR_FEATURE   0x01u
#define USB_REQ_SET_FEATURE     0x03u
#define USB_REQ_SET_ADDRESS     0x05u
#define USB_REQ_GET_DESCRIPTOR  0x06u
#define USB_REQ_SET_CONFIG      0x09u

#define USB_DESC_DEVICE         0x01u
#define USB_DESC_CONFIG         0x02u
#define USB_DESC_INTERFACE      0x04u
#define USB_DESC_ENDPOINT       0x05u
#define USB_DESC_HUB            0x29u

#define USB_PORT_FEAT_RESET     4u
#define USB_PORT_FEAT_POWER     8u
#define USB_PORT_FEAT_C_CONN    16u
#define USB_PORT_FEAT_C_RESET   20u

#define HID_REQ_SET_REPORT      0x09u
#define HID_REQ_SET_IDLE        0x0Au
#define HID_REQ_SET_PROTOCOL    0x0Bu

static void usb_sleep_ms(uint32_t ms) {
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)(ms % 1000u) * 1000000L,
    };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
}

static inline void encode_isp_word_addr(uint32_t byte_addr, uint8_t out[3]) {
    uint32_t wa = (byte_addr >> 1) & 0x1FFFFu;
    out[0] = (uint8_t)((wa >> 16) & 0x01u);
    out[1] = (uint8_t)((wa >> 8) & 0xFFu);
    out[2] = (uint8_t)(wa & 0xFFu);
}

int tnp_isp_pack_read_req(uint8_t *buf, size_t cap, uint32_t byte_addr,
                          uint16_t seq_num, size_t byte_len) {
    if (!buf || cap < 6u || byte_len == 0u || byte_len > 60u) {
        return -1;
    }
    uint8_t nwords = (uint8_t)(((byte_len + 3u) >> 2) & 0x0Fu);
    buf[0] = (uint8_t)((ISP_OP_READ_REQ << 4) | nwords);
    encode_isp_word_addr(byte_addr, buf + 1);
    tnp_put_be16(buf + 4, seq_num);
    return 6;
}

int tnp_isp_pack_write(uint8_t *buf, size_t cap, uint32_t byte_addr,
                       const uint32_t *words, size_t nwords) {
    if (!buf || !words || nwords == 0u) {
        return -1;
    }
    size_t need = 6u + nwords * 4u;
    if (cap < need || need > (TNP_MAX_UDP_PAYLOAD - TNP_HDR_SIZE - TNP_EP_HDR_SIZE)) {
        return -1;
    }
    buf[0] = (uint8_t)(ISP_OP_WRITE << 4);
    encode_isp_word_addr(byte_addr, buf + 1);
    buf[4] = 0u;
    buf[5] = 0u;
    for (size_t i = 0; i < nwords; i++) {
        tnp_put_be32(buf + 6u + i * 4u, words[i]);
    }
    return (int)need;
}

int tnp_isp_unpack_read_rsp(const uint8_t *buf, size_t len,
                            uint32_t *byte_addr_out, uint16_t *seq_out,
                            uint32_t *words_out, size_t max_words) {
    if (!buf || len < 6u) {
        return -1;
    }
    if (((buf[0] >> 4) & 0x0Fu) != ISP_OP_READ_RSP) {
        return -1;
    }
    uint32_t wa = (((uint32_t)buf[1] & 0x01u) << 16) |
                  ((uint32_t)buf[2] << 8) |
                  (uint32_t)buf[3];
    if (byte_addr_out) {
        *byte_addr_out = wa << 1;
    }
    if (seq_out) {
        *seq_out = tnp_get_be16(buf + 4);
    }
    size_t avail = (len - 6u) / 4u;
    size_t copy_n = (words_out && max_words < avail) ? max_words : avail;
    if (words_out) {
        for (size_t i = 0; i < copy_n; i++) {
            words_out[i] = tnp_get_be32(buf + 6u + i * 4u);
        }
    }
    return (int)copy_n;
}

void tnp_isp_build_ptd(const tnp_isp_ptd_cfg_t *cfg, uint32_t dw[8]) {
    memset(dw, 0, 8u * sizeof(uint32_t));
    if (!cfg) {
        return;
    }
    bool is_split = (cfg->speed != TNP_USB_SPEED_HS);
    bool is_int = (cfg->ep_type == ISP_EP_TYPE_INT);
    uint32_t multi = 1u;

    dw[0] = 1u |
            (((uint32_t)cfg->nr_bytes & 0x7FFFu) << 3) |
            (((uint32_t)cfg->max_packet & 0x7FFu) << 18) |
            (multi << 29) |
            (((uint32_t)cfg->ep & 1u) << 31);

    dw[1] = (((uint32_t)cfg->ep >> 1) & 0x7u) |
            (((uint32_t)cfg->dev_addr & 0x7Fu) << 3) |
            (((uint32_t)cfg->token & 0x3u) << 10) |
            (((uint32_t)cfg->ep_type & 0x3u) << 12) |
            (is_split ? (1u << 14) : 0u) |
            ((cfg->speed == TNP_USB_SPEED_LS) ? (2u << 16) : 0u) |
            (is_split ? ((((uint32_t)cfg->tt_port & 0x7Fu) << 18) |
                         (((uint32_t)cfg->tt_hub_addr & 0x7Fu) << 25)) : 0u);

    uint32_t paddr_field = (cfg->nr_bytes > 0u && cfg->payload_addr >= 0x0400u)
                               ? ((((uint32_t)cfg->payload_addr - 0x0400u) >> 3) << 8)
                               : 0u;
    uint32_t rl = (is_split || is_int) ? 0u : 0xFu;
    dw[2] = (is_int ? ((uint32_t)cfg->uframe_period & 0xFFu) : 0u) |
            paddr_field |
            (rl << 25);

    uint32_t nak = (is_split || is_int) ? 0u : 0xFu;
    dw[3] = (1u << 31) |
            (((uint32_t)cfg->toggle & 1u) << 25) |
            (3u << 23) |
            (nak << 19);

    dw[4] = is_int ? (uint32_t)cfg->usa : 0u;
    dw[5] = (is_int && is_split) ? (uint32_t)cfg->uscs : 0u;
    dw[6] = 0u;
    dw[7] = 0u;
}

tnp_usb_xfer_status_t tnp_usb_ptd_decode_status(uint32_t dw3, uint8_t *next_toggle_out) {
    if (next_toggle_out) {
        *next_toggle_out = (uint8_t)((dw3 >> 25) & 1u);
    }
    if (dw3 & (1u << 29)) {
        return TNP_USB_XFER_BABBLE;
    }
    if (dw3 & (1u << 28)) {
        return TNP_USB_XFER_IOERR;
    }
    if (dw3 & (1u << 30)) {
        return TNP_USB_XFER_STALL;
    }
    if (dw3 & (1u << 31)) {
        return TNP_USB_XFER_TIMEOUT;
    }
    return TNP_USB_XFER_OK;
}

size_t tnp_usb_parse_config_desc(const uint8_t *cfg, size_t cfg_len,
                                 tnp_usb_ep_info_t *eps, size_t max_eps,
                                 bool *is_boot_hid_out) {
    size_t count = 0u;
    bool boot_hid = false;
    uint8_t cur_iface = 0u;
    uint8_t cur_alt = 0u;

    for (size_t off = 0u; cfg && off + 2u <= cfg_len;) {
        uint8_t dlen = cfg[off];
        uint8_t dtype = cfg[off + 1u];
        if (dlen < 2u || off + dlen > cfg_len) {
            break;
        }
        if (dtype == USB_DESC_INTERFACE && dlen >= 9u) {
            cur_iface = cfg[off + 2u];
            cur_alt = cfg[off + 3u];
            uint8_t cls = cfg[off + 5u];
            uint8_t sub = cfg[off + 6u];
            uint8_t pro = cfg[off + 7u];
            if (cls == 3u && sub == 1u && (pro == 1u || pro == 2u)) {
                boot_hid = true;
            }
        } else if (dtype == USB_DESC_ENDPOINT && dlen >= 7u) {
            if (eps && count < max_eps) {
                uint16_t mps = (uint16_t)cfg[off + 4u] | ((uint16_t)cfg[off + 5u] << 8);
                eps[count++] = (tnp_usb_ep_info_t){
                    .ep_addr     = cfg[off + 2u],
                    .bm_attr     = cfg[off + 3u],
                    .max_packet  = (uint16_t)(mps & 0x07FFu),
                    .interval    = cfg[off + 6u],
                    .iface_num   = cur_iface,
                    .alt_setting = cur_alt,
                    .toggle      = 0u,
                };
            }
        }
        off += dlen;
    }
    if (is_boot_hid_out) {
        *is_boot_hid_out = boot_hid;
    }
    return count;
}

/* --- HID Usage Page 0x07 -> Linux evdev keycode table --- */

static const uint8_t HID_TO_EVDEV[104] = {
    [0x04] = 30,  /* A */ [0x05] = 48,  /* B */ [0x06] = 46,  /* C */ [0x07] = 32,  /* D */
    [0x08] = 18,  /* E */ [0x09] = 33,  /* F */ [0x0A] = 34,  /* G */ [0x0B] = 35,  /* H */
    [0x0C] = 23,  /* I */ [0x0D] = 36,  /* J */ [0x0E] = 37,  /* K */ [0x0F] = 38,  /* L */
    [0x10] = 50,  /* M */ [0x11] = 49,  /* N */ [0x12] = 24,  /* O */ [0x13] = 25,  /* P */
    [0x14] = 16,  /* Q */ [0x15] = 19,  /* R */ [0x16] = 31,  /* S */ [0x17] = 20,  /* T */
    [0x18] = 22,  /* U */ [0x19] = 47,  /* V */ [0x1A] = 17,  /* W */ [0x1B] = 45,  /* X */
    [0x1C] = 21,  /* Y */ [0x1D] = 44,  /* Z */
    [0x1E] = 2,   /* 1 */ [0x1F] = 3,   /* 2 */ [0x20] = 4,   /* 3 */ [0x21] = 5,   /* 4 */
    [0x22] = 6,   /* 5 */ [0x23] = 7,   /* 6 */ [0x24] = 8,   /* 7 */ [0x25] = 9,   /* 8 */
    [0x26] = 10,  /* 9 */ [0x27] = 11,  /* 0 */
    [0x28] = 28,  /* Enter */     [0x29] = 1,   /* Esc */
    [0x2A] = 14,  /* Backspace */ [0x2B] = 15,  /* Tab */
    [0x2C] = 57,  /* Space */     [0x2D] = 12,  /* - */
    [0x2E] = 13,  /* = */         [0x2F] = 26,  /* [ */
    [0x30] = 27,  /* ] */         [0x31] = 43,  /* \ */
    [0x32] = 43,  /* Non-US # */  [0x33] = 39,  /* ; */
    [0x34] = 40,  /* ' */         [0x35] = 41,  /* ` */
    [0x36] = 51,  /* , */         [0x37] = 52,  /* . */
    [0x38] = 53,  /* / */         [0x39] = 58,  /* CapsLock */
    [0x3A] = 59,  /* F1 */  [0x3B] = 60,  /* F2 */  [0x3C] = 61,  /* F3 */  [0x3D] = 62,  /* F4 */
    [0x3E] = 63,  /* F5 */  [0x3F] = 64,  /* F6 */  [0x40] = 65,  /* F7 */  [0x41] = 66,  /* F8 */
    [0x42] = 67,  /* F9 */  [0x43] = 68,  /* F10 */ [0x44] = 87,  /* F11 */ [0x45] = 88,  /* F12 */
    [0x46] = 99,  /* SysRq */ [0x47] = 70, /* ScrollLock */ [0x48] = 119, /* Pause */
    [0x49] = 110, /* Insert */ [0x4A] = 102, /* Home */ [0x4B] = 104, /* PageUp */
    [0x4C] = 111, /* Delete */ [0x4D] = 107, /* End */  [0x4E] = 109, /* PageDown */
    [0x4F] = 106, /* Right */  [0x50] = 105, /* Left */ [0x51] = 108, /* Down */ [0x52] = 103, /* Up */
    [0x53] = 69,  /* NumLock */ [0x54] = 98, /* KP/ */ [0x55] = 55, /* KP* */ [0x56] = 74, /* KP- */
    [0x57] = 78,  /* KP+ */     [0x58] = 96, /* KPEnter */
    [0x59] = 79,  /* KP1 */ [0x5A] = 80, /* KP2 */ [0x5B] = 81, /* KP3 */
    [0x5C] = 75,  /* KP4 */ [0x5D] = 76, /* KP5 */ [0x5E] = 77, /* KP6 */
    [0x5F] = 71,  /* KP7 */ [0x60] = 72, /* KP8 */ [0x61] = 73, /* KP9 */
    [0x62] = 82,  /* KP0 */ [0x63] = 83, /* KP. */
    [0x64] = 86,  /* Non-US \ */ [0x65] = 127, /* Compose/Menu */
};

static const uint8_t MOD_TO_EVDEV[8] = {
    29,  /* bit 0: LCtrl */
    42,  /* bit 1: LShift */
    56,  /* bit 2: LAlt */
    125, /* bit 3: LMeta */
    97,  /* bit 4: RCtrl */
    54,  /* bit 5: RShift */
    100, /* bit 6: RAlt */
    126, /* bit 7: RMeta */
};

static bool usage_in_list(uint8_t u, const uint8_t arr[6]) {
    for (int i = 0; i < 6; i++) {
        if (arr[i] == u) {
            return true;
        }
    }
    return false;
}

size_t tnp_hid_decode_kbd_report(uint8_t prev[8], const uint8_t cur[8], size_t len,
                                 pano_input_ev_t *out, size_t max_out) {
    if (!prev || !cur || len < 8u || !out || max_out == 0u) {
        return 0u;
    }
    size_t n = 0u;

    /* Modifier byte diff */
    uint8_t mod_diff = (uint8_t)(prev[0] ^ cur[0]);
    for (int b = 0; b < 8 && n < max_out; b++) {
        if (mod_diff & (1u << b)) {
            out[n++] = (pano_input_ev_t){
                .magic = PANO_INPUT_MAGIC,
                .type  = PANO_EV_KEY,
                .code  = MOD_TO_EVDEV[b],
                .value = (uint8_t)((cur[0] >> b) & 1u),
            };
        }
    }
    prev[0] = cur[0];
    prev[1] = cur[1];

    /* Phantom rollover check (ErrorRollOver = 0x01) */
    for (int i = 2; i < 8; i++) {
        if (cur[i] == 0x01u) {
            return n;
        }
    }

    /* Key releases */
    for (int i = 2; i < 8 && n < max_out; i++) {
        uint8_t u = prev[i];
        if (u != 0u && u < sizeof(HID_TO_EVDEV) && HID_TO_EVDEV[u] != 0u &&
            !usage_in_list(u, cur + 2)) {
            out[n++] = (pano_input_ev_t){
                .magic = PANO_INPUT_MAGIC,
                .type  = PANO_EV_KEY,
                .code  = HID_TO_EVDEV[u],
                .value = 0u,
            };
        }
    }

    /* Key presses */
    for (int i = 2; i < 8 && n < max_out; i++) {
        uint8_t u = cur[i];
        if (u != 0u && u < sizeof(HID_TO_EVDEV) && HID_TO_EVDEV[u] != 0u &&
            !usage_in_list(u, prev + 2)) {
            out[n++] = (pano_input_ev_t){
                .magic = PANO_INPUT_MAGIC,
                .type  = PANO_EV_KEY,
                .code  = HID_TO_EVDEV[u],
                .value = 1u,
            };
        }
    }

    memcpy(prev + 2, cur + 2, 6u);
    return n;
}

size_t tnp_hid_decode_mouse_report(uint8_t *prev_buttons, const uint8_t *cur, size_t len,
                                   pano_input_ev_t *out, size_t max_out) {
    if (!prev_buttons || !cur || len < 3u || !out || max_out == 0u) {
        return 0u;
    }
    size_t n = 0u;
    uint8_t btns = cur[0];
    int8_t dx = (int8_t)cur[1];
    int8_t dy = (int8_t)cur[2];
    int8_t wheel = (len >= 4u) ? (int8_t)cur[3] : 0;

    if ((dx != 0 || dy != 0) && n < max_out) {
        out[n++] = (pano_input_ev_t){
            .magic = PANO_INPUT_MAGIC,
            .type  = PANO_EV_REL_MOTION,
            .dx    = (int32_t)dx,
            .dy    = (int32_t)dy,
        };
    }

    if (wheel != 0 && n < max_out) {
        out[n++] = (pano_input_ev_t){
            .magic = PANO_INPUT_MAGIC,
            .type  = PANO_EV_SCROLL,
            .dy    = (int32_t)wheel,
        };
    }

    /* USB HID mouse buttons: bit0=Left(1), bit1=Right(3), bit2=Middle(2), bit3=Side(8), bit4=Extra(9) */
    static const uint8_t BTN_MAP[5] = { 1, 3, 2, 8, 9 };
    uint8_t diff = (uint8_t)(*prev_buttons ^ btns);
    for (int b = 0; b < 5 && n < max_out; b++) {
        if (diff & (1u << b)) {
            out[n++] = (pano_input_ev_t){
                .magic = PANO_INPUT_MAGIC,
                .type  = PANO_EV_BUTTON,
                .code  = BTN_MAP[b],
                .value = (uint8_t)((btns >> b) & 1u),
            };
        }
    }
    *prev_buttons = btns;
    return n;
}

/* --- EP4 RX callback & ISP1760 register/RAM helpers --- */

static void on_ep_rx(uint8_t ep, const uint8_t *data, size_t len, void *ctx) {
    tnp_usb_t *u = (tnp_usb_t *)ctx;
    if (!u) {
        return;
    }
    if (ep == TNP_EP_USB && data && len >= 6u && (((data[0] >> 4) & 0x0Fu) == ISP_OP_READ_RSP)) {
        if (len <= sizeof(u->rx_ring[0].data)) {
            if (u->rx_count >= TNP_USB_RX_RING_CAP) {
                u->rx_tail = (u->rx_tail + 1u) % TNP_USB_RX_RING_CAP;
                u->rx_count--;
            }
            tnp_usb_rx_item_t *it = &u->rx_ring[u->rx_head];
            it->len = (uint16_t)len;
            memcpy(it->data, data, len);
            u->rx_head = (u->rx_head + 1u) % TNP_USB_RX_RING_CAP;
            u->rx_count++;
        }
        return;
    }
    if (ep != TNP_EP_USB && u->prev_ep_cb) {
        u->prev_ep_cb(ep, data, len, u->prev_ep_ctx);
    }
}

static bool rx_ring_pop_seq(tnp_usb_t *u, uint16_t want_seq, uint32_t *words_out,
                            size_t max_words, int *nwords_out) {
    for (size_t i = 0; i < u->rx_count; i++) {
        size_t idx = (u->rx_tail + i) % TNP_USB_RX_RING_CAP;
        tnp_usb_rx_item_t *it = &u->rx_ring[idx];
        uint16_t seq = 0;
        if (tnp_isp_unpack_read_rsp(it->data, it->len, NULL, &seq, NULL, 0) >= 0 &&
            seq == want_seq) {
            int nw = tnp_isp_unpack_read_rsp(it->data, it->len, NULL, NULL, words_out, max_words);
            /* Compact ring entry */
            for (size_t j = i; j + 1u < u->rx_count; j++) {
                size_t dst = (u->rx_tail + j) % TNP_USB_RX_RING_CAP;
                size_t src = (u->rx_tail + j + 1u) % TNP_USB_RX_RING_CAP;
                u->rx_ring[dst] = u->rx_ring[src];
            }
            u->rx_head = (u->rx_head + TNP_USB_RX_RING_CAP - 1u) % TNP_USB_RX_RING_CAP;
            u->rx_count--;
            if (nwords_out) {
                *nwords_out = nw;
            }
            return true;
        }
    }
    return false;
}

static int isp_write_words(tnp_usb_t *u, uint32_t byte_addr, const uint32_t *words,
                           size_t nwords, int timeout_ms) {
    uint8_t pkt[TNP_MAX_UDP_PAYLOAD];
    int n = tnp_isp_pack_write(pkt, sizeof(pkt), byte_addr, words, nwords);
    if (n < 0) {
        return -1;
    }
    return tnp_session_ep_send(u->session, TNP_EP_USB, pkt, (size_t)n, timeout_ms);
}

static int isp_write32(tnp_usb_t *u, uint32_t byte_addr, uint32_t val, int timeout_ms) {
    return isp_write_words(u, byte_addr, &val, 1u, timeout_ms);
}

static int isp_read_words(tnp_usb_t *u, uint32_t byte_addr, uint32_t *words,
                          size_t nwords, int timeout_ms) {
    if (!words || nwords == 0u || nwords > 15u) {
        return -1;
    }
    uint16_t seq = ++u->isp_seq;
    if (seq == 0u) {
        seq = ++u->isp_seq;
    }
    uint8_t req[6];
    int rlen = tnp_isp_pack_read_req(req, sizeof(req), byte_addr, seq, nwords * 4u);
    if (rlen < 0) {
        return -1;
    }
    if (tnp_session_ep_send(u->session, TNP_EP_USB, req, (size_t)rlen, timeout_ms) < 0) {
        return -1;
    }
    uint64_t deadline = tnp_monotonic_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 500);
    while (tnp_monotonic_ms() < deadline) {
        int got = 0;
        if (rx_ring_pop_seq(u, seq, words, nwords, &got)) {
            return (got >= (int)nwords) ? 0 : -1;
        }
        uint64_t now = tnp_monotonic_ms();
        if (now >= deadline) {
            break;
        }
        int wait_ms = (int)((deadline - now) > 20u ? 20u : (deadline - now));
        if (tnp_session_poll(u->session, wait_ms) < 0) {
            return -1;
        }
    }
    int got = 0;
    if (rx_ring_pop_seq(u, seq, words, nwords, &got)) {
        return (got >= (int)nwords) ? 0 : -1;
    }
    errno = ETIMEDOUT;
    return -1;
}

static int isp_read32(tnp_usb_t *u, uint32_t byte_addr, uint32_t *val, int timeout_ms) {
    return isp_read_words(u, byte_addr, val, 1u, timeout_ms);
}

static int isp_write_payload(tnp_usb_t *u, uint32_t byte_addr, const uint8_t *data,
                             size_t len, int timeout_ms) {
    size_t off = 0u;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 256u) {
            chunk = 256u;
        }
        size_t nwords = (chunk + 3u) / 4u;
        uint32_t words[64];
        for (size_t i = 0u; i < nwords; i++) {
            size_t o = off + i * 4u;
            uint32_t b0 = (o + 0u < len) ? data[o + 0u] : 0u;
            uint32_t b1 = (o + 1u < len) ? data[o + 1u] : 0u;
            uint32_t b2 = (o + 2u < len) ? data[o + 2u] : 0u;
            uint32_t b3 = (o + 3u < len) ? data[o + 3u] : 0u;
            words[i] = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        }
        if (isp_write_words(u, byte_addr + (uint32_t)off, words, nwords, timeout_ms) < 0) {
            return -1;
        }
        off += chunk;
    }
    return 0;
}

static int isp_read_payload(tnp_usb_t *u, uint32_t byte_addr, uint8_t *data,
                            size_t len, int timeout_ms) {
    size_t off = 0u;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 60u) {
            chunk = 60u;
        }
        size_t nw = (chunk + 3u) / 4u;
        uint32_t words[15];
        if (isp_read_words(u, byte_addr + (uint32_t)off, words, nw, timeout_ms) < 0) {
            return -1;
        }
        for (size_t i = 0; i < chunk; i++) {
            data[off + i] = (uint8_t)((words[i / 4u] >> ((i % 4u) * 8u)) & 0xFFu);
        }
        off += chunk;
    }
    return 0;
}

/* --- ATL synchronous transfer helper --- */

static tnp_usb_xfer_status_t isp_atl_xfer_ex(tnp_usb_t *u, const tnp_isp_ptd_cfg_t *cfg,
                                             const uint8_t *tx, uint8_t *rx, size_t len,
                                             size_t *xfer_out, uint8_t *next_toggle_out,
                                             int timeout_ms) {
    if (len > 0u && tx && cfg->token != ISP_TOKEN_IN) {
        if (isp_write_payload(u, cfg->payload_addr, tx, len, timeout_ms) < 0) {
            return TNP_USB_XFER_IOERR;
        }
    }

    uint32_t dw[8];
    tnp_isp_build_ptd(cfg, dw);
    /* Write dw[7]..dw[1] first, then dw[0] (with V=1) last to trigger execution */
    if (isp_write_words(u, ISP_ATL_PTD_BASE + 4u, dw + 1, 7u, timeout_ms) < 0) {
        return TNP_USB_XFER_IOERR;
    }
    if (isp_write32(u, ISP_ATL_PTD_BASE, dw[0], timeout_ms) < 0) {
        return TNP_USB_XFER_IOERR;
    }
    if (isp_write32(u, ISP_REG_ATL_PTD_LAST, 0x80000000u, timeout_ms) < 0) {
        return TNP_USB_XFER_IOERR;
    }
    if (isp_write32(u, ISP_REG_BUFFER_STATUS,
                    (u->int_skipmap != 0xFFFFFFFFu) ? 0x00000003u : 0x00000001u,
                    timeout_ms) < 0) {
        return TNP_USB_XFER_IOERR;
    }
    if (isp_write32(u, ISP_REG_ATL_PTD_SKIPMAP, 0xFFFFFFFEu, timeout_ms) < 0) {
        return TNP_USB_XFER_IOERR;
    }

    uint64_t deadline = tnp_monotonic_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 500);
    bool done = false;
    while (tnp_monotonic_ms() < deadline) {
        uint32_t dm = 0;
        if (isp_read32(u, ISP_REG_ATL_PTD_DONEMAP, &dm, 200) < 0) {
            return TNP_USB_XFER_IOERR;
        }
        if (dm & 1u) {
            done = true;
            break;
        }
        usb_sleep_ms(2u);
    }

    (void)isp_write32(u, ISP_REG_ATL_PTD_SKIPMAP, 0xFFFFFFFFu, timeout_ms);
    if (!done) {
        errno = ETIMEDOUT;
        return TNP_USB_XFER_TIMEOUT;
    }

    uint32_t dw3 = 0;
    if (isp_read32(u, ISP_ATL_PTD_BASE + 12u, &dw3, timeout_ms) < 0) {
        return TNP_USB_XFER_IOERR;
    }
    tnp_usb_xfer_status_t st = tnp_usb_ptd_decode_status(dw3, next_toggle_out);
    if (st != TNP_USB_XFER_OK) {
        errno = (st == TNP_USB_XFER_TIMEOUT) ? ETIMEDOUT : EIO;
        return st;
    }

    size_t got = (cfg->speed != TNP_USB_SPEED_HS) ? (size_t)(dw3 & 0x7FFu) : (size_t)(dw3 & 0x7FFFu);
    if (got > len) {
        got = len;
    }
    if (got > 0u && rx && cfg->token == ISP_TOKEN_IN) {
        if (isp_read_payload(u, cfg->payload_addr, rx, got, timeout_ms) < 0) {
            return TNP_USB_XFER_IOERR;
        }
    }
    if (xfer_out) {
        *xfer_out = got;
    }
    return TNP_USB_XFER_OK;
}

static int isp_atl_xfer(tnp_usb_t *u, const tnp_isp_ptd_cfg_t *cfg,
                        const uint8_t *tx, uint8_t *rx, size_t len,
                        size_t *xfer_out, int timeout_ms) {
    return (isp_atl_xfer_ex(u, cfg, tx, rx, len, xfer_out, NULL, timeout_ms) == TNP_USB_XFER_OK)
               ? 0
               : -1;
}

static int usb_ctrl_xfer(tnp_usb_t *u, uint8_t dev_addr, tnp_usb_speed_t speed,
                         uint8_t tt_hub, uint8_t tt_port, uint16_t max_pkt,
                         uint8_t bmRequestType, uint8_t bRequest,
                         uint16_t wValue, uint16_t wIndex,
                         uint8_t *data, uint16_t wLength,
                         size_t *actual_out, int timeout_ms) {
    uint8_t setup[8] = {
        bmRequestType,
        bRequest,
        (uint8_t)(wValue & 0xFFu),
        (uint8_t)((wValue >> 8) & 0xFFu),
        (uint8_t)(wIndex & 0xFFu),
        (uint8_t)((wIndex >> 8) & 0xFFu),
        (uint8_t)(wLength & 0xFFu),
        (uint8_t)((wLength >> 8) & 0xFFu),
    };

    tnp_isp_ptd_cfg_t ptd = {
        .dev_addr     = dev_addr,
        .ep           = 0u,
        .ep_type      = ISP_EP_TYPE_CTRL,
        .token        = ISP_TOKEN_SETUP,
        .toggle       = 0u,
        .tt_hub_addr  = tt_hub,
        .tt_port      = tt_port,
        .max_packet   = max_pkt ? max_pkt : 8u,
        .nr_bytes     = 8u,
        .payload_addr = ISP_ATL_SLOT_0_PAYLOAD,
        .speed        = speed,
    };

    if (isp_atl_xfer(u, &ptd, setup, NULL, 8u, NULL, timeout_ms) < 0) {
        return -1;
    }

    bool is_in = (bmRequestType & 0x80u) != 0u;
    size_t total = 0u;
    uint8_t toggle = 1u;

    if (wLength > 0u && data) {
        size_t off = 0u;
        while (off < wLength) {
            size_t chunk = (size_t)wLength - off;
            if (chunk > ptd.max_packet) {
                chunk = ptd.max_packet;
            }
            ptd.token = is_in ? ISP_TOKEN_IN : ISP_TOKEN_OUT;
            ptd.toggle = toggle;
            ptd.nr_bytes = (uint16_t)chunk;
            size_t got = 0u;
            if (isp_atl_xfer(u, &ptd, is_in ? NULL : (data + off),
                             is_in ? (data + off) : NULL, chunk, &got, timeout_ms) < 0) {
                return -1;
            }
            toggle ^= 1u;
            off += got;
            total += got;
            if (is_in && got < chunk) {
                break; /* short packet terminates IN data stage */
            }
        }
    }

    /* Status stage: opposite direction, DATA1, 0 bytes */
    ptd.token = (wLength > 0u && is_in) ? ISP_TOKEN_OUT : ISP_TOKEN_IN;
    ptd.toggle = 1u;
    ptd.nr_bytes = 0u;
    if (isp_atl_xfer(u, &ptd, NULL, NULL, 0u, NULL, timeout_ms) < 0) {
        return -1;
    }

    if (actual_out) {
        *actual_out = total;
    }
    return 0;
}

static void compute_child_tt(const tnp_usb_hub_t *parent, uint8_t port,
                             tnp_usb_speed_t child_speed,
                             uint8_t *tt_hub_out, uint8_t *tt_port_out) {
    if (child_speed == TNP_USB_SPEED_HS) {
        *tt_hub_out = 0u;
        *tt_port_out = 0u;
    } else if (parent->speed == TNP_USB_SPEED_HS) {
        *tt_hub_out = parent->dev_addr;
        *tt_port_out = port;
    } else {
        *tt_hub_out = parent->tt_hub_addr;
        *tt_port_out = parent->tt_port;
    }
}

static int program_int_slot(tnp_usb_t *u, size_t slot_idx, int timeout_ms) {
    tnp_usb_hid_slot_t *sl = &u->slots[slot_idx];
    uint8_t shift = (uint8_t)(slot_idx % 3u);
    tnp_isp_ptd_cfg_t ptd = {
        .dev_addr      = sl->dev_addr,
        .ep            = sl->ep_num,
        .ep_type       = ISP_EP_TYPE_INT,
        .token         = ISP_TOKEN_IN,
        .toggle        = sl->toggle,
        .tt_hub_addr   = sl->tt_hub_addr,
        .tt_port       = sl->tt_port,
        .max_packet    = sl->max_packet,
        .nr_bytes      = sl->max_packet,
        .payload_addr  = sl->payload_addr,
        .speed         = sl->speed,
        .uframe_period = 0x10u, /* 2 ms */
        .usa           = (uint8_t)(0x01u << shift),
        .uscs          = (uint8_t)(0x1Cu << shift),
    };
    uint32_t dw[8];
    tnp_isp_build_ptd(&ptd, dw);
    uint32_t base = ISP_INT_PTD_BASE + (uint32_t)slot_idx * 32u;
    if (isp_write_words(u, base + 4u, dw + 1, 7u, timeout_ms) < 0) {
        return -1;
    }
    return isp_write32(u, base, dw[0], timeout_ms);
}

static int update_int_maps(tnp_usb_t *u, int timeout_ms) {
    uint32_t last = 0u;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (u->slots[i].active) {
            last = (1u << i);
        }
    }
    if (last == 0u) {
        last = 1u;
    }
    if (isp_write32(u, ISP_REG_INT_PTD_LAST, last, timeout_ms) < 0) {
        return -1;
    }
    if (u->int_skipmap != 0xFFFFFFFFu) {
        (void)isp_write32(u, ISP_REG_BUFFER_STATUS, 0x00000002u, timeout_ms);
    }
    return isp_write32(u, ISP_REG_INT_PTD_SKIPMAP, u->int_skipmap, timeout_ms);
}

static bool disable_port_subtree_inner(tnp_usb_t *u, uint8_t hub_idx, uint8_t port) {
    bool changed = false;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (u->slots[i].active &&
            u->slots[i].hub_idx == hub_idx &&
            u->slots[i].hub_port == port) {
            u->slots[i].active = false;
            u->int_skipmap |= (1u << i);
            u->pending_int_donemap &= ~(1u << i);
            changed = true;
        }
    }
    for (size_t d = 0; d < TNP_USB_MAX_DEVS; d++) {
        if (u->devs[d].active &&
            u->devs[d].hub_idx == hub_idx &&
            u->devs[d].hub_port == port) {
            u->devs[d].active = false;
            u->devs[d].claimed_raw = false;
            changed = true;
        }
    }
    for (size_t h = 0; h < TNP_USB_MAX_HUBS; h++) {
        if (u->hubs[h].active &&
            u->hubs[h].parent_hub_idx == hub_idx &&
            u->hubs[h].parent_port == port) {
            for (uint8_t p = 1u; p <= u->hubs[h].nports; p++) {
                if (disable_port_subtree_inner(u, (uint8_t)h, p)) {
                    changed = true;
                }
            }
            u->hubs[h].active = false;
            u->hubs[h].port_present_mask = 0u;
            changed = true;
        }
    }
    return changed;
}

static void disable_port_subtree(tnp_usb_t *u, uint8_t hub_idx, uint8_t port, int timeout_ms) {
    if (disable_port_subtree_inner(u, hub_idx, port)) {
        (void)update_int_maps(u, timeout_ms);
        u->topology_seq++;
    }
}

static int alloc_hub_slot(tnp_usb_t *u) {
    for (size_t i = 0; i < TNP_USB_MAX_HUBS; i++) {
        if (!u->hubs[i].active) {
            return (int)i;
        }
    }
    return -1;
}

static int alloc_dev_slot(tnp_usb_t *u) {
    for (size_t i = 0; i < TNP_USB_MAX_DEVS; i++) {
        if (!u->devs[i].active) {
            return (int)i;
        }
    }
    return -1;
}

static tnp_usb_dev_t *find_dev_mut(tnp_usb_t *u, uint32_t dev_id) {
    if (!u || dev_id == 0u) return NULL;
    for (size_t i = 0; i < TNP_USB_MAX_DEVS; i++) {
        if (u->devs[i].active && u->devs[i].id == dev_id) {
            return &u->devs[i];
        }
    }
    return NULL;
}

static int alloc_int_slot(tnp_usb_t *u);

static int bind_boot_hid_slots(tnp_usb_t *u, tnp_usb_dev_t *dev, int timeout_ms) {
    typedef struct {
        tnp_hid_kind_t kind;
        uint8_t iface_num;
        uint8_t ep_num;
        uint16_t ep_max;
    } found_hid_t;
    found_hid_t found[4];
    size_t nfound = 0u;

    tnp_hid_kind_t cur_kind = TNP_HID_NONE;
    uint8_t cur_iface = 0u;
    for (size_t off = 0u; off + 2u <= dev->cfg_desc_len;) {
        uint8_t dlen = dev->cfg_desc[off];
        uint8_t dtype = dev->cfg_desc[off + 1u];
        if (dlen < 2u || off + dlen > dev->cfg_desc_len) break;
        if (dtype == USB_DESC_INTERFACE && dlen >= 9u) {
            uint8_t cls = dev->cfg_desc[off + 5u];
            uint8_t sub = dev->cfg_desc[off + 6u];
            uint8_t pro = dev->cfg_desc[off + 7u];
            cur_iface = dev->cfg_desc[off + 2u];
            if (cls == 3u && sub == 1u && pro == 1u) cur_kind = TNP_HID_KBD;
            else if (cls == 3u && sub == 1u && pro == 2u) cur_kind = TNP_HID_MOUSE;
            else cur_kind = TNP_HID_NONE;
        } else if (dtype == USB_DESC_ENDPOINT && dlen >= 7u && cur_kind != TNP_HID_NONE) {
            uint8_t ep_addr = dev->cfg_desc[off + 2u];
            uint8_t bm_attr = dev->cfg_desc[off + 3u];
            uint16_t ep_mps = (uint16_t)dev->cfg_desc[off + 4u] |
                              ((uint16_t)dev->cfg_desc[off + 5u] << 8);
            if ((ep_addr & 0x80u) && ((bm_attr & 3u) == 3u) && nfound < 4u) {
                found[nfound++] = (found_hid_t){
                    .kind      = cur_kind,
                    .iface_num = cur_iface,
                    .ep_num    = (uint8_t)(ep_addr & 0x0Fu),
                    .ep_max    = (ep_mps > 0u && ep_mps <= 64u) ? ep_mps : 8u,
                };
                cur_kind = TNP_HID_NONE;
            }
        }
        off += dlen;
    }
    if (nfound == 0u) return 0;

    if (dev->cur_config == 0u) {
        uint8_t cfg_val = (dev->cfg_desc_len >= 6u) ? dev->cfg_desc[5] : 1u;
        if (usb_ctrl_xfer(u, dev->dev_addr, dev->speed, dev->tt_hub_addr, dev->tt_port,
                          dev->ep0_max_packet, 0x00u, USB_REQ_SET_CONFIG, cfg_val, 0u,
                          NULL, 0u, NULL, timeout_ms) < 0) {
            return -1;
        }
        dev->cur_config = cfg_val;
    }

    for (size_t i = 0; i < nfound; i++) {
        if (usb_ctrl_xfer(u, dev->dev_addr, dev->speed, dev->tt_hub_addr, dev->tt_port,
                          dev->ep0_max_packet, 0x21u, HID_REQ_SET_PROTOCOL, 0u, found[i].iface_num,
                          NULL, 0u, NULL, timeout_ms) < 0) {
            usb_sleep_ms(5u);
            (void)usb_ctrl_xfer(u, dev->dev_addr, dev->speed, dev->tt_hub_addr, dev->tt_port,
                                dev->ep0_max_packet, 0x21u, HID_REQ_SET_PROTOCOL, 0u, found[i].iface_num,
                                NULL, 0u, NULL, timeout_ms);
        }
        (void)usb_ctrl_xfer(u, dev->dev_addr, dev->speed, dev->tt_hub_addr, dev->tt_port,
                            dev->ep0_max_packet, 0x21u, HID_REQ_SET_IDLE, 0u, found[i].iface_num,
                            NULL, 0u, NULL, timeout_ms);
    }

    int added = 0;
    for (size_t i = 0; i < nfound; i++) {
        int slot_idx = alloc_int_slot(u);
        if (slot_idx < 0) break;
        tnp_usb_hid_slot_t *sl = &u->slots[slot_idx];
        memset(sl, 0, sizeof(*sl));
        sl->active         = true;
        sl->is_raw         = false;
        sl->dev_id         = dev->id;
        sl->kind           = found[i].kind;
        sl->hub_idx        = dev->hub_idx;
        sl->hub_port       = dev->hub_port;
        sl->tt_hub_addr    = dev->tt_hub_addr;
        sl->tt_port        = dev->tt_port;
        sl->dev_addr       = dev->dev_addr;
        sl->iface_num      = found[i].iface_num;
        sl->ep_num         = found[i].ep_num;
        sl->toggle         = 0u;
        sl->max_packet     = found[i].ep_max;
        sl->ep0_max_packet = dev->ep0_max_packet;
        sl->vid            = dev->vid;
        sl->pid            = dev->pid;
        sl->payload_addr   = (uint16_t)(ISP_INT_PAYLOAD_BASE + (uint32_t)slot_idx * ISP_INT_PAYLOAD_STRIDE);
        sl->speed          = dev->speed;
        if (program_int_slot(u, (size_t)slot_idx, timeout_ms) == 0) {
            u->int_skipmap &= ~(1u << slot_idx);
            added++;
        } else {
            sl->active = false;
        }
    }
    if (added > 0) {
        (void)update_int_maps(u, timeout_ms);
    }
    return added;
}

static int alloc_int_slot(tnp_usb_t *u) {
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (!u->slots[i].active) {
            return (int)i;
        }
    }
    return -1;
}

static int enumerate_device_on_port(tnp_usb_t *u, uint8_t hub_idx, uint8_t port,
                                    tnp_usb_speed_t speed, int timeout_ms) {
    if (hub_idx >= TNP_USB_MAX_HUBS || !u->hubs[hub_idx].active) {
        return -1;
    }
    uint8_t tt_hub = 0u;
    uint8_t tt_port = 0u;
    compute_child_tt(&u->hubs[hub_idx], port, speed, &tt_hub, &tt_port);

    uint8_t dev_desc[18] = { 0 };
    uint16_t max_pkt = (speed == TNP_USB_SPEED_LS) ? 8u : 64u;
    size_t got = 0u;

    if (usb_ctrl_xfer(u, 0u, speed, tt_hub, tt_port, max_pkt,
                      0x80u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_DEVICE << 8), 0u,
                      dev_desc, 8u, &got, timeout_ms) < 0 || got < 8u) {
        return -1;
    }
    if (dev_desc[7] >= 8u && dev_desc[7] <= 64u) {
        max_pkt = dev_desc[7];
    }

    uint8_t addr = u->next_addr++;
    if (u->next_addr > 63u) {
        u->next_addr = 2u;
    }
    if (usb_ctrl_xfer(u, 0u, speed, tt_hub, tt_port, max_pkt,
                      0x00u, USB_REQ_SET_ADDRESS, addr, 0u,
                      NULL, 0u, NULL, timeout_ms) < 0) {
        return -1;
    }
    usb_sleep_ms(10u);

    if (usb_ctrl_xfer(u, addr, speed, tt_hub, tt_port, max_pkt,
                      0x80u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_DEVICE << 8), 0u,
                      dev_desc, 18u, &got, timeout_ms) < 0 || got < 18u) {
        return -1;
    }

    uint16_t vid = (uint16_t)dev_desc[8] | ((uint16_t)dev_desc[9] << 8);
    uint16_t pid = (uint16_t)dev_desc[10] | ((uint16_t)dev_desc[11] << 8);
    uint8_t dev_class = dev_desc[4];
    uint8_t dev_proto = dev_desc[6];

    if (dev_class == 0x09u) {
        uint8_t cfg_hdr[9] = { 0 };
        uint8_t cfg_val = 1u;
        if (usb_ctrl_xfer(u, addr, speed, tt_hub, tt_port, max_pkt,
                          0x80u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_CONFIG << 8), 0u,
                          cfg_hdr, 9u, &got, timeout_ms) == 0 && got >= 6u && cfg_hdr[5] != 0u) {
            cfg_val = cfg_hdr[5];
        }
        if (usb_ctrl_xfer(u, addr, speed, tt_hub, tt_port, max_pkt,
                          0x00u, USB_REQ_SET_CONFIG, cfg_val, 0u,
                          NULL, 0u, NULL, timeout_ms) < 0) {
            return -1;
        }
        if (dev_proto == 0x02u) {
            /* Enable Multi-TT mode (altsetting 1) on USB 2.0 MTT hubs (e.g. SMSC USB2513) */
            (void)usb_ctrl_xfer(u, addr, speed, tt_hub, tt_port, max_pkt,
                                0x01u, 0x0Bu /* SET_INTERFACE */, 1u, 0u,
                                NULL, 0u, NULL, timeout_ms);
        }
        uint8_t hub_desc[9] = { 0 };
        if (usb_ctrl_xfer(u, addr, speed, tt_hub, tt_port, max_pkt,
                          0xA0u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_HUB << 8), 0u,
                          hub_desc, 9u, &got, timeout_ms) < 0 || got < 3u) {
            return -1;
        }
        int new_idx = alloc_hub_slot(u);
        if (new_idx < 0) {
            return 0;
        }
        uint8_t np = hub_desc[2];
        if (np < 1u) np = 1u;
        if (np > TNP_USB_MAX_HUB_PORT) np = TNP_USB_MAX_HUB_PORT;

        tnp_usb_hub_t *nh = &u->hubs[new_idx];
        memset(nh, 0, sizeof(*nh));
        nh->active            = true;
        nh->dev_addr          = addr;
        nh->parent_hub_idx    = hub_idx;
        nh->parent_port       = port;
        nh->speed             = speed;
        nh->tt_hub_addr       = tt_hub;
        nh->tt_port           = tt_port;
        nh->ep0_max_packet    = max_pkt;
        nh->vid               = vid;
        nh->pid               = pid;
        nh->nports            = np;
        nh->port_present_mask = 0u;

        for (uint8_t p = 1u; p <= np; p++) {
            (void)usb_ctrl_xfer(u, addr, speed, tt_hub, tt_port, max_pkt,
                                0x23u, USB_REQ_SET_FEATURE, USB_PORT_FEAT_POWER, p,
                                NULL, 0u, NULL, timeout_ms);
        }
        usb_sleep_ms(150u);
        u->topology_seq++;
        return 1;
    }

    uint8_t cfg_hdr[9] = { 0 };
    if (usb_ctrl_xfer(u, addr, speed, tt_hub, tt_port, max_pkt,
                      0x80u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_CONFIG << 8), 0u,
                      cfg_hdr, 9u, &got, timeout_ms) < 0 || got < 9u) {
        return -1;
    }
    uint16_t total_len = (uint16_t)cfg_hdr[2] | ((uint16_t)cfg_hdr[3] << 8);
    if (total_len > TNP_USB_MAX_CFG_DESC) {
        total_len = TNP_USB_MAX_CFG_DESC;
    }
    uint8_t cfg_buf[TNP_USB_MAX_CFG_DESC];
    memset(cfg_buf, 0, sizeof(cfg_buf));
    if (usb_ctrl_xfer(u, addr, speed, tt_hub, tt_port, max_pkt,
                      0x80u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_CONFIG << 8), 0u,
                      cfg_buf, total_len, &got, timeout_ms) < 0 || got < 9u) {
        return -1;
    }

    int dev_idx = alloc_dev_slot(u);
    if (dev_idx < 0) {
        return 0;
    }
    tnp_usb_dev_t *dev = &u->devs[dev_idx];
    memset(dev, 0, sizeof(*dev));
    if (++u->next_dev_id == 0u) u->next_dev_id = 1u;
    dev->active         = true;
    dev->id             = u->next_dev_id;
    dev->hub_idx        = hub_idx;
    dev->hub_port       = port;
    dev->tt_hub_addr    = tt_hub;
    dev->tt_port        = tt_port;
    dev->dev_addr       = addr;
    dev->speed          = speed;
    dev->ep0_max_packet = max_pkt;
    dev->vid            = vid;
    dev->pid            = pid;
    dev->dev_class      = dev_desc[4];
    dev->dev_subclass   = dev_desc[5];
    dev->dev_proto      = dev_desc[6];
    dev->bcd_device     = (uint16_t)dev_desc[12] | ((uint16_t)dev_desc[13] << 8);
    dev->num_configs    = dev_desc[17];
    dev->cur_config     = 0u;
    memcpy(dev->dev_desc, dev_desc, 18u);
    memcpy(dev->cfg_desc, cfg_buf, got);
    dev->cfg_desc_len   = (uint16_t)got;

    bool boot_hid = false;
    dev->num_eps = (uint8_t)tnp_usb_parse_config_desc(dev->cfg_desc, dev->cfg_desc_len,
                                                      dev->eps, TNP_USB_MAX_EPS, &boot_hid);
    dev->is_boot_hid = boot_hid;
    u->topology_seq++;

    if (boot_hid && !u->disable_auto_hid) {
        (void)bind_boot_hid_slots(u, dev, timeout_ms);
    }
    return 1;
}

static int scan_single_hub(tnp_usb_t *u, uint8_t hub_idx, int timeout_ms) {
    if (hub_idx >= TNP_USB_MAX_HUBS || !u->hubs[hub_idx].active) {
        return 0;
    }
    int scan_timeout = (timeout_ms > 0 && timeout_ms < 500) ? timeout_ms : 500;
    tnp_usb_hub_t *h = &u->hubs[hub_idx];
    uint16_t mps = h->ep0_max_packet ? h->ep0_max_packet : 64u;
    int changes = 0;

    for (uint8_t port = 1u; port <= h->nports; port++) {
        uint8_t st[4] = { 0 };
        size_t got = 0u;
        if (usb_ctrl_xfer(u, h->dev_addr, h->speed, h->tt_hub_addr, h->tt_port, mps,
                          0xA3u, USB_REQ_GET_STATUS, 0u, port,
                          st, 4u, &got, scan_timeout) < 0 || got < 4u) {
            continue;
        }
        uint16_t status = (uint16_t)st[0] | ((uint16_t)st[1] << 8);
        uint16_t change = (uint16_t)st[2] | ((uint16_t)st[3] << 8);
        bool connected = (status & 0x0001u) != 0u;
        bool was_present = (h->port_present_mask & (1u << port)) != 0u;

        if (!connected) {
            if (was_present) {
                disable_port_subtree(u, hub_idx, port, scan_timeout);
                h->port_present_mask &= ~(1u << port);
                changes++;
            }
            if (change & 0x0001u) {
                (void)usb_ctrl_xfer(u, h->dev_addr, h->speed, h->tt_hub_addr, h->tt_port, mps,
                                    0x23u, USB_REQ_CLEAR_FEATURE, USB_PORT_FEAT_C_CONN, port,
                                    NULL, 0u, NULL, scan_timeout);
            }
            continue;
        }

        if (was_present && !(change & 0x0001u)) {
            continue;
        }

        disable_port_subtree(u, hub_idx, port, scan_timeout);
        (void)usb_ctrl_xfer(u, h->dev_addr, h->speed, h->tt_hub_addr, h->tt_port, mps,
                            0x23u, USB_REQ_CLEAR_FEATURE, USB_PORT_FEAT_C_CONN, port,
                            NULL, 0u, NULL, scan_timeout);
        if (usb_ctrl_xfer(u, h->dev_addr, h->speed, h->tt_hub_addr, h->tt_port, mps,
                          0x23u, USB_REQ_SET_FEATURE, USB_PORT_FEAT_RESET, port,
                          NULL, 0u, NULL, scan_timeout) < 0) {
            continue;
        }
        usb_sleep_ms(60u);
        (void)usb_ctrl_xfer(u, h->dev_addr, h->speed, h->tt_hub_addr, h->tt_port, mps,
                            0x23u, USB_REQ_CLEAR_FEATURE, USB_PORT_FEAT_C_RESET, port,
                            NULL, 0u, NULL, scan_timeout);
        usb_sleep_ms(25u);

        if (usb_ctrl_xfer(u, h->dev_addr, h->speed, h->tt_hub_addr, h->tt_port, mps,
                          0xA3u, USB_REQ_GET_STATUS, 0u, port,
                          st, 4u, &got, scan_timeout) < 0 || got < 4u) {
            continue;
        }
        status = (uint16_t)st[0] | ((uint16_t)st[1] << 8);
        if (!(status & 0x0001u)) {
            continue;
        }
        tnp_usb_speed_t speed = (status & 0x0200u) ? TNP_USB_SPEED_LS :
                                ((status & 0x0400u) ? TNP_USB_SPEED_HS : TNP_USB_SPEED_FS);
        if (enumerate_device_on_port(u, hub_idx, port, speed, scan_timeout) >= 0) {
            h->port_present_mask |= (1u << port);
            changes++;
        }
    }
    return changes;
}

int tnp_usb_scan_hub_ports(tnp_usb_t *u, int timeout_ms) {
    if (!u || !u->initialized || !u->hub_found) {
        return 0;
    }
    int changes = 0;
    uint32_t scanned = 0u;
    bool progressed = true;
    while (progressed) {
        progressed = false;
        for (size_t h = 0u; h < TNP_USB_MAX_HUBS; h++) {
            if (u->hubs[h].active && !(scanned & (1u << h))) {
                scanned |= (1u << h);
                progressed = true;
                changes += scan_single_hub(u, (uint8_t)h, timeout_ms);
            }
        }
    }
    u->port_present_mask = u->hubs[0].port_present_mask;
    u->last_scan_ms = tnp_monotonic_ms();
    return changes;
}

int tnp_usb_init_g1(tnp_usb_t *u, tnp_session_t *s, int timeout_ms) {
    if (!u || !s || !s->connected) {
        return -1;
    }
    memset(u, 0, sizeof(*u));
    u->session = s;
    u->int_skipmap = 0xFFFFFFFFu;
    u->next_addr = 2u;

    /* STRICT BOARD GUARD: EP4 ISP1760 commands wedge stock G2! */
    uint32_t board_id = 0u;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    if (board_id != TNP_BOARD_G1) {
        errno = ENOTSUP;
        return -1;
    }

    /* Install EP4 RX hook while preserving any prior callback */
    u->prev_ep_cb = s->on_ep_msg;
    u->prev_ep_ctx = s->ep_ctx;
    tnp_session_set_ep_cb(s, on_ep_rx, u);

    /* Toggle ONLY bit 0 of mem[0x00F0] to reset ISP1760 (NEVER touch bit 8!) */
    if (tnp_session_mem_write(s, TNP_MEM_RESET, 0u, timeout_ms) < 0 ||
        tnp_session_mem_write(s, TNP_MEM_RESET, 1u, timeout_ms) < 0) {
        return -1;
    }
    usb_sleep_ms(50u);

    /* usbInit() sequence matching series1/progfpga */
    static const struct { uint32_t reg; uint32_t val; } pre_seq[] = {
        { ISP_REG_HW_MODE_CTRL,    0x00000000u },
        { ISP_REG_ISO_PTD_SKIPMAP, 0xFFFFFFFFu },
        { ISP_REG_INT_PTD_SKIPMAP, 0xFFFFFFFFu },
        { ISP_REG_ATL_PTD_SKIPMAP, 0xFFFFFFFFu },
        { ISP_REG_ISO_PTD_DONEMAP, 0x00000000u },
        { ISP_REG_INT_PTD_DONEMAP, 0x00000000u },
        { ISP_REG_ATL_PTD_DONEMAP, 0x00000000u },
        { ISP_REG_SW_RESET,        0x00000001u },
        { ISP_REG_SW_RESET,        0x00000002u },
        { ISP_REG_HW_MODE_CTRL,    0x00008000u },
        { ISP_REG_USBCMD,          0x00000002u },
    };
    for (size_t i = 0; i < sizeof(pre_seq) / sizeof(pre_seq[0]); i++) {
        if (isp_write32(u, pre_seq[i].reg, pre_seq[i].val, timeout_ms) < 0) {
            return -1;
        }
    }
    usb_sleep_ms(20u);

    static const struct { uint32_t reg; uint32_t val; } post_seq[] = {
        { ISP_REG_INTERRUPT_EN,    0x00000000u },
        { ISP_REG_INTERRUPT,       0x00000000u },
        { ISP_REG_INT_IRQ_MASK_OR, 0x00000000u },
        { ISP_REG_INT_IRQ_MASK_AND,0x00000000u },
        { ISP_REG_ATL_IRQ_MASK_OR, 0x00000000u },
        { ISP_REG_ATL_IRQ_MASK_AND,0x00000000u },
        { ISP_REG_ISO_IRQ_MASK_OR, 0xFFFFFFFFu },
        { ISP_REG_ISO_IRQ_MASK_AND,0x00000000u },
        { ISP_REG_USBCMD,          0x00000001u },
        { ISP_REG_CONFIGFLAG,      0x00000001u },
        { ISP_REG_ISO_PTD_LAST,    0x00000001u },
        { ISP_REG_INT_PTD_LAST,    0x80000000u },
        { ISP_REG_ATL_PTD_LAST,    0x80000000u },
        { ISP_REG_PORTSC1,         0x00001000u },
        { ISP_REG_PORT1_CTRL,      0x00800018u },
    };
    for (size_t i = 0; i < sizeof(post_seq) / sizeof(post_seq[0]); i++) {
        if (isp_write32(u, post_seq[i].reg, post_seq[i].val, timeout_ms) < 0) {
            return -1;
        }
    }
    usb_sleep_ms(50u);

    if (isp_read32(u, ISP_REG_CHIP_ID, &u->chip_id, timeout_ms) < 0) {
        return -1;
    }
    if (u->chip_id != ISP_EXPECTED_CHIP_ID) {
        errno = ENODEV;
        return -1;
    }

    u->initialized = true;
    if (isp_read32(u, ISP_REG_PORTSC1, &u->portsc1, timeout_ms) < 0) {
        return 0;
    }

    if (u->portsc1 & 0x00000001u) {
        /* 50 ms Root Port 1 Reset */
        (void)isp_write32(u, ISP_REG_PORTSC1, (u->portsc1 & ~0x4u) | 0x100u, timeout_ms);
        usb_sleep_ms(50u);
        (void)isp_write32(u, ISP_REG_PORTSC1, u->portsc1 & ~0x104u, timeout_ms);
        usb_sleep_ms(30u);
        (void)isp_read32(u, ISP_REG_PORTSC1, &u->portsc1, timeout_ms);

        if (u->portsc1 & 0x00000004u) {
            uint8_t dev_desc[18] = { 0 };
            size_t got = 0u;
            if (usb_ctrl_xfer(u, 0u, TNP_USB_SPEED_HS, 0u, 0u, 64u,
                              0x80u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_DEVICE << 8), 0u,
                              dev_desc, 8u, &got, timeout_ms) == 0 && got >= 8u) {
                uint16_t mps = (dev_desc[7] >= 8u && dev_desc[7] <= 64u) ? dev_desc[7] : 64u;
                if (usb_ctrl_xfer(u, 0u, TNP_USB_SPEED_HS, 0u, 0u, mps,
                                  0x00u, USB_REQ_SET_ADDRESS, 1u, 0u,
                                  NULL, 0u, NULL, timeout_ms) == 0) {
                    usb_sleep_ms(10u);
                    if (usb_ctrl_xfer(u, 1u, TNP_USB_SPEED_HS, 0u, 0u, mps,
                                      0x80u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_DEVICE << 8), 0u,
                                      dev_desc, 18u, &got, timeout_ms) == 0 && got >= 18u) {
                        u->hub_addr = 1u;
                        u->hub_vid = (uint16_t)dev_desc[8] | ((uint16_t)dev_desc[9] << 8);
                        u->hub_pid = (uint16_t)dev_desc[10] | ((uint16_t)dev_desc[11] << 8);
                        if (dev_desc[4] == 0x09u) {
                            uint8_t cfg[9] = { 0 };
                            (void)usb_ctrl_xfer(u, 1u, TNP_USB_SPEED_HS, 0u, 0u, mps,
                                                0x80u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_CONFIG << 8), 0u,
                                                cfg, 9u, &got, timeout_ms);
                            (void)usb_ctrl_xfer(u, 1u, TNP_USB_SPEED_HS, 0u, 0u, mps,
                                                0x00u, USB_REQ_SET_CONFIG, 1u, 0u,
                                                NULL, 0u, NULL, timeout_ms);
                            uint8_t hub_desc[9] = { 0 };
                            if (usb_ctrl_xfer(u, 1u, TNP_USB_SPEED_HS, 0u, 0u, mps,
                                              0xA0u, USB_REQ_GET_DESCRIPTOR, (USB_DESC_HUB << 8), 0u,
                                              hub_desc, 9u, &got, timeout_ms) == 0 && got >= 3u) {
                                uint8_t np = hub_desc[2];
                                if (np < 1u) np = 1u;
                                if (np > TNP_USB_MAX_HUB_PORT) np = TNP_USB_MAX_HUB_PORT;
                                u->hub_nports = np;
                                u->hub_found = true;
                                u->hubs[0] = (tnp_usb_hub_t){
                                    .active            = true,
                                    .dev_addr          = 1u,
                                    .parent_hub_idx    = 0xFFu,
                                    .parent_port       = 0u,
                                    .speed             = TNP_USB_SPEED_HS,
                                    .tt_hub_addr       = 0u,
                                    .tt_port           = 0u,
                                    .ep0_max_packet    = mps,
                                    .vid               = u->hub_vid,
                                    .pid               = u->hub_pid,
                                    .nports            = np,
                                    .port_present_mask = 0u,
                                };
                                u->topology_seq++;
                                for (uint8_t p = 1u; p <= np; p++) {
                                    (void)usb_ctrl_xfer(u, 1u, TNP_USB_SPEED_HS, 0u, 0u, mps,
                                                        0x23u, USB_REQ_SET_FEATURE, USB_PORT_FEAT_POWER, p,
                                                        NULL, 0u, NULL, timeout_ms);
                                }
                                usb_sleep_ms(150u);
                                (void)tnp_usb_scan_hub_ports(u, timeout_ms);
                            }
                        }
                    }
                }
            }
        }
    }

    u->last_scan_ms = tnp_monotonic_ms();
    return 0;
}

int tnp_usb_poll_hid(tnp_usb_t *u, tnp_usb_input_cb_t cb, void *ctx, int timeout_ms) {
    if (!u || !u->initialized) {
        return 0;
    }

    bool any_active = false;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (u->slots[i].active && !u->slots[i].is_raw) {
            any_active = true;
            break;
        }
    }

    int events = 0;
    if (any_active) {
        uint32_t donemap = 0u;
        if (isp_read32(u, ISP_REG_INT_PTD_DONEMAP, &donemap, timeout_ms) < 0) {
            return -1;
        }
        u->pending_int_donemap |= donemap;
        bool rearm = false;
        for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
            tnp_usb_hid_slot_t *sl = &u->slots[i];
            if (!sl->active || sl->is_raw || !(u->pending_int_donemap & (1u << i))) {
                continue;
            }
            u->pending_int_donemap &= ~(1u << i);
            uint32_t dw3 = 0u;
            uint32_t base = ISP_INT_PTD_BASE + (uint32_t)i * 32u;
            if (isp_read32(u, base + 12u, &dw3, timeout_ms) < 0) {
                continue;
            }
            uint8_t next_toggle = (uint8_t)((dw3 >> 25) & 1u);
            uint32_t err_bits = (dw3 >> 28) & 0x7u;
            size_t xfer_len = (sl->speed != TNP_USB_SPEED_HS)
                                  ? (size_t)(dw3 & 0x7FFu)
                                  : (size_t)(dw3 & 0x7FFFu);

            if (err_bits == 0u) {
                sl->err_count = 0u;
                sl->toggle = next_toggle;
                if (xfer_len > 0u && xfer_len <= 64u) {
                    uint8_t rep[64] = { 0 };
                    if (isp_read_payload(u, sl->payload_addr, rep, xfer_len, timeout_ms) == 0) {
                        pano_input_ev_t evs[16];
                        size_t nev = 0u;
                        if (sl->kind == TNP_HID_KBD && xfer_len >= 8u) {
                            nev = tnp_hid_decode_kbd_report(sl->prev_kbd, rep, xfer_len, evs, 16u);
                        } else if (sl->kind == TNP_HID_MOUSE && xfer_len >= 3u) {
                            nev = tnp_hid_decode_mouse_report(&sl->prev_btn, rep, xfer_len, evs, 16u);
                        }
                        for (size_t k = 0; k < nev; k++) {
                            if (cb) {
                                cb(&evs[k], ctx);
                            }
                            events++;
                        }
                    }
                }
            } else {
                sl->err_count++;
                if (sl->err_count > 10u) {
                    uint8_t hidx = sl->hub_idx;
                    uint8_t port = sl->hub_port;
                    disable_port_subtree(u, hidx, port, timeout_ms);
                    if (hidx < TNP_USB_MAX_HUBS) {
                        u->hubs[hidx].port_present_mask &= ~(1u << port);
                    }
                    u->port_present_mask = u->hubs[0].port_present_mask;
                    continue;
                }
            }

            (void)program_int_slot(u, i, timeout_ms);
            rearm = true;
        }
        if (rearm) {
            (void)update_int_maps(u, timeout_ms);
        }
    }

    uint64_t now = tnp_monotonic_ms();
    if (u->hub_found && (now - u->last_scan_ms) >= 1000u) {
        (void)tnp_usb_scan_hub_ports(u, timeout_ms);
    }

    return events;
}

int tnp_usb_set_kbd_leds(tnp_usb_t *u, uint8_t led_mask, int timeout_ms) {
    if (!u || !u->initialized) {
        return -1;
    }
    int rc = 0;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        tnp_usb_hid_slot_t *sl = &u->slots[i];
        if (!sl->active || sl->is_raw || sl->kind != TNP_HID_KBD) {
            continue;
        }
        uint8_t b = led_mask;
        if (usb_ctrl_xfer(u, sl->dev_addr, sl->speed, sl->tt_hub_addr, sl->tt_port,
                          sl->ep0_max_packet ? sl->ep0_max_packet : 8u,
                          0x21u, HID_REQ_SET_REPORT, 0x0200u, sl->iface_num,
                          &b, 1u, NULL, timeout_ms) < 0) {
            rc = -1;
        }
    }
    return rc;
}

void tnp_usb_shutdown(tnp_usb_t *u) {
    if (!u) {
        return;
    }
    if (u->initialized && u->session && u->session->connected) {
        (void)isp_write32(u, ISP_REG_INT_PTD_SKIPMAP, 0xFFFFFFFFu, 200);
        (void)isp_write32(u, ISP_REG_ATL_PTD_SKIPMAP, 0xFFFFFFFFu, 200);
        (void)isp_write32(u, ISP_REG_ISO_PTD_SKIPMAP, 0xFFFFFFFFu, 200);
    }
    if (u->session) {
        tnp_session_set_ep_cb(u->session, u->prev_ep_cb, u->prev_ep_ctx);
    }
    u->initialized = false;
}

/* --- General-purpose G1 ISP1760 USB host API --- */

void tnp_usb_set_auto_hid(tnp_usb_t *u, bool enable) {
    if (!u) return;
    u->disable_auto_hid = !enable;
}

const tnp_usb_dev_t *tnp_usb_find_dev(const tnp_usb_t *u, uint32_t dev_id) {
    return find_dev_mut((tnp_usb_t *)u, dev_id);
}

static tnp_usb_ep_info_t *find_dev_ep(tnp_usb_dev_t *dev, uint8_t ep_addr) {
    for (uint8_t i = 0u; i < dev->num_eps; i++) {
        if (dev->eps[i].ep_addr == ep_addr) {
            return &dev->eps[i];
        }
    }
    return NULL;
}

int tnp_usb_claim_raw(tnp_usb_t *u, uint32_t dev_id, int timeout_ms) {
    tnp_usb_dev_t *dev = find_dev_mut(u, dev_id);
    if (!dev) return -1;
    bool changed = false;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (u->slots[i].active && !u->slots[i].is_raw && u->slots[i].dev_id == dev_id) {
            u->slots[i].active = false;
            u->int_skipmap |= (1u << i);
            u->pending_int_donemap &= ~(1u << i);
            changed = true;
        }
    }
    if (changed) {
        (void)update_int_maps(u, timeout_ms);
    }
    dev->claimed_raw = true;
    return 0;
}

int tnp_usb_release_raw(tnp_usb_t *u, uint32_t dev_id, int timeout_ms) {
    tnp_usb_dev_t *dev = find_dev_mut(u, dev_id);
    if (!dev) return -1;
    bool changed = false;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (u->slots[i].active && u->slots[i].is_raw && u->slots[i].dev_id == dev_id) {
            u->slots[i].active = false;
            u->int_skipmap |= (1u << i);
            u->pending_int_donemap &= ~(1u << i);
            changed = true;
        }
    }
    if (changed) {
        (void)update_int_maps(u, timeout_ms);
    }
    dev->claimed_raw = false;
    if (dev->is_boot_hid && !u->disable_auto_hid) {
        (void)bind_boot_hid_slots(u, dev, timeout_ms);
    }
    return 0;
}

int tnp_usb_reset_dev(tnp_usb_t *u, uint32_t dev_id, int timeout_ms) {
    tnp_usb_dev_t *dev = find_dev_mut(u, dev_id);
    if (!dev || dev->hub_idx >= TNP_USB_MAX_HUBS || !u->hubs[dev->hub_idx].active) {
        return -1;
    }
    tnp_usb_hub_t *h = &u->hubs[dev->hub_idx];
    uint16_t hmps = h->ep0_max_packet ? h->ep0_max_packet : 64u;
    if (usb_ctrl_xfer(u, h->dev_addr, h->speed, h->tt_hub_addr, h->tt_port, hmps,
                      0x23u, USB_REQ_SET_FEATURE, USB_PORT_FEAT_RESET, dev->hub_port,
                      NULL, 0u, NULL, timeout_ms) < 0) {
        return -1;
    }
    usb_sleep_ms(60u);
    (void)usb_ctrl_xfer(u, h->dev_addr, h->speed, h->tt_hub_addr, h->tt_port, hmps,
                        0x23u, USB_REQ_CLEAR_FEATURE, USB_PORT_FEAT_C_RESET, dev->hub_port,
                        NULL, 0u, NULL, timeout_ms);
    usb_sleep_ms(25u);

    /* Re-assign original USB address so caller's handle stays valid */
    if (usb_ctrl_xfer(u, 0u, dev->speed, dev->tt_hub_addr, dev->tt_port,
                      dev->ep0_max_packet ? dev->ep0_max_packet : 8u,
                      0x00u, USB_REQ_SET_ADDRESS, dev->dev_addr, 0u,
                      NULL, 0u, NULL, timeout_ms) < 0) {
        return -1;
    }
    usb_sleep_ms(10u);
    dev->cur_config = 0u;
    for (uint8_t i = 0u; i < dev->num_eps; i++) {
        dev->eps[i].toggle = 0u;
    }
    return 0;
}

tnp_usb_xfer_status_t tnp_usb_ctrl_xfer(tnp_usb_t *u, uint32_t dev_id,
                                        uint8_t req_type, uint8_t req,
                                        uint16_t val, uint16_t idx,
                                        uint8_t *data, uint16_t len,
                                        size_t *actual_out, int timeout_ms) {
    tnp_usb_dev_t *dev = find_dev_mut(u, dev_id);
    if (!dev || !u->initialized) {
        return TNP_USB_XFER_NODEV;
    }
    uint16_t mps = dev->ep0_max_packet ? dev->ep0_max_packet : 8u;
    uint8_t setup[8] = {
        req_type,
        req,
        (uint8_t)(val & 0xFFu),
        (uint8_t)((val >> 8) & 0xFFu),
        (uint8_t)(idx & 0xFFu),
        (uint8_t)((idx >> 8) & 0xFFu),
        (uint8_t)(len & 0xFFu),
        (uint8_t)((len >> 8) & 0xFFu),
    };
    tnp_isp_ptd_cfg_t ptd = {
        .dev_addr     = dev->dev_addr,
        .ep           = 0u,
        .ep_type      = ISP_EP_TYPE_CTRL,
        .token        = ISP_TOKEN_SETUP,
        .toggle       = 0u,
        .tt_hub_addr  = dev->tt_hub_addr,
        .tt_port      = dev->tt_port,
        .max_packet   = mps,
        .nr_bytes     = 8u,
        .payload_addr = ISP_ATL_SLOT_0_PAYLOAD,
        .speed        = dev->speed,
    };
    tnp_usb_xfer_status_t st = isp_atl_xfer_ex(u, &ptd, setup, NULL, 8u, NULL, NULL, timeout_ms);
    if (st != TNP_USB_XFER_OK) {
        return st;
    }

    bool is_in = (req_type & 0x80u) != 0u;
    size_t total = 0u;
    uint8_t toggle = 1u;
    if (len > 0u && data) {
        size_t off = 0u;
        while (off < len) {
            size_t chunk = (size_t)len - off;
            if (chunk > mps) chunk = mps;
            ptd.token = is_in ? ISP_TOKEN_IN : ISP_TOKEN_OUT;
            ptd.toggle = toggle;
            ptd.nr_bytes = (uint16_t)chunk;
            size_t got = 0u;
            st = isp_atl_xfer_ex(u, &ptd, is_in ? NULL : (data + off),
                                 is_in ? (data + off) : NULL, chunk, &got, NULL, timeout_ms);
            if (st != TNP_USB_XFER_OK) {
                return st;
            }
            toggle ^= 1u;
            off += got;
            total += got;
            if (is_in && got < chunk) break;
        }
    }
    ptd.token = (len > 0u && is_in) ? ISP_TOKEN_OUT : ISP_TOKEN_IN;
    ptd.toggle = 1u;
    ptd.nr_bytes = 0u;
    st = isp_atl_xfer_ex(u, &ptd, NULL, NULL, 0u, NULL, NULL, timeout_ms);
    if (st != TNP_USB_XFER_OK) {
        return st;
    }
    if (actual_out) *actual_out = total;

    /* Track configuration / endpoint halt state changes */
    if (req_type == 0x00u && req == USB_REQ_SET_CONFIG) {
        dev->cur_config = (uint8_t)(val & 0xFFu);
        for (uint8_t i = 0u; i < dev->num_eps; i++) {
            dev->eps[i].toggle = 0u;
        }
    } else if (req_type == 0x02u && req == USB_REQ_CLEAR_FEATURE && val == 0u /* ENDPOINT_HALT */) {
        tnp_usb_ep_info_t *ep = find_dev_ep(dev, (uint8_t)(idx & 0xFFu));
        if (ep) ep->toggle = 0u;
    }
    return TNP_USB_XFER_OK;
}

static tnp_usb_xfer_status_t atl_data_xfer(tnp_usb_t *u, uint32_t dev_id,
                                           uint8_t ep_addr, uint8_t ep_type,
                                           uint8_t *data, size_t len,
                                           size_t *actual_out, int timeout_ms) {
    tnp_usb_dev_t *dev = find_dev_mut(u, dev_id);
    if (!dev || !u->initialized) {
        return TNP_USB_XFER_NODEV;
    }
    tnp_usb_ep_info_t *ep = find_dev_ep(dev, ep_addr);
    uint16_t mps = (ep && ep->max_packet > 0u) ? ep->max_packet : 64u;
    uint8_t toggle = ep ? ep->toggle : 0u;
    bool is_in = (ep_addr & 0x80u) != 0u;

    size_t off = 0u;
    do {
        size_t chunk = (len > off) ? (len - off) : 0u;
        if (chunk > ISP_ATL_BULK_MAX_CHUNK) {
            chunk = ISP_ATL_BULK_MAX_CHUNK;
        }
        tnp_isp_ptd_cfg_t ptd = {
            .dev_addr     = dev->dev_addr,
            .ep           = (uint8_t)(ep_addr & 0x0Fu),
            .ep_type      = ep_type,
            .token        = is_in ? ISP_TOKEN_IN : ISP_TOKEN_OUT,
            .toggle       = toggle,
            .tt_hub_addr  = dev->tt_hub_addr,
            .tt_port      = dev->tt_port,
            .max_packet   = mps,
            .nr_bytes     = (uint16_t)chunk,
            .payload_addr = ISP_ATL_BULK_PAYLOAD,
            .speed        = dev->speed,
        };
        size_t got = 0u;
        uint8_t next_tog = toggle;
        tnp_usb_xfer_status_t st = isp_atl_xfer_ex(
            u, &ptd,
            is_in ? NULL : (data ? data + off : NULL),
            is_in ? (data ? data + off : NULL) : NULL,
            chunk, &got, &next_tog, timeout_ms);
        toggle = next_tog;
        if (ep) ep->toggle = toggle;
        if (st != TNP_USB_XFER_OK) {
            if (actual_out) *actual_out = off;
            return st;
        }
        off += got;
        if (is_in && got < chunk) break;
    } while (off < len);

    if (actual_out) *actual_out = off;
    return TNP_USB_XFER_OK;
}

tnp_usb_xfer_status_t tnp_usb_bulk_xfer(tnp_usb_t *u, uint32_t dev_id,
                                        uint8_t ep_addr, uint8_t *data, size_t len,
                                        size_t *actual_out, int timeout_ms) {
    return atl_data_xfer(u, dev_id, ep_addr, ISP_EP_TYPE_BULK, data, len, actual_out, timeout_ms);
}

tnp_usb_xfer_status_t tnp_usb_int_xfer(tnp_usb_t *u, uint32_t dev_id,
                                       uint8_t ep_addr, uint8_t *data, size_t len,
                                       size_t *actual_out, int timeout_ms) {
    return atl_data_xfer(u, dev_id, ep_addr, ISP_EP_TYPE_INT, data, len, actual_out, timeout_ms);
}

int tnp_usb_raw_int_start(tnp_usb_t *u, uint32_t dev_id, uint8_t ep_addr, int timeout_ms) {
    tnp_usb_dev_t *dev = find_dev_mut(u, dev_id);
    if (!dev || !u->initialized) return -1;
    uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (u->slots[i].active && u->slots[i].is_raw &&
            u->slots[i].dev_id == dev_id && u->slots[i].ep_num == ep_num) {
            return 0; /* already active */
        }
    }
    int slot_idx = alloc_int_slot(u);
    if (slot_idx < 0) return -1;
    tnp_usb_ep_info_t *ep = find_dev_ep(dev, ep_addr);
    uint16_t mps = (ep && ep->max_packet > 0u && ep->max_packet <= 64u) ? ep->max_packet : 64u;

    tnp_usb_hid_slot_t *sl = &u->slots[slot_idx];
    memset(sl, 0, sizeof(*sl));
    sl->active         = true;
    sl->is_raw         = true;
    sl->dev_id         = dev_id;
    sl->hub_idx        = dev->hub_idx;
    sl->hub_port       = dev->hub_port;
    sl->tt_hub_addr    = dev->tt_hub_addr;
    sl->tt_port        = dev->tt_port;
    sl->dev_addr       = dev->dev_addr;
    sl->iface_num      = ep ? ep->iface_num : 0u;
    sl->ep_num         = ep_num;
    sl->toggle         = ep ? ep->toggle : 0u;
    sl->max_packet     = mps;
    sl->ep0_max_packet = dev->ep0_max_packet;
    sl->vid            = dev->vid;
    sl->pid            = dev->pid;
    sl->payload_addr   = (uint16_t)(ISP_INT_PAYLOAD_BASE + (uint32_t)slot_idx * ISP_INT_PAYLOAD_STRIDE);
    sl->speed          = dev->speed;
    if (program_int_slot(u, (size_t)slot_idx, timeout_ms) < 0) {
        sl->active = false;
        return -1;
    }
    u->int_skipmap &= ~(1u << slot_idx);
    (void)update_int_maps(u, timeout_ms);
    return 0;
}

int tnp_usb_raw_int_stop(tnp_usb_t *u, uint32_t dev_id, uint8_t ep_addr, int timeout_ms) {
    if (!u || !u->initialized) return -1;
    uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    bool changed = false;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (u->slots[i].active && u->slots[i].is_raw &&
            u->slots[i].dev_id == dev_id && u->slots[i].ep_num == ep_num) {
            u->slots[i].active = false;
            u->int_skipmap |= (1u << i);
            u->pending_int_donemap &= ~(1u << i);
            changed = true;
        }
    }
    if (changed) {
        (void)update_int_maps(u, timeout_ms);
    }
    return 0;
}

int tnp_usb_poll_raw_int(tnp_usb_t *u, tnp_usb_raw_int_cb_t cb, void *ctx, int timeout_ms) {
    if (!u || !u->initialized) return 0;
    bool any_raw = false;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (u->slots[i].active && u->slots[i].is_raw) {
            any_raw = true;
            break;
        }
    }
    if (!any_raw) return 0;
    uint32_t donemap = 0u;
    if (isp_read32(u, ISP_REG_INT_PTD_DONEMAP, &donemap, timeout_ms) < 0) {
        return -1;
    }
    u->pending_int_donemap |= donemap;
    int count = 0;
    bool rearm = false;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        tnp_usb_hid_slot_t *sl = &u->slots[i];
        if (!sl->active || !sl->is_raw || !(u->pending_int_donemap & (1u << i))) continue;
        u->pending_int_donemap &= ~(1u << i);
        uint32_t dw3 = 0u;
        uint32_t base = ISP_INT_PTD_BASE + (uint32_t)i * 32u;
        if (isp_read32(u, base + 12u, &dw3, timeout_ms) < 0) continue;
        uint8_t next_toggle = sl->toggle;
        tnp_usb_xfer_status_t st = tnp_usb_ptd_decode_status(dw3, &next_toggle);
        size_t xfer_len = (sl->speed != TNP_USB_SPEED_HS)
                              ? (size_t)(dw3 & 0x7FFu)
                              : (size_t)(dw3 & 0x7FFFu);
        if (st == TNP_USB_XFER_OK) {
            sl->err_count = 0u;
            sl->toggle = next_toggle;
            if (xfer_len > 0u && xfer_len <= 64u) {
                uint8_t rep[64];
                if (isp_read_payload(u, sl->payload_addr, rep, xfer_len, timeout_ms) == 0) {
                    if (cb) cb(sl->dev_id, (uint8_t)(0x80u | sl->ep_num), st, rep, xfer_len, ctx);
                    count++;
                }
            }
        } else {
            sl->err_count++;
            if (sl->err_count > 10u) {
                if (cb) cb(sl->dev_id, (uint8_t)(0x80u | sl->ep_num), st, NULL, 0u, ctx);
                sl->active = false;
                u->int_skipmap |= (1u << i);
                rearm = true;
                continue;
            }
        }
        (void)program_int_slot(u, i, timeout_ms);
        rearm = true;
    }
    if (rearm) {
        (void)update_int_maps(u, timeout_ms);
    }
    return count;
}
