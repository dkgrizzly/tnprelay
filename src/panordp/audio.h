#ifndef PANORDP_AUDIO_H
#define PANORDP_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t phase_fp;    /* 32.32 fixed-point phase in input frames */
    int16_t  prev_sample; /* last input frame (mono) for cross-chunk linear interp */
    bool     have_prev;
} rdp_audio_resampler_t;

/* Convert RDPSND packed volume ((right_u16 << 16) | left_u16) to 0..100%. */
uint8_t rdp_audio_vol_to_pct(uint32_t rdpsnd_vol, bool *muted_out);

/* Pack 0..100% volume and mute flag into RDPSND ((v16 << 16) | v16). */
uint32_t rdp_audio_pct_to_vol(uint8_t pct, bool muted);

void rdp_audio_resampler_reset(rdp_audio_resampler_t *rs);

/* Downmix 1- or 2-channel S16_LE PCM to mono and resample in_rate -> out_rate.
 * Exact passthrough when in_channels == 1 && in_rate == out_rate.
 * Returns number of output mono samples written. */
size_t rdp_audio_resample_to_mono_s16(rdp_audio_resampler_t *rs,
                                      const int16_t *in, size_t in_frames,
                                      unsigned in_channels,
                                      uint32_t in_rate, uint32_t out_rate,
                                      int16_t *out, size_t out_cap);

/* Resample mono S16_LE PCM from in_rate -> out_rate and expand to 1 or 2 channels.
 * Returns number of output frames written (total int16 samples = frames * out_channels). */
size_t rdp_audio_resample_mono_to_pcm(rdp_audio_resampler_t *rs,
                                      const int16_t *in, size_t in_frames,
                                      uint32_t in_rate, uint32_t out_rate,
                                      unsigned out_channels,
                                      int16_t *out, size_t out_cap_frames);

#endif /* PANORDP_AUDIO_H */
