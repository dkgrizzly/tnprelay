#include "sessions.h"

#include <ctype.h>
#include <dirent.h>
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

void ldm_sessions_init(ldm_session_list_t *list) {
    memset(list, 0, sizeof(*list));
}

void ldm_sessions_free(ldm_session_list_t *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof(*list));
}

static int session_cmp(const void *a, const void *b) {
    const ldm_session_t *sa = (const ldm_session_t *)a;
    const ldm_session_t *sb = (const ldm_session_t *)b;
    return strcasecmp(sa->name, sb->name);
}

static bool parse_desktop_file(const char *path, const char *key, ldm_session_t *out) {
    FILE *fp = fopen(path, "r");
    if (!fp) return false;

    memset(out, 0, sizeof(*out));
    snprintf(out->key, sizeof(out->key), "%s", key);

    char line[512];
    bool in_entry = false;
    bool hidden = false;
    bool has_exec = false;

    while (fgets(line, sizeof(line), fp)) {
        char *s = trim(line);
        if (!*s || *s == '#') continue;
        if (*s == '[') {
            in_entry = (strcmp(s, "[Desktop Entry]") == 0);
            continue;
        }
        if (!in_entry) continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(s);
        char *v = trim(eq + 1);
        if (strcmp(k, "Name") == 0 && !out->name[0]) {
            snprintf(out->name, sizeof(out->name), "%s", v);
        } else if (strcmp(k, "Exec") == 0 && *v) {
            has_exec = true;
        } else if ((strcmp(k, "Hidden") == 0 || strcmp(k, "NoDisplay") == 0) &&
                   strcasecmp(v, "true") == 0) {
            hidden = true;
        }
    }
    fclose(fp);

    if (hidden || !has_exec) return false;
    if (!out->name[0]) snprintf(out->name, sizeof(out->name), "%s", key);
    return true;
}

int ldm_sessions_scan_dir(ldm_session_list_t *list, const char *dir_path) {
    if (!list || !dir_path) return -1;
    DIR *dp = opendir(dir_path);
    if (!dp) return -1;

    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        size_t nlen = strlen(de->d_name);
        if (nlen <= 8u || strcmp(de->d_name + nlen - 8u, ".desktop") != 0) {
            continue;
        }
        char key[64];
        size_t klen = nlen - 8u;
        if (klen >= sizeof(key)) klen = sizeof(key) - 1u;
        memcpy(key, de->d_name, klen);
        key[klen] = '\0';

        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        ldm_session_t sess;
        if (!parse_desktop_file(full, key, &sess)) continue;

        if (list->count == list->cap) {
            size_t ncap = list->cap ? list->cap * 2u : 8u;
            ldm_session_t *ni = (ldm_session_t *)realloc(list->items, ncap * sizeof(*ni));
            if (!ni) {
                closedir(dp);
                return -1;
            }
            list->items = ni;
            list->cap = ncap;
        }
        list->items[list->count++] = sess;
    }
    closedir(dp);

    if (list->count > 1u) {
        qsort(list->items, list->count, sizeof(*list->items), session_cmp);
    }
    return (int)list->count;
}

size_t ldm_sessions_find_key(const ldm_session_list_t *list, const char *key) {
    if (!list || !key || !*key) return 0u;
    for (size_t i = 0u; i < list->count; i++) {
        if (strcmp(list->items[i].key, key) == 0) return i;
    }
    return 0u;
}

void ldm_greeter_cfg_init(ldm_greeter_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->gravity = UI_GRAV_C;
    cfg->margin_x = 32;
    cfg->margin_y = 32;
}

int ldm_greeter_cfg_load(ldm_greeter_cfg_t *cfg, const char *path) {
    ldm_greeter_cfg_init(cfg);
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;

    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';' || *s == '[') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(s);
        char *v = trim(eq + 1);
        if (strcasecmp(k, "gravity") == 0) {
            (void)ui_parse_gravity(v, &cfg->gravity);
        } else if (strcasecmp(k, "margin") == 0) {
            (void)ui_parse_margin(v, &cfg->margin_x, &cfg->margin_y);
        } else if (strcasecmp(k, "background") == 0) {
            snprintf(cfg->background, sizeof(cfg->background), "%s", v);
        } else if (strcasecmp(k, "no_hostname") == 0 || strcasecmp(k, "no-hostname") == 0) {
            cfg->no_hostname = (strcasecmp(v, "true") == 0 || strcmp(v, "1") == 0 || strcasecmp(v, "yes") == 0);
        } else if (strcasecmp(k, "default_session") == 0 || strcasecmp(k, "default-session") == 0) {
            snprintf(cfg->default_session, sizeof(cfg->default_session), "%s", v);
        }
    }
    fclose(fp);
    return 0;
}
