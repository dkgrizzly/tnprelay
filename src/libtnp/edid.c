#include "tnp/video.h"

#include <string.h>

static const uint8_t EDID_MAGIC[8] = {
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00
};

int tnp_edid_read(tnp_session_t *s, uint8_t edid[128], int timeout_ms) {
    if (!s || !edid) {
        return -1;
    }
    tnp_reg_write_t init_writes[3] = {
        { TNP_MEM_I2C_STATUS, 0u },
        { TNP_MEM_I2C_CTRL,   0u },
        { TNP_MEM_I2C_ADDR,   TNP_I2C_ADDR_EDID },
    };
    if (tnp_session_mem_write_batch(s, init_writes, 3, timeout_ms) < 0) {
        return -1;
    }

    for (uint32_t offset = 0; offset < 128u; offset += 4u) {
        tnp_reg_write_t req[2] = {
            { TNP_MEM_I2C_OFFSET, (offset & 0xFFu) << 8 },
            { TNP_MEM_I2C_CTRL,   (4u << 20) | (0x3FFu << 8) | 0x1Fu },
        };
        if (tnp_session_mem_write_batch(s, req, 2, timeout_ms) < 0) {
            return -1;
        }
        uint32_t word = 0;
        if (tnp_session_mem_read(s, TNP_MEM_I2C_DATA, &word, timeout_ms) < 0) {
            return -1;
        }
        /* Match tnptest.cc: offset 0 expects 0xffffff00 (LSB-first bytes). */
        edid[offset + 0] = (uint8_t)(word & 0xFFu);
        edid[offset + 1] = (uint8_t)((word >> 8) & 0xFFu);
        edid[offset + 2] = (uint8_t)((word >> 16) & 0xFFu);
        edid[offset + 3] = (uint8_t)((word >> 24) & 0xFFu);

        tnp_reg_write_t clr[2] = {
            { TNP_MEM_I2C_CTRL,   0u },
            { TNP_MEM_I2C_STATUS, 0u },
        };
        if (tnp_session_mem_write_batch(s, clr, 2, timeout_ms) < 0) {
            return -1;
        }
    }
    return 0;
}

bool tnp_edid_validate(const uint8_t edid[128]) {
    if (!edid) {
        return false;
    }
    if (memcmp(edid, EDID_MAGIC, sizeof(EDID_MAGIC)) != 0) {
        return false;
    }
    uint8_t sum = 0;
    for (size_t i = 0; i < 128u; i++) {
        sum = (uint8_t)(sum + edid[i]);
    }
    return sum == 0;
}

bool tnp_edid_parse_preferred(const uint8_t edid[128], tnp_video_timing_t *out) {
    if (!edid || !out || !tnp_edid_validate(edid)) {
        return false;
    }
    /* First Detailed Timing Descriptor is at offset 54 (0x36) */
    const uint8_t *d = edid + 54;
    uint16_t pclk_10khz = (uint16_t)((uint16_t)d[0] | ((uint16_t)d[1] << 8));
    if (pclk_10khz == 0) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->pixclk_khz = (uint32_t)pclk_10khz * 10u;
    out->hactive = (uint16_t)((((uint16_t)(d[4] & 0xF0u)) << 4) | d[2]);
    out->hblank  = (uint16_t)((((uint16_t)(d[4] & 0x0Fu)) << 8) | d[3]);
    out->vactive = (uint16_t)((((uint16_t)(d[7] & 0xF0u)) << 4) | d[5]);
    out->vblank  = (uint16_t)((((uint16_t)(d[7] & 0x0Fu)) << 8) | d[6]);
    out->hfp     = (uint16_t)((((uint16_t)(d[11] & 0xC0u)) << 2) | d[8]);
    out->hsync   = (uint16_t)((((uint16_t)(d[11] & 0x30u)) << 4) | d[9]);
    out->vfp     = (uint16_t)((((uint16_t)(d[11] & 0x0Cu)) << 2) | ((d[10] >> 4) & 0x0Fu));
    out->vsync   = (uint16_t)((((uint16_t)(d[11] & 0x03u)) << 4) | (d[10] & 0x0Fu));
    out->hborder = d[15];
    out->vborder = d[16];

    uint8_t sync_def = d[17] & 0x1Eu;
    out->hsync_pos = ((sync_def & 0x12u) == 0x12u) ? 1u : 0u;
    out->vsync_pos = ((sync_def & 0x1Cu) == 0x1Cu) ? 1u : 0u;

    if (out->hactive == 0 || out->vactive == 0) {
        return false;
    }
    return true;
}
