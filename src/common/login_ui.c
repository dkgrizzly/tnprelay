#include "tnp/login_ui.h"

#include <ctype.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef HAVE_LIBPNG
#include <png.h>
#endif

#ifdef HAVE_LIBJPEG
#include <jpeglib.h>
#endif

/* --- Self-contained US QWERTY evdev keyboard state & ASCII mapping --- */

enum {
    LEV_1 = 2, LEV_2, LEV_3, LEV_4, LEV_5, LEV_6, LEV_7, LEV_8, LEV_9, LEV_0,
    LEV_MINUS, LEV_EQUAL,
    LEV_Q = 16, LEV_W, LEV_E, LEV_R, LEV_T, LEV_Y, LEV_U, LEV_I, LEV_O, LEV_P,
    LEV_LEFTBRACE, LEV_RIGHTBRACE,
    LEV_LEFTCTRL = 29,
    LEV_A = 30, LEV_S, LEV_D, LEV_F, LEV_G, LEV_H, LEV_J, LEV_K, LEV_L,
    LEV_SEMICOLON, LEV_APOSTROPHE, LEV_GRAVE, LEV_LEFTSHIFT, LEV_BACKSLASH,
    LEV_Z, LEV_X, LEV_C, LEV_V, LEV_B, LEV_N, LEV_M,
    LEV_COMMA, LEV_DOT, LEV_SLASH, LEV_RIGHTSHIFT, LEV_KPASTERISK,
    LEV_SPACE = 57,
    LEV_CAPSLOCK   = 58,
    LEV_NUMLOCK    = 69,
    LEV_SCROLLLOCK = 70,
    LEV_KP7 = 71, LEV_KP8, LEV_KP9, LEV_KPMINUS,
    LEV_KP4, LEV_KP5, LEV_KP6, LEV_KPPLUS,
    LEV_KP1, LEV_KP2, LEV_KP3, LEV_KP0, LEV_KPDOT,
    LEV_RIGHTCTRL  = 97,
    LEV_KPSLASH    = 98,
};

static uint8_t login_hid_led_mask(const login_kbd_state_t *st) {
    return (uint8_t)((st->num_lock    ? 0x01u : 0x00u) |
                     (st->caps_lock   ? 0x02u : 0x00u) |
                     (st->scroll_lock ? 0x04u : 0x00u));
}

static uint8_t login_kbd_update(login_kbd_state_t *st, uint8_t evdev_code, bool down,
                                bool *leds_changed) {
    if (leds_changed) {
        *leds_changed = false;
    }
    if (!st) {
        return 0u;
    }
    uint8_t before = login_hid_led_mask(st);
    switch (evdev_code) {
    case LEV_LEFTSHIFT:  st->shift_l = down; break;
    case LEV_RIGHTSHIFT: st->shift_r = down; break;
    case LEV_LEFTCTRL:   st->ctrl_l  = down; break;
    case LEV_RIGHTCTRL:  st->ctrl_r  = down; break;
    case LEV_CAPSLOCK:
        if (down) st->caps_lock = !st->caps_lock;
        break;
    case LEV_NUMLOCK:
        if (down) st->num_lock = !st->num_lock;
        break;
    case LEV_SCROLLLOCK:
        if (down) st->scroll_lock = !st->scroll_lock;
        break;
    default:
        break;
    }
    uint8_t after = login_hid_led_mask(st);
    if (leds_changed && after != before) {
        *leds_changed = true;
    }
    return after;
}

typedef struct {
    uint8_t evdev;
    char    normal;
    char    shifted;
    bool    is_alpha;
} login_ascii_map_t;

static const login_ascii_map_t g_login_ascii_map[] = {
    { LEV_1, '1', '!', false }, { LEV_2, '2', '@', false }, { LEV_3, '3', '#', false },
    { LEV_4, '4', '$', false }, { LEV_5, '5', '%', false }, { LEV_6, '6', '^', false },
    { LEV_7, '7', '&', false }, { LEV_8, '8', '*', false }, { LEV_9, '9', '(', false },
    { LEV_0, '0', ')', false },
    { LEV_MINUS, '-', '_', false }, { LEV_EQUAL, '=', '+', false },
    { LEV_LEFTBRACE, '[', '{', false }, { LEV_RIGHTBRACE, ']', '}', false },
    { LEV_SEMICOLON, ';', ':', false }, { LEV_APOSTROPHE, '\'', '"', false },
    { LEV_GRAVE, '`', '~', false }, { LEV_BACKSLASH, '\\', '|', false },
    { LEV_COMMA, ',', '<', false }, { LEV_DOT, '.', '>', false },
    { LEV_SLASH, '/', '?', false }, { LEV_SPACE, ' ', ' ', false },

    { LEV_Q, 'q', 'Q', true }, { LEV_W, 'w', 'W', true }, { LEV_E, 'e', 'E', true },
    { LEV_R, 'r', 'R', true }, { LEV_T, 't', 'T', true }, { LEV_Y, 'y', 'Y', true },
    { LEV_U, 'u', 'U', true }, { LEV_I, 'i', 'I', true }, { LEV_O, 'o', 'O', true },
    { LEV_P, 'p', 'P', true },
    { LEV_A, 'a', 'A', true }, { LEV_S, 's', 'S', true }, { LEV_D, 'd', 'D', true },
    { LEV_F, 'f', 'F', true }, { LEV_G, 'g', 'G', true }, { LEV_H, 'h', 'H', true },
    { LEV_J, 'j', 'J', true }, { LEV_K, 'k', 'K', true }, { LEV_L, 'l', 'L', true },
    { LEV_Z, 'z', 'Z', true }, { LEV_X, 'x', 'X', true }, { LEV_C, 'c', 'C', true },
    { LEV_V, 'v', 'V', true }, { LEV_B, 'b', 'B', true }, { LEV_N, 'n', 'N', true },
    { LEV_M, 'm', 'M', true },
};

static char login_evdev_to_ascii(uint8_t evdev_code, const login_kbd_state_t *st) {
    bool shift = st && (st->shift_l || st->shift_r);
    bool caps  = st && st->caps_lock;
    bool num   = st && st->num_lock;

    for (size_t i = 0u; i < sizeof(g_login_ascii_map) / sizeof(g_login_ascii_map[0]); i++) {
        if (g_login_ascii_map[i].evdev == evdev_code) {
            bool use_shift = g_login_ascii_map[i].is_alpha ? (shift ^ caps) : shift;
            return use_shift ? g_login_ascii_map[i].shifted : g_login_ascii_map[i].normal;
        }
    }

    switch (evdev_code) {
    case LEV_KPASTERISK: return '*';
    case LEV_KPMINUS:    return '-';
    case LEV_KPPLUS:     return '+';
    case LEV_KPSLASH:    return '/';
    case LEV_KP0:        return num ? '0' : 0;
    case LEV_KP1:        return num ? '1' : 0;
    case LEV_KP2:        return num ? '2' : 0;
    case LEV_KP3:        return num ? '3' : 0;
    case LEV_KP4:        return num ? '4' : 0;
    case LEV_KP5:        return num ? '5' : 0;
    case LEV_KP6:        return num ? '6' : 0;
    case LEV_KP7:        return num ? '7' : 0;
    case LEV_KP8:        return num ? '8' : 0;
    case LEV_KP9:        return num ? '9' : 0;
    case LEV_KPDOT:      return num ? '.' : 0;
    default:             return 0;
    }
}

/* --- Color & anti-aliased pixel blending helpers (XRGB8888: 0x00RRGGBB) --- */

static inline uint32_t pack_rgb(uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline void blend_px(uint32_t *fb, int fb_w, int fb_h, int x, int y,
                            uint8_t r, uint8_t g, uint8_t b, float alpha) {
    if (x < 0 || y < 0 || x >= fb_w || y >= fb_h || alpha <= 0.0f) {
        return;
    }
    if (alpha >= 1.0f) {
        fb[(size_t)y * (size_t)fb_w + (size_t)x] = pack_rgb(r, g, b);
        return;
    }
    uint32_t dst = fb[(size_t)y * (size_t)fb_w + (size_t)x];
    float dr = (float)((dst >> 16) & 0xFFu);
    float dg = (float)((dst >> 8) & 0xFFu);
    float db = (float)(dst & 0xFFu);
    float inv = 1.0f - alpha;
    uint8_t nr = (uint8_t)(dr * inv + (float)r * alpha + 0.5f);
    uint8_t ng = (uint8_t)(dg * inv + (float)g * alpha + 0.5f);
    uint8_t nb = (uint8_t)(db * inv + (float)b * alpha + 0.5f);
    fb[(size_t)y * (size_t)fb_w + (size_t)x] = pack_rgb(nr, ng, nb);
}

static inline float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Signed distance to rounded rectangle centered at (cx, cy) with half-size (hw, hh) */
static inline float sdf_rrect(float px, float py, float cx, float cy,
                              float hw, float hh, float r) {
    float qx = fabsf(px - cx) - (hw - r);
    float qy = fabsf(py - cy) - (hh - r);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float outside = sqrtf(ox * ox + oy * oy);
    float inside = (qx > qy ? qx : qy);
    if (inside > 0.0f) inside = 0.0f;
    return outside + inside - r;
}

static void draw_rrect_fill(uint32_t *fb, int fb_w, int fb_h,
                            int x, int y, int w, int h, float r,
                            uint8_t r_top, uint8_t g_top, uint8_t b_top,
                            uint8_t r_bot, uint8_t g_bot, uint8_t b_bot) {
    float cx = (float)x + (float)w * 0.5f;
    float cy = (float)y + (float)h * 0.5f;
    float hw = (float)w * 0.5f;
    float hh = (float)h * 0.5f;
    if (r > hw) r = hw;
    if (r > hh) r = hh;

    int x0 = x - 2; if (x0 < 0) x0 = 0;
    int y0 = y - 2; if (y0 < 0) y0 = 0;
    int x1 = x + w + 2; if (x1 > fb_w) x1 = fb_w;
    int y1 = y + h + 2; if (y1 > fb_h) y1 = fb_h;

    for (int py = y0; py < y1; py++) {
        float t = h > 1 ? clampf(((float)py - (float)y) / (float)(h - 1), 0.0f, 1.0f) : 0.0f;
        uint8_t cr = (uint8_t)((float)r_top * (1.0f - t) + (float)r_bot * t + 0.5f);
        uint8_t cg = (uint8_t)((float)g_top * (1.0f - t) + (float)g_bot * t + 0.5f);
        uint8_t cb = (uint8_t)((float)b_top * (1.0f - t) + (float)b_bot * t + 0.5f);
        for (int px = x0; px < x1; px++) {
            float d = sdf_rrect((float)px + 0.5f, (float)py + 0.5f, cx, cy, hw, hh, r);
            float a = clampf(0.5f - d, 0.0f, 1.0f);
            if (a > 0.0f) {
                blend_px(fb, fb_w, fb_h, px, py, cr, cg, cb, a);
            }
        }
    }
}

static void draw_rrect_stroke(uint32_t *fb, int fb_w, int fb_h,
                              int x, int y, int w, int h, float r,
                              float thickness, uint8_t cr, uint8_t cg, uint8_t cb,
                              float max_alpha) {
    float cx = (float)x + (float)w * 0.5f;
    float cy = (float)y + (float)h * 0.5f;
    float hw = (float)w * 0.5f;
    float hh = (float)h * 0.5f;
    float ht = thickness * 0.5f;

    int pad = (int)ceilf(thickness) + 2;
    int x0 = x - pad; if (x0 < 0) x0 = 0;
    int y0 = y - pad; if (y0 < 0) y0 = 0;
    int x1 = x + w + pad; if (x1 > fb_w) x1 = fb_w;
    int y1 = y + h + pad; if (y1 > fb_h) y1 = fb_h;

    for (int py = y0; py < y1; py++) {
        for (int px = x0; px < x1; px++) {
            float d = fabsf(sdf_rrect((float)px + 0.5f, (float)py + 0.5f, cx, cy, hw, hh, r)) - ht;
            float a = clampf(0.5f - d, 0.0f, 1.0f) * max_alpha;
            if (a > 0.0f) {
                blend_px(fb, fb_w, fb_h, px, py, cr, cg, cb, a);
            }
        }
    }
}

static void draw_circle_fill(uint32_t *fb, int fb_w, int fb_h,
                             float cx, float cy, float radius,
                             uint8_t cr, uint8_t cg, uint8_t cb, float max_alpha) {
    int pad = (int)ceilf(radius) + 2;
    int x0 = (int)floorf(cx) - pad; if (x0 < 0) x0 = 0;
    int y0 = (int)floorf(cy) - pad; if (y0 < 0) y0 = 0;
    int x1 = (int)ceilf(cx) + pad;  if (x1 > fb_w) x1 = fb_w;
    int y1 = (int)ceilf(cy) + pad;  if (y1 > fb_h) y1 = fb_h;

    for (int py = y0; py < y1; py++) {
        float dy = ((float)py + 0.5f) - cy;
        for (int px = x0; px < x1; px++) {
            float dx = ((float)px + 0.5f) - cx;
            float d = sqrtf(dx * dx + dy * dy) - radius;
            float a = clampf(0.5f - d, 0.0f, 1.0f) * max_alpha;
            if (a > 0.0f) {
                blend_px(fb, fb_w, fb_h, px, py, cr, cg, cb, a);
            }
        }
    }
}

static void draw_circle_stroke(uint32_t *fb, int fb_w, int fb_h,
                               float cx, float cy, float radius, float thickness,
                               uint8_t cr, uint8_t cg, uint8_t cb, float max_alpha) {
    float ht = thickness * 0.5f;
    int pad = (int)ceilf(radius + thickness) + 2;
    int x0 = (int)floorf(cx) - pad; if (x0 < 0) x0 = 0;
    int y0 = (int)floorf(cy) - pad; if (y0 < 0) y0 = 0;
    int x1 = (int)ceilf(cx) + pad;  if (x1 > fb_w) x1 = fb_w;
    int y1 = (int)ceilf(cy) + pad;  if (y1 > fb_h) y1 = fb_h;

    for (int py = y0; py < y1; py++) {
        float dy = ((float)py + 0.5f) - cy;
        for (int px = x0; px < x1; px++) {
            float dx = ((float)px + 0.5f) - cx;
            float d = fabsf(sqrtf(dx * dx + dy * dy) - radius) - ht;
            float a = clampf(0.5f - d, 0.0f, 1.0f) * max_alpha;
            if (a > 0.0f) {
                blend_px(fb, fb_w, fb_h, px, py, cr, cg, cb, a);
            }
        }
    }
}

static void draw_segment_aa(uint32_t *fb, int fb_w, int fb_h,
                            float x0, float y0, float x1, float y1,
                            float width, uint8_t cr, uint8_t cg, uint8_t cb,
                            float max_alpha) {
    float hw = width * 0.5f;
    int pad = (int)ceilf(hw) + 2;
    int bx0 = (int)floorf((x0 < x1 ? x0 : x1)) - pad; if (bx0 < 0) bx0 = 0;
    int by0 = (int)floorf((y0 < y1 ? y0 : y1)) - pad; if (by0 < 0) by0 = 0;
    int bx1 = (int)ceilf((x0 > x1 ? x0 : x1)) + pad;  if (bx1 > fb_w) bx1 = fb_w;
    int by1 = (int)ceilf((y0 > y1 ? y0 : y1)) + pad;  if (by1 > fb_h) by1 = fb_h;

    float vx = x1 - x0;
    float vy = y1 - y0;
    float vlen2 = vx * vx + vy * vy;

    for (int py = by0; py < by1; py++) {
        float fpy = (float)py + 0.5f;
        for (int px = bx0; px < bx1; px++) {
            float fpx = (float)px + 0.5f;
            float t = (vlen2 > 1e-6f) ? clampf(((fpx - x0) * vx + (fpy - y0) * vy) / vlen2, 0.0f, 1.0f) : 0.0f;
            float cx = x0 + vx * t;
            float cy = y0 + vy * t;
            float dx = fpx - cx;
            float dy = fpy - cy;
            float d = sqrtf(dx * dx + dy * dy) - hw;
            float a = clampf(0.5f - d, 0.0f, 1.0f) * max_alpha;
            if (a > 0.0f) {
                blend_px(fb, fb_w, fb_h, px, py, cr, cg, cb, a);
            }
        }
    }
}

/* --- Clean-room geometric stroke font --- */
typedef struct {
    char ch;
    uint8_t adv;
    const char *segs;
} stroke_glyph_t;

static inline float coord_val(char c) {
    if (c >= '0' && c <= '9') return (float)(c - '0');
    if (c >= 'A' && c <= 'F') return (float)(10 + (c - 'A'));
    return 0.0f;
}

static const stroke_glyph_t g_strokes[] = {
    { ' ', 5, "" },
    { '!', 4, "2025" "2728" },
    { '"', 6, "1012" "4042" },
    { '#', 8, "1262" "1565" "2028" "5058" },
    { '$', 8, "5121" "2112" "1223" "2353" "5364" "6456" "5616" "3038" },
    { '%', 8, "1761" "1121" "2122" "2212" "1211" "5666" "6667" "6757" "5756" },
    { '&', 8, "6823" "2321" "2130" "3040" "4051" "5143" "4316" "1617" "1728" "2848" "4866" },
    { '\'', 4, "2022" },
    { '(', 5, "3022" "2226" "2638" },
    { ')', 5, "1022" "2226" "2618" },
    { '*', 7, "3137" "1256" "5216" },
    { '+', 7, "3236" "1454" },
    { ',', 4, "2728" "2819" },
    { '-', 7, "1454" },
    { '.', 4, "2728" },
    { '/', 6, "1850" },
    { '0', 8, "2040" "4051" "5157" "5748" "4828" "2817" "1711" "1120" "1652" },
    { '1', 6, "1230" "3038" "1858" },
    { '2', 8, "1120" "2040" "4051" "5153" "5318" "1858" },
    { '3', 8, "1120" "2040" "4051" "5152" "5243" "4323" "4354" "5457" "5748" "4828" "2817" },
    { '4', 8, "4840" "4015" "1565" },
    { '5', 8, "5010" "1013" "1343" "4354" "5457" "5748" "4828" "2817" },
    { '6', 8, "5140" "4020" "2011" "1117" "1728" "2848" "4857" "5755" "5544" "4414" },
    { '7', 8, "1050" "5028" },
    { '8', 8, "2040" "4051" "5152" "5243" "4323" "2312" "1211" "1120" "2314" "1417" "1728" "2848" "4857" "5754" "5443" },
    { '9', 8, "1728" "2848" "4857" "5751" "5140" "4020" "2011" "1113" "1324" "2454" },
    { ':', 4, "2223" "2627" },
    { ';', 4, "2223" "2627" "2719" },
    { '<', 6, "5114" "1457" },
    { '=', 7, "1353" "1555" },
    { '>', 6, "1154" "5417" },
    { '?', 8, "1120" "2040" "4051" "5152" "5234" "3435" "3738" },
    { '@', 9, "5546" "4636" "3625" "2523" "2332" "3242" "4253" "5355" "5566" "6675" "7572" "7250" "5020" "2002" "0206" "0628" "2858" },
    { 'A', 8, "0830" "3068" "1555" },
    { 'B', 8, "1810" "1040" "4051" "5152" "5243" "4313" "4354" "5457" "5748" "4818" },
    { 'C', 8, "5140" "4020" "2011" "1117" "1728" "2848" "4857" },
    { 'D', 8, "1810" "1030" "3052" "5256" "5638" "3818" },
    { 'E', 8, "5010" "1018" "1858" "1444" },
    { 'F', 8, "5010" "1018" "1444" },
    { 'G', 8, "5140" "4020" "2011" "1117" "1728" "2848" "4857" "5754" "5434" },
    { 'H', 8, "1018" "5058" "1454" },
    { 'I', 6, "2040" "3038" "2848" },
    { 'J', 7, "4047" "4738" "3828" "2817" },
    { 'K', 8, "1018" "5015" "2458" },
    { 'L', 7, "1018" "1858" },
    { 'M', 9, "0800" "0034" "3460" "6068" },
    { 'N', 8, "1810" "1058" "5850" },
    { 'O', 8, "2040" "4051" "5157" "5748" "4828" "2817" "1711" "1120" },
    { 'P', 8, "1810" "1040" "4051" "5153" "5344" "4414" },
    { 'Q', 8, "2040" "4051" "5157" "5748" "4828" "2817" "1711" "1120" "3668" },
    { 'R', 8, "1810" "1040" "4051" "5153" "5344" "4414" "3458" },
    { 'S', 8, "5140" "4020" "2011" "1112" "1223" "2344" "4455" "5557" "5748" "4828" "2817" },
    { 'T', 8, "0060" "3038" },
    { 'U', 8, "1017" "1728" "2848" "4857" "5750" },
    { 'V', 8, "0038" "3860" },
    { 'W', 9, "0018" "1834" "3458" "5860" },
    { 'X', 8, "1058" "5018" },
    { 'Y', 8, "0034" "6034" "3438" },
    { 'Z', 8, "1050" "5018" "1858" },
    { '[', 5, "3010" "1018" "1838" },
    { '\\', 6, "1058" },
    { ']', 5, "1030" "3038" "3818" },
    { '^', 7, "1330" "3053" },
    { '_', 8, "0868" },
    { '`', 4, "2032" },
    { 'a', 7, "1343" "4354" "5458" "5525" "2516" "1617" "1728" "2858" },
    { 'b', 7, "1018" "1423" "2343" "4354" "5457" "5748" "4828" "2817" },
    { 'c', 7, "5443" "4323" "2314" "1417" "1728" "2848" "4857" },
    { 'd', 7, "5058" "5443" "4323" "2314" "1417" "1728" "2848" "4857" },
    { 'e', 7, "1555" "5554" "5443" "4323" "2314" "1417" "1728" "2848" "4857" },
    { 'f', 6, "4030" "3021" "2128" "1343" },
    { 'g', 7, "5359" "594A" "4A2A" "2A19" "5443" "4323" "2314" "1417" "1728" "2848" "4857" },
    { 'h', 7, "1018" "1423" "2343" "4354" "5458" },
    { 'i', 4, "2121" "2328" },
    { 'j', 5, "3131" "3339" "392A" "2A1A" },
    { 'k', 7, "1018" "5316" "2558" },
    { 'l', 4, "2028" },
    { 'm', 9, "1813" "1423" "2333" "3344" "4448" "4453" "5363" "6374" "7478" },
    { 'n', 7, "1813" "1423" "2343" "4354" "5458" },
    { 'o', 7, "2343" "4354" "5457" "5748" "4828" "2817" "1714" "1423" },
    { 'p', 7, "131A" "1423" "2343" "4354" "5457" "5748" "4828" "2817" },
    { 'q', 7, "535A" "5443" "4323" "2314" "1417" "1728" "2848" "4857" },
    { 'r', 6, "1813" "1423" "2343" "4354" },
    { 's', 7, "5443" "4323" "2314" "1425" "2546" "4657" "5748" "4828" "2817" },
    { 't', 5, "2127" "2738" "3848" "1343" },
    { 'u', 7, "1317" "1728" "2848" "4857" "5753" },
    { 'v', 7, "1338" "3853" },
    { 'w', 9, "1328" "2845" "4568" "6873" },
    { 'x', 7, "1358" "5318" },
    { 'y', 7, "1338" "532A" "2A1A" },
    { 'z', 7, "1353" "5318" "1858" },
    { '{', 5, "3021" "2123" "2314" "1425" "2527" "2738" },
    { '|', 4, "2028" },
    { '}', 5, "1021" "2123" "2334" "3425" "2527" "2718" },
    { '~', 7, "1423" "2345" "4554" },
};

static const stroke_glyph_t *find_glyph(char ch) {
    if (ch < 0x20 || ch > 0x7E) {
        return &g_strokes[0];
    }
    return &g_strokes[(size_t)(ch - 0x20)];
}

static float text_width_px(const char *s, float scale) {
    float w = 0.0f;
    if (!s) return 0.0f;
    for (; *s; s++) {
        w += (float)find_glyph(*s)->adv * scale;
    }
    return w;
}

static void draw_text(uint32_t *fb, int fb_w, int fb_h, float x, float y,
                      const char *s, float scale, float stroke_w,
                      uint8_t cr, uint8_t cg, uint8_t cb, float alpha,
                      float max_x) {
    if (!s) return;
    float cx = x;
    for (; *s; s++) {
        const stroke_glyph_t *g = find_glyph(*s);
        if (max_x > 0.0f && cx + (float)g->adv * scale > max_x) {
            break;
        }
        const char *p = g->segs;
        while (p[0] && p[1] && p[2] && p[3]) {
            float x0 = cx + coord_val(p[0]) * scale;
            float y0 = y  + coord_val(p[1]) * scale;
            float x1 = cx + coord_val(p[2]) * scale;
            float y1 = y  + coord_val(p[3]) * scale;
            draw_segment_aa(fb, fb_w, fb_h, x0, y0, x1, y1, stroke_w, cr, cg, cb, alpha);
            p += 4;
        }
        cx += (float)g->adv * scale;
    }
}

static void draw_segment_mask_soft(uint8_t *mask, int mx0, int my0, int mw, int mh,
                                   float x0, float y0, float x1, float y1,
                                   float width, float blur_px) {
    float hw = width * 0.5f;
    float hb = blur_px * 0.5f;
    int pad = (int)ceilf(hw + hb) + 2;
    int bx0 = (int)floorf((x0 < x1 ? x0 : x1)) - pad; if (bx0 < mx0) bx0 = mx0;
    int by0 = (int)floorf((y0 < y1 ? y0 : y1)) - pad; if (by0 < my0) by0 = my0;
    int bx1 = (int)ceilf((x0 > x1 ? x0 : x1)) + pad;  if (bx1 > mx0 + mw) bx1 = mx0 + mw;
    int by1 = (int)ceilf((y0 > y1 ? y0 : y1)) + pad;  if (by1 > my0 + mh) by1 = my0 + mh;

    float vx = x1 - x0;
    float vy = y1 - y0;
    float vlen2 = vx * vx + vy * vy;
    float inv_blur = (blur_px > 1e-4f) ? (1.0f / blur_px) : 1.0f;

    for (int py = by0; py < by1; py++) {
        float fpy = (float)py + 0.5f;
        uint8_t *row = mask + (size_t)(py - my0) * (size_t)mw;
        for (int px = bx0; px < bx1; px++) {
            float fpx = (float)px + 0.5f;
            float t = (vlen2 > 1e-6f) ? clampf(((fpx - x0) * vx + (fpy - y0) * vy) / vlen2, 0.0f, 1.0f) : 0.0f;
            float cx = x0 + vx * t;
            float cy = y0 + vy * t;
            float dx = fpx - cx;
            float dy = fpy - cy;
            float d = sqrtf(dx * dx + dy * dy) - hw;
            float u = clampf((hb - d) * inv_blur, 0.0f, 1.0f);
            float s = u * u * (3.0f - 2.0f * u);
            uint8_t a = (uint8_t)(s * 255.0f + 0.5f);
            if (a > row[px - mx0]) {
                row[px - mx0] = a;
            }
        }
    }
}

static void draw_text_shadow(uint32_t *fb, int fb_w, int fb_h, float x, float y,
                             const char *s, float scale, float stroke_w,
                             uint8_t cr, uint8_t cg, uint8_t cb, float alpha,
                             float max_x) {
    if (s && *s) {
        const float sx = x + 1.25f;
        const float sy = y + 1.90f;
        const float smax_x = (max_x > 0.0f) ? (max_x + 1.90f) : 0.0f;
        const float shadow_w = (stroke_w + 0.35f) * 1.25f;
        const float blur_px = 3.2f;
        int pad = (int)ceilf(shadow_w * 0.5f + blur_px * 0.5f) + 3;

        float tw = text_width_px(s, scale);
        float rx1 = sx + tw;
        if (smax_x > 0.0f && rx1 > smax_x) {
            rx1 = smax_x;
        }
        int mx0 = (int)floorf(sx) - pad;
        int my0 = (int)floorf(sy) - pad;
        int mx1 = (int)ceilf(rx1) + pad;
        int my1 = (int)ceilf(sy + 10.5f * scale) + pad;
        if (mx0 < 0) mx0 = 0;
        if (my0 < 0) my0 = 0;
        if (mx1 > fb_w) mx1 = fb_w;
        if (my1 > fb_h) my1 = fb_h;

        int mw = mx1 - mx0;
        int mh = my1 - my0;
        if (mw > 0 && mh > 0) {
            uint8_t *mask = (uint8_t *)calloc((size_t)mw * (size_t)mh, 1u);
            if (mask) {
                float cx = sx;
                for (const char *sp = s; *sp; sp++) {
                    const stroke_glyph_t *g = find_glyph(*sp);
                    if (smax_x > 0.0f && cx + (float)g->adv * scale > smax_x) {
                        break;
                    }
                    const char *p = g->segs;
                    while (p[0] && p[1] && p[2] && p[3]) {
                        float x0 = cx + coord_val(p[0]) * scale;
                        float y0 = sy + coord_val(p[1]) * scale;
                        float x1 = cx + coord_val(p[2]) * scale;
                        float y1 = sy + coord_val(p[3]) * scale;
                        draw_segment_mask_soft(mask, mx0, my0, mw, mh,
                                               x0, y0, x1, y1, shadow_w, blur_px);
                        p += 4;
                    }
                    cx += (float)g->adv * scale;
                }
                const float strength = 0.52f * alpha;
                for (int ly = 0; ly < mh; ly++) {
                    const uint8_t *row = mask + (size_t)ly * (size_t)mw;
                    for (int lx = 0; lx < mw; lx++) {
                        if (row[lx] > 0u) {
                            blend_px(fb, fb_w, fb_h, mx0 + lx, my0 + ly,
                                     0, 0, 0, ((float)row[lx] / 255.0f) * strength);
                        }
                    }
                }
                free(mask);
            }
        }
    }
    draw_text(fb, fb_w, fb_h, x, y, s, scale, stroke_w, cr, cg, cb, alpha, max_x);
}

/* --- Argument parsers --- */

bool login_parse_gravity(const char *s, login_gravity_t *out) {
    if (!s || !*s || !out) return false;
    if      (strcasecmp(s, "c")  == 0) *out = LOGIN_GRAV_C;
    else if (strcasecmp(s, "nw") == 0) *out = LOGIN_GRAV_NW;
    else if (strcasecmp(s, "n")  == 0) *out = LOGIN_GRAV_N;
    else if (strcasecmp(s, "ne") == 0) *out = LOGIN_GRAV_NE;
    else if (strcasecmp(s, "e")  == 0) *out = LOGIN_GRAV_E;
    else if (strcasecmp(s, "se") == 0) *out = LOGIN_GRAV_SE;
    else if (strcasecmp(s, "s")  == 0) *out = LOGIN_GRAV_S;
    else if (strcasecmp(s, "sw") == 0) *out = LOGIN_GRAV_SW;
    else if (strcasecmp(s, "w")  == 0) *out = LOGIN_GRAV_W;
    else return false;
    return true;
}

bool login_parse_margin(const char *s, int *mx, int *my) {
    if (!s || !*s || !mx || !my) return false;
    int a = -1, b = -1;
    char tr = '\0';
    if (sscanf(s, "%d,%d%c", &a, &b, &tr) == 2) {
        if (a < 0 || b < 0 || a > 4096 || b > 4096) return false;
        *mx = a;
        *my = b;
        return true;
    }
    if (sscanf(s, "%d%c", &a, &tr) == 1) {
        if (a < 0 || a > 4096) return false;
        *mx = a;
        *my = a;
        return true;
    }
    return false;
}

void login_ui_split_user(const char *raw, char *domain_out, size_t dcap,
                         char *user_out, size_t ucap) {
    if (domain_out && dcap > 0u) domain_out[0] = '\0';
    if (user_out && ucap > 0u) user_out[0] = '\0';
    if (!raw || !*raw) return;

    const char *bs = strchr(raw, '\\');
    if (bs) {
        size_t dlen = (size_t)(bs - raw);
        if (domain_out && dcap > 0u) {
            if (dlen >= dcap) dlen = dcap - 1u;
            memcpy(domain_out, raw, dlen);
            domain_out[dlen] = '\0';
        }
        if (user_out && ucap > 0u) {
            snprintf(user_out, ucap, "%s", bs + 1);
        }
    } else {
        if (user_out && ucap > 0u) {
            snprintf(user_out, ucap, "%s", raw);
        }
    }
}

/* --- Background image decoding & aspect-preserving cover scaling --- */

static void scale_rgb_cover(const uint8_t *src, int sw, int sh,
                            uint32_t *dst, int dw, int dh) {
    float sa = (float)sw / (float)sh;
    float da = (float)dw / (float)dh;
    float crop_w = (float)sw, crop_h = (float)sh;
    float off_x = 0.0f, off_y = 0.0f;
    if (sa > da) {
        crop_w = (float)sh * da;
        off_x = ((float)sw - crop_w) * 0.5f;
    } else if (sa < da) {
        crop_h = (float)sw / da;
        off_y = ((float)sh - crop_h) * 0.5f;
    }

    for (int y = 0; y < dh; y++) {
        float sy = off_y + (((float)y + 0.5f) / (float)dh) * crop_h - 0.5f;
        sy = clampf(sy, 0.0f, (float)(sh - 1));
        int y0 = (int)floorf(sy);
        int y1 = (y0 + 1 < sh) ? y0 + 1 : y0;
        float fy = sy - (float)y0;
        for (int x = 0; x < dw; x++) {
            float sx = off_x + (((float)x + 0.5f) / (float)dw) * crop_w - 0.5f;
            sx = clampf(sx, 0.0f, (float)(sw - 1));
            int x0 = (int)floorf(sx);
            int x1 = (x0 + 1 < sw) ? x0 + 1 : x0;
            float fx = sx - (float)x0;

            const uint8_t *p00 = src + ((size_t)y0 * (size_t)sw + (size_t)x0) * 3u;
            const uint8_t *p10 = src + ((size_t)y0 * (size_t)sw + (size_t)x1) * 3u;
            const uint8_t *p01 = src + ((size_t)y1 * (size_t)sw + (size_t)x0) * 3u;
            const uint8_t *p11 = src + ((size_t)y1 * (size_t)sw + (size_t)x1) * 3u;

            uint8_t rgb[3];
            for (int c = 0; c < 3; c++) {
                float top = (float)p00[c] * (1.0f - fx) + (float)p10[c] * fx;
                float bot = (float)p01[c] * (1.0f - fx) + (float)p11[c] * fx;
                float v = top * (1.0f - fy) + bot * fy + 0.5f;
                rgb[c] = (uint8_t)clampf(v, 0.0f, 255.0f);
            }
            dst[(size_t)y * (size_t)dw + (size_t)x] = pack_rgb(rgb[0], rgb[1], rgb[2]);
        }
    }
}

#ifdef HAVE_LIBPNG
static uint8_t *decode_png_rgb(FILE *fp, int *w_out, int *h_out) {
    fseek(fp, 0, SEEK_SET);
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) return NULL;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        return NULL;
    }
    uint8_t *rgb = NULL;
    png_bytep *rows = NULL;
    if (setjmp(png_jmpbuf(png))) {
        free(rows);
        free(rgb);
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }
    png_init_io(png, fp);
    png_read_info(png, info);

    png_uint_32 pw = png_get_image_width(png, info);
    png_uint_32 ph = png_get_image_height(png, info);
    png_byte ct = png_get_color_type(png, info);
    png_byte bd = png_get_bit_depth(png, info);
    if (pw == 0u || ph == 0u || pw > 8192u || ph > 8192u) {
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }

    if (bd == 16) png_set_strip_16(png);
    if (ct == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (ct == PNG_COLOR_TYPE_GRAY && bd < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
    if (ct & PNG_COLOR_MASK_ALPHA) png_set_strip_alpha(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_strip_alpha(png);
    png_read_update_info(png, info);

    size_t rowbytes = (size_t)pw * 3u;
    rgb = (uint8_t *)malloc(rowbytes * (size_t)ph);
    rows = (png_bytep *)malloc(sizeof(png_bytep) * (size_t)ph);
    if (!rgb || !rows) {
        free(rows);
        free(rgb);
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }
    for (png_uint_32 y = 0u; y < ph; y++) {
        rows[y] = rgb + (size_t)y * rowbytes;
    }
    png_read_image(png, rows);
    png_read_end(png, NULL);
    free(rows);
    png_destroy_read_struct(&png, &info, NULL);

    *w_out = (int)pw;
    *h_out = (int)ph;
    return rgb;
}
#endif

#ifdef HAVE_LIBJPEG
typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf               jbuf;
} jpeg_err_ctx_t;

static void on_jpeg_error(j_common_ptr cinfo) {
    jpeg_err_ctx_t *ec = (jpeg_err_ctx_t *)cinfo->err;
    longjmp(ec->jbuf, 1);
}

static uint8_t *decode_jpeg_rgb(FILE *fp, int *w_out, int *h_out) {
    fseek(fp, 0, SEEK_SET);
    struct jpeg_decompress_struct cinfo;
    jpeg_err_ctx_t jerr;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = on_jpeg_error;

    uint8_t *rgb = NULL;
    if (setjmp(jerr.jbuf)) {
        free(rgb);
        jpeg_destroy_decompress(&cinfo);
        return NULL;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);

    if (cinfo.output_width == 0u || cinfo.output_height == 0u ||
        cinfo.output_width > 8192u || cinfo.output_height > 8192u ||
        cinfo.output_components != 3) {
        jpeg_destroy_decompress(&cinfo);
        return NULL;
    }

    int jw = (int)cinfo.output_width;
    int jh = (int)cinfo.output_height;
    size_t rowbytes = (size_t)jw * 3u;
    rgb = (uint8_t *)malloc(rowbytes * (size_t)jh);
    if (!rgb) {
        jpeg_destroy_decompress(&cinfo);
        return NULL;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = rgb + (size_t)cinfo.output_scanline * rowbytes;
        (void)jpeg_read_scanlines(&cinfo, &row, 1u);
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);

    *w_out = jw;
    *h_out = jh;
    return rgb;
}
#endif

int login_ui_load_background(login_ui_t *ui, const char *path) {
    if (!ui || !path || !*path || ui->disp_w == 0u || ui->disp_h == 0u) {
        return -1;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return -1;
    }
    uint8_t magic[8] = { 0 };
    size_t mn = fread(magic, 1, sizeof(magic), fp);

    uint8_t *rgb = NULL;
    int sw = 0, sh = 0;

    static const uint8_t png_sig[8] = { 0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    if (mn == 8u && memcmp(magic, png_sig, 8u) == 0) {
#ifdef HAVE_LIBPNG
        rgb = decode_png_rgb(fp, &sw, &sh);
#endif
    } else if (mn >= 2u && magic[0] == 0xFFu && magic[1] == 0xD8u) {
#ifdef HAVE_LIBJPEG
        rgb = decode_jpeg_rgb(fp, &sw, &sh);
#endif
    }
    fclose(fp);

    if (!rgb || sw <= 0 || sh <= 0) {
        free(rgb);
        return -1;
    }

    uint32_t *nb = (uint32_t *)malloc((size_t)ui->disp_w * (size_t)ui->disp_h * sizeof(uint32_t));
    if (!nb) {
        free(rgb);
        return -1;
    }
    scale_rgb_cover(rgb, sw, sh, nb, (int)ui->disp_w, (int)ui->disp_h);
    free(rgb);
    free(ui->bg_fb);
    ui->bg_fb = nb;
    ui->dirty = true;
    return 0;
}

/* --- Layout & hit-testing --- */

static inline bool pt_in_rect(int px, int py, const login_rect_t *r) {
    return (px >= r->x && px < r->x + r->w && py >= r->y && py < r->y + r->h);
}

static void recompute_layout(login_ui_t *ui) {
    int dw = (int)ui->disp_w;
    int dh = (int)ui->disp_h;
    int cw = 460;
    int ch;
    if (ui->show_username) {
        ch = ui->show_hostname ? 232 : 202;
    } else {
        ch = ui->show_hostname ? 158 : 128;
    }
    if (cw > dw - 16) cw = dw - 16;
    if (ch > dh - 16) ch = dh - 16;
    if (cw < 100) cw = dw;
    if (ch < 100) ch = dh;

    int cx = (dw - cw) / 2;
    int cy = (dh - ch) / 2;
    int mx = ui->margin_x;
    int my = ui->margin_y;

    switch (ui->gravity) {
    case LOGIN_GRAV_NW: cx = mx;                cy = my;                break;
    case LOGIN_GRAV_N:  cx = (dw - cw) / 2;     cy = my;                break;
    case LOGIN_GRAV_NE: cx = dw - cw - mx;      cy = my;                break;
    case LOGIN_GRAV_W:  cx = mx;                cy = (dh - ch) / 2;     break;
    case LOGIN_GRAV_E:  cx = dw - cw - mx;      cy = (dh - ch) / 2;     break;
    case LOGIN_GRAV_SW: cx = mx;                cy = dh - ch - my;      break;
    case LOGIN_GRAV_S:  cx = (dw - cw) / 2;     cy = dh - ch - my;      break;
    case LOGIN_GRAV_SE: cx = dw - cw - mx;      cy = dh - ch - my;      break;
    case LOGIN_GRAV_C:
    default:            cx = (dw - cw) / 2;     cy = (dh - ch) / 2;     break;
    }

    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (cx + cw > dw) cx = dw - cw;
    if (cy + ch > dh) cy = dh - ch;
    ui->card = (login_rect_t){ cx, cy, cw, ch };

    int pad_x = 28;
    ui->btn_r = 24;
    ui->btn_cx = cx + cw - pad_x - ui->btn_r;
    int btn_gap = 22;
    int input_w = (ui->btn_cx - ui->btn_r - btn_gap) - (cx + pad_x);
    if (input_w < 80) input_w = 80;
    int top_y = ui->show_hostname ? (cy + 77) : (cy + 47);
    int box_h = 32;

    if (ui->show_username) {
        ui->user_box = (login_rect_t){ cx + pad_x, top_y, input_w, box_h };
        ui->pass_box = (login_rect_t){ cx + pad_x, top_y + 74, input_w, box_h };
    } else {
        ui->user_box = (login_rect_t){ 0, 0, 0, 0 };
        ui->pass_box = (login_rect_t){ cx + pad_x, top_y, input_w, box_h };
    }
    ui->btn_cy = ui->pass_box.y + ui->pass_box.h / 2;
}

void login_ui_card_bounds(const login_ui_t *ui, uint16_t *x, uint16_t *y,
                          uint16_t *w, uint16_t *h) {
    int dw = (int)ui->disp_w;
    int dh = (int)ui->disp_h;
    int pad = 8;
    int x0 = ui->card.x - pad; if (x0 < 0) x0 = 0;
    int y0 = ui->card.y - pad; if (y0 < 0) y0 = 0;
    int x1 = ui->card.x + ui->card.w + pad; if (x1 > dw) x1 = dw;
    int y1 = ui->card.y + ui->card.h + pad; if (y1 > dh) y1 = dh;
    *x = (uint16_t)x0;
    *y = (uint16_t)y0;
    *w = (uint16_t)(x1 - x0);
    *h = (uint16_t)(y1 - y0);
}

void login_ui_init(login_ui_t *ui, uint16_t disp_w, uint16_t disp_h,
                   const char *host_label,
                   const char *init_domain, const char *init_user) {
    memset(ui, 0, sizeof(*ui));
    ui->disp_w = disp_w;
    ui->disp_h = disp_h;
    ui->gravity = LOGIN_GRAV_C;
    ui->margin_x = 32;
    ui->margin_y = 32;
    ui->show_hostname = true;
    ui->show_username = true;

    if (host_label && *host_label) {
        snprintf(ui->host_label, sizeof(ui->host_label), "%s", host_label);
    } else {
        snprintf(ui->host_label, sizeof(ui->host_label), "RDP Login");
    }

    if (init_domain && *init_domain && init_user && *init_user) {
        snprintf(ui->username, sizeof(ui->username), "%s\\%s", init_domain, init_user);
    } else if (init_user && *init_user) {
        snprintf(ui->username, sizeof(ui->username), "%s", init_user);
    } else if (init_domain && *init_domain) {
        snprintf(ui->username, sizeof(ui->username), "%s\\", init_domain);
    }

    ui->focus = (init_user && *init_user) ? LOGIN_FOCUS_PASS : LOGIN_FOCUS_USER;
    ui->cursor_x = (int)disp_w / 2;
    ui->cursor_y = (int)disp_h / 2;
    ui->dirty = true;
    recompute_layout(ui);
}

void login_ui_set_position(login_ui_t *ui, login_gravity_t gravity,
                           int margin_x, int margin_y) {
    if (!ui) return;
    ui->gravity = gravity;
    ui->margin_x = margin_x < 0 ? 0 : margin_x;
    ui->margin_y = margin_y < 0 ? 0 : margin_y;
    recompute_layout(ui);
    ui->dirty = true;
}

void login_ui_set_show_hostname(login_ui_t *ui, bool show) {
    if (!ui) return;
    ui->show_hostname = show;
    recompute_layout(ui);
    ui->dirty = true;
}

void login_ui_set_show_username(login_ui_t *ui, bool show) {
    if (!ui) return;
    ui->show_username = show;
    if (!show && ui->focus == LOGIN_FOCUS_USER) {
        ui->focus = LOGIN_FOCUS_PASS;
    }
    recompute_layout(ui);
    ui->dirty = true;
}

void login_ui_set_status(login_ui_t *ui, const char *msg, bool is_error) {
    if (!ui) return;
    if (msg && *msg) {
        snprintf(ui->status, sizeof(ui->status), "%s", msg);
    } else {
        ui->status[0] = '\0';
    }
    ui->status_is_error = is_error;
    ui->dirty = true;
}

void login_ui_clear_password(login_ui_t *ui) {
    if (!ui) return;
    memset(ui->password, 0, sizeof(ui->password));
    ui->btn_pressed = false;
    if (!ui->show_username || ui->username[0] != '\0') {
        ui->focus = LOGIN_FOCUS_PASS;
    } else {
        ui->focus = LOGIN_FOCUS_USER;
    }
    ui->dirty = true;
}

void login_ui_zero_secrets(login_ui_t *ui) {
    if (!ui) return;
    volatile char *p = ui->password;
    for (size_t i = 0u; i < sizeof(ui->password); i++) {
        p[i] = '\0';
    }
}

void login_ui_free(login_ui_t *ui) {
    if (!ui) return;
    login_ui_zero_secrets(ui);
    free(ui->bg_fb);
    ui->bg_fb = NULL;
}

static char *focused_buf(login_ui_t *ui, size_t *cap_out) {
    switch (ui->focus) {
    case LOGIN_FOCUS_USER:
        if (cap_out) *cap_out = sizeof(ui->username);
        return ui->username;
    case LOGIN_FOCUS_PASS:
        if (cap_out) *cap_out = sizeof(ui->password);
        return ui->password;
    default:
        if (cap_out) *cap_out = 0u;
        return NULL;
    }
}

static void cycle_focus(login_ui_t *ui, bool backward) {
    int min_f = ui->show_username ? (int)LOGIN_FOCUS_USER : (int)LOGIN_FOCUS_PASS;
    int f = (int)ui->focus;
    if (backward) {
        f--;
        if (f < min_f) f = (int)LOGIN_FOCUS_SUBMIT;
    } else {
        f++;
        if (f > (int)LOGIN_FOCUS_SUBMIT) f = min_f;
    }
    ui->focus = (login_focus_t)f;
    ui->btn_pressed = false;
    ui->dirty = true;
}

static inline bool pt_in_btn(const login_ui_t *ui, int px, int py) {
    int dx = px - ui->btn_cx;
    int dy = py - ui->btn_cy;
    return (dx * dx + dy * dy <= ui->btn_r * ui->btn_r);
}

login_action_t login_ui_handle_input(login_ui_t *ui, const pano_input_ev_t *ev,
                                     bool *leds_changed_out, uint8_t *leds_out) {
    if (leds_changed_out) *leds_changed_out = false;
    if (leds_out) *leds_out = 0u;
    if (!ui || !ev) return LOGIN_ACT_NONE;

    if (ev->type == PANO_EV_REL_MOTION) {
        ui->cursor_x += ev->dx;
        ui->cursor_y += ev->dy;
        if (ui->cursor_x < 0) ui->cursor_x = 0;
        if (ui->cursor_y < 0) ui->cursor_y = 0;
        if (ui->disp_w > 0u && ui->cursor_x >= (int)ui->disp_w) ui->cursor_x = (int)ui->disp_w - 1;
        if (ui->disp_h > 0u && ui->cursor_y >= (int)ui->disp_h) ui->cursor_y = (int)ui->disp_h - 1;

        bool hbtn = pt_in_btn(ui, ui->cursor_x, ui->cursor_y);
        if (hbtn != ui->hover_btn) {
            ui->hover_btn = hbtn;
            ui->dirty = true;
            return LOGIN_ACT_REDRAW;
        }
        return LOGIN_ACT_NONE;
    }

    if (ev->type == PANO_EV_BUTTON && ev->code == 1u) {
        bool in_btn = pt_in_btn(ui, ui->cursor_x, ui->cursor_y);
        if (ev->value == 1u) {
            if (in_btn) {
                ui->btn_pressed = true;
                ui->focus = LOGIN_FOCUS_SUBMIT;
                ui->dirty = true;
                return LOGIN_ACT_REDRAW;
            }
            if (ui->show_username && pt_in_rect(ui->cursor_x, ui->cursor_y, &ui->user_box)) {
                ui->focus = LOGIN_FOCUS_USER;
                ui->btn_pressed = false;
                ui->dirty = true;
                return LOGIN_ACT_REDRAW;
            }
            if (pt_in_rect(ui->cursor_x, ui->cursor_y, &ui->pass_box)) {
                ui->focus = LOGIN_FOCUS_PASS;
                ui->btn_pressed = false;
                ui->dirty = true;
                return LOGIN_ACT_REDRAW;
            }
        } else {
            if (ui->btn_pressed) {
                ui->btn_pressed = false;
                ui->dirty = true;
                if (in_btn) {
                    return LOGIN_ACT_SUBMIT;
                }
                return LOGIN_ACT_REDRAW;
            }
        }
        return LOGIN_ACT_NONE;
    }

    if (ev->type == PANO_EV_KEY) {
        bool down = (ev->value != 0u);
        bool leds_changed = false;
        uint8_t leds = login_kbd_update(&ui->kbd, ev->code, down, &leds_changed);
        if (leds_changed_out) *leds_changed_out = leds_changed;
        if (leds_out) *leds_out = leds;
        if (!down) {
            return LOGIN_ACT_NONE;
        }

        bool shift = ui->kbd.shift_l || ui->kbd.shift_r;
        bool ctrl = ui->kbd.ctrl_l || ui->kbd.ctrl_r;

        if (ev->code == 15u) { /* Tab */
            cycle_focus(ui, shift);
            return LOGIN_ACT_REDRAW;
        }
        if (ev->code == 28u || ev->code == 96u) { /* Enter / KP_Enter */
            if (ui->focus == LOGIN_FOCUS_USER && ui->password[0] == '\0') {
                ui->focus = LOGIN_FOCUS_PASS;
                ui->dirty = true;
                return LOGIN_ACT_REDRAW;
            }
            return LOGIN_ACT_SUBMIT;
        }
        if (ev->code == 57u && ui->focus == LOGIN_FOCUS_SUBMIT) { /* Space on button */
            return LOGIN_ACT_SUBMIT;
        }
        if (ev->code == 14u) { /* Backspace */
            size_t cap = 0u;
            char *buf = focused_buf(ui, &cap);
            if (buf && buf[0] != '\0') {
                size_t len = strlen(buf);
                buf[len - 1u] = '\0';
                ui->dirty = true;
                return LOGIN_ACT_REDRAW;
            }
            return LOGIN_ACT_NONE;
        }
        if (ev->code == 1u || (ctrl && ev->code == 22u)) { /* Esc or Ctrl+U */
            size_t cap = 0u;
            char *buf = focused_buf(ui, &cap);
            if (buf && cap > 0u) {
                memset(buf, 0, cap);
                ui->dirty = true;
                return LOGIN_ACT_REDRAW;
            }
            return LOGIN_ACT_NONE;
        }
        if (ctrl) {
            return LOGIN_ACT_NONE;
        }

        char ch = login_evdev_to_ascii(ev->code, &ui->kbd);
        if (ch >= 0x20 && ch <= 0x7E) {
            size_t cap = 0u;
            char *buf = focused_buf(ui, &cap);
            if (buf && cap >= 2u) {
                size_t len = strlen(buf);
                if (len + 1u < cap) {
                    buf[len] = ch;
                    buf[len + 1u] = '\0';
                    ui->dirty = true;
                    return LOGIN_ACT_REDRAW;
                }
            }
        }
    }
    return LOGIN_ACT_NONE;
}

/* --- Rendering --- */

static void draw_input_field(uint32_t *fb, int fb_w, int fb_h,
                             const login_rect_t *box, const char *label,
                             const char *value, bool is_password, bool focused) {
    /* White label text with expanded blurred drop shadow */
    draw_text_shadow(fb, fb_w, fb_h, (float)box->x + 2.0f, (float)box->y - 23.0f,
                     label, 1.16f, 1.08f, 255, 255, 255, 0.98f, (float)(box->x + box->w));

    /* Rounded white input box */
    draw_rrect_fill(fb, fb_w, fb_h, box->x, box->y, box->w, box->h, 6.0f,
                    255, 255, 255, 245, 249, 252);
    if (focused) {
        draw_rrect_stroke(fb, fb_w, fb_h, box->x - 1, box->y - 1, box->w + 2, box->h + 2,
                          7.0f, 2.2f, 255, 212, 59, 1.0f);
    } else {
        draw_rrect_stroke(fb, fb_w, fb_h, box->x, box->y, box->w, box->h,
                          6.0f, 1.0f, 38, 102, 149, 0.50f);
    }

    int text_x = box->x + 12;
    int text_max_x = box->x + box->w - 14;
    float mid_y = (float)box->y + (float)box->h * 0.5f;

    if (is_password) {
        size_t len = strlen(value);
        float step = 9.0f;
        size_t max_dots = (size_t)((text_max_x - text_x) / step);
        size_t show = len < max_dots ? len : max_dots;
        float px = (float)text_x + 4.0f;
        for (size_t i = 0u; i < show; i++) {
            draw_circle_fill(fb, fb_w, fb_h, px, mid_y, 2.6f, 22, 36, 48, 1.0f);
            px += step;
        }
        if (focused) {
            float caret_x = (show == 0u) ? (float)text_x : (px - 2.5f);
            draw_segment_aa(fb, fb_w, fb_h, caret_x, (float)box->y + 7.5f,
                            caret_x, (float)box->y + (float)box->h - 7.5f,
                            1.3f, 22, 36, 48, 0.85f);
        }
    } else {
        const float scale = 1.32f;
        const float stroke = 1.16f;
        const char *vis = value;
        while (*vis && (float)text_x + text_width_px(vis, scale) > (float)text_max_x) {
            vis++;
        }
        draw_text(fb, fb_w, fb_h, (float)text_x, (float)box->y + 10.5f,
                  vis, scale, stroke, 22, 36, 48, 1.0f, (float)text_max_x + 4.0f);
        if (focused) {
            float caret_x = (float)text_x + text_width_px(vis, scale) + 2.0f;
            if (caret_x > (float)text_max_x) caret_x = (float)text_max_x;
            draw_segment_aa(fb, fb_w, fb_h, caret_x, (float)box->y + 7.5f,
                            caret_x, (float)box->y + (float)box->h - 7.5f,
                            1.3f, 22, 36, 48, 0.85f);
        }
    }
}

void login_ui_render(const login_ui_t *ui, uint32_t *fb) {
    if (!ui || !fb) return;
    int fw = (int)ui->disp_w;
    int fh = (int)ui->disp_h;
    size_t npx = (size_t)fw * (size_t)fh;

    /* Background: optional scaled image or solid black */
    if (ui->bg_fb) {
        memcpy(fb, ui->bg_fb, npx * sizeof(uint32_t));
    } else {
        memset(fb, 0, npx * sizeof(uint32_t));
    }

    /* Rounded sky-blue window (darkened 15%: #509BCE -> #357FB6, border #81B8D9) */
    draw_rrect_fill(fb, fw, fh, ui->card.x, ui->card.y, ui->card.w, ui->card.h,
                    18.0f, 80, 155, 206, 53, 127, 182);
    draw_rrect_stroke(fb, fw, fh, ui->card.x, ui->card.y, ui->card.w, ui->card.h,
                      18.0f, 1.5f, 129, 184, 217, 0.85f);

    /* Host header label with expanded blurred drop shadow + divider line */
    if (ui->show_hostname) {
        draw_text_shadow(fb, fw, fh, (float)ui->card.x + 28.0f, (float)ui->card.y + 18.0f,
                         ui->host_label, 1.64f, 1.40f, 255, 255, 255, 1.0f,
                         (float)(ui->card.x + ui->card.w - 28));
        draw_segment_aa(fb, fw, fh,
                        (float)ui->card.x + 28.0f, (float)ui->card.y + 40.0f,
                        (float)(ui->card.x + ui->card.w - 28), (float)ui->card.y + 40.0f,
                        1.0f, 255, 255, 255, 0.28f);
    }

    /* Input fields (use DOMAIN\user in Username when a domain is needed) */
    if (ui->show_username) {
        draw_input_field(fb, fw, fh, &ui->user_box, "Username",
                         ui->username, false, ui->focus == LOGIN_FOCUS_USER);
    }
    draw_input_field(fb, fw, fh, &ui->pass_box, "Password",
                     ui->password, true, ui->focus == LOGIN_FOCUS_PASS);

    /* Status / error line */
    if (ui->status[0] != '\0') {
        int sy = ui->pass_box.y + ui->pass_box.h + 13;
        int max_sw = (ui->card.x + ui->card.w - 28) - ui->pass_box.x;
        if (ui->status_is_error) {
            int pill_w = (int)text_width_px(ui->status, 1.00f) + 18;
            if (pill_w > max_sw) pill_w = max_sw;
            if (pill_w < 80) pill_w = 80;
            draw_rrect_fill(fb, fw, fh, ui->pass_box.x, sy, pill_w, 22, 6.0f,
                            204, 70, 70, 178, 52, 52);
            draw_text_shadow(fb, fw, fh, (float)ui->pass_box.x + 9.0f, (float)sy + 7.0f,
                             ui->status, 1.00f, 0.96f, 255, 255, 255, 1.0f,
                             (float)(ui->pass_box.x + pill_w - 8));
        } else {
            draw_text_shadow(fb, fw, fh, (float)ui->pass_box.x + 2.0f, (float)sy + 6.0f,
                             ui->status, 1.08f, 1.00f, 255, 242, 168, 1.0f,
                             (float)(ui->card.x + ui->card.w - 28));
        }
    }

    /* 3-state login button (circle + thin right-pointing line arrow) */
    float bcx = (float)ui->btn_cx + 0.5f;
    float bcy = (float)ui->btn_cy + 0.5f;
    float brf = (float)ui->btn_r;

    uint8_t ar, ag, ab;
    if (ui->btn_pressed) {
        /* Clicked / pressed: black fill, yellow outline, yellow arrow */
        draw_circle_fill(fb, fw, fh, bcx, bcy, brf, 0, 0, 0, 1.0f);
        draw_circle_stroke(fb, fw, fh, bcx, bcy, brf, 2.0f, 255, 212, 59, 1.0f);
        ar = 255; ag = 212; ab = 59;
    } else if (ui->hover_btn || ui->focus == LOGIN_FOCUS_SUBMIT) {
        /* Hover or focus: yellow fill, black arrow */
        draw_circle_fill(fb, fw, fh, bcx, bcy, brf, 255, 212, 59, 1.0f);
        if (ui->focus == LOGIN_FOCUS_SUBMIT) {
            draw_circle_stroke(fb, fw, fh, bcx, bcy, brf + 3.0f, 1.5f, 255, 255, 255, 0.85f);
        }
        ar = 0; ag = 0; ab = 0;
    } else {
        /* Inactive: transparent (window color shows through), white outline, white arrow */
        draw_circle_stroke(fb, fw, fh, bcx, bcy, brf, 2.0f, 255, 255, 255, 0.96f);
        ar = 255; ag = 255; ab = 255;
    }

    /* Thin right-pointing line arrow */
    draw_segment_aa(fb, fw, fh, bcx - 10.0f, bcy, bcx + 9.0f, bcy,
                    2.0f, ar, ag, ab, 1.0f);
    draw_segment_aa(fb, fw, fh, bcx + 2.0f, bcy - 7.0f, bcx + 9.5f, bcy,
                    2.0f, ar, ag, ab, 1.0f);
    draw_segment_aa(fb, fw, fh, bcx + 2.0f, bcy + 7.0f, bcx + 9.5f, bcy,
                    2.0f, ar, ag, ab, 1.0f);
}

void login_ui_build_cursor_argb32(uint32_t dst[32u * 32u]) {
    static const char *const shape[18] = {
        "X",
        "XX",
        "X.X",
        "X..X",
        "X...X",
        "X....X",
        "X.....X",
        "X......X",
        "X.......X",
        "X........X",
        "X.....XXXXX",
        "X..X..X",
        "X.X X..X",
        "XX  X..X",
        "X    X..X",
        "     X..X",
        "      X..X",
        "      XXX",
    };
    memset(dst, 0, 32u * 32u * sizeof(uint32_t));
    for (int y = 0; y < 18; y++) {
        const char *row = shape[y];
        for (int x = 0; row[x] != '\0' && x < 32; x++) {
            if (row[x] == 'X') {
                dst[(size_t)y * 32u + (size_t)x] = 0xFF000000u;
            } else if (row[x] == '.') {
                dst[(size_t)y * 32u + (size_t)x] = 0xFFFFFFFFu;
            }
        }
    }
}
