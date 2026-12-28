#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0u && isspace((unsigned char)s[len - 1u])) s[--len] = '\0';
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

void chooser_cfg_init(chooser_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->title, sizeof(cfg->title), "Select Session");
    cfg->gravity = UI_GRAV_C;
    cfg->margin_x = 32;
    cfg->margin_y = 32;
}

void chooser_cfg_free(chooser_cfg_t *cfg) {
    if (!cfg) return;
    free(cfg->entries);
    memset(cfg, 0, sizeof(*cfg));
}

int chooser_cfg_add_entry(chooser_cfg_t *cfg, const char *label,
                          const char *description, const char *command) {
    if (!cfg || !label || !*label || !command || !*command) {
        return -1;
    }
    if (cfg->count == cfg->cap) {
        size_t ncap = cfg->cap ? cfg->cap * 2u : 8u;
        chooser_entry_t *ne = (chooser_entry_t *)realloc(cfg->entries, ncap * sizeof(*ne));
        if (!ne) return -1;
        cfg->entries = ne;
        cfg->cap = ncap;
    }
    chooser_entry_t *e = &cfg->entries[cfg->count++];
    memset(e, 0, sizeof(*e));
    snprintf(e->label, sizeof(e->label), "%s", label);
    if (description && *description) {
        snprintf(e->description, sizeof(e->description), "%s", description);
    }
    snprintf(e->command, sizeof(e->command), "%s", command);
    e->enabled = true;
    return 0;
}

int chooser_cfg_add_cli_entry(chooser_cfg_t *cfg, const char *spec,
                              char *errbuf, size_t errcap) {
    if (!cfg || !spec || !*spec) {
        if (errbuf && errcap > 0u) snprintf(errbuf, errcap, "empty --entry specification");
        return -1;
    }
    const char *eq = strchr(spec, '=');
    if (!eq || eq == spec || eq[1] == '\0') {
        if (errbuf && errcap > 0u) {
            snprintf(errbuf, errcap, "invalid --entry '%s' (expected Label[|Desc]=command)", spec);
        }
        return -1;
    }
    size_t lhs_len = (size_t)(eq - spec);
    char lhs[260];
    if (lhs_len >= sizeof(lhs)) lhs_len = sizeof(lhs) - 1u;
    memcpy(lhs, spec, lhs_len);
    lhs[lhs_len] = '\0';

    char *bar = strchr(lhs, '|');
    char *lbl = lhs;
    char *desc = NULL;
    if (bar) {
        *bar = '\0';
        desc = trim(bar + 1);
    }
    lbl = trim(lbl);
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "%s", eq + 1);
    char *ct = trim(cmd);
    if (!*lbl || !*ct) {
        if (errbuf && errcap > 0u) {
            snprintf(errbuf, errcap, "invalid --entry '%s' (empty label or command)", spec);
        }
        return -1;
    }
    if (chooser_cfg_add_entry(cfg, lbl, desc, ct) < 0) {
        if (errbuf && errcap > 0u) snprintf(errbuf, errcap, "out of memory");
        return -1;
    }
    return 0;
}

int chooser_cfg_load(chooser_cfg_t *cfg, const char *path, char *errbuf, size_t errcap) {
    chooser_cfg_init(cfg);
    FILE *fp = fopen(path, "r");
    if (!fp) {
        if (errbuf && errcap > 0u) {
            snprintf(errbuf, errcap, "cannot open '%s': %s", path, strerror(errno));
        }
        return -1;
    }

    char line[2048];
    int lineno = 0;
    bool in_global = false;
    chooser_entry_t *cur = NULL;
    int rc = 0;

    while (fgets(line, sizeof(line), fp)) {
        lineno++;
        char *s = trim(line);
        if (*s == '\0' || *s == '#' || *s == ';') continue;

        if (*s == '[') {
            if (cur && cur->enabled && cur->command[0] == '\0') {
                snprintf(errbuf, errcap, "%s:%d: section [%s] is enabled but missing 'command'",
                         path, lineno, cur->label);
                rc = -1;
                break;
            }
            char *rb = strchr(s, ']');
            if (!rb || *trim(rb + 1) != '\0') {
                snprintf(errbuf, errcap, "%s:%d: malformed section header", path, lineno);
                rc = -1;
                break;
            }
            *rb = '\0';
            char *sec = trim(s + 1);
            if (!*sec) {
                snprintf(errbuf, errcap, "%s:%d: empty section name", path, lineno);
                rc = -1;
                break;
            }
            if (strcasecmp(sec, "chooser") == 0) {
                in_global = true;
                cur = NULL;
                continue;
            }
            in_global = false;
            if (cfg->count == cfg->cap) {
                size_t ncap = cfg->cap ? cfg->cap * 2u : 8u;
                chooser_entry_t *ne = (chooser_entry_t *)realloc(cfg->entries, ncap * sizeof(*ne));
                if (!ne) {
                    snprintf(errbuf, errcap, "out of memory");
                    rc = -1;
                    break;
                }
                cfg->entries = ne;
                cfg->cap = ncap;
            }
            cur = &cfg->entries[cfg->count++];
            memset(cur, 0, sizeof(*cur));
            snprintf(cur->label, sizeof(cur->label), "%s", sec);
            cur->enabled = true;
            continue;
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

        if (in_global) {
            if (strcasecmp(key, "title") == 0) {
                snprintf(cfg->title, sizeof(cfg->title), "%s", val);
            } else if (strcasecmp(key, "gravity") == 0) {
                if (!ui_parse_gravity(val, &cfg->gravity)) {
                    snprintf(errbuf, errcap, "%s:%d: invalid gravity '%s'", path, lineno, val);
                    rc = -1;
                    break;
                }
                cfg->has_gravity = true;
            } else if (strcasecmp(key, "margin") == 0) {
                if (!ui_parse_margin(val, &cfg->margin_x, &cfg->margin_y)) {
                    snprintf(errbuf, errcap, "%s:%d: invalid margin '%s'", path, lineno, val);
                    rc = -1;
                    break;
                }
                cfg->has_margin = true;
            } else if (strcasecmp(key, "background") == 0) {
                snprintf(cfg->background, sizeof(cfg->background), "%s", val);
            } else if (strcasecmp(key, "no_title") == 0 || strcasecmp(key, "no-title") == 0) {
                if (parse_bool(val, &cfg->no_title) < 0) {
                    snprintf(errbuf, errcap, "%s:%d: invalid boolean '%s'", path, lineno, val);
                    rc = -1;
                    break;
                }
                cfg->has_no_title = true;
            } else if (strcasecmp(key, "blank_after") == 0) {
                if (!ui_parse_duration_sec(val, &cfg->blank_after_sec)) {
                    snprintf(errbuf, errcap, "%s:%d: invalid duration '%s'", path, lineno, val);
                    rc = -1;
                    break;
                }
                cfg->has_blank_after = true;
            } else if (strcasecmp(key, "saver_after") == 0) {
                if (!ui_parse_duration_sec(val, &cfg->saver_after_sec)) {
                    snprintf(errbuf, errcap, "%s:%d: invalid duration '%s'", path, lineno, val);
                    rc = -1;
                    break;
                }
                cfg->has_saver_after = true;
            } else if (strcasecmp(key, "saver_command") == 0) {
                snprintf(cfg->saver_command, sizeof(cfg->saver_command), "%s", val);
            } else {
                snprintf(errbuf, errcap, "%s:%d: unknown [chooser] key '%s'", path, lineno, key);
                rc = -1;
                break;
            }
        } else if (cur) {
            if (strcasecmp(key, "command") == 0) {
                snprintf(cur->command, sizeof(cur->command), "%s", val);
            } else if (strcasecmp(key, "description") == 0) {
                snprintf(cur->description, sizeof(cur->description), "%s", val);
            } else if (strcasecmp(key, "enabled") == 0) {
                if (parse_bool(val, &cur->enabled) < 0) {
                    snprintf(errbuf, errcap, "%s:%d: invalid boolean '%s'", path, lineno, val);
                    rc = -1;
                    break;
                }
            } else {
                snprintf(errbuf, errcap, "%s:%d: unknown entry key '%s'", path, lineno, key);
                rc = -1;
                break;
            }
        } else {
            snprintf(errbuf, errcap, "%s:%d: key outside section", path, lineno);
            rc = -1;
            break;
        }
    }

    fclose(fp);
    if (rc == 0 && cur && cur->enabled && cur->command[0] == '\0') {
        snprintf(errbuf, errcap, "%s: section [%s] is enabled but missing 'command'",
                 path, cur->label);
        rc = -1;
    }
    if (rc == 0) {
        /* Compact out disabled entries */
        size_t out = 0u;
        for (size_t i = 0u; i < cfg->count; i++) {
            if (cfg->entries[i].enabled) {
                if (out != i) cfg->entries[out] = cfg->entries[i];
                out++;
            }
        }
        cfg->count = out;
    }
    return rc;
}
