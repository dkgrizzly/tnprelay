/*
 * panosaver — Launches Xpano running xlock, xscreensaver, custom command, or
 * a lightweight built-in X11 screensaver, and exits cleanly on any user input
 * so control returns to panochooser.
 */

#define _POSIX_C_SOURCE 200809L

#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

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

static void sleep_ms(uint32_t ms) {
    struct timespec ts = {
        .tv_sec = (time_t)(ms / 1000u),
        .tv_nsec = (long)(ms % 1000u) * 1000000L,
    };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR && !g_stop) {
    }
}

typedef enum {
    SAVER_AUTO         = 0,
    SAVER_XLOCK        = 1,
    SAVER_XSCREENSAVER = 2,
    SAVER_BUILTIN      = 3,
    SAVER_CMD          = 4,
} saver_backend_t;

typedef struct {
    const char     *ip;
    const char     *tnp_port;
    const char     *mac;
    const char     *config_path;
    const char     *geometry;
    const char     *xpano_bin;
    saver_backend_t backend;
    const char     *mode;
    const char     *saver_cmd;
    int             duration_sec;
    bool            cli_backend;
    bool            cli_mode;
    bool            cli_saver_cmd;
    bool            cli_xpano_bin;
    bool            cli_geometry;
    bool            cli_duration;
    bool            no_hardware;
    bool            verbose;
    bool            inner;
} saver_opts_t;

typedef struct {
    saver_backend_t backend;
    bool            has_backend;
    char            mode[128];
    char            saver_cmd[512];
    char            xpano_bin[PATH_MAX];
    char            geometry[32];
    int             duration_sec;
    bool            has_duration;
} saver_cfg_t;

static char *cfg_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0u && isspace((unsigned char)s[n - 1u])) s[--n] = '\0';
    return s;
}

static bool parse_backend_str(const char *b, saver_backend_t *out) {
    if      (strcasecmp(b, "auto") == 0)         *out = SAVER_AUTO;
    else if (strcasecmp(b, "xlock") == 0)        *out = SAVER_XLOCK;
    else if (strcasecmp(b, "xscreensaver") == 0) *out = SAVER_XSCREENSAVER;
    else if (strcasecmp(b, "builtin") == 0)      *out = SAVER_BUILTIN;
    else if (strcasecmp(b, "cmd") == 0)          *out = SAVER_CMD;
    else return false;
    return true;
}

static bool parse_duration_int(const char *s, int *out) {
    if (!s || !isdigit((unsigned char)s[0])) return false;
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s) return false;
    unsigned long mult = 1ul;
    if (*end == '\0') mult = 1ul;
    else if ((end[0] == 's' || end[0] == 'S') && end[1] == '\0') mult = 1ul;
    else if ((end[0] == 'm' || end[0] == 'M') && end[1] == '\0') mult = 60ul;
    else return false;
    if (v > 86400ul / mult) return false;
    *out = (int)(v * mult);
    return true;
}

static int saver_cfg_load(saver_cfg_t *cfg, const char *path, bool required) {
    memset(cfg, 0, sizeof(*cfg));
    FILE *fp = fopen(path, "r");
    if (!fp) {
        if (!required && errno == ENOENT) {
            return 0;
        }
        fprintf(stderr, "panosaver: cannot open config '%s': %s\n",
                path, strerror(errno));
        return -1;
    }

    char line[1024];
    int lineno = 0;
    int rc = 0;
    while (fgets(line, sizeof(line), fp)) {
        lineno++;
        char *s = cfg_trim(line);
        if (*s == '\0' || *s == '#' || *s == ';') continue;
        if (*s == '[') {
            char *rb = strchr(s, ']');
            if (!rb || *cfg_trim(rb + 1) != '\0') {
                fprintf(stderr, "panosaver: %s:%d: malformed section header\n", path, lineno);
                rc = -1;
                break;
            }
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) {
            fprintf(stderr, "panosaver: %s:%d: expected key = value\n", path, lineno);
            rc = -1;
            break;
        }
        *eq = '\0';
        char *k = cfg_trim(s);
        char *v = cfg_trim(eq + 1);
        if (strcasecmp(k, "backend") == 0) {
            if (!parse_backend_str(v, &cfg->backend)) {
                fprintf(stderr, "panosaver: %s:%d: invalid backend '%s'\n", path, lineno, v);
                rc = -1;
                break;
            }
            cfg->has_backend = true;
        } else if (strcasecmp(k, "mode") == 0) {
            snprintf(cfg->mode, sizeof(cfg->mode), "%s", v);
        } else if (strcasecmp(k, "saver_cmd") == 0 || strcasecmp(k, "saver-cmd") == 0) {
            snprintf(cfg->saver_cmd, sizeof(cfg->saver_cmd), "%s", v);
        } else if (strcasecmp(k, "xpano_bin") == 0 || strcasecmp(k, "xpano-bin") == 0) {
            snprintf(cfg->xpano_bin, sizeof(cfg->xpano_bin), "%s", v);
        } else if (strcasecmp(k, "geometry") == 0) {
            snprintf(cfg->geometry, sizeof(cfg->geometry), "%s", v);
        } else if (strcasecmp(k, "duration") == 0) {
            if (!parse_duration_int(v, &cfg->duration_sec)) {
                fprintf(stderr, "panosaver: %s:%d: invalid duration '%s'\n", path, lineno, v);
                rc = -1;
                break;
            }
            cfg->has_duration = true;
        } else {
            fprintf(stderr, "panosaver: %s:%d: unknown key '%s'\n", path, lineno, k);
            rc = -1;
            break;
        }
    }
    fclose(fp);
    return rc;
}

static void usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [options]\n"
        "Options:\n"
        "  --config <path>        Config file (default: /etc/panologic/saver.conf)\n"
        "  --ip <addr>            Pano Logic G1 IP (default: $PANO_IP)\n"
        "  --tnp-port <port>      TNP UDP port (default: $PANO_TNP_PORT or 8321)\n"
        "  --mac <mac>            Unit MAC (optional)\n"
        "  --geometry <WxH>       Force display mode\n"
        "  --xpano-bin <path>     Path to Xpano binary\n"
        "  --backend <name>       auto | xlock | xscreensaver | builtin | cmd (default: auto)\n"
        "  --mode <name>          Optional mode/hack name for xlock/xscreensaver\n"
        "  --saver-cmd <cmd>      Custom command when --backend cmd\n"
        "  --no-hardware          Run headless without Pano hardware (smoke test)\n"
        "  --duration <sec>       Exit automatically after N seconds\n"
        "  --verbose              Log lifecycle details\n"
        "  --help                 Show this help\n",
        prog);
}

static bool file_exec_exists(const char *path) {
    return path && access(path, X_OK) == 0;
}

static bool find_in_path(const char *name, char *out, size_t out_cap) {
    if (!name || !*name) return false;
    if (strchr(name, '/')) {
        if (file_exec_exists(name)) {
            if (out && out_cap > 0u) snprintf(out, out_cap, "%s", name);
            return true;
        }
        return false;
    }
    const char *path_env = getenv("PATH");
    if (!path_env || !*path_env) path_env = "/usr/local/bin:/usr/bin:/bin";
    const char *p = path_env;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);
        if (len > 0u && len + strlen(name) + 2u < PATH_MAX) {
            char cand[PATH_MAX];
            memcpy(cand, p, len);
            cand[len] = '/';
            strcpy(cand + len + 1u, name);
            if (file_exec_exists(cand)) {
                if (out && out_cap > 0u) snprintf(out, out_cap, "%s", cand);
                return true;
            }
        }
        if (!colon) break;
        p = colon + 1;
    }
    return false;
}

static bool detect_self_exe(const char *argv0, char *out, size_t out_cap) {
    ssize_t n = readlink("/proc/self/exe", out, out_cap - 1u);
    if (n > 0) {
        out[n] = '\0';
        return true;
    }
    if (argv0 && file_exec_exists(argv0)) {
        snprintf(out, out_cap, "%s", argv0);
        return true;
    }
    return false;
}

static bool detect_xpano_bin(const char *argv0, char *out, size_t out_cap) {
    char self[PATH_MAX];
    if (detect_self_exe(argv0, self, sizeof(self))) {
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = '\0';
            if (strlen(self) + 8u < PATH_MAX) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof(cand), "%s/Xpano", self);
                if (file_exec_exists(cand)) {
                    snprintf(out, out_cap, "%s", cand);
                    return true;
                }
            }
        }
    }
    if (file_exec_exists("/usr/local/bin/Xpano")) {
        snprintf(out, out_cap, "/usr/local/bin/Xpano");
        return true;
    }
    return find_in_path("Xpano", out, out_cap);
}

static void kill_pgrp_wait(pid_t pid) {
    if (pid <= 0) return;
    (void)kill(-pid, SIGTERM);
    (void)kill(pid, SIGTERM);
    uint64_t deadline = monotonic_ms() + 1500u;
    int st = 0;
    while (monotonic_ms() < deadline) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid || r < 0) return;
        sleep_ms(25u);
    }
    (void)kill(-pid, SIGKILL);
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &st, 0);
}

static bool input_changed(Display *dpy, Window root,
                          int base_x, int base_y, unsigned int base_mask,
                          const char base_keys[32]) {
    Window rret = None, cret = None;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned int mask = 0;
    if (XQueryPointer(dpy, root, &rret, &cret, &rx, &ry, &wx, &wy, &mask)) {
        if (abs(rx - base_x) > 2 || abs(ry - base_y) > 2 || mask != base_mask) {
            return true;
        }
    }
    char keys[32];
    memset(keys, 0, sizeof(keys));
    XQueryKeymap(dpy, keys);
    for (int i = 0; i < 32; i++) {
        /* Any key newly pressed (0 -> 1 transition) */
        if (((uint8_t)keys[i] & ~(uint8_t)base_keys[i]) != 0u) {
            return true;
        }
    }
    return false;
}

typedef struct {
    int x;
    int y;
    int speed;
    int bright;
} star_t;

static int run_builtin_saver(Display *dpy, const saver_opts_t *opts) {
    int scr = DefaultScreen(dpy);
    Window root = RootWindow(dpy, scr);
    int sw = DisplayWidth(dpy, scr);
    int sh = DisplayHeight(dpy, scr);

    XSetWindowAttributes attrs;
    memset(&attrs, 0, sizeof(attrs));
    attrs.background_pixel = BlackPixel(dpy, scr);
    attrs.override_redirect = True;
    attrs.event_mask = ExposureMask | KeyPressMask | ButtonPressMask | PointerMotionMask;

    Window win = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, (unsigned)sh, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWBackPixel | CWOverrideRedirect | CWEventMask, &attrs);
    /* Blank 1x1 cursor */
    Pixmap blank = XCreatePixmap(dpy, win, 1, 1, 1);
    XColor dummy;
    memset(&dummy, 0, sizeof(dummy));
    Cursor cur = XCreatePixmapCursor(dpy, blank, blank, &dummy, &dummy, 0, 0);
    XDefineCursor(dpy, win, cur);
    XFreePixmap(dpy, blank);
    XMapRaised(dpy, win);
    XFlush(dpy);

    GC gc = XCreateGC(dpy, win, 0, NULL);
    const unsigned long bg = BlackPixel(dpy, scr);
    const unsigned long c_dim  = 0x00405570ul;
    const unsigned long c_mid  = 0x00789CC0ul;
    const unsigned long c_hi   = 0x00D8ECFFul;
    const unsigned long c_blue = 0x003D8CC4ul;
    const unsigned long c_rim  = 0x0081B8D9ul;
    const unsigned long c_yel  = 0x00FFD43Bul;

    enum { NUM_STARS = 48 };
    star_t stars[NUM_STARS];
    uint32_t rng = 0xC0FFEE42u ^ (uint32_t)getpid();
    for (int i = 0; i < NUM_STARS; i++) {
        rng = rng * 1664525u + 1013904223u;
        stars[i].x = (int)(rng % (uint32_t)(sw > 0 ? sw : 1));
        rng = rng * 1664525u + 1013904223u;
        stars[i].y = (int)(rng % (uint32_t)(sh > 0 ? sh : 1));
        rng = rng * 1664525u + 1013904223u;
        stars[i].speed = 1 + (int)(rng % 4u);
        stars[i].bright = (int)(rng % 3u);
    }

    int bx = sw / 3;
    int by = sh / 3;
    int bvx = 2;
    int bvy = 2;
    const int bw = 120;
    const int bh = 54;

    if (opts->verbose) {
        fprintf(stderr, "panosaver: running built-in X11 screensaver (%dx%d)\n", sw, sh);
    }

    sleep_ms(250u);
    Window rret = None, cret = None;
    int base_x = 0, base_y = 0, wx = 0, wy = 0;
    unsigned int base_mask = 0;
    char base_keys[32];
    memset(base_keys, 0, sizeof(base_keys));
    (void)XQueryPointer(dpy, root, &rret, &cret, &base_x, &base_y, &wx, &wy, &base_mask);
    XQueryKeymap(dpy, base_keys);

    uint64_t start_ms = monotonic_ms();
    while (!g_stop) {
        uint64_t now = monotonic_ms();
        if (opts->duration_sec > 0 &&
            (now - start_ms) >= (uint64_t)opts->duration_sec * 1000u) {
            break;
        }
        if (input_changed(dpy, root, base_x, base_y, base_mask, base_keys)) {
            if (opts->verbose) {
                fprintf(stderr, "panosaver: input detected, exiting\n");
            }
            break;
        }

        XSetForeground(dpy, gc, bg);
        XFillRectangle(dpy, win, gc, 0, 0, (unsigned)sw, (unsigned)sh);

        for (int i = 0; i < NUM_STARS; i++) {
            stars[i].x -= stars[i].speed;
            if (stars[i].x < 0) {
                stars[i].x = sw - 1;
                rng = rng * 1664525u + 1013904223u;
                stars[i].y = (int)(rng % (uint32_t)(sh > 0 ? sh : 1));
            }
            unsigned long col = (stars[i].bright == 2) ? c_hi : (stars[i].bright == 1 ? c_mid : c_dim);
            XSetForeground(dpy, gc, col);
            XFillRectangle(dpy, win, gc, stars[i].x, stars[i].y, 2, 2);
        }

        bx += bvx;
        by += bvy;
        if (bx <= 8 || bx + bw >= sw - 8) bvx = -bvx;
        if (by <= 8 || by + bh >= sh - 8) bvy = -bvy;

        XSetForeground(dpy, gc, c_blue);
        XFillRectangle(dpy, win, gc, bx, by, (unsigned)bw, (unsigned)bh);
        XSetForeground(dpy, gc, c_rim);
        XDrawRectangle(dpy, win, gc, bx, by, (unsigned)bw, (unsigned)bh);
        XSetForeground(dpy, gc, c_yel);
        XFillArc(dpy, win, gc, bx + bw - 34, by + 15, 24, 24, 0, 360 * 64);
        XSetForeground(dpy, gc, c_hi);
        XDrawString(dpy, win, gc, bx + 16, by + 32, "PANO LOGIC", 10);

        XFlush(dpy);
        sleep_ms(40u);
    }

    XFreeGC(dpy, gc);
    XFreeCursor(dpy, cur);
    XDestroyWindow(dpy, win);
    XFlush(dpy);
    return 0;
}

static int run_inner(const saver_opts_t *opts) {
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "panosaver: failed to open X display\n");
        return 1;
    }

    saver_backend_t eff = opts->backend;
    char bin[PATH_MAX];
    bin[0] = '\0';
    if (eff == SAVER_AUTO) {
        if (find_in_path("xlock", bin, sizeof(bin))) {
            eff = SAVER_XLOCK;
        } else if (find_in_path("xscreensaver", bin, sizeof(bin))) {
            eff = SAVER_XSCREENSAVER;
        } else {
            eff = SAVER_BUILTIN;
        }
    } else if (eff == SAVER_XLOCK) {
        if (!find_in_path("xlock", bin, sizeof(bin))) {
            fprintf(stderr, "panosaver: xlock not found, falling back to builtin\n");
            eff = SAVER_BUILTIN;
        }
    } else if (eff == SAVER_XSCREENSAVER) {
        if (!find_in_path("xscreensaver", bin, sizeof(bin))) {
            fprintf(stderr, "panosaver: xscreensaver not found, falling back to builtin\n");
            eff = SAVER_BUILTIN;
        }
    }

    if (eff == SAVER_BUILTIN) {
        int rc = run_builtin_saver(dpy, opts);
        XCloseDisplay(dpy);
        return rc;
    }

    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "panosaver: fork failed: %s\n", strerror(errno));
        XCloseDisplay(dpy);
        return 1;
    }
    if (pid == 0) {
        (void)setpgid(0, 0);
        if (eff == SAVER_XLOCK) {
            char *args[8];
            int k = 0;
            args[k++] = bin;
            args[k++] = (char *)"-nolock";
            if (opts->mode && *opts->mode) {
                args[k++] = (char *)"-mode";
                args[k++] = (char *)opts->mode;
            }
            args[k] = NULL;
            execv(bin, args);
        } else if (eff == SAVER_XSCREENSAVER) {
            char *args[] = { bin, (char *)"-no-splash", NULL };
            execv(bin, args);
        } else if (eff == SAVER_CMD && opts->saver_cmd && *opts->saver_cmd) {
            execl("/bin/sh", "sh", "-c", opts->saver_cmd, (char *)NULL);
        }
        _exit(127);
    }

    if (opts->verbose) {
        fprintf(stderr, "panosaver: launched backend=%d pid=%d\n", (int)eff, (int)pid);
    }

    if (eff == SAVER_XSCREENSAVER) {
        char cmd_bin[PATH_MAX];
        sleep_ms(300u);
        if (find_in_path("xscreensaver-command", cmd_bin, sizeof(cmd_bin))) {
            pid_t cpid = fork();
            if (cpid == 0) {
                char *args[] = { cmd_bin, (char *)"-activate", NULL };
                execv(cmd_bin, args);
                _exit(127);
            } else if (cpid > 0) {
                int cst = 0;
                (void)waitpid(cpid, &cst, 0);
            }
        }
    }

    sleep_ms(250u);
    Window root = DefaultRootWindow(dpy);
    Window rret = None, cret = None;
    int base_x = 0, base_y = 0, wx = 0, wy = 0;
    unsigned int base_mask = 0;
    char base_keys[32];
    memset(base_keys, 0, sizeof(base_keys));
    (void)XQueryPointer(dpy, root, &rret, &cret, &base_x, &base_y, &wx, &wy, &base_mask);
    XQueryKeymap(dpy, base_keys);

    uint64_t start_ms = monotonic_ms();
    while (!g_stop) {
        int st = 0;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            pid = -1;
            break;
        }
        if (opts->duration_sec > 0 &&
            (monotonic_ms() - start_ms) >= (uint64_t)opts->duration_sec * 1000u) {
            break;
        }
        if (input_changed(dpy, root, base_x, base_y, base_mask, base_keys)) {
            if (opts->verbose) {
                fprintf(stderr, "panosaver: input detected, stopping screensaver\n");
            }
            break;
        }
        sleep_ms(25u);
    }

    if (pid > 0) {
        kill_pgrp_wait(pid);
    }
    XCloseDisplay(dpy);
    return 0;
}

static const char *backend_name(saver_backend_t b) {
    switch (b) {
    case SAVER_XLOCK:        return "xlock";
    case SAVER_XSCREENSAVER: return "xscreensaver";
    case SAVER_BUILTIN:      return "builtin";
    case SAVER_CMD:          return "cmd";
    case SAVER_AUTO:
    default:                 return "auto";
    }
}

static int run_outer(const saver_opts_t *opts, const char *argv0) {
    char xpano[PATH_MAX];
    if (opts->xpano_bin && *opts->xpano_bin) {
        snprintf(xpano, sizeof(xpano), "%s", opts->xpano_bin);
    } else if (!detect_xpano_bin(argv0, xpano, sizeof(xpano))) {
        fprintf(stderr, "panosaver: Xpano binary not found\n");
        return 1;
    }

    char self[PATH_MAX];
    if (!detect_self_exe(argv0, self, sizeof(self))) {
        fprintf(stderr, "panosaver: cannot determine self executable path\n");
        return 1;
    }

    char dur_buf[24];
    char *args[40];
    int k = 0;
    args[k++] = xpano;
    if (opts->no_hardware) {
        args[k++] = (char *)"--no-hardware";
    } else if (opts->ip && *opts->ip) {
        args[k++] = (char *)"--ip";
        args[k++] = (char *)opts->ip;
    } else {
        fprintf(stderr, "panosaver: --ip (or $PANO_IP) is required unless --no-hardware\n");
        return 2;
    }
    if (opts->tnp_port && *opts->tnp_port) {
        args[k++] = (char *)"--port";
        args[k++] = (char *)opts->tnp_port;
    }
    if (opts->mac && *opts->mac) {
        args[k++] = (char *)"--mac";
        args[k++] = (char *)opts->mac;
    }
    if (opts->geometry && *opts->geometry) {
        args[k++] = (char *)"--geometry";
        args[k++] = (char *)opts->geometry;
    }
    args[k++] = (char *)"--no-audio";
    args[k++] = (char *)"--no-hw-cursor";
    args[k++] = (char *)"--";
    args[k++] = self;
    args[k++] = (char *)"--_inner";
    args[k++] = (char *)"--backend";
    args[k++] = (char *)backend_name(opts->backend);
    if (opts->mode && *opts->mode) {
        args[k++] = (char *)"--mode";
        args[k++] = (char *)opts->mode;
    }
    if (opts->saver_cmd && *opts->saver_cmd) {
        args[k++] = (char *)"--saver-cmd";
        args[k++] = (char *)opts->saver_cmd;
    }
    if (opts->duration_sec > 0) {
        snprintf(dur_buf, sizeof(dur_buf), "%d", opts->duration_sec);
        args[k++] = (char *)"--duration";
        args[k++] = dur_buf;
    }
    if (opts->verbose) {
        args[k++] = (char *)"--verbose";
    }
    args[k] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "panosaver: fork failed: %s\n", strerror(errno));
        return 1;
    }
    if (pid == 0) {
        execv(xpano, args);
        fprintf(stderr, "panosaver: execv('%s') failed: %s\n", xpano, strerror(errno));
        _exit(127);
    }

    if (opts->verbose) {
        fprintf(stderr, "panosaver: started Xpano pid=%d (backend=%s)\n",
                (int)pid, backend_name(opts->backend));
    }

    bool sent_term = false;
    int st = 0;
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (g_stop && !sent_term) {
            (void)kill(pid, SIGTERM);
            sent_term = true;
        }
        sleep_ms(20u);
    }
    return 0;
}

int main(int argc, char **argv) {
    saver_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.ip = getenv("PANO_IP");
    opts.tnp_port = getenv("PANO_TNP_PORT");
    opts.backend = SAVER_AUTO;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            opts.config_path = argv[++i];
        } else if (strcmp(argv[i], "--ip") == 0 && i + 1 < argc) {
            opts.ip = argv[++i];
        } else if (strcmp(argv[i], "--tnp-port") == 0 && i + 1 < argc) {
            opts.tnp_port = argv[++i];
        } else if (strcmp(argv[i], "--mac") == 0 && i + 1 < argc) {
            opts.mac = argv[++i];
        } else if (strcmp(argv[i], "--geometry") == 0 && i + 1 < argc) {
            opts.geometry = argv[++i];
            opts.cli_geometry = true;
        } else if (strcmp(argv[i], "--xpano-bin") == 0 && i + 1 < argc) {
            opts.xpano_bin = argv[++i];
            opts.cli_xpano_bin = true;
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            const char *b = argv[++i];
            if (!parse_backend_str(b, &opts.backend)) {
                fprintf(stderr, "panosaver: invalid --backend '%s'\n", b);
                return 2;
            }
            opts.cli_backend = true;
        } else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            opts.mode = argv[++i];
            opts.cli_mode = true;
        } else if (strcmp(argv[i], "--saver-cmd") == 0 && i + 1 < argc) {
            opts.saver_cmd = argv[++i];
            opts.cli_saver_cmd = true;
        } else if (strcmp(argv[i], "--no-hardware") == 0) {
            opts.no_hardware = true;
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            if (!parse_duration_int(argv[++i], &opts.duration_sec)) {
                fprintf(stderr, "panosaver: invalid --duration (use <n>, <n>s, or <n>m)\n");
                return 2;
            }
            opts.cli_duration = true;
        } else if (strcmp(argv[i], "--verbose") == 0 || strcmp(argv[i], "-v") == 0) {
            opts.verbose = true;
        } else if (strcmp(argv[i], "--_inner") == 0) {
            opts.inner = true;
        } else {
            fprintf(stderr, "panosaver: unknown option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    if (opts.inner) {
        return run_inner(&opts);
    }

    saver_cfg_t cfg;
    const char *cpath = opts.config_path ? opts.config_path : "/etc/panologic/saver.conf";
    bool required = (opts.config_path != NULL);
    if (saver_cfg_load(&cfg, cpath, required) < 0) {
        return 1;
    }
    if (!opts.cli_backend && cfg.has_backend)       opts.backend = cfg.backend;
    if (!opts.cli_mode && cfg.mode[0])              opts.mode = cfg.mode;
    if (!opts.cli_saver_cmd && cfg.saver_cmd[0])    opts.saver_cmd = cfg.saver_cmd;
    if (!opts.cli_xpano_bin && cfg.xpano_bin[0])    opts.xpano_bin = cfg.xpano_bin;
    if (!opts.cli_geometry && cfg.geometry[0])      opts.geometry = cfg.geometry;
    if (!opts.cli_duration && cfg.has_duration)     opts.duration_sec = cfg.duration_sec;

    return run_outer(&opts, argv[0]);
}
