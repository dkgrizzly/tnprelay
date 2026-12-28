/*
 * lightdm-pano-greeter — Pure C11 + Xlib LightDM greeter using the shared
 * login_ui renderer (pixel-identical to panordp/panovnc) and LightDM's binary
 * greeter IPC protocol (zero GTK/GLib/liblightdm-gobject dependencies).
 */

#define _POSIX_C_SOURCE 200809L

#include "ldm_proto.h"
#include "sessions.h"

#include "tnp/login_ui.h"
#include "tnp/ui_gfx.h"

#ifdef HAVE_LIBPNG
#include <png.h>
#endif

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

#ifdef HAVE_LIBPNG
static int save_fb_png(const char *path, const uint32_t *fb, int w, int h) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) { fclose(fp); return -1; }
    png_infop info = png_create_info_struct(png);
    if (!info) { png_destroy_write_struct(&png, NULL); fclose(fp); return -1; }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        fclose(fp);
        return -1;
    }
    png_init_io(png, fp);
    png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8,
                 PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3u);
    if (!row) { png_destroy_write_struct(&png, &info); fclose(fp); return -1; }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t p = fb[(size_t)y * (size_t)w + (size_t)x];
            row[x * 3 + 0] = (uint8_t)((p >> 16) & 0xFFu);
            row[x * 3 + 1] = (uint8_t)((p >> 8) & 0xFFu);
            row[x * 3 + 2] = (uint8_t)(p & 0xFFu);
        }
        png_write_row(png, row);
    }
    png_write_end(png, NULL);
    free(row);
    png_destroy_write_struct(&png, &info);
    fclose(fp);
    return 0;
}
#endif

static ui_rect_t session_pill_rect(const login_ui_t *ui, const ldm_session_list_t *sessions, size_t idx) {
    char label[128];
    if (sessions->count > 0u) {
        snprintf(label, sizeof(label), "Session: %s", sessions->items[idx % sessions->count].name);
    } else {
        snprintf(label, sizeof(label), "Session: default");
    }
    int pw = (int)ui_text_width_px(label, 0.96f) + 20;
    if (pw < 108) pw = 108;
    if (pw > ui->card.w - 56) pw = ui->card.w - 56;
    int px = ui->card.x + ui->card.w - 28 - pw;
    int py = ui->card.y + ui->card.h - 32;
    return (ui_rect_t){ px, py, pw, 22 };
}

static void render_greeter_fb(const login_ui_t *ui, const ldm_session_list_t *sessions,
                              size_t sess_idx, bool sess_hover, uint32_t *fb) {
    login_ui_render(ui, fb);
    if (sessions->count == 0u) return;

    char label[128];
    snprintf(label, sizeof(label), "Session: %s", sessions->items[sess_idx % sessions->count].name);
    ui_rect_t r = session_pill_rect(ui, sessions, sess_idx);
    int fw = (int)ui->disp_w;
    int fh = (int)ui->disp_h;
    ui_draw_rrect_fill_alpha(fb, fw, fh, r.x, r.y, r.w, r.h, 6.0f,
                             255, 255, 255, sess_hover ? 0.28f : 0.16f);
    ui_draw_rrect_stroke(fb, fw, fh, r.x, r.y, r.w, r.h, 6.0f, 1.0f,
                         255, 255, 255, sess_hover ? 0.80f : 0.35f);
    ui_draw_text_shadow(fb, fw, fh, (float)r.x + 10.0f, (float)r.y + 7.0f,
                        label, 0.96f, 0.90f, 255, 255, 255, 0.96f,
                        (float)(r.x + r.w - 8));
}

static bool pt_in_rect(int x, int y, ui_rect_t r) {
    return (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h);
}

static void present_fb(Display *dpy, Window win, GC gc, XImage *ximg,
                       const uint32_t *fb, int w, int h) {
    if (!dpy || !ximg) return;
    memcpy(ximg->data, fb, (size_t)w * (size_t)h * 4u);
    XPutImage(dpy, win, gc, ximg, 0, 0, 0, 0, (unsigned)w, (unsigned)h);
    XFlush(dpy);
}

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [options]\n"
        "Options:\n"
        "  --config <path>      Greeter config (default: /etc/lightdm/lightdm-pano-greeter.conf)\n"
        "  --sessions-dir <dir> Directory of .desktop sessions (default: /usr/share/xsessions)\n"
        "  --test-mode          Run standalone without LightDM IPC FDs\n"
        "  --dump-png <path>    Render a preview PNG in --test-mode and exit\n"
        "  --geometry <WxH>     Preview size for --dump-png (default: 1024x768)\n"
        "  --duration <sec>     Auto-exit after N seconds\n"
        "  --help               Show this help\n",
        prog);
}

static void handle_key_event(login_ui_t *ui, ldm_session_list_t *sessions, size_t *sess_idx,
                             XKeyEvent *kev, bool *redraw, bool *submit) {
    char buf[16];
    KeySym ks = NoSymbol;
    int n = XLookupString(kev, buf, (int)sizeof(buf) - 1, &ks, NULL);
    buf[n > 0 ? n : 0] = '\0';

    if (ks == XK_F2 && sessions->count > 1u) {
        *sess_idx = (*sess_idx + 1u) % sessions->count;
        *redraw = true;
        return;
    }
    if (ks == XK_Tab || ks == XK_ISO_Left_Tab) {
        bool back = (ks == XK_ISO_Left_Tab) || ((kev->state & ShiftMask) != 0);
        int f = (int)ui->focus + (back ? -1 : 1);
        if (f < (int)LOGIN_FOCUS_USER) f = (int)LOGIN_FOCUS_SUBMIT;
        if (f > (int)LOGIN_FOCUS_SUBMIT) f = (int)LOGIN_FOCUS_USER;
        ui->focus = (login_focus_t)f;
        ui->btn_pressed = false;
        *redraw = true;
        return;
    }
    if (ks == XK_Return || ks == XK_KP_Enter) {
        if (ui->focus == LOGIN_FOCUS_USER && ui->password[0] == '\0') {
            ui->focus = LOGIN_FOCUS_PASS;
            *redraw = true;
        } else {
            *submit = true;
        }
        return;
    }
    if (ks == XK_space && ui->focus == LOGIN_FOCUS_SUBMIT) {
        *submit = true;
        return;
    }
    if (ks == XK_BackSpace) {
        char *dst = (ui->focus == LOGIN_FOCUS_USER) ? ui->username
                    : (ui->focus == LOGIN_FOCUS_PASS ? ui->password : NULL);
        if (dst && dst[0]) {
            dst[strlen(dst) - 1u] = '\0';
            *redraw = true;
        }
        return;
    }
    if (ks == XK_Escape || (((kev->state & ControlMask) != 0) && (ks == XK_u || ks == XK_U))) {
        char *dst = (ui->focus == LOGIN_FOCUS_USER) ? ui->username
                    : (ui->focus == LOGIN_FOCUS_PASS ? ui->password : NULL);
        if (dst) {
            memset(dst, 0, sizeof(ui->username));
            *redraw = true;
        }
        return;
    }
    if ((kev->state & ControlMask) != 0) return;

    if (n == 1 && (unsigned char)buf[0] >= 0x20u && (unsigned char)buf[0] <= 0x7Eu) {
        char *dst = (ui->focus == LOGIN_FOCUS_USER) ? ui->username
                    : (ui->focus == LOGIN_FOCUS_PASS ? ui->password : NULL);
        if (dst) {
            size_t len = strlen(dst);
            if (len + 1u < 128u) {
                dst[len] = buf[0];
                dst[len + 1u] = '\0';
                *redraw = true;
            }
        }
    }
}

int main(int argc, char **argv) {
    const char *cfg_path = "/etc/lightdm/lightdm-pano-greeter.conf";
    const char *sessions_dir = "/usr/share/xsessions";
    const char *dump_png = NULL;
    const char *geom = "1024x768";
    bool test_mode = false;
    int duration_sec = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            cfg_path = argv[++i];
        } else if (strcmp(argv[i], "--sessions-dir") == 0 && i + 1 < argc) {
            sessions_dir = argv[++i];
        } else if (strcmp(argv[i], "--test-mode") == 0) {
            test_mode = true;
        } else if (strcmp(argv[i], "--dump-png") == 0 && i + 1 < argc) {
            dump_png = argv[++i];
        } else if (strcmp(argv[i], "--geometry") == 0 && i + 1 < argc) {
            geom = argv[++i];
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            duration_sec = atoi(argv[++i]);
        } else {
            fprintf(stderr, "lightdm-pano-greeter: unknown option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    ldm_greeter_cfg_t cfg;
    (void)ldm_greeter_cfg_load(&cfg, cfg_path);

    ldm_session_list_t sessions;
    ldm_sessions_init(&sessions);
    (void)ldm_sessions_scan_dir(&sessions, sessions_dir);
    size_t sess_idx = ldm_sessions_find_key(&sessions, cfg.default_session);

    char host[128] = "Login";
    (void)gethostname(host, sizeof(host) - 1u);
    host[sizeof(host) - 1u] = '\0';

    /* Headless PNG dump preview path */
    if (dump_png) {
        unsigned gw = 1024u, gh = 768u;
        (void)sscanf(geom, "%ux%u", &gw, &gh);
        if (gw < 320u || gh < 240u) { gw = 1024u; gh = 768u; }
        login_ui_t ui;
        login_ui_init(&ui, (uint16_t)gw, (uint16_t)gh, host, NULL, "alice");
        login_ui_set_position(&ui, cfg.gravity, cfg.margin_x, cfg.margin_y);
        login_ui_set_show_hostname(&ui, !cfg.no_hostname);
        if (cfg.background[0]) (void)login_ui_load_background(&ui, cfg.background);
        snprintf(ui.password, sizeof(ui.password), "preview");
        uint32_t *fb = (uint32_t *)calloc((size_t)gw * (size_t)gh, sizeof(uint32_t));
        if (!fb) return 1;
        render_greeter_fb(&ui, &sessions, sess_idx, false, fb);
#ifdef HAVE_LIBPNG
        int rc = save_fb_png(dump_png, fb, (int)gw, (int)gh);
#else
        fprintf(stderr, "lightdm-pano-greeter: built without libpng\n");
        int rc = -1;
#endif
        free(fb);
        login_ui_free(&ui);
        ldm_sessions_free(&sessions);
        return rc == 0 ? 0 : 1;
    }

    ldm_conn_t ldm;
    memset(&ldm, 0, sizeof(ldm));
    ldm.rx_fd = -1;
    ldm.tx_fd = -1;
    if (!test_mode) {
        if (ldm_connect_env(&ldm) < 0) {
            fprintf(stderr, "lightdm-pano-greeter: failed to connect to LightDM IPC\n");
            ldm_sessions_free(&sessions);
            return 1;
        }
        (void)ldm_send_connect(&ldm, "lightdm-pano-greeter", false, 1u);
    }

    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "lightdm-pano-greeter: failed to open X display\n");
        ldm_conn_close(&ldm);
        ldm_sessions_free(&sessions);
        return 1;
    }

    int scr = DefaultScreen(dpy);
    int sw = DisplayWidth(dpy, scr);
    int sh = DisplayHeight(dpy, scr);
    Window root = RootWindow(dpy, scr);

    XSetWindowAttributes attrs;
    memset(&attrs, 0, sizeof(attrs));
    attrs.background_pixel = BlackPixel(dpy, scr);
    attrs.event_mask = ExposureMask | KeyPressMask | ButtonPressMask |
                       ButtonReleaseMask | PointerMotionMask;
    Window win = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, (unsigned)sh, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWBackPixel | CWEventMask, &attrs);
    XStoreName(dpy, win, "lightdm-pano-greeter");
    XMapRaised(dpy, win);
    GC gc = XCreateGC(dpy, win, 0, NULL);

    uint32_t *fb = (uint32_t *)calloc((size_t)sw * (size_t)sh, sizeof(uint32_t));
    char *img_data = (char *)calloc((size_t)sw * (size_t)sh, 4u);
    XImage *ximg = XCreateImage(dpy, DefaultVisual(dpy, scr),
                                (unsigned)DefaultDepth(dpy, scr), ZPixmap, 0,
                                img_data, (unsigned)sw, (unsigned)sh, 32, 0);
    if (!fb || !img_data || !ximg) {
        fprintf(stderr, "lightdm-pano-greeter: out of memory allocating framebuffer\n");
        return 1;
    }

    login_ui_t ui;
    login_ui_init(&ui, (uint16_t)sw, (uint16_t)sh, host, NULL, NULL);
    login_ui_set_position(&ui, cfg.gravity, cfg.margin_x, cfg.margin_y);
    login_ui_set_show_hostname(&ui, !cfg.no_hostname);
    if (cfg.background[0]) (void)login_ui_load_background(&ui, cfg.background);

    bool sess_hover = false;
    bool authenticating = false;
    uint32_t auth_seq = 0u;
    uint64_t start_ms = monotonic_ms();
    int exit_code = 0;

    render_greeter_fb(&ui, &sessions, sess_idx, sess_hover, fb);
    present_fb(dpy, win, gc, ximg, fb, sw, sh);

    int xfd = ConnectionNumber(dpy);
    while (!g_stop) {
        if (duration_sec > 0 && (monotonic_ms() - start_ms) >= (uint64_t)duration_sec * 1000u) {
            break;
        }

        struct pollfd pfds[2];
        nfds_t nfds = 0u;
        pfds[nfds++] = (struct pollfd){ .fd = xfd, .events = POLLIN, .revents = 0 };
        int ldm_idx = -1;
        if (ldm.rx_fd >= 0) {
            ldm_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = ldm.rx_fd, .events = POLLIN, .revents = 0 };
        }
        (void)poll(pfds, nfds, 50);

        bool redraw = false;
        bool submit = false;

        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == Expose) {
                redraw = true;
            } else if (ev.type == MotionNotify) {
                ui.cursor_x = ev.xmotion.x;
                ui.cursor_y = ev.xmotion.y;
                int dx = ui.cursor_x - ui.btn_cx;
                int dy = ui.cursor_y - ui.btn_cy;
                bool hb = (dx * dx + dy * dy <= ui.btn_r * ui.btn_r);
                ui_rect_t sp = session_pill_rect(&ui, &sessions, sess_idx);
                bool hs = (sessions.count > 0u) && pt_in_rect(ui.cursor_x, ui.cursor_y, sp);
                if (hb != ui.hover_btn || hs != sess_hover) {
                    ui.hover_btn = hb;
                    sess_hover = hs;
                    redraw = true;
                }
            } else if (ev.type == ButtonPress && ev.xbutton.button == Button1) {
                int mx = ev.xbutton.x, my = ev.xbutton.y;
                int dx = mx - ui.btn_cx, dy = my - ui.btn_cy;
                ui_rect_t sp = session_pill_rect(&ui, &sessions, sess_idx);
                if (sessions.count > 1u && pt_in_rect(mx, my, sp)) {
                    sess_idx = (sess_idx + 1u) % sessions.count;
                    redraw = true;
                } else if (dx * dx + dy * dy <= ui.btn_r * ui.btn_r) {
                    ui.btn_pressed = true;
                    ui.focus = LOGIN_FOCUS_SUBMIT;
                    redraw = true;
                } else if (mx >= ui.user_box.x && mx < ui.user_box.x + ui.user_box.w &&
                           my >= ui.user_box.y && my < ui.user_box.y + ui.user_box.h) {
                    ui.focus = LOGIN_FOCUS_USER;
                    redraw = true;
                } else if (mx >= ui.pass_box.x && mx < ui.pass_box.x + ui.pass_box.w &&
                           my >= ui.pass_box.y && my < ui.pass_box.y + ui.pass_box.h) {
                    ui.focus = LOGIN_FOCUS_PASS;
                    redraw = true;
                }
            } else if (ev.type == ButtonRelease && ev.xbutton.button == Button1) {
                if (ui.btn_pressed) {
                    ui.btn_pressed = false;
                    int dx = ev.xbutton.x - ui.btn_cx;
                    int dy = ev.xbutton.y - ui.btn_cy;
                    if (dx * dx + dy * dy <= ui.btn_r * ui.btn_r) {
                        submit = true;
                    }
                    redraw = true;
                }
            } else if (ev.type == KeyPress && !authenticating) {
                handle_key_event(&ui, &sessions, &sess_idx, &ev.xkey, &redraw, &submit);
            }
        }

        if (submit && !authenticating) {
            if (test_mode) {
                login_ui_set_status(&ui, "Test mode: submitted", false);
                redraw = true;
            } else if (ui.username[0] == '\0') {
                login_ui_set_status(&ui, "Enter a username", true);
                ui.focus = LOGIN_FOCUS_USER;
                redraw = true;
            } else {
                authenticating = true;
                auth_seq++;
                login_ui_set_status(&ui, "Signing in...", false);
                render_greeter_fb(&ui, &sessions, sess_idx, sess_hover, fb);
                present_fb(dpy, win, gc, ximg, fb, sw, sh);
                (void)ldm_send_authenticate(&ldm, auth_seq, ui.username);
            }
        }

        if (ldm_idx >= 0 && (pfds[ldm_idx].revents & (POLLIN | POLLERR | POLLHUP))) {
            ldm_msg_t msg;
            if (ldm_recv_msg(&ldm, &msg) < 0) {
                break;
            }
            if (msg.id == LDM_S2G_CONNECTED || msg.id == LDM_S2G_CONNECTED_V2) {
                if (msg.default_session[0] && !cfg.default_session[0]) {
                    sess_idx = ldm_sessions_find_key(&sessions, msg.default_session);
                    redraw = true;
                }
            } else if (msg.id == LDM_S2G_PROMPT_AUTHENTICATION) {
                bool need_secret = false;
                for (uint32_t i = 0u; i < msg.n_prompts; i++) {
                    if (msg.prompts[i].style == LDM_PAM_PROMPT_ECHO_OFF) {
                        need_secret = true;
                    }
                }
                if (need_secret) {
                    const char *secrets[1] = { ui.password };
                    (void)ldm_send_continue_auth(&ldm, 1u, secrets);
                } else {
                    const char *secrets[1] = { "" };
                    (void)ldm_send_continue_auth(&ldm, 1u, secrets);
                }
            } else if (msg.id == LDM_S2G_END_AUTHENTICATION) {
                authenticating = false;
                if (msg.return_code == 0u) {
                    const char *skey = (sessions.count > 0u)
                                       ? sessions.items[sess_idx % sessions.count].key
                                       : "";
                    login_ui_zero_secrets(&ui);
                    (void)ldm_send_start_session(&ldm, skey);
                } else {
                    login_ui_clear_password(&ui);
                    login_ui_set_status(&ui, "Invalid username or password", true);
                    redraw = true;
                }
            } else if (msg.id == LDM_S2G_SESSION_RESULT) {
                if (msg.return_code == 0u) {
                    exit_code = 0;
                    break;
                }
                login_ui_clear_password(&ui);
                login_ui_set_status(&ui, "Failed to start session", true);
                redraw = true;
            } else if (msg.id == LDM_S2G_RESET) {
                authenticating = false;
                login_ui_clear_password(&ui);
                login_ui_set_status(&ui, "", false);
                redraw = true;
            }
        }

        if (redraw) {
            render_greeter_fb(&ui, &sessions, sess_idx, sess_hover, fb);
            present_fb(dpy, win, gc, ximg, fb, sw, sh);
        }
    }

    login_ui_free(&ui);
    XDestroyImage(ximg); /* frees img_data */
    free(fb);
    XFreeGC(dpy, gc);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    ldm_conn_close(&ldm);
    ldm_sessions_free(&sessions);
    return exit_code;
}
