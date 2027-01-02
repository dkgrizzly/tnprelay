#include "tnp/video.h"

#include <errno.h>
#include <string.h>
#include <time.h>

static void sleep_ms(uint32_t ms) {
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)(ms % 1000u) * 1000000L,
    };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
}

typedef struct {
    uint32_t freq_mhz;
    uint32_t word;
} clk_synth_entry_t;

static const clk_synth_entry_t P4_CLK_SYNTH_TABLE[] = {
    {  25u, 0x22D3E9u },
    {  31u, 0x201B88u },
    {  40u, 0x200801u },
    {  49u, 0x225F17u },
    {  50u, 0x220801u },
    {  65u, 0x270F83u },
    {  78u, 0x231B88u },
    {  82u, 0x234E17u },
    { 108u, 0x213217u },
    { 135u, 0x210983u },
    { 139u, 0x213392u },
    { 140u, 0x210A03u },
    { 154u, 0x214917u },
    { 162u, 0x214D17u },
};

uint32_t tnp_lookup_clk_synth(uint32_t freq_mhz) {
    for (size_t i = 0; i < sizeof(P4_CLK_SYNTH_TABLE) / sizeof(P4_CLK_SYNTH_TABLE[0]); i++) {
        if (P4_CLK_SYNTH_TABLE[i].freq_mhz == freq_mhz) {
            return P4_CLK_SYNTH_TABLE[i].word;
        }
    }
    return tnp_calc_clk_synth(freq_mhz);
}

uint32_t tnp_g2_calc_pixclk(uint32_t target_khz, uint32_t *actual_khz_out) {
    if (target_khz < 10000u) {
        target_khz = 10000u;
    } else if (target_khz > TNP_G2_MAX_PIXCLK_KHZ) {
        target_khz = TNP_G2_MAX_PIXCLK_KHZ;
    }

    uint32_t best_m = 5u;
    uint32_t best_d = 12u;
    uint32_t best_actual = 40000u;
    uint32_t best_err = UINT32_MAX;

    /* D >= 3 is required for the G2 PLL to lock; iterate D ascending so ties prefer lower D. */
    for (uint32_t d = 3u; d <= 64u; d++) {
        for (uint32_t m = 2u; m <= 64u; m++) {
            uint32_t actual = (uint32_t)(((uint64_t)TNP_G2_PIXCLK_BASE_KHZ * (uint64_t)m) / (uint64_t)d);
            uint32_t err = (actual >= target_khz) ? (actual - target_khz) : (target_khz - actual);
            if (err < best_err) {
                best_err = err;
                best_m = m;
                best_d = d;
                best_actual = actual;
                if (err == 0u) {
                    goto done;
                }
            }
        }
    }

done:
    if (actual_khz_out) {
        *actual_khz_out = best_actual;
    }
    return ((best_m - 1u) << 6) | (best_d - 1u);
}

bool tnp_video_clamp_timing(tnp_video_timing_t *t) {
    if (!t) {
        return false;
    }
    if (t->hactive <= 1920u && t->vactive <= 1080u &&
        t->pixclk_khz > 0u && t->pixclk_khz <= TNP_G2_MAX_PIXCLK_KHZ) {
        return false;
    }
    (void)tnp_video_preset_timing(1920u, 1080u, t);
    return true;
}

bool tnp_video_preset_timing(uint16_t w, uint16_t h, tnp_video_timing_t *out) {
    if (!out || w < 640u || w > 1920u || h < 480u || h > 1080u) {
        return false;
    }
    if (w == 640u && h == 480u) {
        *out = (tnp_video_timing_t){
            .pixclk_khz = 25175u,
            .hactive = 640u, .hblank = 160u, .hfp = 16u, .hsync = 96u, .hborder = 0u,
            .vactive = 480u, .vblank = 45u,  .vfp = 10u, .vsync = 2u,  .vborder = 0u,
            .hsync_pos = 0u, .vsync_pos = 0u,
        };
        return true;
    }
    if (w == 800u && h == 600u) {
        *out = (tnp_video_timing_t){
            .pixclk_khz = 40000u,
            .hactive = 800u, .hblank = 256u, .hfp = 40u, .hsync = 128u, .hborder = 0u,
            .vactive = 600u, .vblank = 28u,  .vfp = 1u,  .vsync = 4u,   .vborder = 0u,
            .hsync_pos = 1u, .vsync_pos = 1u,
        };
        return true;
    }
    if (w == 1024u && h == 768u) {
        *out = (tnp_video_timing_t){
            .pixclk_khz = 65000u,
            .hactive = 1024u, .hblank = 320u, .hfp = 24u, .hsync = 136u, .hborder = 0u,
            .vactive = 768u,  .vblank = 38u,  .vfp = 3u,  .vsync = 6u,   .vborder = 0u,
            .hsync_pos = 0u,  .vsync_pos = 0u,
        };
        return true;
    }
    if (w == 1280u && h == 720u) {
        *out = (tnp_video_timing_t){
            .pixclk_khz = 74250u,
            .hactive = 1280u, .hblank = 370u, .hfp = 110u, .hsync = 40u, .hborder = 0u,
            .vactive = 720u,  .vblank = 30u,  .vfp = 5u,   .vsync = 5u,  .vborder = 0u,
            .hsync_pos = 1u,  .vsync_pos = 1u,
        };
        return true;
    }
    if (w == 1280u && h == 1024u) {
        *out = (tnp_video_timing_t){
            .pixclk_khz = 108000u,
            .hactive = 1280u, .hblank = 408u, .hfp = 48u, .hsync = 112u, .hborder = 0u,
            .vactive = 1024u, .vblank = 42u,  .vfp = 1u,  .vsync = 3u,   .vborder = 0u,
            .hsync_pos = 1u,  .vsync_pos = 1u,
        };
        return true;
    }
    if (w == 1920u && h == 1080u) {
        *out = (tnp_video_timing_t){
            .pixclk_khz = 148500u,
            .hactive = 1920u, .hblank = 280u, .hfp = 88u, .hsync = 44u, .hborder = 0u,
            .vactive = 1080u, .vblank = 45u,  .vfp = 4u,  .vsync = 5u,  .vborder = 0u,
            .hsync_pos = 1u,  .vsync_pos = 1u,
        };
        return true;
    }

    /* CVT reduced-blanking 60 Hz fallback for arbitrary WxH */
    if ((w % 8u) != 0u) {
        return false;
    }
    uint16_t hblank = 160u;
    uint16_t hfp = 48u;
    uint16_t hsync = 32u;
    uint16_t vfp = 3u;
    uint16_t vsync = 6u;
    uint16_t vbp = (uint16_t)(h > 768u ? 23u : 15u);
    uint16_t vblank = (uint16_t)(vfp + vsync + vbp);
    uint32_t pixclk_khz = (uint32_t)((((uint64_t)(w + hblank) * (uint64_t)(h + vblank)) * 60u) / 1000u);
    if (pixclk_khz > 165000u) {
        return false;
    }
    *out = (tnp_video_timing_t){
        .pixclk_khz = pixclk_khz,
        .hactive = w, .hblank = hblank, .hfp = hfp, .hsync = hsync, .hborder = 0u,
        .vactive = h, .vblank = vblank, .vfp = vfp, .vsync = vsync, .vborder = 0u,
        .hsync_pos = 1u, .vsync_pos = 0u,
    };
    return true;
}

int tnp_ddr_init_g1(tnp_session_t *s, int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    uint32_t board_id = 0;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    if (board_id != TNP_BOARD_G1) {
        errno = ENOTSUP;
        return -1;
    }

    const tnp_reg_write_t init_seq[] = {
        { TNP_MEM_DDR_MODE,      0x00000033u },
        { TNP_MEM_DDR_INIT,      0x00000000u },
        { TNP_MEM_DDR_RD_DELAY,  0x00000004u },
        { TNP_MEM_DDR_RD_TO_RD,  0x00000000u },
        { TNP_MEM_DDR_RD_TO_WR,  0x00000000u },
        { TNP_MEM_DDR_RD_TO_REF, 0x00000000u },
        { TNP_MEM_DDR_WR_TO_WR,  0x00000000u },
        { TNP_MEM_DDR_WR_TO_RD,  0x00000000u },
        { TNP_MEM_DDR_WR_TO_REF, 0x00000000u },
        { TNP_MEM_DDR_CLK_SEL,   0x80000000u },
        { TNP_MEM_DDR_COL_BITS,  0x00000008u },
    };
    if (tnp_session_mem_write_batch(s, init_seq, sizeof(init_seq) / sizeof(init_seq[0]), timeout_ms) < 0) {
        return -1;
    }
    uint32_t mode_rb = 0;
    if (tnp_session_mem_read(s, TNP_MEM_DDR_MODE, &mode_rb, timeout_ms) < 0) {
        return -1;
    }
    (void)mode_rb;
    if (tnp_session_mem_write(s, TNP_MEM_DDR_INIT, 0x00000001u, timeout_ms) < 0) {
        return -1;
    }
    sleep_ms(250u);
    return 0;
}

int tnp_video_init_g1(tnp_session_t *s, const tnp_video_timing_t *t, int timeout_ms) {
    if (!s || !s->connected || !t || t->hactive == 0 || t->vactive == 0) {
        return -1;
    }
    uint32_t board_id = 0;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    if (board_id != TNP_BOARD_G1) {
        errno = ENOTSUP;
        return -1;
    }

    uint32_t freq_mhz = t->pixclk_khz / 1000u;
    if (freq_mhz == 0) {
        freq_mhz = 25u;
    }
    uint32_t clk_word = tnp_lookup_clk_synth(freq_mhz);

    if (tnp_session_mem_write(s, TNP_MEM_VGA_CTRL, 0u, timeout_ms) < 0) {
        return -1;
    }
    if (tnp_write_clk_synth(s, clk_word, timeout_ms) < 0) {
        return -1;
    }
    sleep_ms(80u);
    if (tnp_video_set_timing(s, t, timeout_ms) < 0) {
        return -1;
    }
    if (tnp_session_mem_write(s, TNP_MEM_VDC_CTRL, 0x23u, timeout_ms) < 0) {
        return -1;
    }
    uint8_t dest_cmd[8];
    int dest_len = tnp_vdc_set_dest(dest_cmd, sizeof(dest_cmd), 0u, 2048u);
    if (dest_len < 0 || tnp_session_ep_send(s, TNP_EP_VIDEO, dest_cmd, (size_t)dest_len, timeout_ms) < 0) {
        return -1;
    }
    return tnp_session_mem_write(s, TNP_MEM_VGA_CTRL, 1u, timeout_ms);
}

int tnp_video_init_g2(tnp_session_t *s, const tnp_video_timing_t *t, int timeout_ms) {
    if (!s || !s->connected || !t || t->hactive == 0 || t->vactive == 0) {
        errno = EINVAL;
        return -1;
    }
    if (t->pixclk_khz == 0u || t->pixclk_khz > TNP_G2_MAX_PIXCLK_KHZ || t->hactive > 2048u) {
        errno = EINVAL;
        return -1;
    }
    uint32_t board_id = 0;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    if (!tnp_board_is_g2(board_id)) {
        errno = ENOTSUP;
        return -1;
    }

    if (tnp_session_mem_write(s, TNP_MEM_VGA_CTRL, 0u, timeout_ms) < 0) {
        return -1;
    }
    uint32_t actual_khz = 0u;
    uint32_t clk_reg = tnp_g2_calc_pixclk(t->pixclk_khz, &actual_khz);
    if (tnp_session_mem_write(s, TNP_MEM_G2_PIXCLK0, clk_reg, timeout_ms) < 0) {
        return -1;
    }
    for (int i = 0; i < 25; i++) {
        uint32_t lk = 0u;
        sleep_ms(10u);
        if (tnp_session_mem_read(s, TNP_MEM_G2_PIXCLK0, &lk, timeout_ms) == 0 &&
            (lk & TNP_G2_PIXCLK_LOCKED) != 0u) {
            break;
        }
    }
    if (tnp_video_set_timing(s, t, timeout_ms) < 0) {
        return -1;
    }
    if (tnp_ch7301_init_g2(s, actual_khz, timeout_ms) < 0) {
        sleep_ms(50u);
        if (tnp_ch7301_init_g2(s, actual_khz, timeout_ms) < 0) {
            return -1;
        }
    }
    if (tnp_session_mem_write(s, TNP_MEM_VDC_CTRL, 0x23u, timeout_ms) < 0) {
        return -1;
    }
    uint8_t dest_cmd[8];
    int dest_len = tnp_vdc_set_dest(dest_cmd, sizeof(dest_cmd), 0u, 2048u);
    if (dest_len < 0 || tnp_session_ep_send(s, TNP_EP_VIDEO, dest_cmd, (size_t)dest_len, timeout_ms) < 0) {
        return -1;
    }
    return tnp_session_mem_write(s, TNP_MEM_VGA_CTRL, 1u, timeout_ms);
}

int tnp_ddr_init(tnp_session_t *s, int timeout_ms) {
    if (!s || !s->connected) {
        errno = ENOTCONN;
        return -1;
    }
    uint32_t board_id = 0;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    if (board_id == TNP_BOARD_G1) {
        return tnp_ddr_init_g1(s, timeout_ms);
    }
    if (tnp_board_is_g2(board_id)) {
        /* G2 Spartan-6 MCB DDR2 boots initialized and ready. */
        return 0;
    }
    errno = ENOTSUP;
    return -1;
}

int tnp_video_init(tnp_session_t *s, const tnp_video_timing_t *t, int timeout_ms) {
    if (!s || !s->connected || !t || t->hactive == 0 || t->vactive == 0) {
        errno = EINVAL;
        return -1;
    }
    uint32_t board_id = 0;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    if (board_id == TNP_BOARD_G1) {
        return tnp_video_init_g1(s, t, timeout_ms);
    }
    if (tnp_board_is_g2(board_id)) {
        return tnp_video_init_g2(s, t, timeout_ms);
    }
    errno = ENOTSUP;
    return -1;
}

uint32_t tnp_calc_clk_synth(uint32_t freq_mhz) {
    if (freq_mhz == 0) {
        return 0;
    }
    const double fin = 25.0;
    uint32_t best_rdw = 1, best_vdw = 4, best_od = 2;
    double best_ppm = 1e12;
    bool converged = false;

    for (uint32_t rdw = 1; rdw < 123 && !converged; rdw++) {
        double vdw_min = ((55.0 / (2.0 * fin)) * (double)(rdw + 2u)) - 8.0;
        double vdw_max = ((400.0 / (2.0 * fin)) * (double)(rdw + 2u)) - 8.0;
        if (vdw_min < 4.0) {
            vdw_min = 3.0;
        }
        int iv_max = (int)vdw_max;
        int iv_min = (int)vdw_min;
        if (iv_max > 511) {
            iv_max = 511;
        }
        for (int vdw = iv_max; vdw > iv_min && !converged; vdw--) {
            for (uint32_t od = 2; od < 10; od++) {
                if (od == 9) {
                    od = 10;
                }
                double fout = fin * 2.0 * ((double)vdw + 8.0) /
                              ((double)(rdw + 2u) * (double)od);
                double ppm = ((fout - (double)freq_mhz) / (double)freq_mhz) * 1000000.0;
                if (ppm < 0.0) {
                    ppm = -ppm;
                }
                if (ppm < best_ppm) {
                    best_ppm = ppm;
                    best_rdw = rdw;
                    best_vdw = (uint32_t)vdw;
                    best_od = od;
                }
                if (ppm < 500.0) {
                    converged = true;
                    break;
                }
            }
        }
    }

    uint32_t s_bits = 0;
    switch (best_od) {
    case 2:  s_bits = 0x1u; break;
    case 3:  s_bits = 0x6u; break;
    case 4:  s_bits = 0x3u; break;
    case 5:  s_bits = 0x4u; break;
    case 6:  s_bits = 0x7u; break;
    case 7:  s_bits = 0x5u; break;
    case 8:  s_bits = 0x2u; break;
    case 10: s_bits = 0x0u; break;
    default: s_bits = 0x0u; break;
    }

    return (best_rdw & 0x7Fu) |
           ((best_vdw & 0x001u) << 7) |
           (((best_vdw & 0x1FEu) >> 1) << 8) |
           ((s_bits & 0x7u) << 16) |
           (1u << 21); /* TTL = 1, F = 0, C = 0 */
}

int tnp_write_clk_synth(tnp_session_t *s, uint32_t setting, int timeout_ms) {
    if (!s || (setting & 0xFE000000u)) {
        return -1;
    }
    tnp_reg_write_t seq[25 * 4];
    size_t n = 0;
    for (int i = 24; i >= 0; i--) {
        uint32_t bit = (setting >> i) & 1u;
        seq[n++] = (tnp_reg_write_t){ TNP_MEM_CLK_SYNTH, bit };
        seq[n++] = (tnp_reg_write_t){ TNP_MEM_CLK_SYNTH, bit | (1u << 8) };
        if (i == 0) {
            seq[n++] = (tnp_reg_write_t){ TNP_MEM_CLK_SYNTH, bit | (1u << 16) };
        }
        seq[n++] = (tnp_reg_write_t){ TNP_MEM_CLK_SYNTH, bit };
    }
    return tnp_session_mem_write_batch(s, seq, n, timeout_ms);
}

int tnp_video_set_timing(tnp_session_t *s, const tnp_video_timing_t *t, int timeout_ms) {
    if (!s || !t) {
        return -1;
    }
    uint32_t line_pels  = (uint32_t)(t->hactive + t->hblank + 2u * t->hborder - 1u);
    uint32_t hvis_pels  = (uint32_t)(t->hactive - 1u);
    uint32_t vvis_pels  = (uint32_t)(t->vactive - 1u);
    uint32_t hsync_s    = (uint32_t)(2u * t->hborder + t->hactive + t->hfp + 2u);
    uint32_t hsync_e    = (uint32_t)(hsync_s + t->hsync);
    uint32_t vsync_s    = (uint32_t)(2u * t->vborder + t->vactive + t->vfp + 2u);
    uint32_t vsync_e    = (uint32_t)(vsync_s + t->vsync);
    uint32_t frame_ln   = (uint32_t)(t->vactive + t->vblank + 2u * t->vborder - 1u);
    uint32_t hvis_start = (uint32_t)(t->hborder + 2u);
    uint32_t vvis_start = (uint32_t)(t->vborder + 2u);
    uint32_t pol        = (uint32_t)(t->hsync_pos & 1u) | ((uint32_t)(t->vsync_pos & 1u) << 1);

    tnp_reg_write_t writes[11] = {
        { TNP_MEM_VGA_LINE_PELS,   line_pels  },
        { TNP_MEM_VGA_HVIS_PELS,   hvis_pels  },
        { TNP_MEM_VGA_VVIS_PELS,   vvis_pels  },
        { TNP_MEM_VGA_HSYNC_START, hsync_s    },
        { TNP_MEM_VGA_HSYNC_END,   hsync_e    },
        { TNP_MEM_VGA_VSYNC_START, vsync_s    },
        { TNP_MEM_VGA_VSYNC_END,   vsync_e    },
        { TNP_MEM_VGA_FRAME_LINES, frame_ln   },
        { TNP_MEM_VGA_HVIS_START,  hvis_start },
        { TNP_MEM_VGA_VVIS_START,  vvis_start },
        { TNP_MEM_VGA_POLARITY,    pol        },
    };
    return tnp_session_mem_write_batch(s, writes, 11, timeout_ms);
}

int tnp_vdc_set_dest(uint8_t *buf, size_t cap, uint32_t origin, uint16_t stride) {
    if (!buf || cap < 7u) {
        return -1;
    }
    buf[0] = TNP_VDC_CMD_SET_DEST;
    tnp_put_be32(buf + 1, origin);
    tnp_put_be16(buf + 5, stride);
    return 7;
}

int tnp_vdc_mem_blit(uint8_t *buf, size_t cap, uint32_t origin, uint16_t stride,
                     uint16_t src_x, uint16_t src_y, uint16_t w, uint16_t h,
                     uint16_t dst_x, uint16_t dst_y) {
    if (!buf || cap < 19u) {
        return -1;
    }
    buf[0] = TNP_VDC_CMD_MEM_BLIT;
    tnp_put_be32(buf + 1, origin);
    tnp_put_be16(buf + 5, stride);
    tnp_put_be16(buf + 7, src_x);
    tnp_put_be16(buf + 9, src_y);
    tnp_put_be16(buf + 11, w);
    tnp_put_be16(buf + 13, h);
    tnp_put_be16(buf + 15, dst_x);
    tnp_put_be16(buf + 17, dst_y);
    return 19;
}

int tnp_vdc_cursor_blit(uint8_t *buf, size_t cap, uint32_t origin) {
    if (!buf || cap < 5u) {
        return -1;
    }
    buf[0] = TNP_VDC_CMD_CURSOR_BLIT;
    tnp_put_be32(buf + 1, origin);
    return 5;
}

int tnp_vdc_fill_rect(uint8_t *buf, size_t cap, uint16_t x, uint16_t y,
                      uint16_t w, uint16_t h, uint8_t b, uint8_t g, uint8_t r) {
    if (!buf || cap < 12u) {
        return -1;
    }
    buf[0] = TNP_VDC_CMD_FILL_RECT;
    tnp_put_be16(buf + 1, x);
    tnp_put_be16(buf + 3, y);
    tnp_put_be16(buf + 5, w);
    tnp_put_be16(buf + 7, h);
    buf[9]  = b;
    buf[10] = g;
    buf[11] = r;
    return 12;
}

int tnp_vdc_rle_solid_tile(uint8_t *buf, size_t cap, uint8_t tx, uint8_t ty,
                           bool is_16bpp, uint8_t b, uint8_t g, uint8_t r) {
    if (!buf || cap < 7u) {
        return -1;
    }
    buf[0] = (uint8_t)(TNP_VDC_CMD_RLE_TILE | (is_16bpp ? TNP_VDC_TILE_FLAG_16BPP : 0u));
    buf[1] = tx;
    buf[2] = ty;
    buf[3] = 0x80u | 0x3Fu; /* run length 64 (whole 8x8 tile) */
    buf[4] = b;
    buf[5] = g;
    buf[6] = r;
    return 7;
}

int tnp_vdc_2color_tile(uint8_t *buf, size_t cap, uint8_t tx, uint8_t ty,
                        bool is_16bpp, const uint8_t c0[3], const uint8_t c1[3],
                        const uint8_t bitmap[8]) {
    if (!buf || !c0 || !c1 || !bitmap || cap < 17u) {
        return -1;
    }
    buf[0] = (uint8_t)(TNP_VDC_CMD_2COLOR_TILE | TNP_VDC_TILE_FLAG_XY |
                       (is_16bpp ? TNP_VDC_TILE_FLAG_16BPP : 0u));
    buf[1] = tx;
    buf[2] = ty;
    memcpy(buf + 3, c0, 3);
    memcpy(buf + 6, c1, 3);
    memcpy(buf + 9, bitmap, 8);
    return 17;
}

int tnp_vdc_4color_tile(uint8_t *buf, size_t cap, uint8_t tx, uint8_t ty,
                        bool is_16bpp, const uint8_t palette[4][3],
                        const uint8_t pixels[16]) {
    if (!buf || !palette || !pixels || cap < 31u) {
        return -1;
    }
    buf[0] = (uint8_t)(TNP_VDC_CMD_4COLOR_TILE | TNP_VDC_TILE_FLAG_XY |
                       (is_16bpp ? TNP_VDC_TILE_FLAG_16BPP : 0u));
    buf[1] = tx;
    buf[2] = ty;
    for (int i = 0; i < 4; i++) {
        memcpy(buf + 3 + i * 3, palette[i], 3);
    }
    memcpy(buf + 15, pixels, 16);
    return 31;
}

static inline void xrgb_to_bgr(uint32_t px, uint8_t bgr[3]) {
    bgr[0] = (uint8_t)(px & 0xFFu);         /* B */
    bgr[1] = (uint8_t)((px >> 8) & 0xFFu);  /* G */
    bgr[2] = (uint8_t)((px >> 16) & 0xFFu); /* R */
}

int tnp_vdc_encode_tile_xrgb32(uint8_t *buf, size_t cap, uint8_t tx, uint8_t ty,
                               const uint32_t *fb, uint32_t fb_stride_px,
                               uint16_t fb_w, uint16_t fb_h) {
    if (!buf || !fb || fb_w == 0 || fb_h == 0) {
        return -1;
    }

    uint32_t tile[64];
    uint32_t pal[4];
    uint8_t idx_map[64];
    int ncolors = 0;
    bool overflow = false;

    uint32_t bx = (uint32_t)tx * 8u;
    uint32_t by = (uint32_t)ty * 8u;

    for (uint32_t y = 0; y < 8u; y++) {
        uint32_t sy = by + y;
        if (sy >= fb_h) {
            sy = (uint32_t)fb_h - 1u;
        }
        const uint32_t *row = fb + (size_t)sy * fb_stride_px;
        for (uint32_t x = 0; x < 8u; x++) {
            uint32_t sx = bx + x;
            if (sx >= fb_w) {
                sx = (uint32_t)fb_w - 1u;
            }
            uint32_t px = row[sx] & 0x00FFFFFFu;
            uint32_t p = y * 8u + x;
            tile[p] = px;

            if (!overflow) {
                int found = -1;
                for (int c = 0; c < ncolors; c++) {
                    if (pal[c] == px) {
                        found = c;
                        break;
                    }
                }
                if (found < 0) {
                    if (ncolors < 4) {
                        found = ncolors;
                        pal[ncolors++] = px;
                    } else {
                        overflow = true;
                    }
                }
                if (!overflow) {
                    idx_map[p] = (uint8_t)found;
                }
            }
        }
    }

    if (!overflow) {
        if (ncolors == 1) {
            uint8_t bgr[3];
            xrgb_to_bgr(pal[0], bgr);
            return tnp_vdc_rle_solid_tile(buf, cap, tx, ty, false, bgr[0], bgr[1], bgr[2]);
        }
        if (ncolors == 2) {
            uint8_t c0[3], c1[3];
            uint8_t bitmap[8] = { 0 };
            xrgb_to_bgr(pal[0], c0);
            xrgb_to_bgr(pal[1], c1);
            for (int y = 0; y < 8; y++) {
                uint8_t rowb = 0;
                for (int x = 0; x < 8; x++) {
                    if (idx_map[y * 8 + x]) {
                        rowb |= (uint8_t)(1u << x); /* LSB-first */
                    }
                }
                bitmap[y] = rowb;
            }
            return tnp_vdc_2color_tile(buf, cap, tx, ty, false, c0, c1, bitmap);
        }
        uint8_t pal_bgr[4][3];
        uint8_t pixels[16] = { 0 };
        for (int c = 0; c < 4; c++) {
            xrgb_to_bgr(c < ncolors ? pal[c] : 0u, pal_bgr[c]);
        }
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                pixels[y * 2 + (x >> 2)] |= (uint8_t)((idx_map[y * 8 + x] & 0x3u) << (2 * (x & 3)));
            }
        }
        return tnp_vdc_4color_tile(buf, cap, tx, ty, false, pal_bgr, pixels);
    }

    /* 5+ colors: general VDC 1.5 RLE tile (opcode 0x01) */
    if (cap < TNP_VDC_MAX_TILE_BYTES) {
        return -1;
    }
    size_t pos = 0;
    buf[pos++] = TNP_VDC_CMD_RLE_TILE;
    buf[pos++] = tx;
    buf[pos++] = ty;

    int i = 0;
    while (i < 64) {
        /* Count identical run starting at i */
        int run = 1;
        while (i + run < 64 && tile[i + run] == tile[i]) {
            run++;
        }
        if (run >= 2) {
            uint8_t bgr[3];
            xrgb_to_bgr(tile[i], bgr);
            buf[pos++] = (uint8_t)(0x80u | (uint32_t)(run - 1));
            buf[pos++] = bgr[0];
            buf[pos++] = bgr[1];
            buf[pos++] = bgr[2];
            i += run;
        } else {
            /* Literal run until next repeat of >=2 pixels */
            int lit_start = i;
            i++;
            while (i < 64) {
                if (i + 1 < 64 && tile[i + 1] == tile[i]) {
                    break;
                }
                i++;
            }
            int lit_len = i - lit_start;
            buf[pos++] = (uint8_t)(lit_len - 1);
            for (int k = lit_start; k < i; k++) {
                uint8_t bgr[3];
                xrgb_to_bgr(tile[k], bgr);
                buf[pos++] = bgr[0];
                buf[pos++] = bgr[1];
                buf[pos++] = bgr[2];
            }
        }
    }
    return (int)pos;
}

#define VDC_BATCH_CAP 64u

int tnp_vdc_send_rect_xrgb32(tnp_session_t *s, const uint32_t *fb,
                             uint32_t fb_stride_px, uint16_t fb_w, uint16_t fb_h,
                             uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             int timeout_ms) {
    if (!s || !s->connected || !fb || fb_w == 0 || fb_h == 0) {
        return -1;
    }
    if (x >= fb_w || y >= fb_h || w == 0 || h == 0) {
        return 0;
    }
    if ((uint32_t)x + w > fb_w) {
        w = (uint16_t)(fb_w - x);
    }
    if ((uint32_t)y + h > fb_h) {
        h = (uint16_t)(fb_h - y);
    }

    /* Fast path: solid rectangle -> single 12-byte fill_rect command */
    uint32_t first = fb[(size_t)y * fb_stride_px + x] & 0x00FFFFFFu;
    bool solid = true;
    for (uint16_t dy = 0; dy < h && solid; dy++) {
        const uint32_t *row = fb + (size_t)(y + dy) * fb_stride_px + x;
        for (uint16_t dx = 0; dx < w; dx++) {
            if ((row[dx] & 0x00FFFFFFu) != first) {
                solid = false;
                break;
            }
        }
    }
    if (solid) {
        uint8_t cmd[12];
        uint8_t bgr[3];
        xrgb_to_bgr(first, bgr);
        int n = tnp_vdc_fill_rect(cmd, sizeof(cmd), x, y, w, h, bgr[0], bgr[1], bgr[2]);
        if (n < 0) {
            return -1;
        }
        return tnp_session_ep_send(s, TNP_EP_VIDEO, cmd, (size_t)n, timeout_ms);
    }

    uint32_t tx0 = x / 8u;
    uint32_t tx1 = ((uint32_t)x + w - 1u) / 8u;
    uint32_t ty0 = y / 8u;
    uint32_t ty1 = ((uint32_t)y + h - 1u) / 8u;
    if (tx1 > 255u) {
        tx1 = 255u;
    }
    if (ty1 > 255u) {
        ty1 = 255u;
    }

    uint8_t tile_bufs[VDC_BATCH_CAP][TNP_VDC_MAX_TILE_BYTES];
    const uint8_t *ptrs[VDC_BATCH_CAP];
    size_t lens[VDC_BATCH_CAP];
    size_t batch_n = 0;

    for (uint32_t ty = ty0; ty <= ty1; ty++) {
        for (uint32_t tx = tx0; tx <= tx1; tx++) {
            int n = tnp_vdc_encode_tile_xrgb32(tile_bufs[batch_n], TNP_VDC_MAX_TILE_BYTES,
                                               (uint8_t)tx, (uint8_t)ty,
                                               fb, fb_stride_px, fb_w, fb_h);
            if (n < 0) {
                return -1;
            }
            ptrs[batch_n] = tile_bufs[batch_n];
            lens[batch_n] = (size_t)n;
            batch_n++;

            if (batch_n == VDC_BATCH_CAP) {
                if (tnp_session_ep_send_batch(s, TNP_EP_VIDEO, ptrs, lens, batch_n, timeout_ms) < 0) {
                    return -1;
                }
                batch_n = 0;
            }
        }
    }

    if (batch_n > 0) {
        if (tnp_session_ep_send_batch(s, TNP_EP_VIDEO, ptrs, lens, batch_n, timeout_ms) < 0) {
            return -1;
        }
    }
    return 0;
}

void tnp_cursor_encode_argb32(const uint32_t *argb, uint16_t w, uint16_t h,
                              uint8_t pkt0[1025], uint8_t pkt1[1025]) {
    memset(pkt0, 0, 1025);
    memset(pkt1, 0, 1025);
    pkt0[0] = 0x00u;
    pkt1[0] = 0x80u;
    if (!argb) {
        return;
    }

    for (uint16_t y = 0; y < 32u; y++) {
        uint8_t *dst = (y < 16u) ? (pkt0 + 1 + (size_t)y * 64u)
                                 : (pkt1 + 1 + (size_t)(y - 16u) * 64u);
        for (uint16_t x = 0; x < 32u; x++) {
            uint8_t b0 = 0, b1 = 0;
            if (x < w && y < h) {
                uint32_t px = argb[(size_t)y * w + x];
                uint8_t a = (uint8_t)((px >> 24) & 0xFFu);
                if (a >= 128u) {
                    uint8_t r = (uint8_t)((px >> 16) & 0xFFu);
                    uint8_t g = (uint8_t)((px >> 8) & 0xFFu);
                    uint8_t b = (uint8_t)(px & 0xFFu);
                    /* Big-endian RGB5515 with opaque bit 5 (0x20) set */
                    b0 = (uint8_t)((r & 0xF8u) | (g >> 5));
                    b1 = (uint8_t)(((g & 0x18u) << 3) | 0x20u | (b >> 3));
                }
            }
            dst[(size_t)x * 2u]      = b0;
            dst[(size_t)x * 2u + 1u] = b1;
        }
    }
}

int tnp_cursor_set_argb32(tnp_session_t *s, const uint32_t *argb,
                          uint16_t w, uint16_t h, int hot_x, int hot_y,
                          int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    uint8_t pkt0[1025];
    uint8_t pkt1[1025];
    tnp_cursor_encode_argb32(argb, w, h, pkt0, pkt1);

    if (tnp_session_ep_send(s, TNP_EP_CURSOR, pkt0, sizeof(pkt0), timeout_ms) < 0) {
        return -1;
    }
    if (tnp_session_ep_send(s, TNP_EP_CURSOR, pkt1, sizeof(pkt1), timeout_ms) < 0) {
        return -1;
    }
    uint32_t hotspot = ((uint32_t)(hot_y & 0xFFFF) << 16) | (uint32_t)(hot_x & 0xFFFF);
    return tnp_session_mem_write(s, TNP_MEM_MOUSE_HOTSPOT, hotspot, timeout_ms);
}

int tnp_cursor_move(tnp_session_t *s, int x, int y, int hot_x, int hot_y,
                    int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    uint32_t rx = (uint32_t)(hot_x - x) & 0x1FFFu;
    uint32_t ry = (uint32_t)(hot_y - y) & 0x1FFFu;
    return tnp_session_mem_write(s, TNP_MEM_VGA_CURSOR_POS, (rx << 16) | ry, timeout_ms);
}

int tnp_cursor_hide(tnp_session_t *s, int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    uint32_t pos = (TNP_CURSOR_HIDE_COORD << 16) | TNP_CURSOR_HIDE_COORD;
    return tnp_session_mem_write(s, TNP_MEM_VGA_CURSOR_POS, pos, timeout_ms);
}

static int ch7301_wait_done(tnp_session_t *s, int timeout_ms) {
    sleep_ms(2u);
    uint64_t wait_ms = (timeout_ms > 250) ? (uint64_t)timeout_ms : 250u;
    uint64_t deadline = tnp_monotonic_ms() + wait_ms;
    for (;;) {
        uint32_t st = 0;
        if (tnp_session_mem_read(s, TNP_MEM_CH7301_CMD, &st, timeout_ms) < 0) {
            return -1;
        }
        if ((st & TNP_CH7301_CMD_BUSY) == 0u && (st & TNP_CH7301_CMD_DONE) != 0u) {
            return 0;
        }
        if (tnp_monotonic_ms() >= deadline) {
            errno = ETIMEDOUT;
            return -1;
        }
        sleep_ms(2u);
    }
}

static int ch7301_read_raw(tnp_session_t *s, uint8_t addr7, uint8_t reg,
                           uint8_t *val, int timeout_ms) {
    uint32_t cmd = (1u << TNP_CH7301_CMD_NBYTES_SHIFT) |
                   (((uint32_t)addr7 & 0x7Fu) << TNP_CH7301_CMD_ADDR_SHIFT) |
                   TNP_CH7301_CMD_READ |
                   (uint32_t)reg;
    if (tnp_session_mem_write(s, TNP_MEM_CH7301_CMD, cmd, timeout_ms) < 0 ||
        tnp_session_mem_write(s, TNP_MEM_CH7301_CMD, cmd | TNP_CH7301_CMD_GO, timeout_ms) < 0 ||
        ch7301_wait_done(s, timeout_ms) < 0) {
        return -1;
    }
    uint32_t rx = 0;
    if (tnp_session_mem_read(s, TNP_MEM_CH7301_RXDATA, &rx, timeout_ms) < 0) {
        return -1;
    }
    (void)tnp_session_mem_write(s, TNP_MEM_CH7301_CMD, cmd, timeout_ms);
    if (val) {
        *val = (uint8_t)(rx & 0xFFu);
    }
    return 0;
}

int tnp_ch7301_read_g2(tnp_session_t *s, uint8_t addr7, uint8_t reg,
                       uint8_t *val, int timeout_ms) {
    if (!s || !s->connected || !val) {
        return -1;
    }
    /* Stock G2 I2C3 single-byte reads carry a 1-read per-chip RAB pointer lag:
     * read #1 sets RAB=reg, read #2 returns reg's byte in RXDATA[7:0]. */
    if (ch7301_read_raw(s, addr7, reg, NULL, timeout_ms) < 0) {
        return -1;
    }
    return ch7301_read_raw(s, addr7, reg, val, timeout_ms);
}

int tnp_ch7301_write_g2(tnp_session_t *s, uint8_t addr7, uint8_t reg,
                        uint8_t val, int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    uint32_t cmd = (1u << TNP_CH7301_CMD_NBYTES_SHIFT) |
                   (((uint32_t)addr7 & 0x7Fu) << TNP_CH7301_CMD_ADDR_SHIFT) |
                   (uint32_t)reg;
    if (tnp_session_mem_write(s, TNP_MEM_CH7301_TXDATA, (uint32_t)val, timeout_ms) < 0 ||
        tnp_session_mem_write(s, TNP_MEM_CH7301_CMD, cmd, timeout_ms) < 0 ||
        tnp_session_mem_write(s, TNP_MEM_CH7301_CMD, cmd | TNP_CH7301_CMD_GO, timeout_ms) < 0 ||
        ch7301_wait_done(s, timeout_ms) < 0) {
        return -1;
    }
    return tnp_session_mem_write(s, TNP_MEM_CH7301_CMD, cmd, timeout_ms);
}

static int ch7301_wake_one(tnp_session_t *s, uint8_t addr7, bool high_clk,
                           bool required, int timeout_ms) {
    uint8_t vid = 0, did = 0;
    if (tnp_ch7301_read_g2(s, addr7, 0x4Au, &vid, timeout_ms) < 0 ||
        tnp_ch7301_read_g2(s, addr7, 0x4Bu, &did, timeout_ms) < 0) {
        return -1;
    }
    if (vid != 0x95u || did != 0x17u) {
        if (!required) {
            return 0;
        }
        errno = ENODEV;
        return -1;
    }

    const struct {
        uint8_t reg;
        uint8_t val;
    } seq[] = {
        { 0x49u, 0xC0u },
        { 0x21u, 0x09u },
        { 0x33u, high_clk ? 0x06u : 0x08u },
        { 0x34u, high_clk ? 0x26u : 0x16u },
        { 0x36u, high_clk ? 0xA0u : 0x60u },
        { 0x1Cu, 0x00u },
        { 0x1Du, 0x47u },
        { 0x1Fu, 0x80u },
        { 0x48u, 0x18u },
    };
    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        if (tnp_ch7301_write_g2(s, addr7, seq[i].reg, seq[i].val, timeout_ms) < 0) {
            return -1;
        }
    }

    uint8_t rb_pm = 0, rb_tp = 0;
    if (tnp_ch7301_read_g2(s, addr7, 0x49u, &rb_pm, timeout_ms) < 0 ||
        tnp_ch7301_read_g2(s, addr7, 0x48u, &rb_tp, timeout_ms) < 0) {
        return -1;
    }
    if (rb_pm != 0xC0u || rb_tp != 0x18u) {
        errno = EIO;
        return -1;
    }
    return 0;
}

int tnp_ch7301_init_g2(tnp_session_t *s, uint32_t pixclk_khz, int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    uint32_t board_id = 0;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    if (!tnp_board_is_g2(board_id)) {
        errno = ENOTSUP;
        return -1;
    }

    /* Shared V_SPC/V_SPD pinmux requires 0x6011==0 and 0x6025==0 for 0x5026 controller access. */
    uint32_t m0 = 0, m1 = 0;
    if (tnp_session_mem_read(s, TNP_MEM_I2C0_MUX_EN, &m0, timeout_ms) < 0 ||
        tnp_session_mem_read(s, TNP_MEM_I2C1_MUX_EN, &m1, timeout_ms) < 0) {
        return -1;
    }
    if (m0 != 0u && tnp_session_mem_write(s, TNP_MEM_I2C0_MUX_EN, 0u, timeout_ms) < 0) {
        return -1;
    }
    if (m1 != 0u && tnp_session_mem_write(s, TNP_MEM_I2C1_MUX_EN, 0u, timeout_ms) < 0) {
        return -1;
    }

    bool high_clk = (pixclk_khz >= 65000u);
    if (ch7301_wake_one(s, TNP_CH7301_ADDR_DVI, high_clk, true, timeout_ms) < 0) {
        return -1;
    }
    return ch7301_wake_one(s, TNP_CH7301_ADDR_HDMI, high_clk, false, timeout_ms);
}
