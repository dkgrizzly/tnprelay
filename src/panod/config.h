#ifndef PANOD_CONFIG_H
#define PANOD_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "log.h"

#define PANOD_MAX_IFACES  16
#define PANOD_MAX_TARGETS 1024
#define PANOD_PATH_MAX    512
#define PANOD_NAME_MAX    64

typedef struct {
    char        devices_path[PANOD_PATH_MAX];
    char        interfaces[PANOD_MAX_IFACES][32];
    size_t      interface_count;
    bool        interfaces_all;
    uint32_t    targets[PANOD_MAX_TARGETS]; /* host byte order */
    size_t      target_count;
    uint16_t    discover_src_port;
    uint16_t    tnp_port;
    int         poll_interval_ms;
    int         probe_timeout_ms;
    int         offline_timeout_ms;
    int         backoff_initial_ms;
    int         backoff_max_ms;
    int         healthy_uptime_ms;
    int         stop_grace_ms;
    bool        watch_devices;
    char        user[PANOD_NAME_MAX];
    char        group[PANOD_NAME_MAX];
    log_level_t log_level;
} panod_config_t;

void panod_config_defaults(panod_config_t *cfg);
int  panod_config_load(panod_config_t *cfg, const char *path, char *errbuf, size_t errcap);
int  panod_config_parse_targets(panod_config_t *cfg, const char *csv,
                                char *errbuf, size_t errcap);

#endif /* PANOD_CONFIG_H */
