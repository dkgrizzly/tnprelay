#ifndef PANOD_DISCOVER_H
#define PANOD_DISCOVER_H

#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config.h"

#define DISC_MAX_SOCKS   16
#define DISC_MAX_PROBES  128

typedef void (*disc_device_cb_t)(const char *mac, const char *ip,
                                 uint32_t board_id, uint32_t fpga_rev,
                                 uint32_t peer_ip, const char *serial,
                                 void *ctx);
typedef void (*disc_mem_rsp_cb_t)(const char *ip, uint32_t addr,
                                  uint16_t tid, uint32_t val, void *ctx);

typedef struct {
    int                fd;
    struct in_addr     local_ip;
    struct in_addr     bcast_ip;
    char               ifname[32];
    bool               is_unicast;
    bool               is_loopback;
} disc_sock_t;

typedef struct {
    bool     used;
    char     ip[16];
    uint32_t ip_host;
    uint64_t last_seen_ms;
    uint64_t meta_time_ms;
    uint64_t meta_req_ms;
    uint32_t have_mask;
    uint32_t board_id;
    uint32_t fpga_rev;
    uint32_t mac_hi;
    uint32_t mac_lo;
    uint32_t peer_ip;
    uint32_t serial_words[4];
    char     mac[18];
    char     serial[17];
    bool     meta_sent_serial;
    bool     notified;
} disc_probe_t;

typedef struct {
    const panod_config_t *cfg;
    disc_sock_t           socks[DISC_MAX_SOCKS];
    size_t                sock_count;
    int                   unicast_idx; /* -1 if none */
    uint16_t              next_seq;
    uint16_t              next_tid;
    uint64_t              next_poll_ms;
    size_t                target_cursor;
    disc_probe_t          probes[DISC_MAX_PROBES];
    disc_device_cb_t      on_device;
    disc_mem_rsp_cb_t     on_mem_rsp;
    void                 *cb_ctx;
} disc_engine_t;

int  discover_init(disc_engine_t *d, const panod_config_t *cfg,
                   disc_device_cb_t on_device, disc_mem_rsp_cb_t on_mem_rsp, void *ctx);
void discover_close(disc_engine_t *d);
int  discover_get_fds(const disc_engine_t *d, int *fds, int max_fds);
void discover_handle_fd(disc_engine_t *d, int fd, uint64_t now_ms);
void discover_tick(disc_engine_t *d, uint64_t now_ms);
int  discover_next_timeout_ms(const disc_engine_t *d, uint64_t now_ms);

/* Send a connectionless DGRAM EP0 MemRead to a specific IP */
int  discover_send_mem_read(disc_engine_t *d, const char *ip, uint32_t addr, uint16_t *out_tid);

#endif /* PANOD_DISCOVER_H */
