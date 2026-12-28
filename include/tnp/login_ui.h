#ifndef TNP_LOGIN_UI_H
#define TNP_LOGIN_UI_H

#include "tnp/input_ipc.h"
#include "tnp/ui_gfx.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef ui_kbd_state_t login_kbd_state_t;
typedef ui_gravity_t   login_gravity_t;
typedef ui_rect_t      login_rect_t;

#define LOGIN_GRAV_C  UI_GRAV_C
#define LOGIN_GRAV_NW UI_GRAV_NW
#define LOGIN_GRAV_N  UI_GRAV_N
#define LOGIN_GRAV_NE UI_GRAV_NE
#define LOGIN_GRAV_E  UI_GRAV_E
#define LOGIN_GRAV_SE UI_GRAV_SE
#define LOGIN_GRAV_S  UI_GRAV_S
#define LOGIN_GRAV_SW UI_GRAV_SW
#define LOGIN_GRAV_W  UI_GRAV_W

typedef enum {
    LOGIN_FOCUS_USER   = 0,
    LOGIN_FOCUS_PASS   = 1,
    LOGIN_FOCUS_SUBMIT = 2,
} login_focus_t;

typedef enum {
    LOGIN_ACT_NONE   = 0,
    LOGIN_ACT_REDRAW = 1,
    LOGIN_ACT_SUBMIT = 2,
} login_action_t;

typedef struct {
    uint16_t          disp_w;
    uint16_t          disp_h;

    char              host_label[128];
    char              username[128]; /* accepts DOMAIN\user */
    char              password[128];
    char              status[160];
    bool              status_is_error;

    login_gravity_t   gravity;
    int               margin_x;
    int               margin_y;
    bool              show_hostname;
    bool              show_username;

    login_focus_t     focus;
    bool              hover_btn;
    bool              btn_pressed;
    bool              dirty;

    int               cursor_x;
    int               cursor_y;

    login_rect_t      card;
    login_rect_t      user_box;
    login_rect_t      pass_box;
    int               btn_cx;
    int               btn_cy;
    int               btn_r;

    uint32_t         *bg_fb; /* optional disp_w * disp_h XRGB8888 background */
    login_kbd_state_t kbd;
} login_ui_t;

/* Parse gravity string: nw, n, ne, e, se, s, sw, w, c (case-insensitive). */
bool login_parse_gravity(const char *s, login_gravity_t *out);

/* Parse margin string: "N" -> (N, N) or "X,Y" -> (X, Y) (non-negative ints). */
bool login_parse_margin(const char *s, int *mx, int *my);

/* Parse timeout string: "<n>", "<n>s", or "<n>m". */
bool login_parse_duration_sec(const char *s, uint32_t *sec_out);

/* Split "DOMAIN\\user" into domain + user; plain "user" yields domain="". */
void login_ui_split_user(const char *raw, char *domain_out, size_t dcap,
                         char *user_out, size_t ucap);

/* Initialize login dialog on disp_w x disp_h (centered by default). */
void login_ui_init(login_ui_t *ui, uint16_t disp_w, uint16_t disp_h,
                   const char *host_label,
                   const char *init_domain, const char *init_user);

/* Set gravity and edge margins (px) and recompute window layout. */
void login_ui_set_position(login_ui_t *ui, login_gravity_t gravity,
                           int margin_x, int margin_y);

/* Toggle display of the hostname / IP header inside the login window. */
void login_ui_set_show_hostname(login_ui_t *ui, bool show);

/* Toggle display of the Username field (false = compact Password-only mode). */
void login_ui_set_show_username(login_ui_t *ui, bool show);

/* Load a .png or .jpg background image scaled (aspect-preserving cover crop)
 * into ui->bg_fb. Returns 0 on success, -1 on error (keeps solid black fallback). */
int login_ui_load_background(login_ui_t *ui, const char *path);

/* Update status/error line inside the dialog window. */
void login_ui_set_status(login_ui_t *ui, const char *msg, bool is_error);

/* Securely clear password and move focus to password (or username if empty). */
void login_ui_clear_password(login_ui_t *ui);

/* Zero sensitive password buffer before exit. */
void login_ui_zero_secrets(login_ui_t *ui);

/* Zero secrets and free any loaded background buffer. */
void login_ui_free(login_ui_t *ui);

/* Process a single USB HID event; updates keyboard LED mask if requested. */
login_action_t login_ui_handle_input(login_ui_t *ui, const pano_input_ev_t *ev,
                                     bool *leds_changed_out, uint8_t *leds_out);

/* Render full XRGB8888 (0x00RRGGBB little-endian) framebuffer. */
void login_ui_render(const login_ui_t *ui, uint32_t *fb);

/* Return padded bounding rect around the card (for clean partial VDC flushes). */
void login_ui_card_bounds(const login_ui_t *ui, uint16_t *x, uint16_t *y,
                          uint16_t *w, uint16_t *h);

/* Build a crisp 32x32 ARGB32 (0xAARRGGBB) arrow pointer for the G1 EP5 HW cursor. */
void login_ui_build_cursor_argb32(uint32_t dst[32u * 32u]);

#endif /* TNP_LOGIN_UI_H */
