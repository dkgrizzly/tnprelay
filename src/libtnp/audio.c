#include "tnp/audio.h"

#include <errno.h>
#include <string.h>
#include <time.h>

static void audio_sleep_ms(uint32_t ms) {
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)(ms % 1000u) * 1000000L,
    };
    nanosleep(&ts, NULL);
}

uint32_t tnp_wm8750_pack_i2c(uint8_t reg, uint16_t val9) {
    return (0x0000FF00u & ((uint32_t)val9 << 8)) |
           (0x00000001u & ((uint32_t)val9 >> 8)) |
           (0x000000FEu & ((uint32_t)reg << 1));
}

bool tnp_wm8750_sr_reg(uint32_t sample_rate_hz, uint16_t *reg_val_out) {
    uint16_t v;
    switch (sample_rate_hz) {
    case 48000u: v = 0x001u; break; /* 12 MHz / 250 = 48.000 kHz exact */
    case 44100u: v = 0x023u; break; /* 44.118 kHz (USB mode) */
    case 22050u: v = 0x037u; break; /* 22.059 kHz (USB mode) */
    case 8000u:  v = 0x027u; break; /* 8.018 kHz (USB mode) */
    default:
        return false;
    }
    if (reg_val_out) {
        *reg_val_out = v;
    }
    return true;
}

bool tnp_wm8750_sr_reg_g2(uint32_t sample_rate_hz, uint16_t *reg_val_out) {
    uint16_t v = 0u;
    if (!tnp_wm8750_sr_reg(sample_rate_hz, &v)) {
        return false;
    }
    /* Stock G2 feeds 24.000 MHz MCLK (2x G1's 12 MHz); set CLKDIV2 (bit 6). */
    if (reg_val_out) {
        *reg_val_out = (uint16_t)(v | 0x040u);
    }
    return true;
}

uint8_t tnp_audio_pct_to_dac_vol(uint8_t vol_pct) {
    if (vol_pct == 0u) {
        return 0x00u; /* digital mute */
    }
    if (vol_pct > 100u) {
        vol_pct = 100u;
    }
    /* Map 1..100% to 0x9C..0xFF (~-49.5 dB .. 0.0 dB at 0.5 dB/step) */
    return (uint8_t)(0x9Bu + vol_pct);
}

uint8_t tnp_audio_pct_to_adc_vol(uint8_t vol_pct) {
    if (vol_pct == 0u) {
        return 0x00u; /* digital mute */
    }
    if (vol_pct > 100u) {
        vol_pct = 100u;
    }
    /* Map 1..100% to 0x60..0xC3 (~-49.5 dB .. 0.0 dB at 0.5 dB/step) */
    return (uint8_t)(0x5Fu + vol_pct);
}

size_t tnp_audio_s16_to_s8(const int16_t *in, size_t nframes, unsigned channels,
                           int8_t *out, int32_t *err_state) {
    if (!in || !out || nframes == 0u || channels == 0u) {
        return 0u;
    }
    int32_t err = err_state ? *err_state : 0;
    for (size_t i = 0u; i < nframes; i++) {
        int32_t x;
        if (channels == 1u) {
            x = (int32_t)in[i];
        } else if (channels == 2u) {
            x = ((int32_t)in[2u * i] + (int32_t)in[2u * i + 1u]) / 2;
        } else {
            int32_t sum = 0;
            for (unsigned c = 0u; c < channels; c++) {
                sum += (int32_t)in[i * channels + c];
            }
            x = sum / (int32_t)channels;
        }

        /* 1st-order error-feedback noise shaping; clamp without windup */
        int32_t shaped = x + err;
        int32_t biased = shaped + 32896; /* 128 * 256 + 128 */
        int32_t s8;
        if (biased < 0) {
            s8 = -128;
            err = 0;
        } else {
            s8 = (biased >> 8) - 128;
            if (s8 > 127) {
                s8 = 127;
                err = 0;
            } else if (s8 < -128) {
                s8 = -128;
                err = 0;
            } else {
                err = shaped - (s8 * 256);
            }
        }
        out[i] = (int8_t)s8;
    }
    if (err_state) {
        *err_state = err;
    }
    return nframes;
}

size_t tnp_audio_decode_rx_pkt(const uint8_t *pkt, size_t len,
                               int16_t *out, size_t out_cap, uint8_t *seq_out) {
    if (!pkt || len < 2u || !out || out_cap == 0u) {
        return 0u;
    }
    if (seq_out) {
        *seq_out = pkt[len - 1u];
    }
    size_t ns = len - 1u;
    if (ns > out_cap) {
        ns = out_cap;
    }
    for (size_t i = 0u; i < ns; i++) {
        out[i] = (int16_t)((int32_t)(int8_t)pkt[i] * 256);
    }
    return ns;
}

int tnp_wm8750_write(tnp_session_t *s, uint8_t reg, uint16_t val9, int timeout_ms) {
    if (!s || !s->connected) {
        errno = ENOTCONN;
        return -1;
    }
    uint32_t i2cdata = tnp_wm8750_pack_i2c(reg, val9);
    tnp_reg_write_t seq[5] = {
        { TNP_MEM_I2C_STATUS, 0u },
        { TNP_MEM_I2C_CTRL,   0u },
        { TNP_MEM_I2C_ADDR,   TNP_I2C_ADDR_WOLFSON },
        { TNP_MEM_I2C_DATA,   i2cdata },
        { TNP_MEM_I2C_CTRL,   TNP_WM8750_I2C_CTRL },
    };
    if (tnp_session_mem_write_batch(s, seq, 5u, timeout_ms) < 0) {
        return -1;
    }

    uint32_t st = 0u;
    for (int tries = 0; tries < 32; tries++) {
        if (tnp_session_mem_read(s, TNP_MEM_I2C_STATUS, &st, timeout_ms) < 0) {
            return -1;
        }
        if (st & 0x1u) {
            break;
        }
    }
    tnp_reg_write_t clr[2] = {
        { TNP_MEM_I2C_CTRL,   0u },
        { TNP_MEM_I2C_STATUS, 0u },
    };
    (void)tnp_session_mem_write_batch(s, clr, 2u, timeout_ms);
    if (!(st & 0x1u)) {
        errno = EIO;
        return -1;
    }
    return 0;
}

static void audio_on_ep_rx(uint8_t ep, const uint8_t *data, size_t len, void *ctx) {
    tnp_audio_t *a = (tnp_audio_t *)ctx;
    if (!a) {
        return;
    }
    if (ep != TNP_EP_AUDIO) {
        if (a->prev_ep_cb) {
            a->prev_ep_cb(ep, data, len, a->prev_ep_ctx);
        }
        return;
    }
    if (!data || len == 0u) {
        return;
    }
    if (len == 1u) {
        /* 1-byte seq-only silence-suppressed packet */
        a->last_rx_seq = data[0];
        a->have_rx_seq = true;
        a->rx_packets++;
        return;
    }
    int16_t tmp[1024];
    uint8_t seq = 0u;
    size_t ns = tnp_audio_decode_rx_pkt(data, len, tmp, 1024u, &seq);
    a->last_rx_seq = seq;
    a->have_rx_seq = true;
    a->rx_packets++;

    for (size_t i = 0u; i < ns; i++) {
        if (a->rx_count >= TNP_AUDIO_RX_RING_CAP) {
            a->rx_tail = (a->rx_tail + 1u) % TNP_AUDIO_RX_RING_CAP;
            a->rx_count--;
        }
        a->rx_ring[a->rx_head] = tmp[i];
        a->rx_head = (a->rx_head + 1u) % TNP_AUDIO_RX_RING_CAP;
        a->rx_count++;
    }
}

int tnp_audio_set_playback_vol(tnp_audio_t *a, uint8_t vol_pct, bool muted, int timeout_ms) {
    if (!a || !a->session || !a->initialized) {
        errno = ENOTCONN;
        return -1;
    }
    if (vol_pct > 100u) {
        vol_pct = 100u;
    }
    uint8_t dac_vol = muted ? 0x00u : tnp_audio_pct_to_dac_vol(vol_pct);
    int rc = 0;
    rc |= tnp_wm8750_write(a->session, 0x0Au, (uint16_t)dac_vol, timeout_ms);
    rc |= tnp_wm8750_write(a->session, 0x0Bu, (uint16_t)(0x100u | dac_vol), timeout_ms);
    rc |= tnp_wm8750_write(a->session, 0x05u, muted ? 0x008u : 0x000u, timeout_ms);
    if (rc == 0) {
        a->out_vol_pct = vol_pct;
        a->out_muted = muted;
    }
    return rc;
}

int tnp_audio_set_capture_vol(tnp_audio_t *a, uint8_t vol_pct, bool muted, int timeout_ms) {
    if (!a || !a->session || !a->initialized) {
        errno = ENOTCONN;
        return -1;
    }
    if (vol_pct > 100u) {
        vol_pct = 100u;
    }
    uint8_t adc_vol = muted ? 0x00u : tnp_audio_pct_to_adc_vol(vol_pct);
    int rc = 0;
    rc |= tnp_wm8750_write(a->session, 0x15u, (uint16_t)adc_vol, timeout_ms);
    rc |= tnp_wm8750_write(a->session, 0x16u, (uint16_t)(0x100u | adc_vol), timeout_ms);
    if (rc == 0) {
        a->in_vol_pct = vol_pct;
        a->in_muted = muted;
    }
    return rc;
}

int tnp_audio_init(tnp_audio_t *a, tnp_session_t *s,
                   uint32_t sample_rate_hz, int timeout_ms) {
    if (!a || !s || !s->connected) {
        errno = EINVAL;
        return -1;
    }
    if (sample_rate_hz == 0u) {
        sample_rate_hz = TNP_AUDIO_DEFAULT_RATE;
    }

    uint32_t board_id = 0u;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    bool is_g2 = tnp_board_is_g2(board_id);
    if (board_id != TNP_BOARD_G1 && !is_g2) {
        errno = ENOTSUP;
        return -1;
    }

    uint16_t sr_reg = 0u;
    bool sr_ok = is_g2 ? tnp_wm8750_sr_reg_g2(sample_rate_hz, &sr_reg)
                       : tnp_wm8750_sr_reg(sample_rate_hz, &sr_reg);
    if (!sr_ok) {
        errno = EINVAL;
        return -1;
    }

    memset(a, 0, sizeof(*a));
    a->session = s;
    a->is_g2 = is_g2;
    a->sample_rate = sample_rate_hz;
    a->out_vol_pct = 100u;
    a->out_muted = false;
    a->in_vol_pct = 100u;
    a->in_muted = false;
    a->last_poll_ms = tnp_monotonic_ms();

    static const struct { uint8_t reg; uint16_t val; } pre_init[] = {
        { 0x0Fu, 0x001u }, /* software reset */
        { 0x19u, 0x000u }, /* power down before ramping up */
    };
    for (size_t i = 0u; i < sizeof(pre_init) / sizeof(pre_init[0]); i++) {
        if (tnp_wm8750_write(s, pre_init[i].reg, pre_init[i].val, timeout_ms) < 0) {
            return -1;
        }
    }
    audio_sleep_ms(100u);

    const struct { uint8_t reg; uint16_t val; } init_seq[] = {
        { 0x19u, 0x1FEu }, /* PWR1: VMID/VREF/AIN/ADCs */
        { 0x1Au, 0x1FEu }, /* PWR2: DACs/LOUT1/ROUT1/LOUT2/ROUT2 */
        { 0x18u, 0x040u }, /* ADDCTL2: headphone switchover (HPSWEN=1) */
        { 0x17u, 0x1C0u }, /* ADDCTL1: VSEL=3.3V, thermal/zero-cross */
        { 0x08u, sr_reg }, /* sample rate (USB 12 MHz mode) */
        { 0x07u, 0x042u }, /* I2S 16-bit master mode */
        { 0x22u, 0x100u }, /* LMIX: LDAC -> LOUT */
        { 0x25u, 0x100u }, /* RMIX: RDAC -> ROUT */
        { 0x02u, 0x075u }, /* LOUT1 analog vol */
        { 0x03u, 0x175u }, /* ROUT1 analog vol + update */
        { 0x28u, 0x075u }, /* LOUT2 analog vol */
        { 0x29u, 0x175u }, /* ROUT2 analog vol + update */
        { 0x00u, 0x017u }, /* LINVOL: unmuted, 0 dB */
        { 0x01u, 0x117u }, /* RINVOL: unmuted, 0 dB + update */
        { 0x20u, 0x020u }, /* ADCL: LINPUT1, +20 dB mic boost */
        { 0x21u, 0x020u }, /* ADCR: RINPUT1, +20 dB mic boost */
        { 0x11u, 0x000u }, /* ALC disabled (use manual PGA + mic boost) */
        { 0x14u, 0x000u }, /* noise gate disabled */
    };
    for (size_t i = 0u; i < sizeof(init_seq) / sizeof(init_seq[0]); i++) {
        if (tnp_wm8750_write(s, init_seq[i].reg, init_seq[i].val, timeout_ms) < 0) {
            return -1;
        }
    }

    a->initialized = true;
    (void)tnp_audio_set_playback_vol(a, a->out_vol_pct, a->out_muted, timeout_ms);
    (void)tnp_audio_set_capture_vol(a, a->in_vol_pct, a->in_muted, timeout_ms);

    /* Reset BCLK domain and leave FPGA audio core stopped until a stream starts */
    if (tnp_session_mem_write(s, TNP_MEM_AUDIO_CTRL, TNP_AUDIO_CTRL_RESET, timeout_ms) < 0) {
        a->initialized = false;
        return -1;
    }
    audio_sleep_ms(15u);
    tnp_reg_write_t core_init[3] = {
        { TNP_MEM_AUDIO_CTRL, 0u },
        { TNP_MEM_AUDIO_TRIG, 0u },
        { TNP_MEM_AUDIO_IRQ,  1u },
    };
    if (tnp_session_mem_write_batch(s, core_init, 3u, timeout_ms) < 0) {
        a->initialized = false;
        return -1;
    }

    a->prev_ep_cb = s->on_ep_msg;
    a->prev_ep_ctx = s->ep_ctx;
    tnp_session_set_ep_cb(s, audio_on_ep_rx, a);
    return 0;
}

int tnp_audio_init_g1(tnp_audio_t *a, tnp_session_t *s,
                      uint32_t sample_rate_hz, int timeout_ms) {
    if (!a || !s || !s->connected) {
        errno = EINVAL;
        return -1;
    }
    uint32_t board_id = 0u;
    if (tnp_session_cfg_read(s, TNP_CFG_BOARD_ID, &board_id, timeout_ms) < 0) {
        return -1;
    }
    if (board_id != TNP_BOARD_G1) {
        errno = ENOTSUP;
        return -1;
    }
    return tnp_audio_init(a, s, sample_rate_hz, timeout_ms);
}

int tnp_audio_set_stream(tnp_audio_t *a, bool tx_en, bool rx_en, int timeout_ms) {
    if (!a || !a->session || !a->initialized) {
        errno = ENOTCONN;
        return -1;
    }
    uint32_t ctrl = TNP_AUDIO_CTRL_I2S_EN |
                    (tx_en ? TNP_AUDIO_CTRL_TX_EN : 0u) |
                    (rx_en ? TNP_AUDIO_CTRL_RX_EN : 0u);

    if (!tx_en && !rx_en) {
        tnp_reg_write_t stop_seq[3] = {
            { TNP_MEM_AUDIO_CTRL, 0u },
            { TNP_MEM_AUDIO_TRIG, 0u },
            { TNP_MEM_AUDIO_IRQ,  1u },
        };
        if (tnp_session_mem_write_batch(a->session, stop_seq, 3u, timeout_ms) < 0) {
            return -1;
        }
        a->fifo_est_bytes = 0;
        a->tx_err_state = 0;
        a->last_poll_ms = tnp_monotonic_ms();
        a->frac_acc = 0u;
    } else if ((tx_en && !a->tx_enabled) || (rx_en && !a->rx_enabled)) {
        if (tnp_session_mem_write(a->session, TNP_MEM_AUDIO_CTRL,
                                  TNP_AUDIO_CTRL_RESET, timeout_ms) < 0) {
            return -1;
        }
        audio_sleep_ms(15u);
        tnp_reg_write_t start_seq[3] = {
            { TNP_MEM_AUDIO_TRIG, rx_en ? TNP_AUDIO_TRIG_DEFAULT : 0u },
            { TNP_MEM_AUDIO_CTRL, ctrl },
            { TNP_MEM_AUDIO_IRQ,  1u },
        };
        if (tnp_session_mem_write_batch(a->session, start_seq, 3u, timeout_ms) < 0) {
            return -1;
        }
        a->fifo_est_bytes = 0;
        a->tx_err_state = 0;
        a->last_poll_ms = tnp_monotonic_ms();
        a->frac_acc = 0u;
    } else {
        tnp_reg_write_t upd_seq[2] = {
            { TNP_MEM_AUDIO_TRIG, rx_en ? TNP_AUDIO_TRIG_DEFAULT : 0u },
            { TNP_MEM_AUDIO_CTRL, ctrl },
        };
        if (tnp_session_mem_write_batch(a->session, upd_seq, 2u, timeout_ms) < 0) {
            return -1;
        }
        if (!tx_en) {
            a->fifo_est_bytes = 0;
            a->tx_err_state = 0;
            a->last_poll_ms = tnp_monotonic_ms();
            a->frac_acc = 0u;
        }
    }

    if (!rx_en) {
        a->rx_head = 0u;
        a->rx_tail = 0u;
        a->rx_count = 0u;
        a->have_rx_seq = false;
    }

    a->tx_enabled = tx_en;
    a->rx_enabled = rx_en;
    return 0;
}

int tnp_audio_send_s8(tnp_audio_t *a, const int8_t *samples, size_t nsamples, int timeout_ms) {
    if (!a || !a->session || !a->initialized) {
        errno = ENOTCONN;
        return -1;
    }
    if (!samples || nsamples == 0u) {
        return 0;
    }
    size_t off = 0u;
    while (off < nsamples) {
        size_t chunk = nsamples - off;
        if (chunk > TNP_AUDIO_MAX_TX_PKT) {
            chunk = TNP_AUDIO_MAX_TX_PKT;
        }
        if (tnp_session_ep_send(a->session, TNP_EP_AUDIO,
                                (const uint8_t *)(samples + off), chunk,
                                timeout_ms) < 0) {
            return -1;
        }
        off += chunk;
        a->fifo_est_bytes += (int32_t)chunk;
        a->tx_packets++;
    }
    return 0;
}

int tnp_audio_poll_status(tnp_audio_t *a, uint16_t *consumed_out,
                          bool *underrun_out, bool *overflow_out, int timeout_ms) {
    if (!a || !a->session || !a->initialized) {
        errno = ENOTCONN;
        return -1;
    }
    uint32_t st = 0u;
    if (tnp_session_mem_read(a->session, TNP_MEM_AUDIO_IRQ, &st, timeout_ms) < 0) {
        return -1;
    }
    uint16_t consumed = 0u;
    bool ovf = (st & TNP_AUDIO_STAT_TX_OVF) != 0u;
    bool und = (st & TNP_AUDIO_STAT_TX_UND) != 0u;

    if (a->is_g2) {
        /* G2 mem[0x4004][31:16] is always 0 (no consumed-byte counter); pace by wall clock. */
        uint64_t now = tnp_monotonic_ms();
        uint64_t dt = (now >= a->last_poll_ms) ? (now - a->last_poll_ms) : 0u;
        a->last_poll_ms = now;
        if (a->tx_enabled) {
            uint64_t total = dt * (uint64_t)a->sample_rate + a->frac_acc;
            uint64_t est = total / 1000u;
            a->frac_acc = total % 1000u;
            if (est > (uint64_t)INT32_MAX) {
                a->fifo_est_bytes = 0;
                consumed = 0xFFFFu;
            } else {
                a->fifo_est_bytes -= (int32_t)est;
                if (a->fifo_est_bytes < 0) {
                    a->fifo_est_bytes = 0;
                }
                consumed = (est > 0xFFFFu) ? 0xFFFFu : (uint16_t)est;
            }
            if (und) {
                a->fifo_est_bytes = 0;
            } else if (ovf) {
                a->fifo_est_bytes = (int32_t)TNP_AUDIO_TX_FIFO_BYTES;
            }
        } else {
            a->fifo_est_bytes = 0;
            a->frac_acc = 0u;
        }
    } else {
        consumed = (uint16_t)((st >> 16) & 0xFFFFu);
        /* Ignore initial 0xFFFF sentinel on first read after BCLK reset */
        if (consumed != 0xFFFFu) {
            a->fifo_est_bytes -= (int32_t)consumed;
            if (a->fifo_est_bytes < 0) {
                a->fifo_est_bytes = 0;
            }
        } else {
            consumed = 0u;
        }
    }
    if (ovf) {
        a->tx_overflows++;
    }
    if (und) {
        a->tx_underruns++;
    }
    if (ovf || und) {
        (void)tnp_session_mem_write(a->session, TNP_MEM_AUDIO_IRQ, 1u, timeout_ms);
    }

    if (consumed_out) *consumed_out = consumed;
    if (underrun_out) *underrun_out = und;
    if (overflow_out) *overflow_out = ovf;
    return 0;
}

size_t tnp_audio_pop_rx(tnp_audio_t *a, int16_t *out, size_t max_samples) {
    if (!a || !out || max_samples == 0u || a->rx_count == 0u) {
        return 0u;
    }
    size_t n = (a->rx_count < max_samples) ? a->rx_count : max_samples;
    for (size_t i = 0u; i < n; i++) {
        out[i] = a->rx_ring[a->rx_tail];
        a->rx_tail = (a->rx_tail + 1u) % TNP_AUDIO_RX_RING_CAP;
        a->rx_count--;
    }
    return n;
}

void tnp_audio_shutdown(tnp_audio_t *a) {
    if (!a) {
        return;
    }
    if (a->initialized && a->session && a->session->connected) {
        (void)tnp_wm8750_write(a->session, 0x05u, 0x008u, 500);
        tnp_reg_write_t stop_seq[3] = {
            { TNP_MEM_AUDIO_CTRL, 0u },
            { TNP_MEM_AUDIO_TRIG, 0u },
            { TNP_MEM_AUDIO_IRQ,  1u },
        };
        (void)tnp_session_mem_write_batch(a->session, stop_seq, 3u, 500);
    }
    if (a->initialized && a->session) {
        tnp_session_set_ep_cb(a->session, a->prev_ep_cb, a->prev_ep_ctx);
    }
    a->tx_enabled = false;
    a->rx_enabled = false;
    a->initialized = false;
}
