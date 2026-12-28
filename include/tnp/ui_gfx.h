#ifndef TNP_UI_GFX_H
#define TNP_UI_GFX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool shift_l;
    bool shift_r;
    bool ctrl_l;
    bool ctrl_r;
    bool caps_lock;
    bool num_lock;
    bool scroll_lock;
} ui_kbd_state_t;

typedef enum {
    UI_GRAV_C  = 0,
    UI_GRAV_NW = 1,
    UI_GRAV_N  = 2,
    UI_GRAV_NE = 3,
    UI_GRAV_E  = 4,
    UI_GRAV_SE = 5,
    UI_GRAV_S  = 6,
    UI_GRAV_SW = 7,
    UI_GRAV_W  = 8,
} ui_gravity_t;

typedef struct {
    int x;
    int y;
    int w;
    int h;
} ui_rect_t;

/* --- Argument parsers --- */
bool ui_parse_gravity(const char *s, ui_gravity_t *out);
bool ui_parse_margin(const char *s, int *mx, int *my);
/* Parse "<n>", "<n>s", or "<n>m" (case-insensitive, 0..86400 seconds). */
bool ui_parse_duration_sec(const char *s, uint32_t *sec_out);

/* Compute card top-left (x, y) on disp_w x disp_h for given gravity and margins. */
void ui_place_rect(int disp_w, int disp_h, int cw, int ch,
                   ui_gravity_t gravity, int margin_x, int margin_y,
                   int *cx_out, int *cy_out);

/* --- Self-contained US QWERTY evdev keyboard state & ASCII mapping --- */
uint8_t ui_kbd_update(ui_kbd_state_t *st, uint8_t evdev_code, bool down,
                      bool *leds_changed);
char    ui_evdev_to_ascii(uint8_t evdev_code, const ui_kbd_state_t *st);

/* --- XRGB8888 (0x00RRGGBB little-endian) drawing primitives --- */
void ui_blend_px(uint32_t *fb, int fb_w, int fb_h, int x, int y,
                 uint8_t r, uint8_t g, uint8_t b, float alpha);

void ui_draw_rrect_fill(uint32_t *fb, int fb_w, int fb_h,
                        int x, int y, int w, int h, float r,
                        uint8_t r_top, uint8_t g_top, uint8_t b_top,
                        uint8_t r_bot, uint8_t g_bot, uint8_t b_bot);

void ui_draw_rrect_fill_alpha(uint32_t *fb, int fb_w, int fb_h,
                              int x, int y, int w, int h, float r,
                              uint8_t cr, uint8_t cg, uint8_t cb, float max_alpha);

void ui_draw_rrect_stroke(uint32_t *fb, int fb_w, int fb_h,
                          int x, int y, int w, int h, float r,
                          float thickness, uint8_t cr, uint8_t cg, uint8_t cb,
                          float max_alpha);

void ui_draw_circle_fill(uint32_t *fb, int fb_w, int fb_h,
                         float cx, float cy, float radius,
                         uint8_t cr, uint8_t cg, uint8_t cb, float max_alpha);

void ui_draw_circle_stroke(uint32_t *fb, int fb_w, int fb_h,
                           float cx, float cy, float radius, float thickness,
                           uint8_t cr, uint8_t cg, uint8_t cb, float max_alpha);

void ui_draw_segment_aa(uint32_t *fb, int fb_w, int fb_h,
                        float x0, float y0, float x1, float y1,
                        float width, uint8_t cr, uint8_t cg, uint8_t cb,
                        float max_alpha);

/* --- Geometric stroke font + blurred SDF drop shadow --- */
float ui_text_width_px(const char *s, float scale);

void  ui_draw_text(uint32_t *fb, int fb_w, int fb_h, float x, float y,
                   const char *s, float scale, float stroke_w,
                   uint8_t cr, uint8_t cg, uint8_t cb, float alpha,
                   float max_x);

void  ui_draw_text_shadow(uint32_t *fb, int fb_w, int fb_h, float x, float y,
                          const char *s, float scale, float stroke_w,
                          uint8_t cr, uint8_t cg, uint8_t cb, float alpha,
                          float max_x);

/* --- Standard Pano 3-state circular right-arrow action button --- */
void  ui_draw_submit_btn(uint32_t *fb, int fb_w, int fb_h,
                         int btn_cx, int btn_cy, int btn_r,
                         bool focused, bool hovered, bool pressed);

/* --- Standard Pano darkened sky-blue rounded card container --- */
void  ui_draw_card(uint32_t *fb, int fb_w, int fb_h, int x, int y, int w, int h);

/* --- Background PNG/JPEG cover-scaled loader (returns malloc'd XRGB8888 buffer) --- */
uint32_t *ui_load_bg_cover(const char *path, uint16_t disp_w, uint16_t disp_h);

/* --- Crisp 32x32 ARGB32 (0xAARRGGBB) arrow pointer for G1 EP5 HW cursor --- */
void  ui_build_cursor_argb32(uint32_t dst[32u * 32u]);

#endif /* TNP_UI_GFX_H */
