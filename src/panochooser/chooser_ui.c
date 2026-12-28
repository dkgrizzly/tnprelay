#include "chooser_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline bool pt_in_rect(int px, int py, const ui_rect_t *r) {
    return (px >= r->x && px < r->x + r->w && py >= r->y && py < r->y + r->h);
}

static inline bool pt_in_btn(const chooser_ui_t *ui, int px, int py) {
    int dx = px - ui->btn_cx;
    int dy = py - ui->btn_cy;
    return (dx * dx + dy * dy <= ui->btn_r * ui->btn_r);
}

static void clamp_scroll(chooser_ui_t *ui) {
    if (ui->count == 0u) {
        ui->selected = 0u;
        ui->scroll = 0u;
        return;
    }
    if (ui->selected >= ui->count) {
        ui->selected = ui->count - 1u;
    }
    size_t vis = (size_t)ui->visible_rows;
    if (vis == 0u) vis = 1u;
    if (ui->selected < ui->scroll) {
        ui->scroll = ui->selected;
    }
    if (ui->selected >= ui->scroll + vis) {
        ui->scroll = ui->selected - vis + 1u;
    }
    if (ui->count > vis) {
        size_t max_scroll = ui->count - vis;
        if (ui->scroll > max_scroll) ui->scroll = max_scroll;
    } else {
        ui->scroll = 0u;
    }
}

static void update_btn_pos(chooser_ui_t *ui) {
    int vis_idx = (int)(ui->selected - ui->scroll);
    if (vis_idx < 0) vis_idx = 0;
    if (vis_idx >= ui->visible_rows) vis_idx = ui->visible_rows - 1;
    ui->btn_cy = ui->list_rect.y + vis_idx * ui->row_h + ui->row_h / 2;
}

static void recompute_layout(chooser_ui_t *ui) {
    int dw = (int)ui->disp_w;
    int dh = (int)ui->disp_h;
    int vis = (int)ui->count;
    if (vis < 1) vis = 1;
    if (vis > CHOOSER_MAX_VISIBLE) vis = CHOOSER_MAX_VISIBLE;
    ui->visible_rows = vis;
    ui->row_h = 44;

    int header_h = ui->show_header ? 54 : 22;
    int footer_h = 42;
    int list_h = vis * ui->row_h;
    int cw = 520;
    int ch = header_h + list_h + footer_h;
    if (cw > dw - 16) cw = dw - 16;
    if (ch > dh - 16) ch = dh - 16;

    int cx = 0, cy = 0;
    ui_place_rect(dw, dh, cw, ch, ui->gravity, ui->margin_x, ui->margin_y, &cx, &cy);
    ui->card = (ui_rect_t){ cx, cy, cw, ch };

    int pad_x = 26;
    ui->btn_r = 22;
    ui->btn_cx = cx + cw - pad_x - ui->btn_r;
    int btn_gap = 18;
    int sb_reserve = (ui->count > (size_t)CHOOSER_MAX_VISIBLE) ? 14 : 0;
    int list_w = (ui->btn_cx - ui->btn_r - btn_gap - sb_reserve) - (cx + pad_x);
    if (list_w < 160) list_w = 160;

    ui->list_rect = (ui_rect_t){ cx + pad_x, cy + header_h, list_w, list_h };
    clamp_scroll(ui);
    update_btn_pos(ui);
}

void chooser_ui_init(chooser_ui_t *ui, uint16_t disp_w, uint16_t disp_h,
                     const char *title, const chooser_entry_t *entries, size_t count) {
    memset(ui, 0, sizeof(*ui));
    ui->disp_w = disp_w;
    ui->disp_h = disp_h;
    ui->gravity = UI_GRAV_C;
    ui->margin_x = 32;
    ui->margin_y = 32;
    ui->show_header = true;
    ui->hover_row = -1;
    ui->last_click_row = -1;
    if (title && *title) {
        snprintf(ui->title, sizeof(ui->title), "%s", title);
    } else {
        snprintf(ui->title, sizeof(ui->title), "Select Session");
    }
    ui->entries = entries;
    ui->count = count;
    ui->cursor_x = (int)disp_w / 2;
    ui->cursor_y = (int)disp_h / 2;
    recompute_layout(ui);
}

void chooser_ui_set_entries(chooser_ui_t *ui, const chooser_entry_t *entries, size_t count) {
    if (!ui) return;
    ui->entries = entries;
    ui->count = count;
    ui->hover_row = -1;
    ui->btn_pressed = false;
    recompute_layout(ui);
}

void chooser_ui_set_position(chooser_ui_t *ui, ui_gravity_t gravity, int mx, int my) {
    if (!ui) return;
    ui->gravity = gravity;
    ui->margin_x = mx < 0 ? 0 : mx;
    ui->margin_y = my < 0 ? 0 : my;
    recompute_layout(ui);
}

void chooser_ui_set_show_header(chooser_ui_t *ui, bool show) {
    if (!ui) return;
    ui->show_header = show;
    recompute_layout(ui);
}

int chooser_ui_load_background(chooser_ui_t *ui, const char *path) {
    if (!ui || !path || !*path) return -1;
    uint32_t *nb = ui_load_bg_cover(path, ui->disp_w, ui->disp_h);
    if (!nb) return -1;
    free(ui->bg_fb);
    ui->bg_fb = nb;
    return 0;
}

void chooser_ui_set_status(chooser_ui_t *ui, const char *msg, bool is_error) {
    if (!ui) return;
    if (msg && *msg) {
        snprintf(ui->status, sizeof(ui->status), "%s", msg);
    } else {
        ui->status[0] = '\0';
    }
    ui->status_is_error = is_error;
}

void chooser_ui_free(chooser_ui_t *ui) {
    if (!ui) return;
    free(ui->bg_fb);
    ui->bg_fb = NULL;
}

void chooser_ui_card_bounds(const chooser_ui_t *ui, uint16_t *x, uint16_t *y,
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

static int row_at_point(const chooser_ui_t *ui, int px, int py) {
    if (!pt_in_rect(px, py, &ui->list_rect)) return -1;
    int rel = (py - ui->list_rect.y) / ui->row_h;
    size_t idx = ui->scroll + (size_t)rel;
    if (rel < 0 || rel >= ui->visible_rows || idx >= ui->count) return -1;
    return (int)idx;
}

chooser_action_t chooser_ui_handle_input(chooser_ui_t *ui, const pano_input_ev_t *ev,
                                         uint64_t now_ms,
                                         bool *leds_changed_out, uint8_t *leds_out) {
    if (leds_changed_out) *leds_changed_out = false;
    if (leds_out) *leds_out = 0u;
    if (!ui || !ev) return CHOOSER_ACT_NONE;

    if (ev->type == PANO_EV_REL_MOTION) {
        ui->cursor_x += ev->dx;
        ui->cursor_y += ev->dy;
        if (ui->cursor_x < 0) ui->cursor_x = 0;
        if (ui->cursor_y < 0) ui->cursor_y = 0;
        if (ui->disp_w > 0u && ui->cursor_x >= (int)ui->disp_w) ui->cursor_x = (int)ui->disp_w - 1;
        if (ui->disp_h > 0u && ui->cursor_y >= (int)ui->disp_h) ui->cursor_y = (int)ui->disp_h - 1;

        int hr = row_at_point(ui, ui->cursor_x, ui->cursor_y);
        bool hb = pt_in_btn(ui, ui->cursor_x, ui->cursor_y);
        if (hr != ui->hover_row || hb != ui->hover_btn) {
            ui->hover_row = hr;
            ui->hover_btn = hb;
            return CHOOSER_ACT_REDRAW;
        }
        return CHOOSER_ACT_NONE;
    }

    if (ev->type == PANO_EV_SCROLL && ui->count > (size_t)ui->visible_rows) {
        size_t old = ui->scroll;
        if (ev->dy > 0 && ui->scroll > 0u) ui->scroll--;
        else if (ev->dy < 0 && ui->scroll + (size_t)ui->visible_rows < ui->count) ui->scroll++;
        if (ui->scroll != old) {
            update_btn_pos(ui);
            return CHOOSER_ACT_REDRAW;
        }
        return CHOOSER_ACT_NONE;
    }

    if (ev->type == PANO_EV_BUTTON && ev->code == 1u) {
        bool in_btn = (ui->count > 0u) && pt_in_btn(ui, ui->cursor_x, ui->cursor_y);
        if (ev->value == 1u) {
            if (in_btn) {
                ui->btn_pressed = true;
                ui->focus_btn = true;
                return CHOOSER_ACT_REDRAW;
            }
            int row = row_at_point(ui, ui->cursor_x, ui->cursor_y);
            if (row >= 0) {
                bool dbl = (row == ui->last_click_row &&
                            now_ms >= ui->last_click_ms &&
                            (now_ms - ui->last_click_ms) <= 450u);
                ui->selected = (size_t)row;
                ui->focus_btn = false;
                ui->last_click_row = row;
                ui->last_click_ms = now_ms;
                update_btn_pos(ui);
                return dbl ? CHOOSER_ACT_LAUNCH : CHOOSER_ACT_REDRAW;
            }
        } else {
            if (ui->btn_pressed) {
                ui->btn_pressed = false;
                if (in_btn && ui->count > 0u) {
                    return CHOOSER_ACT_LAUNCH;
                }
                return CHOOSER_ACT_REDRAW;
            }
        }
        return CHOOSER_ACT_NONE;
    }

    if (ev->type == PANO_EV_KEY) {
        bool down = (ev->value != 0u);
        bool leds_changed = false;
        uint8_t leds = ui_kbd_update(&ui->kbd, ev->code, down, &leds_changed);
        if (leds_changed_out) *leds_changed_out = leds_changed;
        if (leds_out) *leds_out = leds;
        if (!down || ui->count == 0u) return CHOOSER_ACT_NONE;

        if (ev->code == 15u) { /* Tab */
            ui->focus_btn = !ui->focus_btn;
            return CHOOSER_ACT_REDRAW;
        }
        if (ev->code == 28u || ev->code == 96u || ev->code == 57u) { /* Enter/KP_Enter/Space */
            return CHOOSER_ACT_LAUNCH;
        }
        if (ev->code == 103u) { /* Up */
            if (ui->selected > 0u) ui->selected--;
            else ui->selected = ui->count - 1u;
            clamp_scroll(ui);
            update_btn_pos(ui);
            return CHOOSER_ACT_REDRAW;
        }
        if (ev->code == 108u) { /* Down */
            ui->selected = (ui->selected + 1u) % ui->count;
            clamp_scroll(ui);
            update_btn_pos(ui);
            return CHOOSER_ACT_REDRAW;
        }
        if (ev->code == 102u) { /* Home */
            ui->selected = 0u;
            clamp_scroll(ui);
            update_btn_pos(ui);
            return CHOOSER_ACT_REDRAW;
        }
        if (ev->code == 107u) { /* End */
            ui->selected = ui->count - 1u;
            clamp_scroll(ui);
            update_btn_pos(ui);
            return CHOOSER_ACT_REDRAW;
        }
        if (ev->code == 104u) { /* PageUp */
            size_t step = (size_t)ui->visible_rows;
            ui->selected = (ui->selected > step) ? (ui->selected - step) : 0u;
            clamp_scroll(ui);
            update_btn_pos(ui);
            return CHOOSER_ACT_REDRAW;
        }
        if (ev->code == 109u) { /* PageDown */
            size_t step = (size_t)ui->visible_rows;
            ui->selected = (ui->selected + step < ui->count) ? (ui->selected + step) : (ui->count - 1u);
            clamp_scroll(ui);
            update_btn_pos(ui);
            return CHOOSER_ACT_REDRAW;
        }
        if (ev->code >= 2u && ev->code <= 10u) { /* Keys 1..9 quick select */
            size_t idx = (size_t)(ev->code - 2u);
            if (idx < ui->count) {
                ui->selected = idx;
                clamp_scroll(ui);
                update_btn_pos(ui);
                return CHOOSER_ACT_REDRAW;
            }
        }
    }
    return CHOOSER_ACT_NONE;
}

void chooser_ui_render(const chooser_ui_t *ui, uint32_t *fb) {
    if (!ui || !fb) return;
    int fw = (int)ui->disp_w;
    int fh = (int)ui->disp_h;
    size_t npx = (size_t)fw * (size_t)fh;

    if (ui->bg_fb) {
        memcpy(fb, ui->bg_fb, npx * sizeof(uint32_t));
    } else {
        memset(fb, 0, npx * sizeof(uint32_t));
    }

    ui_draw_card(fb, fw, fh, ui->card.x, ui->card.y, ui->card.w, ui->card.h);

    if (ui->show_header) {
        ui_draw_text_shadow(fb, fw, fh, (float)ui->card.x + 26.0f, (float)ui->card.y + 18.0f,
                            ui->title, 1.64f, 1.40f, 255, 255, 255, 1.0f,
                            (float)(ui->card.x + ui->card.w - 26));
        ui_draw_segment_aa(fb, fw, fh,
                           (float)ui->card.x + 26.0f, (float)ui->card.y + 40.0f,
                           (float)(ui->card.x + ui->card.w - 26), (float)ui->card.y + 40.0f,
                           1.0f, 255, 255, 255, 0.28f);
    }

    if (ui->count == 0u) {
        ui_draw_text_shadow(fb, fw, fh, (float)ui->list_rect.x + 8.0f,
                            (float)ui->list_rect.y + 14.0f,
                            "No sessions configured", 1.16f, 1.08f, 255, 242, 168, 1.0f,
                            (float)(ui->list_rect.x + ui->list_rect.w));
    } else {
        for (int r = 0; r < ui->visible_rows; r++) {
            size_t idx = ui->scroll + (size_t)r;
            if (idx >= ui->count) break;
            const chooser_entry_t *e = &ui->entries[idx];
            int ry = ui->list_rect.y + r * ui->row_h + 2;
            int rh = ui->row_h - 4;
            bool is_sel = (idx == ui->selected);
            bool is_hov = ((int)idx == ui->hover_row);

            if (is_sel) {
                ui_draw_rrect_fill(fb, fw, fh, ui->list_rect.x, ry, ui->list_rect.w, rh, 8.0f,
                                   255, 255, 255, 242, 248, 252);
                ui_draw_rrect_stroke(fb, fw, fh, ui->list_rect.x - 1, ry - 1,
                                     ui->list_rect.w + 2, rh + 2, 9.0f, 2.0f,
                                     255, 212, 59, ui->focus_btn ? 0.55f : 1.0f);
            } else if (is_hov) {
                ui_draw_rrect_fill_alpha(fb, fw, fh, ui->list_rect.x, ry, ui->list_rect.w, rh, 8.0f,
                                         255, 255, 255, 0.22f);
                ui_draw_rrect_stroke(fb, fw, fh, ui->list_rect.x, ry, ui->list_rect.w, rh, 8.0f,
                                     1.0f, 255, 255, 255, 0.45f);
            } else {
                ui_draw_rrect_fill_alpha(fb, fw, fh, ui->list_rect.x, ry, ui->list_rect.w, rh, 8.0f,
                                         20, 62, 98, 0.30f);
                ui_draw_rrect_stroke(fb, fw, fh, ui->list_rect.x, ry, ui->list_rect.w, rh, 8.0f,
                                     1.0f, 255, 255, 255, 0.20f);
            }

            float max_tx = (float)(ui->list_rect.x + ui->list_rect.w - 12);
            if (is_sel) {
                float ly = e->description[0] ? ((float)ry + 8.0f) : ((float)ry + 14.0f);
                ui_draw_text(fb, fw, fh, (float)ui->list_rect.x + 12.0f, ly,
                             e->label, 1.24f, 1.12f, 20, 38, 56, 1.0f, max_tx);
                if (e->description[0]) {
                    ui_draw_text(fb, fw, fh, (float)ui->list_rect.x + 12.0f, (float)ry + 24.0f,
                                 e->description, 0.94f, 0.88f, 68, 96, 122, 1.0f, max_tx);
                }
            } else {
                float ly = e->description[0] ? ((float)ry + 8.0f) : ((float)ry + 14.0f);
                ui_draw_text_shadow(fb, fw, fh, (float)ui->list_rect.x + 12.0f, ly,
                                    e->label, 1.24f, 1.10f, 255, 255, 255, 0.98f, max_tx);
                if (e->description[0]) {
                    ui_draw_text_shadow(fb, fw, fh, (float)ui->list_rect.x + 12.0f, (float)ry + 24.0f,
                                        e->description, 0.94f, 0.86f, 224, 240, 252, 0.92f, max_tx);
                }
            }
        }

        /* Scrollbar when count > visible_rows */
        if (ui->count > (size_t)ui->visible_rows) {
            int sbx = ui->list_rect.x + ui->list_rect.w + 6;
            int sby = ui->list_rect.y + 3;
            int sbh = ui->list_rect.h - 6;
            ui_draw_rrect_fill_alpha(fb, fw, fh, sbx, sby, 5, sbh, 2.5f, 255, 255, 255, 0.20f);
            int thumb_h = (int)((sbh * ui->visible_rows) / (int)ui->count);
            if (thumb_h < 22) thumb_h = 22;
            size_t max_sc = ui->count - (size_t)ui->visible_rows;
            int thumb_y = sby + (max_sc > 0u ? (int)(((sbh - thumb_h) * (int)ui->scroll) / (int)max_sc) : 0);
            ui_draw_rrect_fill_alpha(fb, fw, fh, sbx, thumb_y, 5, thumb_h, 2.5f, 255, 212, 59, 0.95f);
        }

        ui_draw_submit_btn(fb, fw, fh, ui->btn_cx, ui->btn_cy, ui->btn_r,
                           ui->focus_btn, ui->hover_btn, ui->btn_pressed);
    }

    int sy = ui->list_rect.y + ui->list_rect.h + 10;
    if (ui->status[0] != '\0') {
        int max_sw = (ui->card.x + ui->card.w - 26) - ui->list_rect.x;
        if (ui->status_is_error) {
            int pill_w = (int)ui_text_width_px(ui->status, 1.00f) + 18;
            if (pill_w > max_sw) pill_w = max_sw;
            if (pill_w < 80) pill_w = 80;
            ui_draw_rrect_fill(fb, fw, fh, ui->list_rect.x, sy, pill_w, 22, 6.0f,
                               204, 70, 70, 178, 52, 52);
            ui_draw_text_shadow(fb, fw, fh, (float)ui->list_rect.x + 9.0f, (float)sy + 7.0f,
                                ui->status, 1.00f, 0.96f, 255, 255, 255, 1.0f,
                                (float)(ui->list_rect.x + pill_w - 8));
        } else {
            ui_draw_text_shadow(fb, fw, fh, (float)ui->list_rect.x + 2.0f, (float)sy + 6.0f,
                                ui->status, 1.04f, 0.96f, 255, 242, 168, 1.0f,
                                (float)(ui->card.x + ui->card.w - 26));
        }
    } else {
        ui_draw_text_shadow(fb, fw, fh, (float)ui->list_rect.x + 2.0f, (float)sy + 6.0f,
                            "Up/Down select  Enter launch", 0.96f, 0.88f,
                            230, 242, 252, 0.85f,
                            (float)(ui->card.x + ui->card.w - 26));
    }
}
