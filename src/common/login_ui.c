#include "tnp/login_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool login_parse_gravity(const char *s, login_gravity_t *out) {
    return ui_parse_gravity(s, out);
}

bool login_parse_margin(const char *s, int *mx, int *my) {
    return ui_parse_margin(s, mx, my);
}

bool login_parse_duration_sec(const char *s, uint32_t *sec_out) {
    return ui_parse_duration_sec(s, sec_out);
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

int login_ui_load_background(login_ui_t *ui, const char *path) {
    if (!ui || !path || !*path || ui->disp_w == 0u || ui->disp_h == 0u) {
        return -1;
    }
    uint32_t *nb = ui_load_bg_cover(path, ui->disp_w, ui->disp_h);
    if (!nb) {
        return -1;
    }
    free(ui->bg_fb);
    ui->bg_fb = nb;
    ui->dirty = true;
    return 0;
}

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

    int cx = 0, cy = 0;
    ui_place_rect(dw, dh, cw, ch, ui->gravity, ui->margin_x, ui->margin_y, &cx, &cy);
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
        snprintf(ui->host_label, sizeof(ui->host_label), "Login");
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
        uint8_t leds = ui_kbd_update(&ui->kbd, ev->code, down, &leds_changed);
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

        char ch = ui_evdev_to_ascii(ev->code, &ui->kbd);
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

static void draw_input_field(uint32_t *fb, int fb_w, int fb_h,
                             const login_rect_t *box, const char *label,
                             const char *value, bool is_password, bool focused) {
    ui_draw_text_shadow(fb, fb_w, fb_h, (float)box->x + 2.0f, (float)box->y - 23.0f,
                        label, 1.16f, 1.08f, 255, 255, 255, 0.98f, (float)(box->x + box->w));

    ui_draw_rrect_fill(fb, fb_w, fb_h, box->x, box->y, box->w, box->h, 6.0f,
                       255, 255, 255, 245, 249, 252);
    if (focused) {
        ui_draw_rrect_stroke(fb, fb_w, fb_h, box->x - 1, box->y - 1, box->w + 2, box->h + 2,
                             7.0f, 2.2f, 255, 212, 59, 1.0f);
    } else {
        ui_draw_rrect_stroke(fb, fb_w, fb_h, box->x, box->y, box->w, box->h,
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
            ui_draw_circle_fill(fb, fb_w, fb_h, px, mid_y, 2.6f, 22, 36, 48, 1.0f);
            px += step;
        }
        if (focused) {
            float caret_x = (show == 0u) ? (float)text_x : (px - 2.5f);
            ui_draw_segment_aa(fb, fb_w, fb_h, caret_x, (float)box->y + 7.5f,
                               caret_x, (float)box->y + (float)box->h - 7.5f,
                               1.3f, 22, 36, 48, 0.85f);
        }
    } else {
        const float scale = 1.32f;
        const float stroke = 1.16f;
        const char *vis = value;
        while (*vis && (float)text_x + ui_text_width_px(vis, scale) > (float)text_max_x) {
            vis++;
        }
        ui_draw_text(fb, fb_w, fb_h, (float)text_x, (float)box->y + 10.5f,
                     vis, scale, stroke, 22, 36, 48, 1.0f, (float)text_max_x + 4.0f);
        if (focused) {
            float caret_x = (float)text_x + ui_text_width_px(vis, scale) + 2.0f;
            if (caret_x > (float)text_max_x) caret_x = (float)text_max_x;
            ui_draw_segment_aa(fb, fb_w, fb_h, caret_x, (float)box->y + 7.5f,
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

    if (ui->bg_fb) {
        memcpy(fb, ui->bg_fb, npx * sizeof(uint32_t));
    } else {
        memset(fb, 0, npx * sizeof(uint32_t));
    }

    ui_draw_card(fb, fw, fh, ui->card.x, ui->card.y, ui->card.w, ui->card.h);

    if (ui->show_hostname) {
        ui_draw_text_shadow(fb, fw, fh, (float)ui->card.x + 28.0f, (float)ui->card.y + 18.0f,
                            ui->host_label, 1.64f, 1.40f, 255, 255, 255, 1.0f,
                            (float)(ui->card.x + ui->card.w - 28));
        ui_draw_segment_aa(fb, fw, fh,
                           (float)ui->card.x + 28.0f, (float)ui->card.y + 40.0f,
                           (float)(ui->card.x + ui->card.w - 28), (float)ui->card.y + 40.0f,
                           1.0f, 255, 255, 255, 0.28f);
    }

    if (ui->show_username) {
        draw_input_field(fb, fw, fh, &ui->user_box, "Username",
                         ui->username, false, ui->focus == LOGIN_FOCUS_USER);
    }
    draw_input_field(fb, fw, fh, &ui->pass_box, "Password",
                     ui->password, true, ui->focus == LOGIN_FOCUS_PASS);

    if (ui->status[0] != '\0') {
        int sy = ui->pass_box.y + ui->pass_box.h + 13;
        int max_sw = (ui->card.x + ui->card.w - 28) - ui->pass_box.x;
        if (ui->status_is_error) {
            int pill_w = (int)ui_text_width_px(ui->status, 1.00f) + 18;
            if (pill_w > max_sw) pill_w = max_sw;
            if (pill_w < 80) pill_w = 80;
            ui_draw_rrect_fill(fb, fw, fh, ui->pass_box.x, sy, pill_w, 22, 6.0f,
                               204, 70, 70, 178, 52, 52);
            ui_draw_text_shadow(fb, fw, fh, (float)ui->pass_box.x + 9.0f, (float)sy + 7.0f,
                                ui->status, 1.00f, 0.96f, 255, 255, 255, 1.0f,
                                (float)(ui->pass_box.x + pill_w - 8));
        } else {
            ui_draw_text_shadow(fb, fw, fh, (float)ui->pass_box.x + 2.0f, (float)sy + 6.0f,
                                ui->status, 1.08f, 1.00f, 255, 242, 168, 1.0f,
                                (float)(ui->card.x + ui->card.w - 28));
        }
    }

    ui_draw_submit_btn(fb, fw, fh, ui->btn_cx, ui->btn_cy, ui->btn_r,
                       ui->focus == LOGIN_FOCUS_SUBMIT, ui->hover_btn, ui->btn_pressed);
}

void login_ui_build_cursor_argb32(uint32_t dst[32u * 32u]) {
    ui_build_cursor_argb32(dst);
}
