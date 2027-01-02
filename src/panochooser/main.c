/*
 * panochooser — On-screen session/host chooser for stock Pano Logic G1 clients.
 *
 * Shares the rounded sky-blue UI style of panordp/panovnc, launches selected
 * relay commands via direct execv() (no shell), and implements a two-stage
 * idle pipeline: --saver-after launches panosaver, and --blank-after puts
 * the monitor to sleep (VGA_CTRL=0) until USB HID input or button press.
 */

#define _POSIX_C_SOURCE 200809L

#include "chooser_ui.h"
#include "config.h"

#include "../panod/argv.h"
#include "tnp/protocol.h"
#include "tnp/session.h"
#include "tnp/usb.h"
#include "tnp/video.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_reload = 0;

static void on_signal(int sig) {
    if (sig == SIGHUP) {
        g_reload = 1;
    } else {
        g_stop = 1;
    }
}

static void sleep_ms(uint32_t ms) {
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)(ms % 1000u) * 1000000L,
    };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR && !g_stop && !g_reload) {
    }
}

typedef struct {
    const char  *pano_ip;
    uint16_t     tnp_port;
    const char  *mac;
    const char  *config_path;
    const char  *geometry;
    const char  *title;
    ui_gravity_t gravity;
    int          margin_x;
    int          margin_y;
    bool         cli_gravity;
    bool         cli_margin;
    const char  *background;
    bool         no_title;
    bool         cli_no_title;
    uint32_t     blank_after_sec;
    uint32_t     saver_after_sec;
    bool         cli_blank_after;
    bool         cli_saver_after;
    const char  *saver_cmd;
    bool         no_hw_cursor;
    int          duration_sec;
    bool         verbose;
} cli_opts_t;

typedef struct {
    cli_opts_t         opts;
    chooser_cfg_t      cfg;
    chooser_entry_t   *cli_entries;
    size_t             cli_count;
    size_t             cli_cap;

    tnp_session_t      tnp;
    bool               tnp_open;
    tnp_usb_t          usb;
    bool               usb_active;
    bool               hw_cursor_active;
    bool               irq_exit;
    bool               blanked;

    uint32_t           board_id;
    uint32_t           fpga_rev;
    char               mac_str[18];
    char               serial_str[32];

    uint16_t           disp_w;
    uint16_t           disp_h;
    tnp_video_timing_t timing;
    uint32_t          *disp_fb;
    bool               ddr_done;

    uint64_t           vdc_flushes;
    uint64_t           vdc_errors;
} app_t;

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [options]\n"
        "Options:\n"
        "  --ip <addr>              Pano Logic G1 IP (default: $PANO_IP)\n"
        "  --tnp-port <port>        Pano TNP UDP port (default: $PANO_TNP_PORT or 8321)\n"
        "  --mac <mac>              Unit MAC (informational / %%m placeholder)\n"
        "  --config <path>          INI chooser config file (e.g. /etc/panologic/chooser.conf)\n"
        "  --entry <L[|D]=cmd>      Add session entry (repeatable)\n"
        "  --title <text>           Window header title (default: Select Session)\n"
        "  --geometry <WxH>         Force display mode (default: EDID or 1024x768)\n"
        "  --menu-gravity <g>       Window position: nw|n|ne|e|se|s|sw|w|c (default: c)\n"
        "  --menu-margin <N|X,Y>    Window edge margin in pixels (default: 32,32)\n"
        "  --menu-background <f>    Optional .png or .jpg background image\n"
        "  --no-title               Hide header title and divider line\n"
        "  --saver-after <n>[s|m]   Launch panosaver after idle time\n"
        "  --blank-after <n>[s|m]   Sleep monitor (VGA_CTRL=0) after idle time\n"
        "  --saver-cmd <cmd>        Custom screensaver command override\n"
        "  --no-hw-cursor           Disable G1 EP5 hardware cursor\n"
        "  --duration <sec>         Exit cleanly after N seconds (testing)\n"
        "  --verbose                Log lifecycle details\n"
        "  --help                   Show this help\n",
        prog);
}

static bool parse_geom(const char *s, uint16_t *w, uint16_t *h) {
    unsigned uw = 0, uh = 0;
    char tr = '\0';
    if (!s || sscanf(s, "%ux%u%c", &uw, &uh, &tr) != 2) return false;
    if (uw < 640u || uw > 1920u || uh < 480u || uh > 1080u) return false;
    *w = (uint16_t)uw;
    *h = (uint16_t)uh;
    return true;
}

static void on_tnp_irq(uint32_t mask, void *ctx) {
    app_t *app = (app_t *)ctx;
    if (mask & TNP_IRQ_BUTTON) {
        app->irq_exit = true;
    }
}

static bool detect_panosaver_bin(const char *argv0, char *out, size_t out_cap) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            if (strlen(exe) + 12u < PATH_MAX) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof(cand), "%s/panosaver", exe);
                if (access(cand, X_OK) == 0) {
                    snprintf(out, out_cap, "%s", cand);
                    return true;
                }
            }
        }
    }
    if (argv0) {
        const char *slash = strrchr(argv0, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - argv0);
            if (dlen > 0u && dlen + 20u < PATH_MAX) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof(cand), "%.*s/panosaver", (int)dlen, argv0);
                if (access(cand, X_OK) == 0) {
                    snprintf(out, out_cap, "%s", cand);
                    return true;
                }
            }
        }
    }
    if (access("/usr/local/bin/panosaver", X_OK) == 0) {
        snprintf(out, out_cap, "/usr/local/bin/panosaver");
        return true;
    }
    out[0] = '\0';
    return false;
}

static void close_g1(app_t *app, bool disable_vga) {
    if (app->usb_active) {
        tnp_usb_shutdown(&app->usb);
        app->usb_active = false;
    }
    if (app->tnp_open) {
        if (app->hw_cursor_active) {
            (void)tnp_cursor_hide(&app->tnp, 300);
        }
        if (disable_vga) {
            (void)tnp_session_mem_write(&app->tnp, TNP_MEM_VGA_CTRL, 0u, 300);
        }
        tnp_session_close(&app->tnp);
        app->tnp_open = false;
    }
}

static int connect_g1(app_t *app) {
    if (app->tnp_open) return 0;

    tnp_session_init(&app->tnp);
    if (tnp_session_connect(&app->tnp, app->opts.pano_ip, app->opts.tnp_port, 3000) < 0) {
        fprintf(stderr, "panochooser: TNP connect to %s:%u failed: %s\n",
                app->opts.pano_ip, (unsigned)app->opts.tnp_port, strerror(errno));
        return -1;
    }
    app->tnp_open = true;

    if (tnp_session_cfg_read(&app->tnp, TNP_CFG_BOARD_ID, &app->board_id, 1500) < 0 ||
        tnp_session_cfg_read(&app->tnp, TNP_CFG_FPGA_REV, &app->fpga_rev, 1500) < 0) {
        fprintf(stderr, "panochooser: failed reading G1 identity\n");
        close_g1(app, false);
        return -1;
    }
    if (app->board_id != TNP_BOARD_G1 && !tnp_board_is_g2(app->board_id)) {
        fprintf(stderr, "panochooser: board 0x%08x (%s) not supported\n",
                (unsigned)app->board_id, tnp_board_name(app->board_id));
        close_g1(app, false);
        return -1;
    }
    bool is_g2 = tnp_board_is_g2(app->board_id);

    if (!app->mac_str[0]) {
        if (app->opts.mac && *app->opts.mac) {
            snprintf(app->mac_str, sizeof(app->mac_str), "%s", app->opts.mac);
        } else {
            uint32_t mhi = 0, mlo = 0;
            if (tnp_session_cfg_read(&app->tnp, TNP_CFG_MAC_HI, &mhi, 500) == 0 &&
                tnp_session_cfg_read(&app->tnp, TNP_CFG_MAC_LO, &mlo, 500) == 0) {
                snprintf(app->mac_str, sizeof(app->mac_str), "%02x:%02x:%02x:%02x:%02x:%02x",
                         (unsigned)((mhi >> 8) & 0xFFu), (unsigned)(mhi & 0xFFu),
                         (unsigned)((mlo >> 24) & 0xFFu), (unsigned)((mlo >> 16) & 0xFFu),
                         (unsigned)((mlo >> 8) & 0xFFu), (unsigned)(mlo & 0xFFu));
            }
        }
    }

    if (!app->ddr_done) {
        bool have_timing = false;
        if (app->opts.geometry) {
            uint16_t gw = 0, gh = 0;
            if (!parse_geom(app->opts.geometry, &gw, &gh) ||
                !tnp_video_preset_timing(gw, gh, &app->timing)) {
                fprintf(stderr, "panochooser: invalid --geometry '%s'\n", app->opts.geometry);
                close_g1(app, false);
                return -1;
            }
            have_timing = true;
        } else {
            uint8_t edid[128];
            if (tnp_edid_read(&app->tnp, edid, 1500) == 0 &&
                tnp_edid_validate(edid) &&
                tnp_edid_parse_preferred(edid, &app->timing) &&
                app->timing.hactive >= 640u && app->timing.vactive >= 480u) {
                have_timing = true;
                if (is_g2) {
                    (void)tnp_video_clamp_timing(&app->timing);
                }
            }
        }
        if (!have_timing) {
            (void)tnp_video_preset_timing(1024u, 768u, &app->timing);
        }
        if (tnp_ddr_init(&app->tnp, 3000) < 0 ||
            tnp_video_init(&app->tnp, &app->timing, 3000) < 0) {
            fprintf(stderr, "panochooser: DDR/video init failed\n");
            close_g1(app, false);
            return -1;
        }
        app->disp_w = app->timing.hactive;
        app->disp_h = app->timing.vactive;
        free(app->disp_fb);
        app->disp_fb = (uint32_t *)calloc((size_t)app->disp_w * (size_t)app->disp_h, sizeof(uint32_t));
        app->ddr_done = true;
    } else {
        /* Re-arm video after returning from a child relay or screensaver */
        if (tnp_video_init(&app->tnp, &app->timing, 3000) < 0) {
            fprintf(stderr, "panochooser: video re-init failed\n");
            close_g1(app, false);
            return -1;
        }
    }

    tnp_session_set_irq_cb(&app->tnp, on_tnp_irq, app);
    (void)tnp_led_set_blue(&app->tnp, TNP_LED_STATE_CONNECTED, 500);
    if (is_g2) {
        app->opts.no_hw_cursor = true;
    }
    app->hw_cursor_active = !app->opts.no_hw_cursor;
    app->irq_exit = false;

    if (app->board_id == TNP_BOARD_G1) {
        if (tnp_usb_init_g1(&app->usb, &app->tnp, 1500) == 0) {
            app->usb_active = true;
        } else {
            fprintf(stderr, "panochooser: warning: USB init failed (%s)\n", strerror(errno));
        }
    } else {
        fprintf(stderr, "panochooser: G2 USB HID (EP7) not yet implemented; continuing without USB\n");
    }

    if (app->opts.verbose) {
        fprintf(stderr, "panochooser: G1 connected (%ux%u, mac=%s, usb=%d)\n",
                (unsigned)app->disp_w, (unsigned)app->disp_h,
                app->mac_str[0] ? app->mac_str : "unknown",
                app->usb_active ? 1 : 0);
    }
    return 0;
}

static int reconnect_g1(app_t *app) {
    for (int attempt = 0; attempt < 10 && !g_stop; attempt++) {
        if (connect_g1(app) == 0) {
            return 0;
        }
        sleep_ms(250u);
    }
    return -1;
}

static void render_and_flush(app_t *app, const chooser_ui_t *ui, bool full) {
    if (!app->tnp_open || !app->disp_fb) return;
    chooser_ui_render(ui, app->disp_fb);
    int rc = 0;
    if (full) {
        if (!ui->bg_fb) {
            uint8_t cmd[12];
            int n = tnp_vdc_fill_rect(cmd, sizeof(cmd), 0, 0, app->disp_w, app->disp_h, 0, 0, 0);
            if (n > 0) (void)tnp_session_ep_send(&app->tnp, TNP_EP_VIDEO, cmd, (size_t)n, 1000);
            uint16_t bx = 0, by = 0, bw = 0, bh = 0;
            chooser_ui_card_bounds(ui, &bx, &by, &bw, &bh);
            rc = tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb, app->disp_w,
                                          app->disp_w, app->disp_h, bx, by, bw, bh, 2000);
        } else {
            rc = tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb, app->disp_w,
                                          app->disp_w, app->disp_h, 0, 0,
                                          app->disp_w, app->disp_h, 4000);
        }
    } else {
        uint16_t bx = 0, by = 0, bw = 0, bh = 0;
        chooser_ui_card_bounds(ui, &bx, &by, &bw, &bh);
        rc = tnp_vdc_send_rect_xrgb32(&app->tnp, app->disp_fb, app->disp_w,
                                      app->disp_w, app->disp_h, bx, by, bw, bh, 1500);
    }
    if (rc < 0) app->vdc_errors++;
    else app->vdc_flushes++;
}

static void show_cursor(app_t *app, const chooser_ui_t *ui) {
    if (!app->hw_cursor_active || !app->tnp_open) return;
    uint32_t cur[32u * 32u];
    ui_build_cursor_argb32(cur);
    (void)tnp_cursor_set_argb32(&app->tnp, cur, 32u, 32u, 0, 0, 500);
    (void)tnp_cursor_move(&app->tnp, ui->cursor_x, ui->cursor_y, 0, 0, 500);
}

static void build_unit_info(const app_t *app, pano_unit_info_t *info,
                            char geom_buf[32]) {
    if (app->opts.geometry && app->opts.geometry[0]) {
        snprintf(geom_buf, 32, "%s", app->opts.geometry);
    } else if (app->disp_w > 0u && app->disp_h > 0u) {
        snprintf(geom_buf, 32, "%ux%u", (unsigned)app->disp_w, (unsigned)app->disp_h);
    } else {
        geom_buf[0] = '\0';
    }
    info->ip = app->opts.pano_ip;
    info->mac = app->mac_str[0] ? app->mac_str : "00:00:00:00:00:00";
    info->board_id = app->board_id;
    info->board_name = tnp_board_name(app->board_id);
    info->fpga_rev = app->fpga_rev;
    info->serial = app->serial_str[0] ? app->serial_str : "unknown";
    info->geometry = geom_buf[0] ? geom_buf : NULL;
    info->tnp_port = app->opts.tnp_port;
}

static void set_child_env(const app_t *app) {
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%u", (unsigned)app->opts.tnp_port);
    setenv("PANO_IP", app->opts.pano_ip, 1);
    setenv("PANO_TNP_PORT", port_s, 1);
    if (app->mac_str[0]) setenv("PANO_MAC", app->mac_str, 1);
}

static pid_t spawn_cmd(const app_t *app, const char *cmdline) {
    pano_unit_info_t info;
    char geom_buf[32];
    build_unit_info(app, &info, geom_buf);
    char **argv = NULL;
    char err[256];
    if (argv_build(cmdline, &info, &argv, err, sizeof(err)) < 0) {
        fprintf(stderr, "panochooser: invalid command '%s': %s\n", cmdline, err);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "panochooser: fork failed: %s\n", strerror(errno));
        argv_free(argv);
        return -1;
    }
    if (pid == 0) {
        set_child_env(app);
        execv(argv[0], argv);
        execvp(argv[0], argv);
        fprintf(stderr, "panochooser: exec '%s' failed: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    argv_free(argv);
    return pid;
}

static void kill_child_wait(pid_t pid) {
    if (pid <= 0) return;
    (void)kill(pid, SIGTERM);
    uint64_t deadline = tnp_monotonic_ms() + 3000u;
    int st = 0;
    while (tnp_monotonic_ms() < deadline) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid || r < 0) return;
        sleep_ms(25u);
    }
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &st, 0);
}

typedef struct {
    app_t           *app;
    chooser_ui_t    *ui;
    chooser_action_t action;
    bool             got_input;
} chooser_cb_ctx_t;

static void on_chooser_usb_input(const pano_input_ev_t *ev, void *ctx) {
    chooser_cb_ctx_t *cc = (chooser_cb_ctx_t *)ctx;
    cc->got_input = true;
    if (cc->app->blanked) {
        return; /* consume wake event */
    }
    bool leds_changed = false;
    uint8_t leds = 0u;
    chooser_action_t act = chooser_ui_handle_input(cc->ui, ev, tnp_monotonic_ms(),
                                                   &leds_changed, &leds);
    if (ev->type == PANO_EV_REL_MOTION && cc->app->hw_cursor_active && cc->app->tnp_open) {
        (void)tnp_cursor_move(&cc->app->tnp, cc->ui->cursor_x, cc->ui->cursor_y, 0, 0, 200);
    }
    if (leds_changed && cc->app->usb_active) {
        (void)tnp_usb_set_kbd_leds(&cc->app->usb, leds, 200);
    }
    if (act == CHOOSER_ACT_LAUNCH) {
        cc->action = CHOOSER_ACT_LAUNCH;
    } else if (act == CHOOSER_ACT_REDRAW && cc->action == CHOOSER_ACT_NONE) {
        cc->action = CHOOSER_ACT_REDRAW;
    }
}

static void reload_config(app_t *app, chooser_ui_t *ui) {
    if (!app->opts.config_path) return;
    chooser_cfg_t fresh;
    char err[256];
    if (chooser_cfg_load(&fresh, app->opts.config_path, err, sizeof(err)) < 0) {
        fprintf(stderr, "panochooser: config reload failed: %s\n", err);
        chooser_ui_set_status_timed(ui, "Config reload failed", true,
                                    tnp_monotonic_ms(), CHOOSER_STATUS_TIMEOUT_MS);
        return;
    }
    for (size_t i = 0u; i < app->cli_count; i++) {
        (void)chooser_cfg_add_entry(&fresh, app->cli_entries[i].label,
                                    app->cli_entries[i].description,
                                    app->cli_entries[i].command);
    }
    chooser_cfg_free(&app->cfg);
    app->cfg = fresh;
    chooser_ui_set_entries(ui, app->cfg.entries, app->cfg.count);
    chooser_ui_set_status_timed(ui, "Config reloaded", false,
                                tnp_monotonic_ms(), CHOOSER_STATUS_TIMEOUT_MS);
}

static void run_monitor_sleep(app_t *app, chooser_ui_t *ui, uint64_t start_ms) {
    if (!app->tnp_open) {
        if (connect_g1(app) < 0) return;
    }
    app->blanked = true;
    app->irq_exit = false;
    if (app->hw_cursor_active) (void)tnp_cursor_hide(&app->tnp, 300);
    (void)tnp_session_mem_write(&app->tnp, TNP_MEM_VGA_CTRL, 0u, 500);
    if (app->opts.verbose) {
        fprintf(stderr, "panochooser: monitor blanked (VGA_CTRL=0)\n");
    }

    while (!g_stop) {
        if (app->opts.duration_sec > 0 &&
            (tnp_monotonic_ms() - start_ms) >= (uint64_t)app->opts.duration_sec * 1000u) {
            break;
        }
        if (tnp_session_poll(&app->tnp, 0) < 0) {
            app->irq_exit = true;
            g_stop = 1;
            break;
        }
        chooser_cb_ctx_t cc = { .app = app, .ui = ui, .action = CHOOSER_ACT_NONE, .got_input = false };
        if (app->usb_active) {
            (void)tnp_usb_poll_hid(&app->usb, on_chooser_usb_input, &cc, 200);
        }
        if (cc.got_input || app->irq_exit) {
            app->irq_exit = false;
            if (app->opts.verbose) {
                fprintf(stderr, "panochooser: waking monitor (VGA_CTRL=1)\n");
            }
            (void)tnp_session_mem_write(&app->tnp, TNP_MEM_VGA_CTRL, 1u, 500);
            app->blanked = false;
            (void)chooser_ui_tick(ui, tnp_monotonic_ms());
            render_and_flush(app, ui, true);
            show_cursor(app, ui);
            return;
        }
        sleep_ms(20u);
    }
}

int main(int argc, char **argv) {
    app_t app;
    memset(&app, 0, sizeof(app));
    chooser_cfg_init(&app.cfg);
    app.opts.pano_ip = getenv("PANO_IP");
    const char *env_tp = getenv("PANO_TNP_PORT");
    app.opts.tnp_port = (env_tp && *env_tp) ? (uint16_t)atoi(env_tp) : TNP_STREAM_PORT;
    app.opts.mac = getenv("PANO_MAC");
    app.opts.gravity = UI_GRAV_C;
    app.opts.margin_x = 32;
    app.opts.margin_y = 32;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--ip") == 0 && i + 1 < argc) {
            app.opts.pano_ip = argv[++i];
        } else if (strcmp(argv[i], "--tnp-port") == 0 && i + 1 < argc) {
            app.opts.tnp_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--mac") == 0 && i + 1 < argc) {
            app.opts.mac = argv[++i];
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            app.opts.config_path = argv[++i];
        } else if (strcmp(argv[i], "--entry") == 0 && i + 1 < argc) {
            chooser_cfg_t tmp;
            chooser_cfg_init(&tmp);
            char err[256];
            if (chooser_cfg_add_cli_entry(&tmp, argv[++i], err, sizeof(err)) < 0) {
                fprintf(stderr, "panochooser: %s\n", err);
                chooser_cfg_free(&tmp);
                return 2;
            }
            if (app.cli_count == app.cli_cap) {
                size_t ncap = app.cli_cap ? app.cli_cap * 2u : 8u;
                chooser_entry_t *ne = (chooser_entry_t *)realloc(app.cli_entries, ncap * sizeof(*ne));
                if (!ne) {
                    chooser_cfg_free(&tmp);
                    return 1;
                }
                app.cli_entries = ne;
                app.cli_cap = ncap;
            }
            app.cli_entries[app.cli_count++] = tmp.entries[0];
            chooser_cfg_free(&tmp);
        } else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
            app.opts.title = argv[++i];
        } else if (strcmp(argv[i], "--geometry") == 0 && i + 1 < argc) {
            app.opts.geometry = argv[++i];
        } else if (strcmp(argv[i], "--menu-gravity") == 0 && i + 1 < argc) {
            if (!ui_parse_gravity(argv[++i], &app.opts.gravity)) {
                fprintf(stderr, "panochooser: invalid --menu-gravity\n");
                return 2;
            }
            app.opts.cli_gravity = true;
        } else if (strcmp(argv[i], "--menu-margin") == 0 && i + 1 < argc) {
            if (!ui_parse_margin(argv[++i], &app.opts.margin_x, &app.opts.margin_y)) {
                fprintf(stderr, "panochooser: invalid --menu-margin\n");
                return 2;
            }
            app.opts.cli_margin = true;
        } else if (strcmp(argv[i], "--menu-background") == 0 && i + 1 < argc) {
            app.opts.background = argv[++i];
        } else if (strcmp(argv[i], "--no-title") == 0) {
            app.opts.no_title = true;
            app.opts.cli_no_title = true;
        } else if (strcmp(argv[i], "--saver-after") == 0 && i + 1 < argc) {
            if (!ui_parse_duration_sec(argv[++i], &app.opts.saver_after_sec)) {
                fprintf(stderr, "panochooser: invalid --saver-after (use <n>, <n>s, or <n>m)\n");
                return 2;
            }
            app.opts.cli_saver_after = true;
        } else if (strcmp(argv[i], "--blank-after") == 0 && i + 1 < argc) {
            if (!ui_parse_duration_sec(argv[++i], &app.opts.blank_after_sec)) {
                fprintf(stderr, "panochooser: invalid --blank-after (use <n>, <n>s, or <n>m)\n");
                return 2;
            }
            app.opts.cli_blank_after = true;
        } else if (strcmp(argv[i], "--saver-cmd") == 0 && i + 1 < argc) {
            app.opts.saver_cmd = argv[++i];
        } else if (strcmp(argv[i], "--no-hw-cursor") == 0) {
            app.opts.no_hw_cursor = true;
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            app.opts.duration_sec = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--verbose") == 0 || strcmp(argv[i], "-v") == 0) {
            app.opts.verbose = true;
        } else {
            fprintf(stderr, "panochooser: unknown option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    if (!app.opts.pano_ip || !*app.opts.pano_ip) {
        fprintf(stderr, "panochooser: --ip (or $PANO_IP) is required\n");
        return 2;
    }

    if (app.opts.config_path) {
        char err[256];
        if (chooser_cfg_load(&app.cfg, app.opts.config_path, err, sizeof(err)) < 0) {
            fprintf(stderr, "panochooser: %s\n", err);
            free(app.cli_entries);
            return 1;
        }
    }
    for (size_t i = 0u; i < app.cli_count; i++) {
        (void)chooser_cfg_add_entry(&app.cfg, app.cli_entries[i].label,
                                    app.cli_entries[i].description,
                                    app.cli_entries[i].command);
    }

    /* Merge config defaults with CLI overrides */
    const char *eff_title = app.opts.title ? app.opts.title : app.cfg.title;
    ui_gravity_t eff_grav = app.opts.cli_gravity ? app.opts.gravity
                            : (app.cfg.has_gravity ? app.cfg.gravity : UI_GRAV_C);
    int eff_mx = app.opts.cli_margin ? app.opts.margin_x
                 : (app.cfg.has_margin ? app.cfg.margin_x : 32);
    int eff_my = app.opts.cli_margin ? app.opts.margin_y
                 : (app.cfg.has_margin ? app.cfg.margin_y : 32);
    const char *eff_bg = app.opts.background ? app.opts.background
                         : (app.cfg.background[0] ? app.cfg.background : NULL);
    bool eff_no_hdr = app.opts.cli_no_title ? app.opts.no_title
                      : (app.cfg.has_no_title ? app.cfg.no_title : false);
    uint32_t eff_saver = app.opts.cli_saver_after ? app.opts.saver_after_sec
                         : (app.cfg.has_saver_after ? app.cfg.saver_after_sec : 0u);
    uint32_t eff_blank = app.opts.cli_blank_after ? app.opts.blank_after_sec
                         : (app.cfg.has_blank_after ? app.cfg.blank_after_sec : 0u);
    const char *eff_saver_cmd = app.opts.saver_cmd ? app.opts.saver_cmd
                                : (app.cfg.saver_command[0] ? app.cfg.saver_command : NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    if (connect_g1(&app) < 0) {
        chooser_cfg_free(&app.cfg);
        free(app.cli_entries);
        return 1;
    }

    chooser_ui_t ui;
    chooser_ui_init(&ui, app.disp_w, app.disp_h, eff_title, app.cfg.entries, app.cfg.count);
    chooser_ui_set_position(&ui, eff_grav, eff_mx, eff_my);
    chooser_ui_set_show_header(&ui, !eff_no_hdr);
    if (eff_bg && chooser_ui_load_background(&ui, eff_bg) < 0) {
        fprintf(stderr, "panochooser: warning: failed loading background '%s'\n", eff_bg);
    }

    render_and_flush(&app, &ui, true);
    show_cursor(&app, &ui);
    if (app.opts.verbose) {
        fprintf(stderr, "panochooser: ready (%zu sessions, card=%dx%d+%d+%d, saver=%us, blank=%us)\n",
                app.cfg.count, ui.card.w, ui.card.h, ui.card.x, ui.card.y,
                (unsigned)eff_saver, (unsigned)eff_blank);
    }

    uint64_t start_ms = tnp_monotonic_ms();
    uint64_t idle_start_ms = start_ms;

    while (!g_stop && !app.irq_exit) {
        uint64_t now = tnp_monotonic_ms();
        if (chooser_ui_tick(&ui, now)) {
            render_and_flush(&app, &ui, false);
        }
        if (app.opts.duration_sec > 0 &&
            (now - start_ms) >= (uint64_t)app.opts.duration_sec * 1000u) {
            break;
        }
        if (g_reload) {
            g_reload = 0;
            reload_config(&app, &ui);
            render_and_flush(&app, &ui, true);
        }

        /* Stage 1: Screensaver (if configured and before blank_after) */
        if (eff_saver > 0u && (eff_blank == 0u || eff_saver < eff_blank) &&
            (now - idle_start_ms) >= (uint64_t)eff_saver * 1000u) {
            char saver_cmd[PATH_MAX + 64];
            if (eff_saver_cmd && *eff_saver_cmd) {
                snprintf(saver_cmd, sizeof(saver_cmd), "%s", eff_saver_cmd);
            } else {
                char sbin[PATH_MAX];
                if (detect_panosaver_bin(argv[0], sbin, sizeof(sbin))) {
                    if (app.opts.geometry && app.opts.geometry[0]) {
                        snprintf(saver_cmd, sizeof(saver_cmd),
                                 "%s --ip %%i --tnp-port %u --geometry %%g",
                                 sbin, (unsigned)app.opts.tnp_port);
                    } else {
                        snprintf(saver_cmd, sizeof(saver_cmd), "%s --ip %%i --tnp-port %u",
                                 sbin, (unsigned)app.opts.tnp_port);
                    }
                } else {
                    saver_cmd[0] = '\0';
                }
            }
            if (saver_cmd[0]) {
                if (app.opts.verbose) {
                    fprintf(stderr, "panochooser: idle %u s -> launching panosaver\n",
                            (unsigned)eff_saver);
                }
                close_g1(&app, false);
                pid_t spid = spawn_cmd(&app, saver_cmd);
                bool enter_blank = false;
                if (spid > 0) {
                    while (!g_stop) {
                        int st = 0;
                        pid_t r = waitpid(spid, &st, WNOHANG);
                        if (r == spid || r < 0) {
                            spid = -1;
                            break;
                        }
                        uint64_t tnow = tnp_monotonic_ms();
                        if (app.opts.duration_sec > 0 &&
                            (tnow - start_ms) >= (uint64_t)app.opts.duration_sec * 1000u) {
                            kill_child_wait(spid);
                            spid = -1;
                            g_stop = 1;
                            break;
                        }
                        if (eff_blank > 0u &&
                            (tnow - idle_start_ms) >= (uint64_t)eff_blank * 1000u) {
                            if (app.opts.verbose) {
                                fprintf(stderr, "panochooser: idle %u s -> stopping panosaver to blank\n",
                                        (unsigned)eff_blank);
                            }
                            kill_child_wait(spid);
                            spid = -1;
                            enter_blank = true;
                            break;
                        }
                        sleep_ms(25u);
                    }
                    if (spid > 0) kill_child_wait(spid);
                }
                if (g_stop) break;
                if (reconnect_g1(&app) < 0) break;
                if (enter_blank) {
                    run_monitor_sleep(&app, &ui, start_ms);
                } else {
                    (void)chooser_ui_tick(&ui, tnp_monotonic_ms());
                    render_and_flush(&app, &ui, true);
                    show_cursor(&app, &ui);
                }
                idle_start_ms = tnp_monotonic_ms();
                continue;
            }
        }

        /* Stage 2: Monitor sleep (--blank-after) */
        if (eff_blank > 0u && (now - idle_start_ms) >= (uint64_t)eff_blank * 1000u) {
            run_monitor_sleep(&app, &ui, start_ms);
            idle_start_ms = tnp_monotonic_ms();
            continue;
        }

        if (tnp_session_poll(&app.tnp, 0) < 0) {
            fprintf(stderr, "panochooser: TNP session reset by peer\n");
            break;
        }

        chooser_cb_ctx_t cc = { .app = &app, .ui = &ui, .action = CHOOSER_ACT_NONE, .got_input = false };
        if (app.usb_active) {
            (void)tnp_usb_poll_hid(&app.usb, on_chooser_usb_input, &cc, 200);
        }
        if (cc.got_input) {
            idle_start_ms = tnp_monotonic_ms();
        }

        if (cc.action == CHOOSER_ACT_REDRAW) {
            render_and_flush(&app, &ui, false);
        } else if (cc.action == CHOOSER_ACT_LAUNCH && app.cfg.count > 0u) {
            const chooser_entry_t *sel = &app.cfg.entries[ui.selected];
            char msg[160];
            snprintf(msg, sizeof(msg), "Starting %s...", sel->label);
            chooser_ui_set_status(&ui, msg, false);
            render_and_flush(&app, &ui, false);

            if (app.opts.verbose) {
                fprintf(stderr, "panochooser: launching '%s' -> '%s'\n",
                        sel->label, sel->command);
            }

            close_g1(&app, false);
            pid_t cpid = spawn_cmd(&app, sel->command);
            int child_status = -1;
            bool reaped = false;
            if (cpid > 0) {
                for (;;) {
                    pid_t r = waitpid(cpid, &child_status, WNOHANG);
                    if (r == cpid) {
                        reaped = true;
                        break;
                    }
                    if (r < 0) {
                        if (errno == EINTR) continue;
                        break;
                    }
                    if (g_stop) {
                        kill_child_wait(cpid);
                        break;
                    }
                    sleep_ms(25u);
                }
            }
            if (g_stop) break;
            if (reconnect_g1(&app) < 0) break;
            chooser_ui_reset_interaction(&ui);
            bool clean_exit = (cpid > 0 && reaped &&
                               WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0);
            uint64_t ret_now = tnp_monotonic_ms();
            if (clean_exit) {
                chooser_ui_set_status_timed(&ui, "session ended", false,
                                            ret_now, CHOOSER_STATUS_TIMEOUT_MS);
            } else {
                chooser_ui_set_status_timed(&ui, "session failed", true,
                                            ret_now, CHOOSER_STATUS_TIMEOUT_MS);
            }
            if (app.opts.verbose) {
                fprintf(stderr, "panochooser: '%s' returned (%s)\n",
                        sel->label, clean_exit ? "session ended" : "session failed");
            }
            render_and_flush(&app, &ui, true);
            show_cursor(&app, &ui);
            idle_start_ms = ret_now;
        }

        sleep_ms(4u);
    }

    if (app.opts.verbose) {
        fprintf(stderr, "panochooser: exit summary vdc_flushes=%lu vdc_err=%lu\n",
                (unsigned long)app.vdc_flushes, (unsigned long)app.vdc_errors);
    }
    close_g1(&app, true);
    chooser_ui_free(&ui);
    chooser_cfg_free(&app.cfg);
    free(app.cli_entries);
    free(app.disp_fb);
    return 0;
}
