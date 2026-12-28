#include "config.h"
#include "discover.h"
#include "log.h"
#include "supervisor.h"
#include "tnp/session.h"

#include <errno.h>
#include <libgen.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <unistd.h>

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [-c discovery.conf] [-d devices.conf] [-f] [-v]\n"
            "  -c <path>   daemon config file (default: /etc/panologic/discovery.conf)\n"
            "  -d <path>   override devices.conf path\n"
            "  -f          stay in foreground (log to stderr)\n"
            "  -v          verbose debug logging\n"
            "  -h          show this help\n",
            prog);
}

static int setup_inotify(const char *devices_path, char *base_out, size_t base_cap) {
    char dir_copy[PANOD_PATH_MAX];
    char base_copy[PANOD_PATH_MAX];
    snprintf(dir_copy, sizeof(dir_copy), "%s", devices_path);
    snprintf(base_copy, sizeof(base_copy), "%s", devices_path);

    const char *dir = dirname(dir_copy);
    const char *base = basename(base_copy);
    snprintf(base_out, base_cap, "%s", base);

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd < 0) {
        LOG_WRN("inotify_init1 failed: %s", strerror(errno));
        return -1;
    }
    int wd = inotify_add_watch(ifd, dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
    if (wd < 0) {
        LOG_WRN("inotify_add_watch('%s') failed: %s", dir, strerror(errno));
        close(ifd);
        return -1;
    }
    LOG_INF("watching %s/%s for changes", dir, base);
    return ifd;
}

static bool handle_inotify(int ifd, const char *target_base) {
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    bool changed = false;
    for (;;) {
        ssize_t n = read(ifd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        for (char *p = buf; p < buf + n; ) {
            const struct inotify_event *ev = (const struct inotify_event *)p;
            if (ev->len > 0 && strcmp(ev->name, target_base) == 0) {
                changed = true;
            }
            p += sizeof(struct inotify_event) + ev->len;
        }
    }
    return changed;
}

int main(int argc, char **argv) {
    const char *cfg_path = "/etc/panologic/discovery.conf";
    const char *dev_override = NULL;
    bool foreground = false;
    bool verbose = false;

    int opt;
    while ((opt = getopt(argc, argv, "c:d:fvh")) != -1) {
        switch (opt) {
        case 'c': cfg_path = optarg; break;
        case 'd': dev_override = optarg; break;
        case 'f': foreground = true; break;
        case 'v': verbose = true; break;
        case 'h': usage(argv[0]); return 0;
        default:  usage(argv[0]); return 2;
        }
    }

    panod_config_t cfg;
    char errbuf[256];
    if (panod_config_load(&cfg, cfg_path, errbuf, sizeof(errbuf)) < 0) {
        fprintf(stderr, "panod: config error: %s\n", errbuf);
        return 1;
    }
    if (dev_override) {
        snprintf(cfg.devices_path, sizeof(cfg.devices_path), "%s", dev_override);
    }
    log_set_level(verbose ? PANOD_LOG_DEBUG : cfg.log_level);

    if (!foreground) {
        if (daemon(0, 0) < 0) {
            fprintf(stderr, "panod: daemon() failed: %s\n", strerror(errno));
            return 1;
        }
        log_set_syslog(1);
    }

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
        LOG_ERR("sigprocmask failed: %s", strerror(errno));
        return 1;
    }
    int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (sfd < 0) {
        LOG_ERR("signalfd failed: %s", strerror(errno));
        return 1;
    }

    disc_engine_t disc;
    supervisor_t sup;

    if (discover_init(&disc, &cfg, supervisor_on_device_seen,
                      supervisor_on_mem_rsp, &sup) < 0) {
        close(sfd);
        return 1;
    }
    if (supervisor_init(&sup, &cfg, &disc) < 0) {
        discover_close(&disc);
        close(sfd);
        return 1;
    }

    char dev_base[PANOD_PATH_MAX] = { 0 };
    int ifd = -1;
    if (cfg.watch_devices) {
        ifd = setup_inotify(cfg.devices_path, dev_base, sizeof(dev_base));
    }

    LOG_INF("panod started (discover_src=%u, tnp_port=%u, poll=%dms)",
            cfg.discover_src_port, cfg.tnp_port, cfg.poll_interval_ms);

    bool running = true;
    while (running) {
        uint64_t now_ms = tnp_monotonic_ms();
        if (!sup.shutting_down) {
            discover_tick(&disc, now_ms);
        }
        supervisor_tick(&sup, now_ms);

        if (sup.shutting_down && supervisor_all_stopped(&sup)) {
            break;
        }

        struct pollfd pfds[2 + DISC_MAX_SOCKS + SUP_MAX_UNITS];
        int disc_fds[DISC_MAX_SOCKS];
        int idle_fds[SUP_MAX_UNITS];
        nfds_t nfds = 0;

        pfds[nfds++] = (struct pollfd){ .fd = sfd, .events = POLLIN };
        int inot_idx = -1;
        if (ifd >= 0) {
            inot_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = ifd, .events = POLLIN };
        }
        int ndisc = discover_get_fds(&disc, disc_fds, DISC_MAX_SOCKS);
        int disc_start = (int)nfds;
        for (int i = 0; i < ndisc; i++) {
            pfds[nfds++] = (struct pollfd){ .fd = disc_fds[i], .events = POLLIN };
        }
        int nidle = supervisor_get_idle_fds(&sup, idle_fds, SUP_MAX_UNITS);
        int idle_start = (int)nfds;
        for (int i = 0; i < nidle; i++) {
            pfds[nfds++] = (struct pollfd){ .fd = idle_fds[i], .events = POLLIN };
        }

        int t_disc = sup.shutting_down ? 1000 : discover_next_timeout_ms(&disc, now_ms);
        int t_sup = supervisor_next_timeout_ms(&sup, now_ms);
        int timeout_ms = (t_disc < t_sup) ? t_disc : t_sup;

        int pr = poll(pfds, nfds, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            LOG_ERR("poll failed: %s", strerror(errno));
            break;
        }

        now_ms = tnp_monotonic_ms();

        if (pfds[0].revents & POLLIN) {
            struct signalfd_siginfo si;
            while (read(sfd, &si, sizeof(si)) == (ssize_t)sizeof(si)) {
                if (si.ssi_signo == SIGHUP) {
                    LOG_INF("SIGHUP received; reloading %s", cfg.devices_path);
                    (void)supervisor_reload_devices(&sup);
                } else if (si.ssi_signo == SIGCHLD) {
                    supervisor_on_sigchld(&sup, now_ms);
                } else if (si.ssi_signo == SIGTERM || si.ssi_signo == SIGINT) {
                    LOG_INF("signal %u received; shutting down", si.ssi_signo);
                    supervisor_begin_shutdown(&sup, now_ms);
                }
            }
        }
        if (inot_idx >= 0 && (pfds[inot_idx].revents & POLLIN)) {
            if (handle_inotify(ifd, dev_base) && !sup.shutting_down) {
                LOG_INF("detected change in %s; reloading", cfg.devices_path);
                (void)supervisor_reload_devices(&sup);
            }
        }
        if (!sup.shutting_down) {
            for (int i = 0; i < ndisc; i++) {
                if (pfds[disc_start + i].revents & POLLIN) {
                    discover_handle_fd(&disc, disc_fds[i], now_ms);
                }
            }
            for (int i = 0; i < nidle; i++) {
                if (pfds[idle_start + i].revents & POLLIN) {
                    supervisor_handle_idle_fd(&sup, idle_fds[i], now_ms);
                }
            }
        }
    }

    LOG_INF("panod stopped");
    supervisor_destroy(&sup);
    discover_close(&disc);
    if (ifd >= 0) {
        close(ifd);
    }
    close(sfd);
    return 0;
}
