/*
 * main.c — Xpano launcher wrapping /usr/lib/xorg/Xorg with pano_drv.so.
 *
 * Bypasses Debian's console-only Xorg.wrap, generates a minimal isolated
 * xorg.conf + empty configdir, negotiates a free :N via -displayfd, and
 * supports --exec, --xdmcp-query, --xdmcp-broadcast, and passive modes.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void
on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void
usage(const char *prog)
{
    fprintf(stderr,
        "Usage: %s [options] [-- <client-cmd> [args...]]\n"
        "Options:\n"
        "  --ip <addr>            Pano G1 IP address (or env PANO_IP)\n"
        "  --mac <mac>            Pano MAC (optional, or env PANO_MAC)\n"
        "  --port <port>          TNP UDP port (default 8321, or env PANO_TNP_PORT)\n"
        "  --display <:N>         Bind specific X display (default: auto via -displayfd)\n"
        "  --geometry <WxH>       Override EDID resolution (e.g. 1024x768, 1920x1080)\n"
        "  --no-hw-cursor         Disable EP5/0x3021 hardware cursor\n"
        "  --no-usb               Disable G1 ISP1760 USB HID polling\n"
        "  --no-audio             Disable G1 WM8750BL / PipeWire audio relay\n"
        "  --audio-rate <hz>      Audio sample rate: 48000, 44100, 22050, 8000 (default 48000)\n"
        "  --audio-socket <path>  Override audio AF_UNIX SOCK_SEQPACKET socket path\n"
        "  --audio-bin <path>     Override pano-audio helper binary path\n"
        "  --kbd-socket <path>    Override keyboard AF_UNIX datagram socket path\n"
        "  --ptr-socket <path>    Override pointer AF_UNIX datagram socket path\n"
        "  --no-hardware          Run headless without connecting to a Pano client\n"
        "  --xdmcp-query <host>   Contact XDMCP host (Xorg -query)\n"
        "  --xdmcp-broadcast      Broadcast for XDMCP (Xorg -broadcast)\n"
        "  --exec <cmd>           Launch session command via /bin/sh -c with DISPLAY set\n"
        "  --xorg-bin <path>      Xorg binary path (default /usr/lib/xorg/Xorg)\n"
        "  --module-path <dir>    Directory containing drivers/pano_drv.so\n"
        "  --log <path>           Xorg log path (default /tmp/xpano-<pid>.log)\n"
        "  --help                 Show this help\n",
        prog);
}

static bool
file_exists(const char *path)
{
    struct stat st;
    return path && stat(path, &st) == 0;
}

static bool
detect_module_path(const char *argv0, char *out, size_t out_cap)
{
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            char cand[PATH_MAX + 64];
            snprintf(cand, sizeof(cand), "%s/xorg/drivers/pano_drv.so", exe);
            if (file_exists(cand)) {
                snprintf(out, out_cap, "%s/xorg,/usr/lib/xorg/modules", exe);
                return true;
            }
        }
    }
    if (argv0) {
        const char *slash = strrchr(argv0, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - argv0);
            if (dlen > 0 && dlen + 40 < PATH_MAX) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof(cand), "%.*s/xorg/drivers/pano_drv.so", (int)dlen, argv0);
                if (file_exists(cand)) {
                    snprintf(out, out_cap, "%.*s/xorg,/usr/lib/xorg/modules", (int)dlen, argv0);
                    return true;
                }
            }
        }
    }
    if (file_exists("/usr/local/lib/xorg/modules/drivers/pano_drv.so")) {
        snprintf(out, out_cap, "/usr/local/lib/xorg/modules,/usr/lib/xorg/modules");
        return true;
    }
    snprintf(out, out_cap, "/usr/lib/xorg/modules");
    return false;
}

static void
print_log_tail(const char *log_path)
{
    FILE *fp = fopen(log_path, "r");
    if (!fp) {
        return;
    }
    char lines[32][256];
    size_t count = 0;
    while (fgets(lines[count % 32], sizeof(lines[0]), fp)) {
        count++;
    }
    fclose(fp);
    size_t start = count > 32 ? count - 32 : 0;
    fprintf(stderr, "--- Xorg log tail (%s) ---\n", log_path);
    for (size_t i = start; i < count; i++) {
        fputs(lines[i % 32], stderr);
    }
    fprintf(stderr, "--- end Xorg log tail ---\n");
}

static bool
detect_audio_bin(const char *argv0, char *out, size_t out_cap)
{
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            if (strlen(exe) + 12 < PATH_MAX) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof(cand), "%s/pano-audio", exe);
                if (file_exists(cand)) {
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
            if (dlen > 0 && dlen + 20 < PATH_MAX) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof(cand), "%.*s/pano-audio", (int)dlen, argv0);
                if (file_exists(cand)) {
                    snprintf(out, out_cap, "%s", cand);
                    return true;
                }
            }
        }
    }
    if (file_exists("/usr/local/bin/pano-audio")) {
        snprintf(out, out_cap, "/usr/local/bin/pano-audio");
        return true;
    }
    out[0] = '\0';
    return false;
}

static bool
write_xorg_conf(const char *conf_path, const char *ip, uint16_t port,
                const char *geom, bool hw_cursor, bool usb_input,
                bool audio_enable, uint32_t audio_rate, const char *audio_sock,
                const char *kbd_sock, const char *ptr_sock, bool no_hardware)
{
    FILE *fp = fopen(conf_path, "w");
    if (!fp) {
        fprintf(stderr, "Xpano: failed to create %s: %s\n", conf_path, strerror(errno));
        return false;
    }
    fprintf(fp,
        "Section \"ServerFlags\"\n"
        "    Option \"AutoAddDevices\" \"false\"\n"
        "    Option \"AutoEnableDevices\" \"false\"\n"
        "    Option \"DontVTSwitch\" \"true\"\n"
        "    Option \"DontZap\" \"true\"\n"
        "    Option \"StandbyTime\" \"0\"\n"
        "    Option \"SuspendTime\" \"0\"\n"
        "    Option \"OffTime\" \"0\"\n"
        "    Option \"BlankTime\" \"0\"\n"
        "EndSection\n\n"
        "Section \"InputDevice\"\n"
        "    Identifier \"PanoKbd\"\n"
        "    Driver \"panoinput\"\n"
        "    Option \"DeviceType\" \"keyboard\"\n"
        "    Option \"SocketPath\" \"%s\"\n"
        "EndSection\n\n"
        "Section \"InputDevice\"\n"
        "    Identifier \"PanoMouse\"\n"
        "    Driver \"panoinput\"\n"
        "    Option \"DeviceType\" \"pointer\"\n"
        "    Option \"SocketPath\" \"%s\"\n"
        "EndSection\n\n"
        "Section \"Device\"\n"
        "    Identifier \"PanoDev\"\n"
        "    Driver \"pano\"\n"
        "    Option \"PanoPort\" \"%u\"\n"
        "    Option \"HwCursor\" \"%s\"\n"
        "    Option \"UsbInput\" \"%s\"\n"
        "    Option \"KbdSocket\" \"%s\"\n"
        "    Option \"PtrSocket\" \"%s\"\n",
        kbd_sock,
        ptr_sock,
        (unsigned)port,
        hw_cursor ? "true" : "false",
        usb_input ? "true" : "false",
        kbd_sock,
        ptr_sock);
    if (ip && *ip) {
        fprintf(fp, "    Option \"PanoIP\" \"%s\"\n", ip);
    }
    if (geom && *geom) {
        fprintf(fp, "    Option \"Geometry\" \"%s\"\n", geom);
    }
    if (no_hardware) {
        fprintf(fp, "    Option \"NoHardware\" \"true\"\n");
    }
    fprintf(fp,
        "    Option \"Audio\" \"%s\"\n"
        "    Option \"AudioRate\" \"%u\"\n",
        (audio_enable && !no_hardware) ? "true" : "false",
        (unsigned)audio_rate);
    if (audio_enable && !no_hardware && audio_sock && *audio_sock) {
        fprintf(fp, "    Option \"AudioSocket\" \"%s\"\n", audio_sock);
    }
    fprintf(fp,
        "EndSection\n\n"
        "Section \"Screen\"\n"
        "    Identifier \"PanoScreen\"\n"
        "    Device \"PanoDev\"\n"
        "    DefaultDepth 24\n"
        "    SubSection \"Display\"\n"
        "        Depth 24\n"
        "    EndSubSection\n"
        "EndSection\n\n"
        "Section \"ServerLayout\"\n"
        "    Identifier \"PanoLayout\"\n"
        "    Screen 0 \"PanoScreen\"\n"
        "    InputDevice \"PanoKbd\" \"CoreKeyboard\"\n"
        "    InputDevice \"PanoMouse\" \"CorePointer\"\n"
        "EndSection\n");
    if (fclose(fp) != 0) {
        fprintf(stderr, "Xpano: failed writing %s: %s\n", conf_path, strerror(errno));
        return false;
    }
    return true;
}

static void
terminate_child(pid_t pid, const char *label)
{
    if (pid <= 0) {
        return;
    }
    kill(pid, SIGTERM);
    for (int i = 0; i < 30; i++) {
        int status = 0;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid || r < 0) {
            return;
        }
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 100000000L };
        nanosleep(&ts, NULL);
    }
    fprintf(stderr, "Xpano: %s (pid %ld) did not exit after SIGTERM; sending SIGKILL\n",
            label, (long)pid);
    kill(pid, SIGKILL);
    int status = 0;
    (void)waitpid(pid, &status, 0);
}

int
main(int argc, char **argv)
{
    const char *ip = getenv("PANO_IP");
    const char *mac = getenv("PANO_MAC");
    uint16_t port = 8321u;
    const char *env_port = getenv("PANO_TNP_PORT");
    if (env_port && *env_port) {
        int p = atoi(env_port);
        if (p > 0 && p <= 65535) {
            port = (uint16_t)p;
        }
    }

    const char *display_arg = NULL;
    const char *geometry = NULL;
    const char *xdmcp_query = NULL;
    bool xdmcp_broadcast = false;
    bool hw_cursor = true;
    bool usb_input = true;
    bool audio_enable = true;
    uint32_t audio_rate = 48000u;
    const char *audio_sock = NULL;
    const char *audio_bin = NULL;
    bool no_hardware = false;
    const char *kbd_sock = NULL;
    const char *ptr_sock = NULL;
    const char *exec_cmd = NULL;
    char **exec_argv = NULL;
    const char *xorg_bin = NULL;
    const char *mod_dir = NULL;
    const char *log_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                exec_argv = &argv[i + 1];
            }
            break;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--ip") == 0 && i + 1 < argc) {
            ip = argv[++i];
        } else if (strcmp(argv[i], "--mac") == 0 && i + 1 < argc) {
            mac = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Xpano: invalid --port\n");
                return 2;
            }
            port = (uint16_t)p;
        } else if (strcmp(argv[i], "--display") == 0 && i + 1 < argc) {
            display_arg = argv[++i];
        } else if (strcmp(argv[i], "--geometry") == 0 && i + 1 < argc) {
            geometry = argv[++i];
        } else if (strcmp(argv[i], "--no-hw-cursor") == 0) {
            hw_cursor = false;
        } else if (strcmp(argv[i], "--no-usb") == 0) {
            usb_input = false;
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            audio_enable = false;
        } else if (strcmp(argv[i], "--audio-rate") == 0 && i + 1 < argc) {
            int r = atoi(argv[++i]);
            if (r != 48000 && r != 44100 && r != 22050 && r != 8000) {
                fprintf(stderr, "Xpano: invalid --audio-rate '%s'\n", argv[i]);
                return 2;
            }
            audio_rate = (uint32_t)r;
        } else if (strcmp(argv[i], "--audio-socket") == 0 && i + 1 < argc) {
            audio_sock = argv[++i];
        } else if (strcmp(argv[i], "--audio-bin") == 0 && i + 1 < argc) {
            audio_bin = argv[++i];
        } else if (strcmp(argv[i], "--kbd-socket") == 0 && i + 1 < argc) {
            kbd_sock = argv[++i];
        } else if (strcmp(argv[i], "--ptr-socket") == 0 && i + 1 < argc) {
            ptr_sock = argv[++i];
        } else if (strcmp(argv[i], "--no-hardware") == 0) {
            no_hardware = true;
        } else if (strcmp(argv[i], "--xdmcp-query") == 0 && i + 1 < argc) {
            xdmcp_query = argv[++i];
        } else if (strcmp(argv[i], "--xdmcp-broadcast") == 0) {
            xdmcp_broadcast = true;
        } else if (strcmp(argv[i], "--exec") == 0 && i + 1 < argc) {
            exec_cmd = argv[++i];
        } else if (strcmp(argv[i], "--xorg-bin") == 0 && i + 1 < argc) {
            xorg_bin = argv[++i];
        } else if (strcmp(argv[i], "--module-path") == 0 && i + 1 < argc) {
            mod_dir = argv[++i];
        } else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            log_path = argv[++i];
        } else {
            fprintf(stderr, "Xpano: unknown option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    if (!no_hardware && (!ip || !*ip)) {
        fprintf(stderr, "Xpano: --ip (or PANO_IP) is required unless --no-hardware is set\n");
        return 2;
    }

    if (!xorg_bin) {
        if (file_exists("/usr/lib/xorg/Xorg")) {
            xorg_bin = "/usr/lib/xorg/Xorg";
        } else {
            xorg_bin = "/usr/bin/Xorg";
        }
    }

    char modpath[PATH_MAX * 2];
    if (mod_dir && *mod_dir) {
        snprintf(modpath, sizeof(modpath), "%s,/usr/lib/xorg/modules", mod_dir);
    } else if (!detect_module_path(argv[0], modpath, sizeof(modpath))) {
        fprintf(stderr, "Xpano: warning: pano_drv.so not found in default paths; using %s\n", modpath);
    }

    pid_t self = getpid();
    char conf_path[128];
    char conf_dir[128];
    char default_log[128];
    char default_kbd_sock[128];
    char default_ptr_sock[128];
    char default_audio_sock[128];
    char detected_audio_bin[PATH_MAX];
    snprintf(conf_path, sizeof(conf_path), "/tmp/xpano-%ld.conf", (long)self);
    snprintf(conf_dir, sizeof(conf_dir), "/tmp/xpano-%ld-confdir", (long)self);
    snprintf(default_kbd_sock, sizeof(default_kbd_sock), "/tmp/xpano-%ld-kbd.sock", (long)self);
    snprintf(default_ptr_sock, sizeof(default_ptr_sock), "/tmp/xpano-%ld-ptr.sock", (long)self);
    snprintf(default_audio_sock, sizeof(default_audio_sock), "/tmp/xpano-%ld-audio.sock", (long)self);
    if (!kbd_sock) {
        kbd_sock = default_kbd_sock;
    }
    if (!ptr_sock) {
        ptr_sock = default_ptr_sock;
    }
    if (!audio_sock) {
        audio_sock = default_audio_sock;
    }
    if (audio_enable && !no_hardware && !audio_bin) {
        if (detect_audio_bin(argv[0], detected_audio_bin, sizeof(detected_audio_bin))) {
            audio_bin = detected_audio_bin;
        }
    }
    if (!log_path) {
        snprintf(default_log, sizeof(default_log), "/tmp/xpano-%ld.log", (long)self);
        log_path = default_log;
    }

    if (mkdir(conf_dir, 0700) < 0 && errno != EEXIST) {
        fprintf(stderr, "Xpano: mkdir %s failed: %s\n", conf_dir, strerror(errno));
        return 1;
    }
    if (!write_xorg_conf(conf_path, ip, port, geometry, hw_cursor, usb_input,
                         audio_enable, audio_rate, audio_sock,
                         kbd_sock, ptr_sock, no_hardware)) {
        rmdir(conf_dir);
        return 1;
    }

    int dfd[2];
    if (pipe(dfd) < 0) {
        fprintf(stderr, "Xpano: pipe failed: %s\n", strerror(errno));
        unlink(conf_path);
        rmdir(conf_dir);
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    pid_t xorg_pid = fork();
    if (xorg_pid < 0) {
        fprintf(stderr, "Xpano: fork Xorg failed: %s\n", strerror(errno));
        close(dfd[0]);
        close(dfd[1]);
        unlink(conf_path);
        rmdir(conf_dir);
        return 1;
    }

    if (xorg_pid == 0) {
        close(dfd[0]);
        char fd_str[16];
        snprintf(fd_str, sizeof(fd_str), "%d", dfd[1]);

        char *xargs[32];
        int n = 0;
        xargs[n++] = (char *)xorg_bin;
        if (display_arg && *display_arg) {
            xargs[n++] = (char *)display_arg;
        }
        xargs[n++] = (char *)"-config";
        xargs[n++] = conf_path;
        xargs[n++] = (char *)"-configdir";
        xargs[n++] = conf_dir;
        xargs[n++] = (char *)"-modulepath";
        xargs[n++] = modpath;
        xargs[n++] = (char *)"-logfile";
        xargs[n++] = (char *)log_path;
        xargs[n++] = (char *)"-displayfd";
        xargs[n++] = fd_str;
        xargs[n++] = (char *)"-novtswitch";
        if (xdmcp_query && *xdmcp_query) {
            xargs[n++] = (char *)"-query";
            xargs[n++] = (char *)xdmcp_query;
        } else if (xdmcp_broadcast) {
            xargs[n++] = (char *)"-broadcast";
        } else {
            xargs[n++] = (char *)"-noreset";
        }
        xargs[n++] = NULL;

        execv(xorg_bin, xargs);
        fprintf(stderr, "Xpano: execv(%s) failed: %s\n", xorg_bin, strerror(errno));
        _exit(127);
    }

    close(dfd[1]);

    char disp_buf[64];
    ssize_t rlen = 0;
    while (rlen < (ssize_t)sizeof(disp_buf) - 1) {
        ssize_t n = read(dfd[0], disp_buf + rlen, (size_t)((ssize_t)sizeof(disp_buf) - 1 - rlen));
        if (n < 0) {
            if (errno == EINTR) {
                if (g_stop) {
                    break;
                }
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        rlen += n;
        if (memchr(disp_buf, '\n', (size_t)rlen) != NULL) {
            break;
        }
    }
    close(dfd[0]);

    int exit_code = 0;
    pid_t client_pid = -1;
    pid_t audio_pid = -1;

    if (rlen <= 0) {
        fprintf(stderr, "Xpano: Xorg exited before reporting DISPLAY\n");
        print_log_tail(log_path);
        terminate_child(xorg_pid, "Xorg");
        exit_code = 1;
        goto cleanup;
    }

    disp_buf[rlen] = '\0';
    char *nl = strchr(disp_buf, '\n');
    if (nl) {
        *nl = '\0';
    }
    char display_env[80];
    snprintf(display_env, sizeof(display_env), ":%s", disp_buf);

    fprintf(stderr, "Xpano: listening on DISPLAY=%s (target=%s:%u%s%s, log=%s)\n",
            display_env,
            no_hardware ? "offline" : ip,
            (unsigned)port,
            (mac && *mac) ? ", mac=" : "",
            (mac && *mac) ? mac : "",
            log_path);
    fflush(stderr);

    if (audio_enable && !no_hardware && audio_bin && *audio_bin) {
        audio_pid = fork();
        if (audio_pid == 0) {
            char rate_str[16];
            char node_prefix[96];
            snprintf(rate_str, sizeof(rate_str), "%u", (unsigned)audio_rate);
            snprintf(node_prefix, sizeof(node_prefix), "pano-%s", ip ? ip : "g1");
            char *aargs[] = {
                (char *)audio_bin,
                (char *)"--socket",
                (char *)audio_sock,
                (char *)"--rate",
                rate_str,
                (char *)"--name",
                node_prefix,
                NULL,
            };
            execv(audio_bin, aargs);
            fprintf(stderr, "Xpano: execv(%s) failed: %s\n", audio_bin, strerror(errno));
            _exit(127);
        } else if (audio_pid < 0) {
            fprintf(stderr, "Xpano: warning: fork pano-audio failed: %s\n", strerror(errno));
        }
    }

    if (exec_cmd || exec_argv) {
        client_pid = fork();
        if (client_pid < 0) {
            fprintf(stderr, "Xpano: fork client failed: %s\n", strerror(errno));
            terminate_child(xorg_pid, "Xorg");
            exit_code = 1;
            goto cleanup;
        }
        if (client_pid == 0) {
            setenv("DISPLAY", display_env, 1);
            if (exec_argv) {
                execvp(exec_argv[0], exec_argv);
                fprintf(stderr, "Xpano: execvp(%s) failed: %s\n", exec_argv[0], strerror(errno));
            } else {
                execl("/bin/sh", "sh", "-c", exec_cmd, (char *)NULL);
                fprintf(stderr, "Xpano: execl(/bin/sh) failed: %s\n", strerror(errno));
            }
            _exit(127);
        }
    }

    bool xorg_alive = true;
    bool client_alive = (client_pid > 0);
    bool audio_alive = (audio_pid > 0);
    while (!g_stop && xorg_alive) {
        int status = 0;
        pid_t w = waitpid(-1, &status, 0);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (w == xorg_pid) {
            xorg_alive = false;
            if (WIFEXITED(status)) {
                exit_code = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                exit_code = 128 + WTERMSIG(status);
            }
        } else if (audio_alive && w == audio_pid) {
            audio_alive = false;
            if (WIFEXITED(status)) {
                fprintf(stderr, "Xpano: pano-audio exited (%d); continuing without PipeWire bridge\n",
                        WEXITSTATUS(status));
            }
        } else if (client_alive && w == client_pid) {
            client_alive = false;
            if (WIFEXITED(status)) {
                exit_code = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                exit_code = 128 + WTERMSIG(status);
            }
            break;
        }
    }

    if (audio_alive) {
        terminate_child(audio_pid, "pano-audio");
    }
    if (client_alive) {
        terminate_child(client_pid, "client");
    }
    if (xorg_alive) {
        terminate_child(xorg_pid, "Xorg");
    }

cleanup:
    unlink(conf_path);
    unlink(kbd_sock);
    unlink(ptr_sock);
    unlink(audio_sock);
    rmdir(conf_dir);
    return exit_code;
}
