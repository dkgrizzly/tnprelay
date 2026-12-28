#include "supervisor.h"
#include "argv.h"
#include "log.h"
#include "tnp/protocol.h"

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

static void unit_close_idle(sup_unit_t *u) {
    if (u->idle_open) {
        tnp_session_close(&u->idle_sess);
        u->idle_open = false;
    }
    u->idle_btn_pressed = false;
}

static void unit_reset_button(sup_unit_t *u) {
    unit_close_idle(u);
    u->dgram_pending = false;
    u->dgram_misses = 0;
    u->dgram_next_poll_ms = 0;
    u->btn_base_valid = false;
    u->btn_base = 0;
    u->idle_retry_ms = 0;
}

static void idle_irq_cb(uint32_t mask, void *ctx) {
    sup_unit_t *u = (sup_unit_t *)ctx;
    if (mask & TNP_IRQ_BUTTON) {
        LOG_INF("[%s] button interrupt received on idle session", u->mac);
        u->idle_btn_pressed = true;
    }
}

static void stop_child(sup_unit_t *u, uint64_t now_ms, bool reapply) {
    unit_reset_button(u);
    u->reapply_after_stop = reapply;
    if (u->pid > 0 && u->state != UNIT_STOPPING) {
        LOG_INF("[%s] stopping relay pid=%d (SIGTERM)", u->mac, (int)u->pid);
        (void)kill(u->pid, SIGTERM);
        u->state = UNIT_STOPPING;
        u->stop_sent_ms = now_ms;
    }
}

static int apply_priv_drop(const char *user, const char *group) {
    uid_t uid = 0;
    gid_t gid = 0;
    bool set_g = false;
    bool set_u = false;

    if (group && group[0]) {
        struct group *gr = getgrnam(group);
        if (!gr) {
            return -1;
        }
        gid = gr->gr_gid;
        set_g = true;
    }
    if (user && user[0]) {
        struct passwd *pw = getpwnam(user);
        if (!pw) {
            return -1;
        }
        uid = pw->pw_uid;
        if (!set_g) {
            gid = pw->pw_gid;
            set_g = true;
        }
        set_u = true;
        if (geteuid() == 0) {
            (void)initgroups(user, gid);
        }
    }
    if (set_g && geteuid() == 0 && setgid(gid) < 0) {
        return -1;
    }
    if (set_u && geteuid() == 0 && setuid(uid) < 0) {
        return -1;
    }
    return 0;
}

static int spawn_relay(supervisor_t *sup, sup_unit_t *u, uint64_t now_ms) {
    if (!u->has_entry || !u->entry.enabled || u->entry.command[0] == '\0') {
        return -1;
    }
    unit_reset_button(u);

    pano_unit_info_t info = {
        .ip = u->ip,
        .mac = u->mac,
        .board_id = u->board_id,
        .board_name = tnp_board_name(u->board_id),
        .fpga_rev = u->fpga_rev,
        .serial = u->serial[0] ? u->serial : "unknown",
        .tnp_port = sup->cfg->tnp_port,
    };

    char **argv = NULL;
    char errbuf[256];
    if (argv_build(u->entry.command, &info, &argv, errbuf, sizeof(errbuf)) < 0) {
        LOG_ERR("[%s] failed to parse command: %s", u->mac, errbuf);
        u->state = UNIT_BACKOFF;
        u->next_launch_ms = now_ms + (uint64_t)(u->backoff_ms > 0 ? u->backoff_ms : sup->cfg->backoff_initial_ms);
        return -1;
    }

    const char *run_user = u->entry.user[0] ? u->entry.user : sup->cfg->user;
    const char *run_group = u->entry.group[0] ? u->entry.group : sup->cfg->group;

    char board_hex[16], rev_str[24], port_str[16];
    snprintf(board_hex, sizeof(board_hex), "0x%08x", u->board_id);
    snprintf(rev_str, sizeof(rev_str), "%u.%u",
             (unsigned)((u->fpga_rev >> 16) & 0xFFFFu),
             (unsigned)(u->fpga_rev & 0xFFFFu));
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)sup->cfg->tnp_port);

    pid_t pid = fork();
    if (pid < 0) {
        LOG_ERR("[%s] fork failed: %s", u->mac, strerror(errno));
        argv_free(argv);
        u->state = UNIT_BACKOFF;
        u->next_launch_ms = now_ms + (uint64_t)sup->cfg->backoff_initial_ms;
        return -1;
    }
    if (pid == 0) {
        /* Unblock signals inherited from signalfd-masked parent */
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM);

        if (apply_priv_drop(run_user, run_group) < 0) {
            fprintf(stderr, "panod child: privilege drop failed for user='%s' group='%s'\n",
                    run_user ? run_user : "", run_group ? run_group : "");
            _exit(126);
        }

        setenv("PANO_IP", u->ip, 1);
        setenv("PANO_MAC", u->mac, 1);
        setenv("PANO_BOARD_ID", board_hex, 1);
        setenv("PANO_BOARD_NAME", info.board_name, 1);
        setenv("PANO_FPGA_REV", rev_str, 1);
        setenv("PANO_SERIAL", info.serial, 1);
        setenv("PANO_TNP_PORT", port_str, 1);

        execv(argv[0], argv);
        fprintf(stderr, "panod child: execv('%s') failed: %s\n", argv[0], strerror(errno));
        _exit(127);
    }

    u->pid = pid;
    u->state = UNIT_RUNNING;
    u->started_ms = now_ms;
    u->reapply_after_stop = false;
    LOG_INF("[%s] launched relay pid=%d ip=%s cmd='%s'",
            u->mac, (int)pid, u->ip, argv[0]);
    argv_free(argv);
    return 0;
}

static void apply_policy(supervisor_t *sup, sup_unit_t *u, uint64_t now_ms) {
    if (sup->shutting_down) {
        return;
    }
    const device_entry_t *resolved = devices_lookup(&sup->devices, u->mac);
    if (!resolved) {
        if (u->pid > 0) {
            stop_child(u, now_ms, true);
            return;
        }
        unit_reset_button(u);
        u->has_entry = false;
        u->state = UNIT_UNCONFIGURED;
        LOG_INF("[%s] no matching section in devices.conf (ignoring)", u->mac);
        return;
    }

    if (!resolved->enabled) {
        if (u->pid > 0) {
            stop_child(u, now_ms, true);
            return;
        }
        unit_reset_button(u);
        u->has_entry = true;
        u->entry = *resolved;
        u->state = UNIT_DISABLED;
        LOG_INF("[%s] disabled by configuration", u->mac);
        return;
    }

    if (u->pid > 0) {
        if (u->has_entry && device_entry_equal(&u->entry, resolved)) {
            /* Unchanged active relay stays alive */
            return;
        }
        LOG_INF("[%s] config changed, restarting relay", u->mac);
        u->entry = *resolved;
        u->has_entry = true;
        stop_child(u, now_ms, true);
        return;
    }

    bool changed = !u->has_entry || !device_entry_equal(&u->entry, resolved);
    u->entry = *resolved;
    u->has_entry = true;
    if (changed || u->backoff_ms <= 0) {
        u->backoff_ms = (resolved->restart_delay_ms >= 0)
                        ? resolved->restart_delay_ms
                        : sup->cfg->backoff_initial_ms;
    }

    if (resolved->autoconnect) {
        (void)spawn_relay(sup, u, now_ms);
    } else if (u->state != UNIT_WAIT_BUTTON_DGRAM && u->state != UNIT_WAIT_BUTTON_SESSION) {
        unit_reset_button(u);
        u->state = UNIT_WAIT_BUTTON_DGRAM;
        u->dgram_next_poll_ms = now_ms;
        LOG_INF("[%s] waiting for button press (autoconnect=false, trying DGRAM 0x00ff)", u->mac);
    }
}

int supervisor_init(supervisor_t *sup, const panod_config_t *cfg, disc_engine_t *disc) {
    memset(sup, 0, sizeof(*sup));
    sup->cfg = cfg;
    sup->disc = disc;
    devices_cfg_init(&sup->devices);

    char errbuf[256];
    if (devices_cfg_load(&sup->devices, cfg->devices_path, errbuf, sizeof(errbuf)) < 0) {
        LOG_ERR("failed to load %s: %s", cfg->devices_path, errbuf);
        return -1;
    }
    LOG_INF("loaded %s (%zu MAC section(s), default=%s)",
            cfg->devices_path, sup->devices.count,
            sup->devices.has_default ? "yes" : "no");
    return 0;
}

void supervisor_destroy(supervisor_t *sup) {
    if (!sup) {
        return;
    }
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        if (sup->units[i].used) {
            unit_close_idle(&sup->units[i]);
        }
    }
    devices_cfg_free(&sup->devices);
}

int supervisor_reload_devices(supervisor_t *sup) {
    devices_cfg_t fresh;
    char errbuf[256];
    if (devices_cfg_load(&fresh, sup->cfg->devices_path, errbuf, sizeof(errbuf)) < 0) {
        LOG_ERR("reload rejected (%s): %s; keeping previous config",
                sup->cfg->devices_path, errbuf);
        return -1;
    }
    devices_cfg_free(&sup->devices);
    sup->devices = fresh;
    LOG_INF("reloaded %s (%zu MAC section(s), default=%s)",
            sup->cfg->devices_path, sup->devices.count,
            sup->devices.has_default ? "yes" : "no");

    uint64_t now_ms = tnp_monotonic_ms();
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        if (sup->units[i].used) {
            apply_policy(sup, &sup->units[i], now_ms);
        }
    }
    return 0;
}

static sup_unit_t *find_or_add_unit(supervisor_t *sup, const char *mac) {
    sup_unit_t *free_slot = NULL;
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        sup_unit_t *u = &sup->units[i];
        if (u->used) {
            if (strcmp(u->mac, mac) == 0) {
                return u;
            }
        } else if (!free_slot) {
            free_slot = u;
        }
    }
    if (!free_slot) {
        return NULL;
    }
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->used = true;
    snprintf(free_slot->mac, sizeof(free_slot->mac), "%s", mac);
    tnp_session_init(&free_slot->idle_sess);
    return free_slot;
}

void supervisor_on_device_seen(const char *mac, const char *ip,
                              uint32_t board_id, uint32_t fpga_rev,
                              uint32_t peer_ip, const char *serial, void *ctx) {
    supervisor_t *sup = (supervisor_t *)ctx;
    if (!sup || sup->shutting_down) {
        return;
    }
    char norm[18];
    if (devices_normalize_mac(mac, norm) < 0) {
        return;
    }
    uint64_t now_ms = tnp_monotonic_ms();
    sup_unit_t *u = find_or_add_unit(sup, norm);
    if (!u) {
        LOG_WRN("unit table full (%d), ignoring %s", SUP_MAX_UNITS, norm);
        return;
    }

    bool is_new = (u->ip[0] == '\0');
    bool ip_changed = (!is_new && strcmp(u->ip, ip) != 0);

    snprintf(u->ip, sizeof(u->ip), "%s", ip);
    u->board_id = board_id;
    u->fpga_rev = fpga_rev;
    u->peer_ip = peer_ip;
    snprintf(u->serial, sizeof(u->serial), "%s", (serial && serial[0]) ? serial : "unknown");
    u->last_seen_ms = now_ms;

    if (is_new) {
        LOG_INF("discovered %s ip=%s board=0x%08x (%s) rev=%u.%u serial=%s",
                u->mac, u->ip, u->board_id, tnp_board_name(u->board_id),
                (unsigned)((u->fpga_rev >> 16) & 0xFFFFu),
                (unsigned)(u->fpga_rev & 0xFFFFu), u->serial);
        apply_policy(sup, u, now_ms);
    } else if (ip_changed) {
        LOG_INF("[%s] IP changed to %s", u->mac, u->ip);
        if (u->pid > 0) {
            stop_child(u, now_ms, true);
        } else {
            unit_reset_button(u);
            apply_policy(sup, u, now_ms);
        }
    }
}

void supervisor_on_mem_rsp(const char *ip, uint32_t addr,
                           uint16_t tid, uint32_t val, void *ctx) {
    supervisor_t *sup = (supervisor_t *)ctx;
    if (!sup || addr != TNP_MEM_BUTTON_CNT) {
        return;
    }
    uint64_t now_ms = tnp_monotonic_ms();
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        sup_unit_t *u = &sup->units[i];
        if (!u->used || u->state != UNIT_WAIT_BUTTON_DGRAM) {
            continue;
        }
        if (strcmp(u->ip, ip) != 0 || !u->dgram_pending || u->dgram_tid != tid) {
            continue;
        }
        u->dgram_pending = false;
        u->dgram_misses = 0;
        u->last_seen_ms = now_ms;
        if (!u->btn_base_valid) {
            u->btn_base_valid = true;
            u->btn_base = val;
            LOG_DBG("[%s] DGRAM button baseline=0x%08x", u->mac, val);
        } else if (val != u->btn_base) {
            LOG_INF("[%s] button press detected via DGRAM 0x00ff (0x%08x -> 0x%08x)",
                    u->mac, u->btn_base, val);
            (void)spawn_relay(sup, u, now_ms);
        }
        break;
    }
}

void supervisor_on_sigchld(supervisor_t *sup, uint64_t now_ms) {
    int status = 0;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
            sup_unit_t *u = &sup->units[i];
            if (!u->used || u->pid != pid) {
                continue;
            }
            u->pid = 0;
            uint64_t uptime = (now_ms >= u->started_ms) ? (now_ms - u->started_ms) : 0;
            if (WIFEXITED(status)) {
                LOG_INF("[%s] relay pid=%d exited status=%d uptime=%llums",
                        u->mac, (int)pid, WEXITSTATUS(status), (unsigned long long)uptime);
            } else if (WIFSIGNALED(status)) {
                LOG_INF("[%s] relay pid=%d killed by sig=%d uptime=%llums",
                        u->mac, (int)pid, WTERMSIG(status), (unsigned long long)uptime);
            }

            if (sup->shutting_down) {
                u->state = UNIT_DISABLED;
                break;
            }
            if (u->state == UNIT_STOPPING && u->reapply_after_stop) {
                u->reapply_after_stop = false;
                u->state = UNIT_UNCONFIGURED;
                apply_policy(sup, u, now_ms);
                break;
            }
            /* Unexpected exit: apply backoff if autoconnect, else wait for button again */
            if (!u->has_entry || !u->entry.enabled) {
                u->state = UNIT_DISABLED;
            } else if (!u->entry.autoconnect) {
                unit_reset_button(u);
                u->state = UNIT_WAIT_BUTTON_DGRAM;
                u->dgram_next_poll_ms = now_ms + 500u;
                LOG_INF("[%s] relay ended; returning to button wait", u->mac);
            } else {
                int delay;
                if (u->entry.restart_delay_ms >= 0) {
                    delay = u->entry.restart_delay_ms;
                } else if (uptime >= (uint64_t)sup->cfg->healthy_uptime_ms) {
                    u->backoff_ms = sup->cfg->backoff_initial_ms;
                    delay = u->backoff_ms;
                } else {
                    delay = u->backoff_ms > 0 ? u->backoff_ms : sup->cfg->backoff_initial_ms;
                    int next = delay * 2;
                    u->backoff_ms = (next > sup->cfg->backoff_max_ms)
                                    ? sup->cfg->backoff_max_ms : next;
                }
                u->state = UNIT_BACKOFF;
                u->next_launch_ms = now_ms + (uint64_t)delay;
                LOG_INF("[%s] restarting relay in %dms", u->mac, delay);
            }
            break;
        }
    }
}

void supervisor_begin_shutdown(supervisor_t *sup, uint64_t now_ms) {
    sup->shutting_down = true;
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        sup_unit_t *u = &sup->units[i];
        if (!u->used) {
            continue;
        }
        unit_close_idle(u);
        if (u->pid > 0) {
            stop_child(u, now_ms, false);
        }
    }
}

bool supervisor_all_stopped(const supervisor_t *sup) {
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        if (sup->units[i].used && sup->units[i].pid > 0) {
            return false;
        }
    }
    return true;
}

int supervisor_get_idle_fds(const supervisor_t *sup, int *fds, int max_fds) {
    int n = 0;
    for (size_t i = 0; i < SUP_MAX_UNITS && n < max_fds; i++) {
        const sup_unit_t *u = &sup->units[i];
        if (u->used && u->state == UNIT_WAIT_BUTTON_SESSION && u->idle_open) {
            int fd = tnp_session_fd(&u->idle_sess);
            if (fd >= 0) {
                fds[n++] = fd;
            }
        }
    }
    return n;
}

void supervisor_handle_idle_fd(supervisor_t *sup, int fd, uint64_t now_ms) {
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        sup_unit_t *u = &sup->units[i];
        if (!u->used || u->state != UNIT_WAIT_BUTTON_SESSION || !u->idle_open) {
            continue;
        }
        if (tnp_session_fd(&u->idle_sess) != fd) {
            continue;
        }
        int r = tnp_session_poll(&u->idle_sess, 0);
        if (r < 0) {
            LOG_WRN("[%s] idle TNP session dropped; will retry", u->mac);
            unit_close_idle(u);
            u->idle_retry_ms = now_ms + 1000u;
            return;
        }
        if (u->idle_btn_pressed) {
            LOG_INF("[%s] releasing idle session (RST) and launching relay", u->mac);
            unit_close_idle(u);
            (void)spawn_relay(sup, u, now_ms);
        }
        return;
    }
}

void supervisor_tick(supervisor_t *sup, uint64_t now_ms) {
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        sup_unit_t *u = &sup->units[i];
        if (!u->used) {
            continue;
        }

        if (u->state == UNIT_STOPPING && u->pid > 0) {
            if (now_ms >= u->stop_sent_ms + (uint64_t)sup->cfg->stop_grace_ms) {
                LOG_WRN("[%s] relay pid=%d ignored SIGTERM, sending SIGKILL",
                        u->mac, (int)u->pid);
                (void)kill(u->pid, SIGKILL);
                u->stop_sent_ms = now_ms;
            }
            continue;
        }
        if (sup->shutting_down) {
            continue;
        }

        if (u->state == UNIT_BACKOFF && now_ms >= u->next_launch_ms) {
            (void)spawn_relay(sup, u, now_ms);
            continue;
        }

        if (u->state == UNIT_WAIT_BUTTON_DGRAM) {
            if (u->dgram_pending && now_ms >= u->dgram_deadline_ms) {
                u->dgram_pending = false;
                u->dgram_misses++;
                LOG_DBG("[%s] DGRAM 0x00ff timeout (%d/2)", u->mac, u->dgram_misses);
                if (u->dgram_misses >= 2) {
                    LOG_INF("[%s] DGRAM 0x00ff unresponsive; falling back to idle TNP session",
                            u->mac);
                    u->state = UNIT_WAIT_BUTTON_SESSION;
                    u->idle_retry_ms = now_ms;
                    continue;
                }
            }
            if (!u->dgram_pending && now_ms >= u->dgram_next_poll_ms) {
                uint16_t tid = 0;
                if (discover_send_mem_read(sup->disc, u->ip, TNP_MEM_BUTTON_CNT, &tid) == 0) {
                    u->dgram_pending = true;
                    u->dgram_tid = tid;
                    u->dgram_deadline_ms = now_ms + (uint64_t)sup->cfg->probe_timeout_ms;
                }
                u->dgram_next_poll_ms = now_ms + 500u;
            }
            continue;
        }

        if (u->state == UNIT_WAIT_BUTTON_SESSION) {
            if (!u->idle_open) {
                if (now_ms < u->idle_retry_ms) {
                    continue;
                }
                tnp_session_init(&u->idle_sess);
                tnp_session_set_irq_cb(&u->idle_sess, idle_irq_cb, u);
                if (tnp_session_connect(&u->idle_sess, u->ip, sup->cfg->tnp_port,
                                        sup->cfg->probe_timeout_ms) < 0) {
                    LOG_DBG("[%s] idle session connect failed: %s", u->mac, strerror(errno));
                    u->idle_retry_ms = now_ms + 2000u;
                    continue;
                }
                u->idle_open = true;
                (void)tnp_session_cfg_write(&u->idle_sess, TNP_CFG_WATCHDOG, 0u,
                                            sup->cfg->probe_timeout_ms);
                uint32_t btn = 0;
                if (tnp_session_mem_read(&u->idle_sess, TNP_MEM_BUTTON_CNT, &btn,
                                         sup->cfg->probe_timeout_ms) == 0) {
                    u->btn_base_valid = true;
                    u->btn_base = btn;
                }
                u->idle_next_poll_ms = now_ms + 500u;
                LOG_INF("[%s] idle TNP session active; waiting for button interrupt/counter",
                        u->mac);
            }
            if (u->idle_btn_pressed) {
                unit_close_idle(u);
                (void)spawn_relay(sup, u, now_ms);
                continue;
            }
            if (now_ms >= u->idle_next_poll_ms) {
                uint32_t btn = 0;
                if (tnp_session_mem_read(&u->idle_sess, TNP_MEM_BUTTON_CNT, &btn,
                                         sup->cfg->probe_timeout_ms) < 0) {
                    LOG_WRN("[%s] idle session poll failed; reconnecting", u->mac);
                    unit_close_idle(u);
                    u->idle_retry_ms = now_ms + 1000u;
                    continue;
                }
                u->idle_next_poll_ms = now_ms + 500u;
                if (u->idle_btn_pressed ||
                    (u->btn_base_valid && btn != u->btn_base)) {
                    LOG_INF("[%s] button press detected on idle session", u->mac);
                    unit_close_idle(u);
                    (void)spawn_relay(sup, u, now_ms);
                    continue;
                }
                u->btn_base_valid = true;
                u->btn_base = btn;
            }
        }
    }
}

int supervisor_next_timeout_ms(const supervisor_t *sup, uint64_t now_ms) {
    int best = 1000;
    for (size_t i = 0; i < SUP_MAX_UNITS; i++) {
        const sup_unit_t *u = &sup->units[i];
        if (!u->used) {
            continue;
        }
        uint64_t target = 0;
        if (u->state == UNIT_STOPPING) {
            target = u->stop_sent_ms + (uint64_t)sup->cfg->stop_grace_ms;
        } else if (u->state == UNIT_BACKOFF) {
            target = u->next_launch_ms;
        } else if (u->state == UNIT_WAIT_BUTTON_DGRAM) {
            target = u->dgram_pending ? u->dgram_deadline_ms : u->dgram_next_poll_ms;
        } else if (u->state == UNIT_WAIT_BUTTON_SESSION) {
            target = u->idle_open ? u->idle_next_poll_ms : u->idle_retry_ms;
        } else {
            continue;
        }
        if (now_ms >= target) {
            return 0;
        }
        uint64_t diff = target - now_ms;
        if (diff < (uint64_t)best) {
            best = (int)diff;
        }
    }
    return best;
}
