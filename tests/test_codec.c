#include "tnp/codec.h"
#include "tnp/discover.h"
#include "tnp/protocol.h"
#include "tnp/video.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_hdr_roundtrip(void) {
    tnp_hdr_t in = {
        .version = TNP_VERSION,
        .flags = TNP_FLAG_ACK | TNP_FLAG_SYN,
        .seq = 0xABC,
        .ack = 0x345,
        .security_param = 0x00123456u,
    };
    uint8_t buf[16];
    assert(tnp_pack_hdr(buf, 7, &in) == -1);
    assert(tnp_pack_hdr(buf, sizeof(buf), &in) == 8);

    tnp_hdr_t out;
    const uint8_t *pay = NULL;
    size_t pay_len = 0;
    assert(tnp_unpack_hdr(buf, 8, &out, &pay, &pay_len) == 0);
    assert(out.version == TNP_VERSION);
    assert(out.flags == in.flags);
    assert(out.seq == in.seq);
    assert(out.ack == in.ack);
    assert(out.security_param == in.security_param);
    assert(pay_len == 0);

    /* Known discovery packet byte sequence from TNP-Protocol.md */
    uint8_t probe[32];
    int n = tnp_build_discover_probe(probe, sizeof(probe), 0x123, 1);
    assert(n == 16);
    static const uint8_t expected[16] = {
        0x01, 0x08, 0x12, 0x30, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x06,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x01
    };
    assert(memcmp(probe, expected, 16) == 0);
}

static void test_seq_wrap(void) {
    assert(tnp_seq_sub(0x000, 0xFFF) == 1);
    assert(tnp_seq_sub(0xFFF, 0x000) == -1);
    assert(tnp_seq_sub(0x005, 0xFFE) == 7);
    assert(tnp_seq_sub(0xFFE, 0x005) == -7);
    assert(tnp_seq_sub(0x100, 0x100) == 0);
    assert(tnp_seq_sub(0x800, 0x000) == -2048);
    assert(tnp_seq_sub(0x7FF, 0x000) == 2047);
}

static void test_ep_and_ep0(void) {
    uint8_t frame[128];
    tnp_ep0_msg_t rd = {
        .op = TNP_EP0_OP_CFG_READ,
        .nwords = 1,
        .addr = TNP_CFG_MAC_HI,
        .tid = 0x1234,
    };
    uint8_t e0[32];
    int l0 = tnp_ep0_pack(e0, sizeof(e0), &rd);
    assert(l0 == 6);

    tnp_ep0_msg_t wr = {
        .op = TNP_EP0_OP_MEM_WRITE,
        .nwords = 2,
        .addr = 0x005001u,
        .tid = 0x0042,
        .words = { 0x80000100u, 0xDEADBEEFu },
    };
    uint8_t e1[32];
    int l1 = tnp_ep0_pack(e1, sizeof(e1), &wr);
    assert(l1 == 14);

    int m0 = tnp_pack_ep_msg(frame, sizeof(frame), TNP_EP_EP0, e0, (size_t)l0);
    int m1 = tnp_pack_ep_msg(frame + m0, sizeof(frame) - (size_t)m0, TNP_EP_EP0, e1, (size_t)l1);
    assert(m0 == 8 && m1 == 16);

    size_t off = 0;
    uint8_t ep = 0;
    const uint8_t *pay = NULL;
    size_t plen = 0;

    assert(tnp_iter_ep_msgs(frame, (size_t)(m0 + m1), &off, &ep, &pay, &plen));
    assert(ep == TNP_EP_EP0 && plen == 6);
    tnp_ep0_msg_t u0;
    assert(tnp_ep0_unpack(pay, plen, &u0) == 0);
    assert(u0.op == TNP_EP0_OP_CFG_READ && u0.addr == TNP_CFG_MAC_HI && u0.tid == 0x1234);

    assert(tnp_iter_ep_msgs(frame, (size_t)(m0 + m1), &off, &ep, &pay, &plen));
    assert(ep == TNP_EP_EP0 && plen == 14);
    tnp_ep0_msg_t u1;
    assert(tnp_ep0_unpack(pay, plen, &u1) == 0);
    assert(u1.op == TNP_EP0_OP_MEM_WRITE && u1.nwords == 2);
    assert(u1.words[0] == 0x80000100u && u1.words[1] == 0xDEADBEEFu);

    assert(!tnp_iter_ep_msgs(frame, (size_t)(m0 + m1), &off, &ep, &pay, &plen));

    /* Interrupt decode */
    uint8_t irq_raw[10] = { 0x60, 0x00, 0x00, 0x00, 0x00, 0x09, 0x12, 0x30, 0x00, 0x05 };
    tnp_ep0_msg_t irq;
    assert(tnp_ep0_unpack(irq_raw, sizeof(irq_raw), &irq) == 0);
    assert(irq.op == TNP_EP0_OP_INTERRUPT);
    assert((irq.words[0] & TNP_IRQ_BUTTON) != 0);
    assert((irq.words[0] & TNP_IRQ_VIDEO_TOKEN) != 0);
    assert(((irq.words[0] >> TNP_IRQ_TOKEN_SHIFT) & TNP_IRQ_TOKEN_MASK) == 0x123u);
}

static void test_serial_and_mac(void) {
    /* "PANO-G2-0001" reversed per 32-bit word */
    const uint32_t words[4] = {
        'P' | ('A' << 8) | ('N' << 16) | ('O' << 24),
        '-' | ('G' << 8) | ('2' << 16) | ('-' << 24),
        '0' | ('0' << 8) | ('0' << 16) | ('1' << 24),
        0
    };
    char serial[17];
    assert(tnp_decode_serial_words(words, serial));
    assert(strcmp(serial, "PANO-G2-0001") == 0);

    const uint32_t bad[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    assert(!tnp_decode_serial_words(bad, serial));

    char mac[18];
    tnp_format_mac_regs(0x001Cu, 0x02AABBCCu, mac);
    assert(strcmp(mac, "00:1c:02:aa:bb:cc") == 0);

    assert(tnp_board_is_g2(TNP_BOARD_G2_REV_B));
    assert(tnp_board_is_g2(TNP_BOARD_G2_REV_C));
    assert(tnp_board_is_g2(TNP_BOARD_FUJITSU_DZ22));
    assert(!tnp_board_is_g2(TNP_BOARD_G1));
}

static void test_edid_and_vdc(void) {
    uint8_t edid[128];
    memset(edid, 0, sizeof(edid));
    static const uint8_t magic[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    memcpy(edid, magic, 8);
    /* 1920x1200 @ 60Hz RB DTD at byte 54 */
    uint8_t *d = edid + 54;
    d[0] = 0x28; d[1] = 0x3C; /* 154.00 MHz */
    d[2] = 0x80; d[3] = 0xA0; d[4] = 0x70;
    d[5] = 0xB0; d[6] = 0x23; d[7] = 0x40;
    d[8] = 0x30; d[9] = 0x20; d[10] = 0x36; d[11] = 0x00;
    d[17] = 0x1A;
    uint8_t sum = 0;
    for (int i = 0; i < 127; i++) sum = (uint8_t)(sum + edid[i]);
    edid[127] = (uint8_t)(0u - sum);

    tnp_video_timing_t t;
    assert(tnp_edid_parse_preferred(edid, &t));
    assert(t.pixclk_khz == 154000u);
    assert(t.hactive == 1920u && t.hblank == 160u);
    assert(t.vactive == 1200u && t.vblank == 35u);
    assert(t.hfp == 48u && t.hsync == 32u);
    assert(t.vfp == 3u && t.vsync == 6u);
    assert(t.hsync_pos == 1u && t.vsync_pos == 0u);

    /* Corrupt checksum */
    edid[127] ^= 0x01;
    assert(!tnp_edid_validate(edid));

    /* VDC encoders */
    uint8_t buf[64];
    assert(tnp_vdc_set_dest(buf, sizeof(buf), 0x00100000u, 1920u) == 7);
    assert(buf[0] == 0x90u && tnp_get_be32(buf + 1) == 0x00100000u && tnp_get_be16(buf + 5) == 1920u);

    assert(tnp_vdc_mem_blit(buf, sizeof(buf), 0x2000u, 800u, 1, 2, 30, 40, 5, 6) == 19);
    assert(buf[0] == 0xA0u && tnp_get_be16(buf + 15) == 5u && tnp_get_be16(buf + 17) == 6u);

    assert(tnp_vdc_cursor_blit(buf, sizeof(buf), 0x4000u) == 5);
    assert(buf[0] == 0xB0u);

    assert(tnp_vdc_fill_rect(buf, sizeof(buf), 10, 20, 100, 200, 0x11, 0x22, 0x33) == 12);
    assert(buf[0] == 0xC0u && buf[9] == 0x11 && buf[10] == 0x22 && buf[11] == 0x33);

    assert(tnp_vdc_rle_solid_tile(buf, sizeof(buf), 3, 4, false, 0xAA, 0xBB, 0xCC) == 7);
    assert(buf[0] == 0x01u && buf[1] == 3 && buf[2] == 4 && buf[3] == 0xBFu);

    uint8_t c0[3] = { 0, 0, 0 }, c1[3] = { 255, 255, 255 }, bm[8] = { 0xAA };
    assert(tnp_vdc_2color_tile(buf, sizeof(buf), 1, 2, false, c0, c1, bm) == 17);
    assert(buf[0] == 0x15u);

    uint8_t pal[4][3] = { {0,0,0}, {1,1,1}, {2,2,2}, {3,3,3} }, px[16] = { 0 };
    assert(tnp_vdc_4color_tile(buf, sizeof(buf), 1, 2, true, pal, px) == 31);
    assert(buf[0] == 0x2Du);
}

int main(void) {
    test_hdr_roundtrip();
    test_seq_wrap();
    test_ep_and_ep0();
    test_serial_and_mac();
    test_edid_and_vdc();
    printf("test_codec: PASS\n");
    return 0;
}
