#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "tnp/audio.h"
#include "tnp/audio_ipc.h"

int main(void) {
    /* 1. WM8750BL I2C packing: (val9[7:0] << 8) | val9[8] | (reg[6:0] << 1) */
    assert(tnp_wm8750_pack_i2c(0x0F, 0x001) == 0x0000011Eu);
    assert(tnp_wm8750_pack_i2c(0x0B, 0x1EF) == 0x0000EF17u);
    assert(tnp_wm8750_pack_i2c(0x19, 0x1FE) == 0x0000FE33u);

    /* 2. Sample rate register mapping */
    uint16_t reg = 0;
    assert(tnp_wm8750_sr_reg(48000, &reg) && reg == 0x001u);
    assert(tnp_wm8750_sr_reg(44100, &reg) && reg == 0x023u);
    assert(tnp_wm8750_sr_reg(22050, &reg) && reg == 0x037u);
    assert(tnp_wm8750_sr_reg(8000,  &reg) && reg == 0x027u);
    assert(!tnp_wm8750_sr_reg(96000, &reg));

    /* G2 WM8750BL sample rate mapping (24.0 MHz MCLK -> CLKDIV2 bit 6 set) */
    assert(tnp_wm8750_sr_reg_g2(48000, &reg) && reg == 0x041u);
    assert(tnp_wm8750_sr_reg_g2(44100, &reg) && reg == 0x063u);
    assert(tnp_wm8750_sr_reg_g2(22050, &reg) && reg == 0x077u);
    assert(tnp_wm8750_sr_reg_g2(8000,  &reg) && reg == 0x067u);
    assert(!tnp_wm8750_sr_reg_g2(96000, &reg));

    /* 3. Volume curve boundary checks */
    assert(tnp_audio_pct_to_dac_vol(0) == 0x00u);
    assert(tnp_audio_pct_to_dac_vol(100) == 0xFFu);
    assert(tnp_audio_pct_to_dac_vol(50) > 0x00u && tnp_audio_pct_to_dac_vol(50) < 0xFFu);
    assert(tnp_audio_pct_to_adc_vol(0) == 0x00u);
    assert(tnp_audio_pct_to_adc_vol(100) == 0xC3u);
    assert(tnp_audio_pct_to_adc_vol(50) > 0x00u && tnp_audio_pct_to_adc_vol(50) < 0xC3u);

    /* 4. S16_LE -> S8 mono conversion: stereo downmix + clipping + sine fidelity */
    int16_t st_in[8] = {
        32767, 32767,
        -32768, -32768,
        16000, -16000,
        0, 0,
    };
    int8_t s8_out[4];
    int32_t err = 0;
    assert(tnp_audio_s16_to_s8(st_in, 4, 2, s8_out, &err) == 4);
    assert(s8_out[0] == 127);
    assert(s8_out[1] == -128);
    assert(s8_out[2] == 0);
    assert(s8_out[3] == 0);

    /* Sine wave check (480 samples of 1 kHz @ 48 kHz) */
    int16_t sine16[480];
    int8_t sine8[480];
    err = 0;
    double sq_err = 0.0;
    for (int i = 0; i < 480; i++) {
        sine16[i] = (int16_t)(16000.0 * sin(2.0 * 3.141592653589793 * 1000.0 * i / 48000.0));
    }
    assert(tnp_audio_s16_to_s8(sine16, 480, 1, sine8, &err) == 480);
    for (int i = 0; i < 480; i++) {
        double d = (double)sine16[i] - (double)(sine8[i] * 256);
        sq_err += d * d;
    }
    double rms_err = sqrt(sq_err / 480.0);
    assert(rms_err < 256.0);

    /* 5. EP3 RX decode (strips trailing seq byte) */
    uint8_t rx_pkt[5] = { 0x00, 0x40, 0xC0, 0x80, 0xAB };
    int16_t rx_out[8];
    uint8_t seq = 0;
    assert(tnp_audio_decode_rx_pkt(rx_pkt, 1, rx_out, 8, &seq) == 0);
    assert(tnp_audio_decode_rx_pkt(rx_pkt, 5, rx_out, 8, &seq) == 4);
    assert(seq == 0xAB);
    assert(rx_out[0] == 0);
    assert(rx_out[1] == 0x40 * 256);
    assert(rx_out[2] == -0x40 * 256);
    assert(rx_out[3] == -0x80 * 256);

    /* 6. Audio IPC framing pack/validate */
    uint8_t ipc_buf[128];
    pano_audio_hello_t hello = { .sample_rate = 48000, .tx_channels = 2, .rx_channels = 1, .reserved = 0 };
    size_t plen = pano_audio_pack_msg(ipc_buf, sizeof(ipc_buf), PANO_AUD_MSG_HELLO,
                                      0, 0, 0, &hello, (uint32_t)sizeof(hello));
    assert(plen == sizeof(pano_audio_msg_hdr_t) + sizeof(hello));
    pano_audio_msg_hdr_t hdr;
    memcpy(&hdr, ipc_buf, sizeof(hdr));
    assert(pano_audio_hdr_valid(&hdr, plen));
    assert(!pano_audio_hdr_valid(&hdr, plen - 1));
    hdr.magic = 0x12345678u;
    assert(!pano_audio_hdr_valid(&hdr, plen));

    puts("test_audio: PASS");
    return 0;
}
