#include "ldm_proto.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define LDM_MAX_MSG_LEN 65536u

void ldm_put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

uint32_t ldm_get_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t sent = 0u;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int read_exact(int fd, uint8_t *buf, size_t len) {
    size_t got = 0u;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

int ldm_write_packet(int fd, uint32_t id, const uint8_t *payload, uint32_t len) {
    if (fd < 0 || len > LDM_MAX_MSG_LEN) return -1;
    uint8_t hdr[8];
    ldm_put_u32(hdr, id);
    ldm_put_u32(hdr + 4, len);
    if (write_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (len > 0u && payload && write_all(fd, payload, len) < 0) return -1;
    return 0;
}

int ldm_read_packet(int fd, uint32_t *id_out, uint8_t **payload_out, uint32_t *len_out) {
    if (fd < 0 || !id_out || !payload_out || !len_out) return -1;
    *payload_out = NULL;
    *len_out = 0u;
    uint8_t hdr[8];
    if (read_exact(fd, hdr, sizeof(hdr)) < 0) return -1;
    uint32_t id = ldm_get_u32(hdr);
    uint32_t len = ldm_get_u32(hdr + 4);
    if (len > LDM_MAX_MSG_LEN) return -1;
    uint8_t *buf = NULL;
    if (len > 0u) {
        buf = (uint8_t *)malloc(len);
        if (!buf) return -1;
        if (read_exact(fd, buf, len) < 0) {
            free(buf);
            return -1;
        }
    }
    *id_out = id;
    *payload_out = buf;
    *len_out = len;
    return 0;
}

typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
} wbuf_t;

static int wbuf_reserve(wbuf_t *w, size_t add) {
    if (w->len + add <= w->cap) return 0;
    size_t ncap = w->cap ? w->cap * 2u : 128u;
    while (ncap < w->len + add) ncap *= 2u;
    uint8_t *nb = (uint8_t *)realloc(w->buf, ncap);
    if (!nb) return -1;
    w->buf = nb;
    w->cap = ncap;
    return 0;
}

static int wbuf_u32(wbuf_t *w, uint32_t v) {
    if (wbuf_reserve(w, 4u) < 0) return -1;
    ldm_put_u32(w->buf + w->len, v);
    w->len += 4u;
    return 0;
}

static int wbuf_str(wbuf_t *w, const char *s) {
    uint32_t n = s ? (uint32_t)strlen(s) : 0u;
    if (wbuf_u32(w, n) < 0) return -1;
    if (n > 0u) {
        if (wbuf_reserve(w, n) < 0) return -1;
        memcpy(w->buf + w->len, s, n);
        w->len += n;
    }
    return 0;
}

static bool rbuf_u32(const uint8_t *buf, uint32_t len, uint32_t *off, uint32_t *out) {
    if (*off + 4u > len) return false;
    *out = ldm_get_u32(buf + *off);
    *off += 4u;
    return true;
}

static bool rbuf_str(const uint8_t *buf, uint32_t len, uint32_t *off, char *out, size_t cap) {
    uint32_t n = 0u;
    if (!rbuf_u32(buf, len, off, &n)) return false;
    if (*off + n > len) return false;
    if (out && cap > 0u) {
        size_t take = n < cap - 1u ? (size_t)n : cap - 1u;
        if (take > 0u) memcpy(out, buf + *off, take);
        out[take] = '\0';
    }
    *off += n;
    return true;
}

void ldm_conn_init(ldm_conn_t *c, int rx_fd, int tx_fd, bool owns_fds) {
    c->rx_fd = rx_fd;
    c->tx_fd = tx_fd;
    c->owns_fds = owns_fds;
}

int ldm_connect_env(ldm_conn_t *c) {
    memset(c, 0, sizeof(*c));
    c->rx_fd = -1;
    c->tx_fd = -1;

    const char *to_s = getenv("LIGHTDM_TO_SERVER_FD");
    const char *from_s = getenv("LIGHTDM_FROM_SERVER_FD");
    if (to_s && *to_s && from_s && *from_s) {
        int tx = atoi(to_s);
        int rx = atoi(from_s);
        if (tx >= 0 && rx >= 0) {
            ldm_conn_init(c, rx, tx, false);
            return 0;
        }
    }

    const char *pipe_path = getenv("LIGHTDM_GREETER_PIPE");
    if (pipe_path && *pipe_path) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        if (strlen(pipe_path) >= sizeof(addr.sun_path)) {
            close(fd);
            return -1;
        }
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", pipe_path);
        if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
            close(fd);
            return -1;
        }
        ldm_conn_init(c, fd, fd, true);
        return 0;
    }
    return -1;
}

void ldm_conn_close(ldm_conn_t *c) {
    if (!c) return;
    if (c->owns_fds) {
        if (c->rx_fd >= 0) close(c->rx_fd);
        if (c->tx_fd >= 0 && c->tx_fd != c->rx_fd) close(c->tx_fd);
    }
    c->rx_fd = -1;
    c->tx_fd = -1;
}

int ldm_send_connect(ldm_conn_t *c, const char *version, bool resettable, uint32_t api_version) {
    wbuf_t w = { 0 };
    int rc = -1;
    if (wbuf_str(&w, version ? version : "lightdm-pano-greeter") == 0 &&
        wbuf_u32(&w, resettable ? 1u : 0u) == 0 &&
        wbuf_u32(&w, api_version) == 0) {
        rc = ldm_write_packet(c->tx_fd, LDM_G2S_CONNECT, w.buf, (uint32_t)w.len);
    }
    free(w.buf);
    return rc;
}

int ldm_send_authenticate(ldm_conn_t *c, uint32_t seq, const char *username) {
    wbuf_t w = { 0 };
    int rc = -1;
    if (wbuf_u32(&w, seq) == 0 &&
        wbuf_str(&w, username ? username : "") == 0) {
        rc = ldm_write_packet(c->tx_fd, LDM_G2S_AUTHENTICATE, w.buf, (uint32_t)w.len);
    }
    free(w.buf);
    return rc;
}

int ldm_send_continue_auth(ldm_conn_t *c, uint32_t n_secrets, const char *const *secrets) {
    wbuf_t w = { 0 };
    int rc = -1;
    if (wbuf_u32(&w, n_secrets) == 0) {
        bool ok = true;
        for (uint32_t i = 0u; i < n_secrets; i++) {
            if (wbuf_str(&w, secrets && secrets[i] ? secrets[i] : "") < 0) {
                ok = false;
                break;
            }
        }
        if (ok) {
            rc = ldm_write_packet(c->tx_fd, LDM_G2S_CONTINUE_AUTHENTICATION, w.buf, (uint32_t)w.len);
        }
    }
    if (w.buf) {
        memset(w.buf, 0, w.len);
        free(w.buf);
    }
    return rc;
}

int ldm_send_start_session(ldm_conn_t *c, const char *session_key) {
    wbuf_t w = { 0 };
    int rc = -1;
    if (wbuf_str(&w, session_key ? session_key : "") == 0) {
        rc = ldm_write_packet(c->tx_fd, LDM_G2S_START_SESSION, w.buf, (uint32_t)w.len);
    }
    free(w.buf);
    return rc;
}

int ldm_send_cancel_auth(ldm_conn_t *c) {
    return ldm_write_packet(c->tx_fd, LDM_G2S_CANCEL_AUTHENTICATION, NULL, 0u);
}

int ldm_recv_msg(ldm_conn_t *c, ldm_msg_t *out) {
    memset(out, 0, sizeof(*out));
    uint32_t id = 0u, len = 0u;
    uint8_t *pay = NULL;
    if (ldm_read_packet(c->rx_fd, &id, &pay, &len) < 0) {
        return -1;
    }
    out->id = id;
    uint32_t off = 0u;

    switch (id) {
    case LDM_S2G_CONNECTED:
        (void)rbuf_str(pay, len, &off, out->version, sizeof(out->version));
        while (off < len) {
            char k[64] = { 0 }, v[128] = { 0 };
            if (!rbuf_str(pay, len, &off, k, sizeof(k)) ||
                !rbuf_str(pay, len, &off, v, sizeof(v))) {
                break;
            }
            if (strcmp(k, "default-session") == 0) {
                snprintf(out->default_session, sizeof(out->default_session), "%s", v);
            }
        }
        break;
    case LDM_S2G_CONNECTED_V2:
        (void)rbuf_str(pay, len, &off, out->version, sizeof(out->version));
        (void)rbuf_u32(pay, len, &off, &out->api_version);
        while (off < len) {
            char k[64] = { 0 }, v[128] = { 0 };
            if (!rbuf_str(pay, len, &off, k, sizeof(k)) ||
                !rbuf_str(pay, len, &off, v, sizeof(v))) {
                break;
            }
            if (strcmp(k, "default-session") == 0) {
                snprintf(out->default_session, sizeof(out->default_session), "%s", v);
            }
        }
        break;
    case LDM_S2G_PROMPT_AUTHENTICATION: {
        uint32_t nmsg = 0u;
        if (rbuf_u32(pay, len, &off, &out->seq) &&
            rbuf_str(pay, len, &off, out->username, sizeof(out->username)) &&
            rbuf_u32(pay, len, &off, &nmsg)) {
            uint32_t keep = 0u;
            for (uint32_t i = 0u; i < nmsg; i++) {
                uint32_t style = 0u;
                char text[256] = { 0 };
                if (!rbuf_u32(pay, len, &off, &style) ||
                    !rbuf_str(pay, len, &off, text, sizeof(text))) {
                    break;
                }
                if (keep < LDM_MAX_PROMPTS) {
                    out->prompts[keep].style = style;
                    snprintf(out->prompts[keep].text, sizeof(out->prompts[keep].text), "%s", text);
                    keep++;
                }
            }
            out->n_prompts = keep;
        }
        break;
    }
    case LDM_S2G_END_AUTHENTICATION:
        (void)rbuf_u32(pay, len, &off, &out->seq);
        (void)rbuf_str(pay, len, &off, out->username, sizeof(out->username));
        (void)rbuf_u32(pay, len, &off, &out->return_code);
        break;
    case LDM_S2G_SESSION_RESULT:
        (void)rbuf_u32(pay, len, &off, &out->return_code);
        break;
    default:
        break;
    }

    free(pay);
    return 0;
}
