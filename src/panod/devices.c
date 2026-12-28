#include "devices.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

static int parse_bool(const char *s, bool *out) {
    if (strcasecmp(s, "true") == 0 || strcasecmp(s, "yes") == 0 ||
        strcasecmp(s, "1") == 0 || strcasecmp(s, "on") == 0) {
        *out = true;
        return 0;
    }
    if (strcasecmp(s, "false") == 0 || strcasecmp(s, "no") == 0 ||
        strcasecmp(s, "0") == 0 || strcasecmp(s, "off") == 0) {
        *out = false;
        return 0;
    }
    return -1;
}

int devices_normalize_mac(const char *in, char out[18]) {
    if (!in || !out) {
        return -1;
    }
    unsigned int b[6];
    char sep = '\0';
    const char *p = in;
    for (int i = 0; i < 6; i++) {
        if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) {
            return -1;
        }
        char hex[3] = { p[0], p[1], '\0' };
        b[i] = (unsigned int)strtoul(hex, NULL, 16);
        p += 2;
        if (i < 5) {
            if (*p != ':' && *p != '-') {
                return -1;
            }
            if (sep == '\0') {
                sep = *p;
            } else if (*p != sep) {
                return -1;
            }
            p++;
        }
    }
    if (*p != '\0') {
        return -1;
    }
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
             b[0], b[1], b[2], b[3], b[4], b[5]);
    return 0;
}

void devices_cfg_init(devices_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
}

void devices_cfg_free(devices_cfg_t *cfg) {
    if (!cfg) {
        return;
    }
    free(cfg->entries);
    memset(cfg, 0, sizeof(*cfg));
}

static void entry_defaults(device_entry_t *e) {
    memset(e, 0, sizeof(*e));
    e->enabled = true;
    e->autoconnect = true;
    e->restart_delay_ms = -1;
}

static int validate_entry(const device_entry_t *e, const char *path, int lineno,
                          char *errbuf, size_t errcap) {
    if (!e) {
        return 0;
    }
    if (e->enabled && e->command[0] == '\0') {
        const char *name = e->is_default ? "default" : e->mac;
        snprintf(errbuf, errcap, "%s:%d: section [%s] is enabled but missing 'command'",
                 path, lineno, name);
        return -1;
    }
    return 0;
}

int devices_cfg_load(devices_cfg_t *cfg, const char *path, char *errbuf, size_t errcap) {
    devices_cfg_init(cfg);
    FILE *fp = fopen(path, "r");
    if (!fp) {
        snprintf(errbuf, errcap, "cannot open '%s': %s", path, strerror(errno));
        return -1;
    }

    char line[4096];
    int lineno = 0;
    int sec_start_line = 0;
    device_entry_t *cur = NULL;
    int rc = 0;

    while (fgets(line, sizeof(line), fp)) {
        lineno++;
        char *s = trim(line);
        if (*s == '\0' || *s == '#' || *s == ';') {
            continue;
        }
        if (*s == '[') {
            if (cur && validate_entry(cur, path, sec_start_line, errbuf, errcap) < 0) {
                rc = -1;
                break;
            }
            char *rb = strchr(s, ']');
            if (!rb || *(trim(rb + 1)) != '\0') {
                snprintf(errbuf, errcap, "%s:%d: malformed section header", path, lineno);
                rc = -1;
                break;
            }
            *rb = '\0';
            char *sec = trim(s + 1);
            sec_start_line = lineno;
            if (strcasecmp(sec, "default") == 0) {
                if (cfg->has_default) {
                    snprintf(errbuf, errcap, "%s:%d: duplicate [default] section", path, lineno);
                    rc = -1;
                    break;
                }
                cfg->has_default = true;
                cur = &cfg->default_entry;
                entry_defaults(cur);
                cur->is_default = true;
                continue;
            }

            char norm[18];
            if (devices_normalize_mac(sec, norm) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid MAC section '[%s]'", path, lineno, sec);
                rc = -1;
                break;
            }
            for (size_t i = 0; i < cfg->count; i++) {
                if (strcmp(cfg->entries[i].mac, norm) == 0) {
                    snprintf(errbuf, errcap, "%s:%d: duplicate section [%s]", path, lineno, norm);
                    rc = -1;
                    break;
                }
            }
            if (rc < 0) {
                break;
            }
            if (cfg->count == cfg->cap) {
                size_t ncap = cfg->cap ? cfg->cap * 2u : 16u;
                device_entry_t *nptr = realloc(cfg->entries, ncap * sizeof(*nptr));
                if (!nptr) {
                    snprintf(errbuf, errcap, "out of memory");
                    rc = -1;
                    break;
                }
                cfg->entries = nptr;
                cfg->cap = ncap;
            }
            cur = &cfg->entries[cfg->count++];
            entry_defaults(cur);
            strcpy(cur->mac, norm);
            continue;
        }

        if (!cur) {
            snprintf(errbuf, errcap, "%s:%d: key outside section", path, lineno);
            rc = -1;
            break;
        }
        char *eq = strchr(s, '=');
        if (!eq) {
            snprintf(errbuf, errcap, "%s:%d: expected key = value", path, lineno);
            rc = -1;
            break;
        }
        *eq = '\0';
        char *key = trim(s);
        char *val = trim(eq + 1);

        if (strcasecmp(key, "enabled") == 0) {
            if (parse_bool(val, &cur->enabled) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid boolean '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "autoconnect") == 0) {
            if (parse_bool(val, &cur->autoconnect) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid boolean '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "command") == 0) {
            if (strlen(val) >= sizeof(cur->command)) {
                snprintf(errbuf, errcap, "%s:%d: command too long", path, lineno);
                rc = -1;
                break;
            }
            strcpy(cur->command, val);
        } else if (strcasecmp(key, "user") == 0) {
            snprintf(cur->user, sizeof(cur->user), "%s", val);
        } else if (strcasecmp(key, "group") == 0) {
            snprintf(cur->group, sizeof(cur->group), "%s", val);
        } else if (strcasecmp(key, "restart_delay_ms") == 0) {
            char *end = NULL;
            errno = 0;
            long v = strtol(val, &end, 10);
            if (errno != 0 || end == val || *end != '\0' || v < 0 || v > 3600000) {
                snprintf(errbuf, errcap, "%s:%d: invalid restart_delay_ms '%s'",
                         path, lineno, val);
                rc = -1;
                break;
            }
            cur->restart_delay_ms = (int)v;
        } else {
            snprintf(errbuf, errcap, "%s:%d: unknown key '%s'", path, lineno, key);
            rc = -1;
            break;
        }
    }

    if (rc == 0 && cur && validate_entry(cur, path, sec_start_line, errbuf, errcap) < 0) {
        rc = -1;
    }

    fclose(fp);
    if (rc < 0) {
        devices_cfg_free(cfg);
    }
    return rc;
}

const device_entry_t *devices_lookup(const devices_cfg_t *cfg, const char *mac) {
    if (!cfg || !mac) {
        return NULL;
    }
    char norm[18];
    if (devices_normalize_mac(mac, norm) == 0) {
        for (size_t i = 0; i < cfg->count; i++) {
            if (strcmp(cfg->entries[i].mac, norm) == 0) {
                return &cfg->entries[i];
            }
        }
    }
    if (cfg->has_default) {
        return &cfg->default_entry;
    }
    return NULL;
}

bool device_entry_equal(const device_entry_t *a, const device_entry_t *b) {
    if (a == b) {
        return true;
    }
    if (!a || !b) {
        return false;
    }
    return a->enabled == b->enabled &&
           a->autoconnect == b->autoconnect &&
           a->restart_delay_ms == b->restart_delay_ms &&
           strcmp(a->command, b->command) == 0 &&
           strcmp(a->user, b->user) == 0 &&
           strcmp(a->group, b->group) == 0;
}
