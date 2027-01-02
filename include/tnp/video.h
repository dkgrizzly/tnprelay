#ifndef TNP_VIDEO_H
#define TNP_VIDEO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tnp/session.h"

typedef struct {
    uint32_t pixclk_khz;
    uint16_t hactive;
    uint16_t hblank;
    uint16_t hfp;
    uint16_t hsync;
    uint16_t hborder;
    uint16_t vactive;
    uint16_t vblank;
    uint16_t vfp;
    uint16_t vsync;
    uint16_t vborder;
    uint8_t  hsync_pos;
    uint8_t  vsync_pos;
} tnp_video_timing_t;

/* EDID over I2C (0x6000..0x6010) */
int  tnp_edid_read(tnp_session_t *s, uint8_t edid[128], int timeout_ms);
bool tnp_edid_validate(const uint8_t edid[128]);
bool tnp_edid_parse_preferred(const uint8_t edid[128], tnp_video_timing_t *out);

/* Clock synthesizer and VGA timing registers (opt-in on G2) */
uint32_t tnp_calc_clk_synth(uint32_t freq_mhz);
uint32_t tnp_lookup_clk_synth(uint32_t freq_mhz);
uint32_t tnp_g2_calc_pixclk(uint32_t target_khz, uint32_t *actual_khz_out);
bool tnp_video_clamp_timing(tnp_video_timing_t *t);
bool tnp_video_preset_timing(uint16_t w, uint16_t h, tnp_video_timing_t *out);
int  tnp_write_clk_synth(tnp_session_t *s, uint32_t setting, int timeout_ms);
int  tnp_video_set_timing(tnp_session_t *s, const tnp_video_timing_t *t, int timeout_ms);

/* Board-aware bring-up helpers (support G1 and G2; guard others with ENOTSUP) */
int  tnp_ddr_init(tnp_session_t *s, int timeout_ms);
int  tnp_video_init(tnp_session_t *s, const tnp_video_timing_t *t, int timeout_ms);

/* G1-only bring-up helpers (strictly guarded by cfg[0x00] == TNP_BOARD_G1) */
int  tnp_ddr_init_g1(tnp_session_t *s, int timeout_ms);
int  tnp_video_init_g1(tnp_session_t *s, const tnp_video_timing_t *t, int timeout_ms);

/* G2-only bring-up & Chrontel CH7301C I2C3 helpers (guarded by tnp_board_is_g2) */
int  tnp_video_init_g2(tnp_session_t *s, const tnp_video_timing_t *t, int timeout_ms);
int  tnp_ch7301_read_g2(tnp_session_t *s, uint8_t addr7, uint8_t reg,
                        uint8_t *val, int timeout_ms);
int  tnp_ch7301_write_g2(tnp_session_t *s, uint8_t addr7, uint8_t reg,
                         uint8_t val, int timeout_ms);
int  tnp_ch7301_init_g2(tnp_session_t *s, uint32_t pixclk_khz, int timeout_ms);

/* VDC 1.5 Endpoint 1 packet encoders (BGR byte order, big-endian coords).
 * Return encoded byte length or -1 if cap is too small. */
int tnp_vdc_set_dest(uint8_t *buf, size_t cap, uint32_t origin, uint16_t stride);
int tnp_vdc_mem_blit(uint8_t *buf, size_t cap, uint32_t origin, uint16_t stride,
                     uint16_t src_x, uint16_t src_y, uint16_t w, uint16_t h,
                     uint16_t dst_x, uint16_t dst_y);
int tnp_vdc_cursor_blit(uint8_t *buf, size_t cap, uint32_t origin);
int tnp_vdc_fill_rect(uint8_t *buf, size_t cap, uint16_t x, uint16_t y,
                      uint16_t w, uint16_t h, uint8_t b, uint8_t g, uint8_t r);
int tnp_vdc_rle_solid_tile(uint8_t *buf, size_t cap, uint8_t tx, uint8_t ty,
                           bool is_16bpp, uint8_t b, uint8_t g, uint8_t r);
int tnp_vdc_2color_tile(uint8_t *buf, size_t cap, uint8_t tx, uint8_t ty,
                        bool is_16bpp, const uint8_t c0[3], const uint8_t c1[3],
                        const uint8_t bitmap[8]);
int tnp_vdc_4color_tile(uint8_t *buf, size_t cap, uint8_t tx, uint8_t ty,
                        bool is_16bpp, const uint8_t palette[4][3],
                        const uint8_t pixels[16]);

/* High-level 24bpp XRGB8888 (0x00RRGGBB host little-endian) tile/rect encoders */
#define TNP_VDC_MAX_TILE_BYTES 196u /* 3-byte hdr + 1-byte lit hdr + 64 * 3 BGR */

int tnp_vdc_encode_tile_xrgb32(uint8_t *buf, size_t cap, uint8_t tx, uint8_t ty,
                               const uint32_t *fb, uint32_t fb_stride_px,
                               uint16_t fb_w, uint16_t fb_h);
int tnp_vdc_send_rect_xrgb32(tnp_session_t *s, const uint32_t *fb,
                             uint32_t fb_stride_px, uint16_t fb_w, uint16_t fb_h,
                             uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             int timeout_ms);

/* G1 EP5 32x32 hardware cursor (big-endian RGB5515, bit 5 opaque) + 0x3021 pos */
void tnp_cursor_encode_argb32(const uint32_t *argb, uint16_t w, uint16_t h,
                              uint8_t pkt0[1025], uint8_t pkt1[1025]);
int  tnp_cursor_set_argb32(tnp_session_t *s, const uint32_t *argb,
                           uint16_t w, uint16_t h, int hot_x, int hot_y,
                           int timeout_ms);
int  tnp_cursor_move(tnp_session_t *s, int x, int y, int hot_x, int hot_y,
                     int timeout_ms);
int  tnp_cursor_hide(tnp_session_t *s, int timeout_ms);

#endif /* TNP_VIDEO_H */
