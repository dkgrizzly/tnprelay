#ifndef PANOCHOOSER_UI_H
#define PANOCHOOSER_UI_H

#include "config.h"
#include "tnp/input_ipc.h"
#include "tnp/ui_gfx.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHOOSER_MAX_VISIBLE 6

typedef enum {
    CHOOSER_ACT_NONE   = 0,
    CHOOSER_ACT_REDRAW = 1,
    CHOOSER_ACT_LAUNCH = 2,
} chooser_action_t;

typedef struct {
    uint16_t               disp_w;
    uint16_t               disp_h;

    char                   title[128];
    char                   status[160];
    bool                   status_is_error;

    const chooser_entry_t *entries;
    size_t                 count;
    size_t                 selected;
    size_t                 scroll;
    int                    hover_row; /* -1 = none */
    bool                   focus_btn;
    bool                   hover_btn;
    bool                   btn_pressed;

    int                    last_click_row;
    uint64_t               last_click_ms;

    ui_gravity_t           gravity;
    int                    margin_x;
    int                    margin_y;
    bool                   show_header;

    int                    cursor_x;
    int                    cursor_y;

    ui_rect_t              card;
    ui_rect_t              list_rect;
    int                    row_h;
    int                    visible_rows;
    int                    btn_cx;
    int                    btn_cy;
    int                    btn_r;

    uint32_t              *bg_fb;
    ui_kbd_state_t         kbd;
} chooser_ui_t;

void chooser_ui_init(chooser_ui_t *ui, uint16_t disp_w, uint16_t disp_h,
                     const char *title, const chooser_entry_t *entries, size_t count);

void chooser_ui_set_entries(chooser_ui_t *ui, const chooser_entry_t *entries, size_t count);
void chooser_ui_set_position(chooser_ui_t *ui, ui_gravity_t gravity, int mx, int my);
void chooser_ui_set_show_header(chooser_ui_t *ui, bool show);
int  chooser_ui_load_background(chooser_ui_t *ui, const char *path);
void chooser_ui_set_status(chooser_ui_t *ui, const char *msg, bool is_error);
void chooser_ui_free(chooser_ui_t *ui);

chooser_action_t chooser_ui_handle_input(chooser_ui_t *ui, const pano_input_ev_t *ev,
                                         uint64_t now_ms,
                                         bool *leds_changed_out, uint8_t *leds_out);

void chooser_ui_render(const chooser_ui_t *ui, uint32_t *fb);
void chooser_ui_card_bounds(const chooser_ui_t *ui, uint16_t *x, uint16_t *y,
                            uint16_t *w, uint16_t *h);

#endif /* PANOCHOOSER_UI_H */
