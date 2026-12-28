#include "audio.h"

#include <string.h>

#define FP_SHIFT 32u
#define FP_ONE   (1ULL << FP_SHIFT)
#define FP_MASK  (FP_ONE - 1ULL)

uint8_t rdp_audio_vol_to_pct(uint32_t rdpsnd_vol, bool *muted_out) {
    if (muted_out) {
        *muted_out = (rdpsnd_vol == 0u);
    }
    if (rdpsnd_vol == 0u) {
        return 0u;
    }
    uint32_t left = rdpsnd_vol & 0xFFFFu;
    uint32_t right = (rdpsnd_vol >> 16) & 0xFFFFu;
    uint32_t avg = (left + right + 1u) / 2u;
    uint32_t pct = (avg * 100u + 32767u) / 65535u;
    if (pct > 100u) pct = 100u;
    return (uint8_t)pct;
}

uint32_t rdp_audio_pct_to_vol(uint8_t pct, bool muted) {
    if (muted || pct == 0u) {
        return 0u;
    }
    if (pct > 100u) pct = 100u;
    uint32_t v = ((uint32_t)pct * 65535u + 50u) / 100u;
    if (v > 0xFFFFu) v = 0xFFFFu;
    return (v << 16) | v;
}

void rdp_audio_resampler_reset(rdp_audio_resampler_t *rs) {
    if (!rs) {
        return;
    }
    memset(rs, 0, sizeof(*rs));
}

static inline int16_t read_mono_frame(const int16_t *in, size_t idx, unsigned ch) {
    if (ch == 1u) {
        return in[idx];
    }
    int32_t l = in[idx * ch];
    int32_t r = in[idx * ch + 1u];
    return (int16_t)((l + r) / 2);
}

static inline int16_t interp_sample(int16_t a, int16_t b, uint64_t frac) {
    int64_t diff = (int64_t)b - (int64_t)a;
    int64_t val = (int64_t)a + ((diff * (int64_t)frac) >> FP_SHIFT);
    if (val > 32767) val = 32767;
    if (val < -32768) val = -32768;
    return (int16_t)val;
}

size_t rdp_audio_resample_to_mono_s16(rdp_audio_resampler_t *rs,
                                      const int16_t *in, size_t in_frames,
                                      unsigned in_channels,
                                      uint32_t in_rate, uint32_t out_rate,
                                      int16_t *out, size_t out_cap) {
    if (!rs || !in || in_frames == 0u || !out || out_cap == 0u ||
        (in_channels != 1u && in_channels != 2u) || in_rate == 0u || out_rate == 0u) {
        return 0u;
    }

    if (in_rate == out_rate) {
        size_t n = (in_frames < out_cap) ? in_frames : out_cap;
        if (in_channels == 1u) {
            memcpy(out, in, n * sizeof(int16_t));
        } else {
            for (size_t i = 0u; i < n; i++) {
                out[i] = read_mono_frame(in, i, in_channels);
            }
        }
        rs->prev_sample = read_mono_frame(in, n - 1u, in_channels);
        rs->have_prev = true;
        rs->phase_fp = 0u;
        return n;
    }

    /* Linear interpolation using 32.32 fixed-point step = in_rate / out_rate */
    uint64_t step = ((uint64_t)in_rate << FP_SHIFT) / (uint64_t)out_rate;
    uint64_t limit = (uint64_t)in_frames << FP_SHIFT;
    size_t produced = 0u;

    while (rs->phase_fp < limit && produced < out_cap) {
        uint64_t idx = rs->phase_fp >> FP_SHIFT;
        uint64_t frac = rs->phase_fp & FP_MASK;
        int16_t s0, s1;
        if (idx == 0u) {
            s1 = read_mono_frame(in, 0u, in_channels);
            s0 = rs->have_prev ? rs->prev_sample : s1;
        } else {
            s0 = read_mono_frame(in, (size_t)(idx - 1u), in_channels);
            s1 = read_mono_frame(in, (size_t)idx, in_channels);
        }
        out[produced++] = interp_sample(s0, s1, frac);
        rs->phase_fp += step;
    }

    if (rs->phase_fp >= limit) {
        rs->phase_fp -= limit;
        rs->prev_sample = read_mono_frame(in, in_frames - 1u, in_channels);
        rs->have_prev = true;
    }
    return produced;
}

size_t rdp_audio_resample_mono_to_pcm(rdp_audio_resampler_t *rs,
                                      const int16_t *in, size_t in_frames,
                                      uint32_t in_rate, uint32_t out_rate,
                                      unsigned out_channels,
                                      int16_t *out, size_t out_cap_frames) {
    if (!rs || !in || in_frames == 0u || !out || out_cap_frames == 0u ||
        (out_channels != 1u && out_channels != 2u) || in_rate == 0u || out_rate == 0u) {
        return 0u;
    }

    if (in_rate == out_rate) {
        size_t n = (in_frames < out_cap_frames) ? in_frames : out_cap_frames;
        if (out_channels == 1u) {
            memcpy(out, in, n * sizeof(int16_t));
        } else {
            for (size_t i = 0u; i < n; i++) {
                out[i * 2u] = in[i];
                out[i * 2u + 1u] = in[i];
            }
        }
        rs->prev_sample = in[n - 1u];
        rs->have_prev = true;
        rs->phase_fp = 0u;
        return n;
    }

    uint64_t step = ((uint64_t)in_rate << FP_SHIFT) / (uint64_t)out_rate;
    uint64_t limit = (uint64_t)in_frames << FP_SHIFT;
    size_t produced = 0u;

    while (rs->phase_fp < limit && produced < out_cap_frames) {
        uint64_t idx = rs->phase_fp >> FP_SHIFT;
        uint64_t frac = rs->phase_fp & FP_MASK;
        int16_t s0, s1;
        if (idx == 0u) {
            s1 = in[0];
            s0 = rs->have_prev ? rs->prev_sample : s1;
        } else {
            s0 = in[(size_t)(idx - 1u)];
            s1 = in[(size_t)idx];
        }
        int16_t sample = interp_sample(s0, s1, frac);
        if (out_channels == 1u) {
            out[produced] = sample;
        } else {
            out[produced * 2u] = sample;
            out[produced * 2u + 1u] = sample;
        }
        produced++;
        rs->phase_fp += step;
    }

    if (rs->phase_fp >= limit) {
        rs->phase_fp -= limit;
        rs->prev_sample = in[in_frames - 1u];
        rs->have_prev = true;
    }
    return produced;
}
