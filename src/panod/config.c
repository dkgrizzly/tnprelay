#include "config.h"
#include "tnp/protocol.h"

#include <arpa/inet.h>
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

static int parse_int_range(const char *s, int min_v, int max_v, int *out) {
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < min_v || v > max_v) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

void panod_config_defaults(panod_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->devices_path, sizeof(cfg->devices_path), "/etc/panologic/devices.conf");
    cfg->interfaces_all = true;
    cfg->discover_src_port = TNP_DISCOVER_SRC_PORT;
    cfg->tnp_port = TNP_STREAM_PORT;
    cfg->poll_interval_ms = 2000;
    cfg->probe_timeout_ms = 500;
    cfg->offline_timeout_ms = 15000;
    cfg->backoff_initial_ms = 1000;
    cfg->backoff_max_ms = 30000;
    cfg->healthy_uptime_ms = 10000;
    cfg->stop_grace_ms = 3000;
    cfg->watch_devices = true;
    cfg->log_level = PANOD_LOG_INFO;
}

static int parse_interfaces(panod_config_t *cfg, const char *csv, char *errbuf, size_t errcap) {
    cfg->interface_count = 0;
    cfg->interfaces_all = false;

    char copy[512];
    if (strlen(csv) >= sizeof(copy)) {
        snprintf(errbuf, errcap, "interfaces list too long");
        return -1;
    }
    strcpy(copy, csv);
    char *p = trim(copy);
    if (*p == '\0' || strcasecmp(p, "all") == 0) {
        cfg->interfaces_all = true;
        return 0;
    }

    char *save = NULL;
    for (char *tok = strtok_r(p, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        tok = trim(tok);
        if (*tok == '\0') {
            continue;
        }
        if (strcasecmp(tok, "all") == 0) {
            cfg->interfaces_all = true;
            cfg->interface_count = 0;
            return 0;
        }
        if (cfg->interface_count >= PANOD_MAX_IFACES) {
            snprintf(errbuf, errcap, "too many interfaces (max %d)", PANOD_MAX_IFACES);
            return -1;
        }
        snprintf(cfg->interfaces[cfg->interface_count],
                 sizeof(cfg->interfaces[0]), "%s", tok);
        cfg->interface_count++;
    }
    return 0;
}

int panod_config_parse_targets(panod_config_t *cfg, const char *csv,
                               char *errbuf, size_t errcap) {
    cfg->target_count = 0;
    if (!csv) {
        return 0;
    }
    char copy[2048];
    if (strlen(csv) >= sizeof(copy)) {
        snprintf(errbuf, errcap, "targets list too long");
        return -1;
    }
    strcpy(copy, csv);
    char *p = trim(copy);
    if (*p == '\0') {
        return 0;
    }

    char *save = NULL;
    for (char *tok = strtok_r(p, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        tok = trim(tok);
        if (*tok == '\0') {
            continue;
        }
        char *slash = strchr(tok, '/');
        if (!slash) {
            struct in_addr ina;
            if (inet_pton(AF_INET, tok, &ina) != 1) {
                snprintf(errbuf, errcap, "invalid target IP '%s'", tok);
                return -1;
            }
            if (cfg->target_count >= PANOD_MAX_TARGETS) {
                snprintf(errbuf, errcap, "too many targets (max %d)", PANOD_MAX_TARGETS);
                return -1;
            }
            cfg->targets[cfg->target_count++] = ntohl(ina.s_addr);
        } else {
            *slash = '\0';
            int prefix = 0;
            if (parse_int_range(slash + 1, 0, 32, &prefix) < 0) {
                snprintf(errbuf, errcap, "invalid CIDR prefix '/%s'", slash + 1);
                return -1;
            }
            struct in_addr ina;
            if (inet_pton(AF_INET, tok, &ina) != 1) {
                snprintf(errbuf, errcap, "invalid CIDR base IP '%s'", tok);
                return -1;
            }
            uint32_t base = ntohl(ina.s_addr);
            uint32_t mask = (prefix == 0) ? 0u : (0xFFFFFFFFu << (32 - prefix));
            uint32_t net = base & mask;
            uint32_t host_count = (prefix == 32) ? 1u : (1u << (32 - prefix));
            if (prefix <= 21 || host_count > PANOD_MAX_TARGETS) {
                snprintf(errbuf, errcap, "CIDR '%s/%d' exceeds max %d targets",
                         tok, prefix, PANOD_MAX_TARGETS);
                return -1;
            }
            uint32_t start = (prefix <= 30) ? (net + 1u) : net;
            uint32_t end = (prefix <= 30) ? (net + host_count - 1u) : (net + host_count);
            for (uint32_t ip = start; ip < end; ip++) {
                if (cfg->target_count >= PANOD_MAX_TARGETS) {
                    snprintf(errbuf, errcap, "too many expanded targets (max %d)",
                             PANOD_MAX_TARGETS);
                    return -1;
                }
                cfg->targets[cfg->target_count++] = ip;
            }
        }
    }
    return 0;
}

int panod_config_load(panod_config_t *cfg, const char *path, char *errbuf, size_t errcap) {
    panod_config_defaults(cfg);
    FILE *fp = fopen(path, "r");
    if (!fp) {
        snprintf(errbuf, errcap, "cannot open '%s': %s", path, strerror(errno));
        return -1;
    }

    char line[4096];
    int lineno = 0;
    bool in_section = false;
    int rc = 0;

    while (fgets(line, sizeof(line), fp)) {
        lineno++;
        char *s = trim(line);
        if (*s == '\0' || *s == '#' || *s == ';') {
            continue;
        }
        if (*s == '[') {
            char *rb = strchr(s, ']');
            if (!rb || *(trim(rb + 1)) != '\0') {
                snprintf(errbuf, errcap, "%s:%d: malformed section header", path, lineno);
                rc = -1;
                break;
            }
            *rb = '\0';
            char *sec = trim(s + 1);
            if (strcasecmp(sec, "discovery") == 0 || strcasecmp(sec, "panod") == 0) {
                in_section = true;
                continue;
            }
            snprintf(errbuf, errcap, "%s:%d: unknown section '[%s]' (expected [discovery])",
                     path, lineno, sec);
            rc = -1;
            break;
        }
        if (!in_section) {
            snprintf(errbuf, errcap, "%s:%d: key outside [discovery] section", path, lineno);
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

        if (strcasecmp(key, "devices") == 0) {
            if (strlen(val) >= sizeof(cfg->devices_path)) {
                snprintf(errbuf, errcap, "%s:%d: devices path too long", path, lineno);
                rc = -1;
                break;
            }
            strcpy(cfg->devices_path, val);
        } else if (strcasecmp(key, "interfaces") == 0) {
            if (parse_interfaces(cfg, val, errbuf, errcap) < 0) {
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "targets") == 0) {
            if (panod_config_parse_targets(cfg, val, errbuf, errcap) < 0) {
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "discover_src_port") == 0) {
            int p = 0;
            if (parse_int_range(val, 1, 65535, &p) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid discover_src_port '%s'", path, lineno, val);
                rc = -1;
                break;
            }
            cfg->discover_src_port = (uint16_t)p;
        } else if (strcasecmp(key, "tnp_port") == 0) {
            int p = 0;
            if (parse_int_range(val, 1, 65535, &p) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid tnp_port '%s'", path, lineno, val);
                rc = -1;
                break;
            }
            cfg->tnp_port = (uint16_t)p;
        } else if (strcasecmp(key, "poll_interval_ms") == 0) {
            if (parse_int_range(val, 50, 3600000, &cfg->poll_interval_ms) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid poll_interval_ms '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "probe_timeout_ms") == 0) {
            if (parse_int_range(val, 50, 60000, &cfg->probe_timeout_ms) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid probe_timeout_ms '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "offline_timeout_ms") == 0) {
            if (parse_int_range(val, 100, 3600000, &cfg->offline_timeout_ms) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid offline_timeout_ms '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "backoff_initial_ms") == 0) {
            if (parse_int_range(val, 50, 600000, &cfg->backoff_initial_ms) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid backoff_initial_ms '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "backoff_max_ms") == 0) {
            if (parse_int_range(val, 50, 3600000, &cfg->backoff_max_ms) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid backoff_max_ms '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "healthy_uptime_ms") == 0) {
            if (parse_int_range(val, 100, 3600000, &cfg->healthy_uptime_ms) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid healthy_uptime_ms '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "stop_grace_ms") == 0) {
            if (parse_int_range(val, 50, 60000, &cfg->stop_grace_ms) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid stop_grace_ms '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "watch_devices") == 0) {
            if (parse_bool(val, &cfg->watch_devices) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid boolean '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else if (strcasecmp(key, "user") == 0) {
            snprintf(cfg->user, sizeof(cfg->user), "%s", val);
        } else if (strcasecmp(key, "group") == 0) {
            snprintf(cfg->group, sizeof(cfg->group), "%s", val);
        } else if (strcasecmp(key, "log_level") == 0) {
            if (log_parse_level(val, &cfg->log_level) < 0) {
                snprintf(errbuf, errcap, "%s:%d: invalid log_level '%s'", path, lineno, val);
                rc = -1;
                break;
            }
        } else {
            snprintf(errbuf, errcap, "%s:%d: unknown key '%s'", path, lineno, key);
            rc = -1;
            break;
        }
    }

    fclose(fp);
    return rc;
}
