#ifndef TNP_AUDIO_H
#define TNP_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tnp/protocol.h"
#include "tnp/session.h"

/* FPGA audio control register (mem[0x4000]) bits verified on stock G1 */
#define TNP_AUDIO_CTRL_RESET      0x00000001u
#define TNP_AUDIO_CTRL_GATE       0x00100000u /* keep 0 for active audio */
#define TNP_AUDIO_CTRL_I2S_EN     0x08000000u /* WM8750BL I2S enable (must be 1) */
#define TNP_AUDIO_CTRL_TX_EN      0x40000000u
#define TNP_AUDIO_CTRL_RX_EN      0x80000000u

/* Default RX packet trigger (mem[0x4003]); 9 -> ~512 S8 samples + 1B seq @ 48 kHz */
#define TNP_AUDIO_TRIG_DEFAULT    9u

/* Status bits in mem[0x4004] */
#define TNP_AUDIO_STAT_TX_OVF     0x00000001u
#define TNP_AUDIO_STAT_TX_UND     0x00000002u

/* Hardware TX FIFO & EP3 packet sizing */
#define TNP_AUDIO_TX_FIFO_BYTES   8192u
#define TNP_AUDIO_TX_TARGET_BYTES 3072u
#define TNP_AUDIO_MAX_TX_PKT      1024u

/* Internal RX ring capacity (decoded S16_LE mono samples) */
#define TNP_AUDIO_RX_RING_CAP     8192u

/* Default sample rate (exact 12 MHz / 250 on WM8750BL USB mode) */
#define TNP_AUDIO_DEFAULT_RATE    48000u

/* WM8750BL I2C control word for mem[0x600C] */
#define TNP_WM8750_I2C_CTRL       0x0020FF31u

typedef void (*tnp_audio_rx_cb_t)(const int16_t *samples, size_t nsamples, void *ctx);

typedef struct tnp_audio {
    tnp_session_t *session;
    bool           initialized;
    bool           is_g2;
    uint32_t       sample_rate;
    bool           tx_enabled;
    bool           rx_enabled;

    uint8_t        out_vol_pct;
    bool           out_muted;
    uint8_t        in_vol_pct;
    bool           in_muted;

    int32_t        tx_err_state;
    int32_t        fifo_est_bytes;
    uint64_t       last_poll_ms;
    uint64_t       frac_acc;

    uint8_t        last_rx_seq;
    bool           have_rx_seq;

    uint32_t       rx_packets;
    uint32_t       tx_packets;
    uint32_t       tx_underruns;
    uint32_t       tx_overflows;

    tnp_ep_cb_t    prev_ep_cb;
    void          *prev_ep_ctx;

    int16_t        rx_ring[TNP_AUDIO_RX_RING_CAP];
    size_t         rx_head;
    size_t         rx_tail;
    size_t         rx_count;
} tnp_audio_t;

/* Pure codec / math helpers (unit-testable without hardware) */
uint32_t tnp_wm8750_pack_i2c(uint8_t reg, uint16_t val9);
bool     tnp_wm8750_sr_reg(uint32_t sample_rate_hz, uint16_t *reg_val_out);
bool     tnp_wm8750_sr_reg_g2(uint32_t sample_rate_hz, uint16_t *reg_val_out);
uint8_t  tnp_audio_pct_to_dac_vol(uint8_t vol_pct);
uint8_t  tnp_audio_pct_to_adc_vol(uint8_t vol_pct);
size_t   tnp_audio_s16_to_s8(const int16_t *in, size_t nframes, unsigned channels,
                             int8_t *out, int32_t *err_state);
size_t   tnp_audio_decode_rx_pkt(const uint8_t *pkt, size_t len,
                                 int16_t *out, size_t out_cap, uint8_t *seq_out);

/* Hardware control & streaming (supports G1 and G2; guards others with ENOTSUP) */
int    tnp_wm8750_write(tnp_session_t *s, uint8_t reg, uint16_t val9, int timeout_ms);
int    tnp_audio_init(tnp_audio_t *a, tnp_session_t *s,
                      uint32_t sample_rate_hz, int timeout_ms);
int    tnp_audio_init_g1(tnp_audio_t *a, tnp_session_t *s,
                         uint32_t sample_rate_hz, int timeout_ms);
int    tnp_audio_set_stream(tnp_audio_t *a, bool tx_en, bool rx_en, int timeout_ms);
int    tnp_audio_set_playback_vol(tnp_audio_t *a, uint8_t vol_pct, bool muted, int timeout_ms);
int    tnp_audio_set_capture_vol(tnp_audio_t *a, uint8_t vol_pct, bool muted, int timeout_ms);
int    tnp_audio_send_s8(tnp_audio_t *a, const int8_t *samples, size_t nsamples, int timeout_ms);
int    tnp_audio_poll_status(tnp_audio_t *a, uint16_t *consumed_out,
                             bool *underrun_out, bool *overflow_out, int timeout_ms);
size_t tnp_audio_pop_rx(tnp_audio_t *a, int16_t *out, size_t max_samples);
void   tnp_audio_shutdown(tnp_audio_t *a);

#endif /* TNP_AUDIO_H */
