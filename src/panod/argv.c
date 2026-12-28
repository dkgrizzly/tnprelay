#include "argv.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} sbuf_t;

static int sbuf_push(sbuf_t *b, char c) {
    if (b->len + 2u > b->cap) {
        size_t ncap = b->cap ? b->cap * 2u : 64u;
        char *nptr = realloc(b->data, ncap);
        if (!nptr) {
            return -1;
        }
        b->data = nptr;
        b->cap = ncap;
    }
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
    return 0;
}

static int sbuf_append(sbuf_t *b, const char *s) {
    while (*s) {
        if (sbuf_push(b, *s++) < 0) {
            return -1;
        }
    }
    return 0;
}

static void mac_upper_compact(const char *mac, char out[13]) {
    size_t j = 0;
    for (size_t i = 0; mac && mac[i] && j < 12u; i++) {
        if (isxdigit((unsigned char)mac[i])) {
            out[j++] = (char)toupper((unsigned char)mac[i]);
        }
    }
    out[j] = '\0';
}

static int expand_placeholder(sbuf_t *b, char spec, const pano_unit_info_t *info,
                              char *errbuf, size_t errcap) {
    char tmp[64];
    switch (spec) {
    case '%':
        return sbuf_push(b, '%');
    case 'i':
        return sbuf_append(b, info->ip ? info->ip : "");
    case 'm':
        return sbuf_append(b, info->mac ? info->mac : "");
    case 'M':
        mac_upper_compact(info->mac, tmp);
        return sbuf_append(b, tmp);
    case 'b':
        snprintf(tmp, sizeof(tmp), "0x%08x", info->board_id);
        return sbuf_append(b, tmp);
    case 'B':
        return sbuf_append(b, info->board_name ? info->board_name : "Unknown");
    case 'r':
        snprintf(tmp, sizeof(tmp), "%u.%u",
                 (unsigned)((info->fpga_rev >> 16) & 0xFFFFu),
                 (unsigned)(info->fpga_rev & 0xFFFFu));
        return sbuf_append(b, tmp);
    case 's':
        return sbuf_append(b, (info->serial && info->serial[0]) ? info->serial : "unknown");
    case 'g':
        return sbuf_append(b, (info->geometry && info->geometry[0]) ? info->geometry : "");
    default:
        snprintf(errbuf, errcap, "unknown command placeholder '%%%c'", spec);
        return -1;
    }
}

void argv_free(char **argv) {
    if (!argv) {
        return;
    }
    for (size_t i = 0; argv[i]; i++) {
        free(argv[i]);
    }
    free(argv);
}

int argv_build(const char *cmd, const pano_unit_info_t *info,
               char ***out_argv, char *errbuf, size_t errcap) {
    if (!cmd || !info || !out_argv) {
        snprintf(errbuf, errcap, "invalid arguments to argv_build");
        return -1;
    }

    char **argv = NULL;
    size_t argc = 0;
    size_t cap = 0;
    const char *p = cmd;

    while (*p) {
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (!*p) {
            break;
        }

        sbuf_t tok = { 0 };
        if (sbuf_push(&tok, '\0') < 0) {
            argv_free(argv);
            snprintf(errbuf, errcap, "out of memory");
            return -1;
        }
        tok.len = 0;
        tok.data[0] = '\0';

        char quote = 0;
        while (*p && (quote || !isspace((unsigned char)*p))) {
            if (!quote && (*p == '\'' || *p == '"')) {
                quote = *p++;
                continue;
            }
            if (quote && *p == quote) {
                quote = 0;
                p++;
                continue;
            }
            if (*p == '\\' && quote != '\'') {
                p++;
                if (!*p) {
                    free(tok.data);
                    argv_free(argv);
                    snprintf(errbuf, errcap, "trailing backslash in command");
                    return -1;
                }
                if (sbuf_push(&tok, *p++) < 0) {
                    free(tok.data);
                    argv_free(argv);
                    snprintf(errbuf, errcap, "out of memory");
                    return -1;
                }
                continue;
            }
            if (*p == '%') {
                p++;
                if (!*p) {
                    free(tok.data);
                    argv_free(argv);
                    snprintf(errbuf, errcap, "trailing '%%' in command");
                    return -1;
                }
                if (expand_placeholder(&tok, *p++, info, errbuf, errcap) < 0) {
                    free(tok.data);
                    argv_free(argv);
                    return -1;
                }
                continue;
            }
            if (sbuf_push(&tok, *p++) < 0) {
                free(tok.data);
                argv_free(argv);
                snprintf(errbuf, errcap, "out of memory");
                return -1;
            }
        }

        if (quote) {
            free(tok.data);
            argv_free(argv);
            snprintf(errbuf, errcap, "unclosed quote in command");
            return -1;
        }

        if (argc + 2u > cap) {
            size_t ncap = cap ? cap * 2u : 8u;
            char **nargv = realloc(argv, ncap * sizeof(*nargv));
            if (!nargv) {
                free(tok.data);
                argv_free(argv);
                snprintf(errbuf, errcap, "out of memory");
                return -1;
            }
            argv = nargv;
            cap = ncap;
        }
        argv[argc++] = tok.data;
        argv[argc] = NULL;
    }

    if (argc == 0) {
        argv_free(argv);
        snprintf(errbuf, errcap, "empty command");
        return -1;
    }
    *out_argv = argv;
    return 0;
}
