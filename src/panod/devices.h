#ifndef PANOD_DEVICES_H
#define PANOD_DEVICES_H

#include <stdbool.h>
#include <stddef.h>

#define DEVICE_CMD_MAX   1024
#define DEVICE_NAME_MAX  64

typedef struct {
    bool is_default;
    char mac[18]; /* lowercase aa:bb:cc:dd:ee:ff */
    bool enabled;
    bool autoconnect;
    char command[DEVICE_CMD_MAX];
    char user[DEVICE_NAME_MAX];
    char group[DEVICE_NAME_MAX];
    int  restart_delay_ms; /* -1 = use daemon default */
} device_entry_t;

typedef struct {
    bool            has_default;
    device_entry_t  default_entry;
    device_entry_t *entries;
    size_t          count;
    size_t          cap;
} devices_cfg_t;

void devices_cfg_init(devices_cfg_t *cfg);
void devices_cfg_free(devices_cfg_t *cfg);

/* Load /etc/panologic/devices.conf. Returns 0 on success, -1 on error. */
int  devices_cfg_load(devices_cfg_t *cfg, const char *path, char *errbuf, size_t errcap);

/* Strict lookup with NO inheritance from [default]:
 * returns exact MAC match if present, else [default] if present, else NULL. */
const device_entry_t *devices_lookup(const devices_cfg_t *cfg, const char *mac);

/* Equality check for hot-reload diffing. */
bool device_entry_equal(const device_entry_t *a, const device_entry_t *b);

/* Normalize MAC (accepts ':' or '-' separators) to lowercase aa:bb:cc:dd:ee:ff.
 * Returns 0 on success, -1 if malformed. */
int  devices_normalize_mac(const char *in, char out[18]);

#endif /* PANOD_DEVICES_H */
