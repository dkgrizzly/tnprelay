#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool parse_port_str(const char *s, uint16_t *out) {
    if (!s || !*s) {
        return false;
    }
    char *end = NULL;
    unsigned long val = strtoul(s, &end, 10);
    if (!end || *end != '\0' || val == 0ul || val > 65535ul) {
        return false;
    }
    *out = (uint16_t)val;
    return true;
}

int rdp_parse_host_spec(const char *raw, uint16_t default_port, bool port_explicit,
                        char *host_out, size_t host_cap, uint16_t *port_out) {
    if (!raw || !*raw || !host_out || host_cap < 2u || !port_out) {
        return -1;
    }

    uint16_t port = (default_port != 0u) ? default_port : 3389u;
    const char *hstart = raw;
    size_t hlen = 0u;

    if (raw[0] == '[') {
        const char *rb = strchr(raw + 1, ']');
        if (!rb || rb == raw + 1) {
            return -1;
        }
        hstart = raw + 1;
        hlen = (size_t)(rb - hstart);
        if (rb[1] == ':') {
            uint16_t parsed = 0u;
            if (!parse_port_str(rb + 2, &parsed)) {
                return -1;
            }
            if (!port_explicit) {
                port = parsed;
            }
        } else if (rb[1] != '\0') {
            return -1;
        }
    } else {
        const char *first_colon = strchr(raw, ':');
        const char *last_colon = strrchr(raw, ':');
        if (first_colon && first_colon == last_colon) {
            /* Single colon => host:port */
            if (first_colon == raw) {
                return -1;
            }
            uint16_t parsed = 0u;
            if (!parse_port_str(first_colon + 1, &parsed)) {
                return -1;
            }
            hlen = (size_t)(first_colon - raw);
            if (!port_explicit) {
                port = parsed;
            }
        } else {
            /* Bare hostname, IPv4, or unbracketed IPv6 */
            hlen = strlen(raw);
        }
    }

    if (hlen == 0u || hlen >= host_cap) {
        return -1;
    }
    memcpy(host_out, hstart, hlen);
    host_out[hlen] = '\0';
    *port_out = port;
    return 0;
}

int rdp_load_password_file(const char *path, char *out, size_t cap) {
    if (!path || !*path || !out || cap < 2u) {
        return -1;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return -1;
    }

    char tmp[1024];
    size_t max_read = sizeof(tmp) - 1u;
    if (cap - 1u < max_read) {
        max_read = cap - 1u;
    }

    size_t n = fread(tmp, 1, max_read, fp);
    int err = ferror(fp);
    fclose(fp);

    if (err) {
        memset(tmp, 0, sizeof(tmp));
        return -1;
    }

    while (n > 0u && (tmp[n - 1u] == '\n' || tmp[n - 1u] == '\r')) {
        n--;
    }

    memcpy(out, tmp, n);
    out[n] = '\0';
    memset(tmp, 0, sizeof(tmp));
    return (int)n;
}

void rdp_pointer_crop_32x32(const uint32_t *src, uint32_t src_w, uint32_t src_h,
                            int hot_x, int hot_y, uint32_t dst[32u * 32u],
                            int *out_hot_x, int *out_hot_y) {
    memset(dst, 0, 32u * 32u * sizeof(uint32_t));

    if (hot_x < 0) hot_x = 0;
    if (hot_y < 0) hot_y = 0;
    if (src_w > 0u && (uint32_t)hot_x >= src_w) hot_x = (int)src_w - 1;
    if (src_h > 0u && (uint32_t)hot_y >= src_h) hot_y = (int)src_h - 1;

    int sx0 = 0;
    int sy0 = 0;
    if (src_w > 32u && hot_x >= 32) {
        sx0 = hot_x - 31;
        if ((uint32_t)(sx0 + 32) > src_w) {
            sx0 = (int)src_w - 32;
        }
    }
    if (src_h > 32u && hot_y >= 32) {
        sy0 = hot_y - 31;
        if ((uint32_t)(sy0 + 32) > src_h) {
            sy0 = (int)src_h - 32;
        }
    }

    if (out_hot_x) {
        int hx = hot_x - sx0;
        if (hx < 0) hx = 0;
        if (hx > 31) hx = 31;
        *out_hot_x = hx;
    }
    if (out_hot_y) {
        int hy = hot_y - sy0;
        if (hy < 0) hy = 0;
        if (hy > 31) hy = 31;
        *out_hot_y = hy;
    }

    if (!src || src_w == 0u || src_h == 0u) {
        return;
    }

    uint32_t copy_w = (src_w > (uint32_t)sx0) ? (src_w - (uint32_t)sx0) : 0u;
    uint32_t copy_h = (src_h > (uint32_t)sy0) ? (src_h - (uint32_t)sy0) : 0u;
    if (copy_w > 32u) copy_w = 32u;
    if (copy_h > 32u) copy_h = 32u;

    for (uint32_t y = 0u; y < copy_h; y++) {
        memcpy(dst + y * 32u,
               src + ((uint32_t)sy0 + y) * src_w + (uint32_t)sx0,
               copy_w * sizeof(uint32_t));
    }
}
