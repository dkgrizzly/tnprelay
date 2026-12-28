#include "spice_util.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* SpiceSurfaceFmt constants (from spice/enums.h, kept standalone for tests) */
#define FMT_16_555  16
#define FMT_32_xRGB 32
#define FMT_16_565  80
#define FMT_32_ARGB 96

/* SpiceMouseButton / SpiceMouseButtonMask constants (from spice/enums.h) */
#define BTN_LEFT    1
#define BTN_MIDDLE  2
#define BTN_RIGHT   3
#define BTN_SIDE    6
#define BTN_EXTRA   7

#define MASK_LEFT   (1 << 0)
#define MASK_MIDDLE (1 << 1)
#define MASK_RIGHT  (1 << 2)
#define MASK_SIDE   (1 << 5)
#define MASK_EXTRA  (1 << 6)

bool spice_parse_usb_mode(const char *s, spice_usb_mode_t *out) {
    if (!s || !out) return false;
    if (strcasecmp(s, "all") == 0) {
        *out = SPICE_USB_MODE_ALL;
        return true;
    }
    if (strcasecmp(s, "non-hid") == 0 || strcasecmp(s, "non_hid") == 0) {
        *out = SPICE_USB_MODE_NON_HID;
        return true;
    }
    if (strcasecmp(s, "inputs") == 0) {
        *out = SPICE_USB_MODE_INPUTS;
        return true;
    }
    return false;
}

static bool parse_hex_or_star(const char *tok, size_t len, uint16_t *val_out, bool *any_out) {
    if (len == 0u) return false;
    if (len == 1u && tok[0] == '*') {
        *val_out = 0u;
        *any_out = true;
        return true;
    }
    if (len > 4u) return false;
    uint32_t v = 0u;
    for (size_t i = 0u; i < len; i++) {
        char c = tok[i];
        v <<= 4;
        if (c >= '0' && c <= '9') {
            v |= (uint32_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v |= (uint32_t)(10 + (c - 'a'));
        } else if (c >= 'A' && c <= 'F') {
            v |= (uint32_t)(10 + (c - 'A'));
        } else {
            return false;
        }
    }
    *val_out = (uint16_t)v;
    *any_out = false;
    return true;
}

int spice_usb_filter_add(spice_usb_filter_t *f, const char *spec, bool allow) {
    if (!f || !spec || f->count >= SPICE_USB_FILTER_MAX_RULES) {
        return -1;
    }
    const char *colon = strchr(spec, ':');
    if (!colon || strchr(colon + 1, ':') != NULL) {
        return -1;
    }
    uint16_t vid = 0u, pid = 0u;
    bool any_vid = false, any_pid = false;
    if (!parse_hex_or_star(spec, (size_t)(colon - spec), &vid, &any_vid)) {
        return -1;
    }
    if (!parse_hex_or_star(colon + 1, strlen(colon + 1), &pid, &any_pid)) {
        return -1;
    }
    f->rules[f->count++] = (spice_usb_rule_t){
        .allow   = allow,
        .vid     = vid,
        .pid     = pid,
        .any_vid = any_vid,
        .any_pid = any_pid,
    };
    if (allow) {
        f->has_allow = true;
    }
    return 0;
}

static bool rule_matches(const spice_usb_rule_t *r, uint16_t vid, uint16_t pid) {
    if (!r->any_vid && r->vid != vid) return false;
    if (!r->any_pid && r->pid != pid) return false;
    return true;
}

bool spice_usb_filter_match(const spice_usb_filter_t *f, uint16_t vid, uint16_t pid) {
    if (!f || f->count == 0u) {
        return true;
    }
    /* Explicit deny always wins. */
    for (size_t i = 0u; i < f->count; i++) {
        if (!f->rules[i].allow && rule_matches(&f->rules[i], vid, pid)) {
            return false;
        }
    }
    if (!f->has_allow) {
        return true;
    }
    for (size_t i = 0u; i < f->count; i++) {
        if (f->rules[i].allow && rule_matches(&f->rules[i], vid, pid)) {
            return true;
        }
    }
    return false;
}

const uint8_t *spice_surface_row_ptr(const uint8_t *base, int stride, int height, int y) {
    if (!base || y < 0 || y >= height) {
        return NULL;
    }
    if (stride >= 0) {
        return base + (size_t)y * (size_t)stride;
    }
    return base + (size_t)(height - 1 - y) * (size_t)(-stride);
}

void spice_pixel_convert_row(uint32_t *dst_xrgb, const uint8_t *src,
                             uint32_t width, int spice_fmt) {
    if (!dst_xrgb || !src || width == 0u) {
        return;
    }
    switch (spice_fmt) {
    case FMT_32_xRGB:
    case FMT_32_ARGB:
        for (uint32_t x = 0u; x < width; x++) {
            const uint8_t *p = src + (size_t)x * 4u;
            uint32_t b = p[0];
            uint32_t g = p[1];
            uint32_t r = p[2];
            dst_xrgb[x] = (r << 16) | (g << 8) | b;
        }
        break;
    case FMT_16_565:
        for (uint32_t x = 0u; x < width; x++) {
            const uint8_t *p = src + (size_t)x * 2u;
            uint16_t v = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
            uint32_t r = (v >> 11) & 0x1Fu;
            uint32_t g = (v >> 5) & 0x3Fu;
            uint32_t b = v & 0x1Fu;
            r = (r << 3) | (r >> 2);
            g = (g << 2) | (g >> 4);
            b = (b << 3) | (b >> 2);
            dst_xrgb[x] = (r << 16) | (g << 8) | b;
        }
        break;
    case FMT_16_555:
        for (uint32_t x = 0u; x < width; x++) {
            const uint8_t *p = src + (size_t)x * 2u;
            uint16_t v = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
            uint32_t r = (v >> 10) & 0x1Fu;
            uint32_t g = (v >> 5) & 0x1Fu;
            uint32_t b = v & 0x1Fu;
            r = (r << 3) | (r >> 2);
            g = (g << 3) | (g >> 2);
            b = (b << 3) | (b >> 2);
            dst_xrgb[x] = (r << 16) | (g << 8) | b;
        }
        break;
    default:
        memset(dst_xrgb, 0, (size_t)width * sizeof(uint32_t));
        break;
    }
}

uint8_t spice_vol_to_pct(const uint16_t *vol, unsigned nch, bool mute, bool *muted_out) {
    if (mute) {
        if (muted_out) *muted_out = true;
        return 0u;
    }
    if (!vol || nch == 0u) {
        if (muted_out) *muted_out = false;
        return 100u;
    }
    uint64_t sum = 0u;
    for (unsigned i = 0u; i < nch; i++) {
        sum += vol[i];
    }
    uint32_t avg = (uint32_t)((sum + nch / 2u) / nch);
    uint32_t pct = (avg * 100u + 32767u) / 65535u;
    if (pct > 100u) pct = 100u;
    if (muted_out) *muted_out = (pct == 0u);
    return (uint8_t)pct;
}

bool spice_button_from_evdev(uint8_t pano_btn, int *spice_btn_out, int *spice_mask_out) {
    int btn = 0;
    int mask = 0;
    switch (pano_btn) {
    case 1u: btn = BTN_LEFT;   mask = MASK_LEFT;   break;
    case 2u: btn = BTN_MIDDLE; mask = MASK_MIDDLE; break;
    case 3u: btn = BTN_RIGHT;  mask = MASK_RIGHT;  break;
    case 8u: btn = BTN_SIDE;   mask = MASK_SIDE;   break;
    case 9u: btn = BTN_EXTRA;  mask = MASK_EXTRA;  break;
    default: return false;
    }
    if (spice_btn_out) *spice_btn_out = btn;
    if (spice_mask_out) *spice_mask_out = mask;
    return true;
}
