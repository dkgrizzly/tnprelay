#include "tnp/protocol.h"
#include "tnp/video.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t decode_bgr(const uint8_t *p) {
    return ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
}

static void decode_vdc_tile(const uint8_t *buf, size_t len, uint32_t out[64]) {
    assert(len >= 7);
    uint8_t cmd = buf[0];
    if (cmd == TNP_VDC_CMD_RLE_TILE) {
        size_t pos = 3;
        size_t p = 0;
        while (p < 64) {
            assert(pos < len);
            uint8_t hdr = buf[pos++];
            if (hdr & 0x80u) {
                size_t run = (size_t)(hdr & 0x7Fu) + 1u;
                assert(pos + 3 <= len && p + run <= 64);
                uint32_t px = decode_bgr(buf + pos);
                pos += 3;
                for (size_t i = 0; i < run; i++) {
                    out[p++] = px;
                }
            } else {
                size_t lit = (size_t)(hdr & 0x7Fu) + 1u;
                assert(pos + lit * 3 <= len && p + lit <= 64);
                for (size_t i = 0; i < lit; i++) {
                    out[p++] = decode_bgr(buf + pos);
                    pos += 3;
                }
            }
        }
        assert(pos == len);
        return;
    }
    if (cmd == (TNP_VDC_CMD_2COLOR_TILE | TNP_VDC_TILE_FLAG_XY)) {
        assert(len == 17);
        uint32_t c0 = decode_bgr(buf + 3);
        uint32_t c1 = decode_bgr(buf + 6);
        for (int y = 0; y < 8; y++) {
            uint8_t row = buf[9 + y];
            for (int x = 0; x < 8; x++) {
                out[y * 8 + x] = (row & (1u << x)) ? c1 : c0;
            }
        }
        return;
    }
    if (cmd == (TNP_VDC_CMD_4COLOR_TILE | TNP_VDC_TILE_FLAG_XY)) {
        assert(len == 31);
        uint32_t pal[4];
        for (int c = 0; c < 4; c++) {
            pal[c] = decode_bgr(buf + 3 + c * 3);
        }
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                uint8_t byte = buf[15 + y * 2 + (x >> 2)];
                uint8_t idx = (uint8_t)((byte >> (2 * (x & 3))) & 0x3u);
                out[y * 8 + x] = pal[idx];
            }
        }
        return;
    }
    assert(0 && "unexpected VDC tile opcode");
}

static void test_tile_encoders(void) {
    uint32_t fb[16 * 16];
    uint32_t decoded[64];
    uint8_t buf[TNP_VDC_MAX_TILE_BYTES];

    /* 1-color solid tile */
    for (int i = 0; i < 16 * 16; i++) {
        fb[i] = 0x112233u;
    }
    int n = tnp_vdc_encode_tile_xrgb32(buf, sizeof(buf), 1, 1, fb, 16, 16, 16);
    assert(n == 7);
    assert(buf[0] == 0x01 && buf[1] == 1 && buf[2] == 1 && buf[3] == 0xBF);
    decode_vdc_tile(buf, (size_t)n, decoded);
    for (int i = 0; i < 64; i++) {
        assert(decoded[i] == 0x112233u);
    }

    /* 2-color tile (LSB-first check: asymmetric pattern) */
    uint32_t expect2[64];
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            uint32_t px = (x < y) ? 0xFF0000u : 0x0000FFu;
            fb[y * 16 + x] = px;
            expect2[y * 8 + x] = px;
        }
    }
    n = tnp_vdc_encode_tile_xrgb32(buf, sizeof(buf), 0, 0, fb, 16, 16, 16);
    assert(n == 17);
    assert(buf[0] == 0x15);
    decode_vdc_tile(buf, (size_t)n, decoded);
    assert(memcmp(decoded, expect2, sizeof(expect2)) == 0);

    /* 4-color tile (LSB-first 2bpp check) */
    static const uint32_t c4[4] = { 0xFF0000u, 0x00FF00u, 0x0000FFu, 0xFFFFFFu };
    uint32_t expect4[64];
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            uint32_t px = c4[(x + y * 3) & 3];
            fb[(8 + y) * 16 + (8 + x)] = px;
            expect4[y * 8 + x] = px;
        }
    }
    n = tnp_vdc_encode_tile_xrgb32(buf, sizeof(buf), 1, 1, fb, 16, 16, 16);
    assert(n == 31);
    assert(buf[0] == 0x25 && buf[1] == 1 && buf[2] == 1);
    decode_vdc_tile(buf, (size_t)n, decoded);
    assert(memcmp(decoded, expect4, sizeof(expect4)) == 0);

    /* 5+ color general RLE tile (mixed repeat + literal runs) */
    uint32_t expectR[64];
    for (int i = 0; i < 64; i++) {
        uint32_t px;
        if (i < 10) {
            px = 0xAA0000u; /* repeat run of 10 */
        } else if (i < 20) {
            px = (uint32_t)(0x010203u * (uint32_t)i); /* literals */
        } else if (i < 22) {
            px = 0x00FF00u; /* repeat run of 2 */
        } else {
            px = (uint32_t)(0x000100u * (uint32_t)i + 0x10u);
        }
        fb[(8 + i / 8) * 16 + (i % 8)] = px;
        expectR[i] = px;
    }
    n = tnp_vdc_encode_tile_xrgb32(buf, sizeof(buf), 0, 1, fb, 16, 16, 16);
    assert(n > 31 && n <= (int)TNP_VDC_MAX_TILE_BYTES);
    assert(buf[0] == 0x01 && buf[1] == 0 && buf[2] == 1);
    decode_vdc_tile(buf, (size_t)n, decoded);
    assert(memcmp(decoded, expectR, sizeof(expectR)) == 0);

    /* Partial edge tile clamping (10x10 fb, tile tx=1 ty=1 covers 8..9) */
    uint32_t small[10 * 10];
    for (int y = 0; y < 10; y++) {
        for (int x = 0; x < 10; x++) {
            small[y * 10 + x] = (x == 9 && y == 9) ? 0x123456u : 0x654321u;
        }
    }
    n = tnp_vdc_encode_tile_xrgb32(buf, sizeof(buf), 1, 1, small, 10, 10, 10);
    assert(n == 17);
    decode_vdc_tile(buf, (size_t)n, decoded);
    assert(decoded[0] == 0x654321u);
    assert(decoded[7 * 8 + 7] == 0x123456u);
}

static void test_cursor_encoder(void) {
    uint32_t argb[4 * 4];
    for (int i = 0; i < 16; i++) {
        argb[i] = 0x00000000u;
    }
    argb[0] = 0xFFFF0000u; /* opaque pure red at (0,0) */
    argb[1] = 0xFF00FF00u; /* opaque pure green at (1,0) */
    argb[2] = 0xFF0000FFu; /* opaque pure blue at (2,0) */
    argb[3] = 0x7FFFFFFFu; /* alpha=127 -> transparent */

    uint8_t pkt0[1025], pkt1[1025];
    tnp_cursor_encode_argb32(argb, 4, 4, pkt0, pkt1);

    assert(pkt0[0] == 0x00u);
    assert(pkt1[0] == 0x80u);
    /* Red: R=0xFF->0xF8, G=0, B=0, opaque=0x20 */
    assert(pkt0[1] == 0xF8u && pkt0[2] == 0x20u);
    /* Green: R=0, G=0xFF -> b0=0x07, b1=(0x18<<3)|0x20 = 0xE0 */
    assert(pkt0[3] == 0x07u && pkt0[4] == 0xE0u);
    /* Blue: R=0, G=0, B=0xFF -> b0=0x00, b1=0x20|0x1F = 0x3F */
    assert(pkt0[5] == 0x00u && pkt0[6] == 0x3Fu);
    /* Transparent pixel */
    assert(pkt0[7] == 0x00u && pkt0[8] == 0x00u);
    /* Lower half row 16..31 all zero */
    for (size_t i = 1; i < 1025; i++) {
        assert(pkt1[i] == 0x00u);
    }
}

static void test_clk_and_presets(void) {
    assert(tnp_lookup_clk_synth(25) == 0x22D3E9u);
    assert(tnp_lookup_clk_synth(40) == 0x200801u);
    assert(tnp_lookup_clk_synth(65) == 0x270F83u);
    assert(tnp_lookup_clk_synth(108) == 0x213217u);
    assert(tnp_lookup_clk_synth(148) == tnp_calc_clk_synth(148));

    tnp_video_timing_t t;
    assert(tnp_video_preset_timing(640, 480, &t) && t.pixclk_khz == 25175u);
    assert(tnp_video_preset_timing(800, 600, &t) && t.pixclk_khz == 40000u);
    assert(tnp_video_preset_timing(1024, 768, &t) && t.pixclk_khz == 65000u);
    assert(tnp_video_preset_timing(1280, 720, &t) && t.pixclk_khz == 74250u);
    assert(tnp_video_preset_timing(1280, 1024, &t) && t.pixclk_khz == 108000u);
    assert(tnp_video_preset_timing(1920, 1080, &t) && t.pixclk_khz == 148500u);
    assert(tnp_video_preset_timing(1440, 900, &t) && t.hactive == 1440u && t.vactive == 900u);
    assert(!tnp_video_preset_timing(320, 200, &t));

    /* G2 pixel clock PLL (96.0 MHz base, D >= 3) */
    static const uint32_t targets[] = { 25175u, 40000u, 65000u, 74250u, 108000u, 148500u };
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        uint32_t actual = 0u;
        uint32_t reg = tnp_g2_calc_pixclk(targets[i], &actual);
        uint32_t m = ((reg >> 6) & 0x3Fu) + 1u;
        uint32_t d = (reg & 0x3Fu) + 1u;
        assert(m >= 2u && m <= 64u);
        assert(d >= 3u && d <= 64u);
        uint32_t err = (actual >= targets[i]) ? (actual - targets[i]) : (targets[i] - actual);
        assert(err * 200u <= targets[i]); /* < 0.5% error */
    }
    uint32_t act40 = 0u;
    assert(tnp_g2_calc_pixclk(40000u, &act40) == 0x010Bu && act40 == 40000u);

    /* G2 EDID timing clamp (> 1920x1080 or > 165 MHz -> 1920x1080) */
    tnp_video_timing_t hi = { .hactive = 2560u, .vactive = 1440u, .pixclk_khz = 240550u };
    assert(tnp_video_clamp_timing(&hi));
    assert(hi.hactive == 1920u && hi.vactive == 1080u && hi.pixclk_khz == 148500u);
    assert(!tnp_video_clamp_timing(&hi));

    assert(tnp_video_preset_timing(1024u, 768u, &t));
    assert(!tnp_video_clamp_timing(&t));
    assert(t.hactive == 1024u && t.vactive == 768u);
}

int main(void) {
    test_tile_encoders();
    test_cursor_encoder();
    test_clk_and_presets();
    printf("test_vdc: PASS\n");
    return 0;
}
