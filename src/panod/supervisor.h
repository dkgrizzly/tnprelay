#ifndef PANOD_SUPERVISOR_H
#define PANOD_SUPERVISOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "config.h"
#include "devices.h"
#include "discover.h"
#include "tnp/session.h"

#define SUP_MAX_UNITS 64

typedef enum {
    UNIT_UNCONFIGURED = 0,
    UNIT_DISABLED,
    UNIT_WAIT_BUTTON_DGRAM,
    UNIT_WAIT_BUTTON_SESSION,
    UNIT_BACKOFF,
    UNIT_RUNNING,
    UNIT_STOPPING
} unit_state_t;

typedef struct {
    bool            used;
    unit_state_t    state;
    char            mac[18];
    char            ip[16];
    uint32_t        board_id;
    uint32_t        fpga_rev;
    uint32_t        peer_ip;
    char            serial[17];
    uint64_t        last_seen_ms;

    bool            has_entry;
    device_entry_t  entry;

    /* Child process supervision */
    pid_t           pid;
    uint64_t        started_ms;
    uint64_t        stop_sent_ms;
    int             backoff_ms;
    uint64_t        next_launch_ms;
    bool            reapply_after_stop;

    /* Button watcher (autoconnect = false) */
    bool            dgram_pending;
    uint16_t        dgram_tid;
    uint64_t        dgram_deadline_ms;
    uint64_t        dgram_next_poll_ms;
    int             dgram_misses;
    bool            btn_base_valid;
    uint32_t        btn_base;

    tnp_session_t   idle_sess;
    bool            idle_open;
    uint64_t        idle_next_poll_ms;
    uint64_t        idle_retry_ms;
    bool            idle_btn_pressed;
} sup_unit_t;

typedef struct {
    const panod_config_t *cfg;
    disc_engine_t        *disc;
    devices_cfg_t         devices;
    sup_unit_t            units[SUP_MAX_UNITS];
    bool                  shutting_down;
} supervisor_t;

int  supervisor_init(supervisor_t *sup, const panod_config_t *cfg, disc_engine_t *disc);
void supervisor_destroy(supervisor_t *sup);

/* Reload devices.conf atomically; keeps previous config on parse error. */
int  supervisor_reload_devices(supervisor_t *sup);

void supervisor_on_device_seen(const char *mac, const char *ip,
                               uint32_t board_id, uint32_t fpga_rev,
                               uint32_t peer_ip, const char *serial, void *ctx);
void supervisor_on_mem_rsp(const char *ip, uint32_t addr,
                           uint16_t tid, uint32_t val, void *ctx);
void supervisor_on_sigchld(supervisor_t *sup, uint64_t now_ms);
void supervisor_begin_shutdown(supervisor_t *sup, uint64_t now_ms);
bool supervisor_all_stopped(const supervisor_t *sup);

int  supervisor_get_idle_fds(const supervisor_t *sup, int *fds, int max_fds);
void supervisor_handle_idle_fd(supervisor_t *sup, int fd, uint64_t now_ms);
void supervisor_tick(supervisor_t *sup, uint64_t now_ms);
int  supervisor_next_timeout_ms(const supervisor_t *sup, uint64_t now_ms);

#endif /* PANOD_SUPERVISOR_H */
