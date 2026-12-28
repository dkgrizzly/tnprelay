#include "spice_usb_chan.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef HAVE_OPENSSL
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#endif

static inline void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint16_t get_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

size_t spice_usb_chan_pack_link(uint8_t *buf, size_t cap,
                                uint32_t connection_id, uint8_t channel_id) {
    /* SpiceLinkHeader (16) + SpiceLinkMess (18) + 1 common cap word (4) = 38 */
    if (!buf || cap < 38u) return 0u;
    uint32_t common_caps = (1u << SPICE_CAP_AUTH_SELECTION) |
                           (1u << SPICE_CAP_AUTH_SPICE) |
                           (1u << SPICE_CAP_MINI_HEADER);
    put_le32(buf + 0,  SPICE_LINK_MAGIC_VAL);
    put_le32(buf + 4,  SPICE_PROTO_VER_MAJOR);
    put_le32(buf + 8,  SPICE_PROTO_VER_MINOR);
    put_le32(buf + 12, 22u); /* size of SpiceLinkMess + caps */

    put_le32(buf + 16, connection_id);
    buf[20] = SPICE_CHAN_TYPE_USBREDIR;
    buf[21] = channel_id;
    put_le32(buf + 22, 1u);  /* num_common_caps */
    put_le32(buf + 26, 0u);  /* num_channel_caps */
    put_le32(buf + 30, 18u); /* caps_offset from start of SpiceLinkMess */
    put_le32(buf + 34, common_caps);
    return 38u;
}

int spice_usb_chan_parse_reply(const uint8_t *buf, size_t len,
                               uint32_t *err_out, uint8_t pub_key_out[SPICE_PUBKEY_LEN],
                               uint32_t *server_common_caps_out) {
    /* SpiceLinkReply minimum: error(4) + pub_key(162) + ncommon(4) + nchan(4) + offset(4) = 178 */
    if (!buf || len < 178u) return -1;
    uint32_t err = get_le32(buf + 0);
    uint32_t ncommon = get_le32(buf + 166);
    uint32_t caps_off = get_le32(buf + 174);
    if (err_out) *err_out = err;
    if (pub_key_out) memcpy(pub_key_out, buf + 4, SPICE_PUBKEY_LEN);
    if (server_common_caps_out) {
        if (ncommon >= 1u && (size_t)caps_off + 4u <= len) {
            *server_common_caps_out = get_le32(buf + caps_off);
        } else {
            *server_common_caps_out = 0u;
        }
    }
    return 0;
}

int spice_usb_chan_encrypt_ticket(const uint8_t pub_key[SPICE_PUBKEY_LEN],
                                  const char *password,
                                  uint8_t ticket_out[SPICE_TICKET_LEN]) {
#ifdef HAVE_OPENSSL
    if (!pub_key || !ticket_out) return -1;
    const unsigned char *p = pub_key;
    EVP_PKEY *pkey = d2i_PUBKEY(NULL, &p, (long)SPICE_PUBKEY_LEN);
    if (!pkey) return -1;

    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(pkey, NULL);
    if (!ctx) {
        EVP_PKEY_free(pkey);
        return -1;
    }
    int rc = -1;
    const char *pw = password ? password : "";
    size_t pw_len = strlen(pw) + 1u; /* SPICE RSA ticket includes trailing NUL */
    if (pw_len > 61u) pw_len = 61u;
    size_t outlen = SPICE_TICKET_LEN;

    if (EVP_PKEY_encrypt_init(ctx) > 0 &&
        EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_OAEP_PADDING) > 0 &&
        EVP_PKEY_CTX_set_rsa_oaep_md(ctx, EVP_sha1()) > 0 &&
        EVP_PKEY_CTX_set_rsa_mgf1_md(ctx, EVP_sha1()) > 0 &&
        EVP_PKEY_encrypt(ctx, ticket_out, &outlen, (const unsigned char *)pw, pw_len) > 0 &&
        outlen == SPICE_TICKET_LEN) {
        rc = 0;
    }
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return rc;
#else
    (void)pub_key; (void)password; (void)ticket_out;
    return -1;
#endif
}

size_t spice_usb_chan_pack_mini(uint8_t *buf, size_t cap,
                                uint16_t type, const uint8_t *payload, uint32_t len) {
    if (!buf || cap < 6u + (size_t)len) return 0u;
    put_le16(buf + 0, type);
    put_le32(buf + 2, len);
    if (len > 0u && payload) {
        memcpy(buf + 6, payload, len);
    }
    return 6u + (size_t)len;
}

int spice_usb_chan_parse_mini_hdr(const uint8_t hdr[6],
                                  uint16_t *type_out, uint32_t *size_out) {
    if (!hdr) return -1;
    if (type_out) *type_out = get_le16(hdr);
    if (size_out) *size_out = get_le32(hdr + 2);
    return 0;
}

/* --- Live socket/TLS I/O --- */

void spice_usb_chan_init(spice_usb_chan_t *ch) {
    if (!ch) return;
    memset(ch, 0, sizeof(*ch));
    ch->fd = -1;
}

static int chan_raw_write(spice_usb_chan_t *ch, const uint8_t *buf, size_t len) {
    size_t off = 0u;
    while (off < len) {
        ssize_t n;
#ifdef HAVE_OPENSSL
        if (ch->ssl) {
            n = SSL_write(ch->ssl, buf + off, (int)(len - off));
            if (n <= 0) {
                int err = SSL_get_error(ch->ssl, (int)n);
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                    struct pollfd pfd = {
                        .fd = ch->fd,
                        .events = (short)(err == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT),
                    };
                    (void)poll(&pfd, 1, 200);
                    continue;
                }
                return -1;
            }
            off += (size_t)n;
            continue;
        }
#endif
        n = send(ch->fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = { .fd = ch->fd, .events = POLLOUT };
                if (poll(&pfd, 1, 200) <= 0) return -1;
                continue;
            }
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int chan_raw_read_exact(spice_usb_chan_t *ch, uint8_t *buf, size_t len, int timeout_ms) {
    size_t off = 0u;
    while (off < len) {
        struct pollfd pfd = { .fd = ch->fd, .events = POLLIN };
        int pr = poll(&pfd, 1, timeout_ms);
        if (pr <= 0) return -1;
        ssize_t n;
#ifdef HAVE_OPENSSL
        if (ch->ssl) {
            n = SSL_read(ch->ssl, buf + off, (int)(len - off));
            if (n <= 0) {
                int err = SSL_get_error(ch->ssl, (int)n);
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) continue;
                return -1;
            }
            off += (size_t)n;
            continue;
        }
#endif
        n = recv(ch->fd, buf + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int tcp_connect_host(const char *host, uint16_t port, int timeout_ms) {
    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%u", (unsigned)port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    if (getaddrinfo(host, pstr, &hints, &res) != 0 || !res) return -1;

    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) break;
        if (errno == EINPROGRESS) {
            struct pollfd pfd = { .fd = fd, .events = POLLOUT };
            if (poll(&pfd, 1, timeout_ms > 0 ? timeout_ms : 3000) > 0) {
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) {
                    break;
                }
            }
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

int spice_usb_chan_connect(spice_usb_chan_t *ch, const char *host, uint16_t port,
                           bool use_tls, const char *ca_file, bool tls_insecure,
                           uint32_t connection_id, uint8_t channel_id,
                           const char *password, int timeout_ms) {
    if (!ch || !host || port == 0u) return -1;
    spice_usb_chan_close(ch);
    ch->channel_id = channel_id;

    int fd = tcp_connect_host(host, port, timeout_ms);
    if (fd < 0) return -1;
    ch->fd = fd;

#ifdef HAVE_OPENSSL
    if (use_tls) {
        ch->ssl_ctx = SSL_CTX_new(TLS_client_method());
        if (!ch->ssl_ctx) { spice_usb_chan_close(ch); return -1; }
        if (tls_insecure) {
            SSL_CTX_set_verify(ch->ssl_ctx, SSL_VERIFY_NONE, NULL);
        } else {
            if (ca_file && *ca_file) {
                (void)SSL_CTX_load_verify_locations(ch->ssl_ctx, ca_file, NULL);
            } else {
                (void)SSL_CTX_set_default_verify_paths(ch->ssl_ctx);
            }
            SSL_CTX_set_verify(ch->ssl_ctx, SSL_VERIFY_PEER, NULL);
        }
        ch->ssl = SSL_new(ch->ssl_ctx);
        if (!ch->ssl) { spice_usb_chan_close(ch); return -1; }
        SSL_set_fd(ch->ssl, ch->fd);
        int sr;
        while ((sr = SSL_connect(ch->ssl)) <= 0) {
            int err = SSL_get_error(ch->ssl, sr);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                struct pollfd pfd = {
                    .fd = ch->fd,
                    .events = (short)(err == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT),
                };
                if (poll(&pfd, 1, timeout_ms > 0 ? timeout_ms : 3000) <= 0) {
                    spice_usb_chan_close(ch);
                    return -1;
                }
                continue;
            }
            spice_usb_chan_close(ch);
            return -1;
        }
    }
#else
    (void)ca_file; (void)tls_insecure;
    if (use_tls) { spice_usb_chan_close(ch); return -1; }
#endif

    /* Send SpiceLinkHeader + SpiceLinkMess */
    uint8_t link[64];
    size_t lsz = spice_usb_chan_pack_link(link, sizeof(link), connection_id, channel_id);
    if (lsz == 0u || chan_raw_write(ch, link, lsz) < 0) {
        spice_usb_chan_close(ch);
        return -1;
    }

    /* Read reply SpiceLinkHeader (16 bytes) + body */
    uint8_t rhdr[16];
    if (chan_raw_read_exact(ch, rhdr, 16u, timeout_ms > 0 ? timeout_ms : 3000) < 0) {
        spice_usb_chan_close(ch);
        return -1;
    }
    uint32_t magic = get_le32(rhdr);
    uint32_t rsize = get_le32(rhdr + 12);
    if (magic != SPICE_LINK_MAGIC_VAL || rsize < 178u || rsize > 4096u) {
        spice_usb_chan_close(ch);
        return -1;
    }
    uint8_t rbody[4096];
    if (chan_raw_read_exact(ch, rbody, rsize, timeout_ms > 0 ? timeout_ms : 3000) < 0) {
        spice_usb_chan_close(ch);
        return -1;
    }

    uint32_t lerr = 0u, scaps = 0u;
    uint8_t pubkey[SPICE_PUBKEY_LEN];
    if (spice_usb_chan_parse_reply(rbody, rsize, &lerr, pubkey, &scaps) < 0 || lerr != 0u) {
        spice_usb_chan_close(ch);
        return -1;
    }

    /* Select SPICE ticket auth (enum value, not bitmask) if server supports AUTH_SELECTION */
    if (scaps & (1u << SPICE_CAP_AUTH_SELECTION)) {
        uint8_t auth_sel[4];
        put_le32(auth_sel, SPICE_CAP_AUTH_SPICE);
        if (chan_raw_write(ch, auth_sel, 4u) < 0) {
            spice_usb_chan_close(ch);
            return -1;
        }
    }

    uint8_t ticket[SPICE_TICKET_LEN];
    if (spice_usb_chan_encrypt_ticket(pubkey, password, ticket) < 0 ||
        chan_raw_write(ch, ticket, SPICE_TICKET_LEN) < 0) {
        spice_usb_chan_close(ch);
        return -1;
    }

    uint8_t auth_res[4];
    if (chan_raw_read_exact(ch, auth_res, 4u, timeout_ms > 0 ? timeout_ms : 3000) < 0 ||
        get_le32(auth_res) != 0u) {
        spice_usb_chan_close(ch);
        return -1;
    }

    ch->rx_cap = 65536u;
    ch->rx_buf = (uint8_t *)malloc(ch->rx_cap);
    if (!ch->rx_buf) {
        spice_usb_chan_close(ch);
        return -1;
    }
    ch->rx_len = 0u;
    ch->rx_pos = 0u;
    ch->connected = true;
    return 0;
}

int spice_usb_chan_send_data(spice_usb_chan_t *ch, const uint8_t *data, size_t len) {
    if (!ch || !ch->connected) return -1;
    uint8_t hdr[6];
    put_le16(hdr, SPICE_MSGC_VMC_DATA);
    put_le32(hdr + 2, (uint32_t)len);
    if (chan_raw_write(ch, hdr, 6u) < 0) return -1;
    if (len > 0u && data) {
        if (chan_raw_write(ch, data, len) < 0) return -1;
    }
    return 0;
}

static int send_mini_ctrl(spice_usb_chan_t *ch, uint16_t type,
                          const uint8_t *payload, uint32_t len) {
    uint8_t buf[64];
    size_t n = spice_usb_chan_pack_mini(buf, sizeof(buf), type, payload, len);
    if (n == 0u) return -1;
    return chan_raw_write(ch, buf, n);
}

int spice_usb_chan_poll_read(spice_usb_chan_t *ch,
                             spice_usb_chan_data_cb_t on_data, void *ctx) {
    if (!ch || !ch->connected) return -1;

    /* Read any available non-blocking bytes into rx_buf */
    for (;;) {
        if (ch->rx_pos > 0u) {
            size_t rem = ch->rx_len - ch->rx_pos;
            if (rem > 0u) memmove(ch->rx_buf, ch->rx_buf + ch->rx_pos, rem);
            ch->rx_len = rem;
            ch->rx_pos = 0u;
        }
        if (ch->rx_len == ch->rx_cap) {
            size_t ncap = ch->rx_cap * 2u;
            if (ncap > (4u * 1024u * 1024u)) return -1;
            uint8_t *nb = (uint8_t *)realloc(ch->rx_buf, ncap);
            if (!nb) return -1;
            ch->rx_buf = nb;
            ch->rx_cap = ncap;
        }
        ssize_t n;
#ifdef HAVE_OPENSSL
        if (ch->ssl) {
            n = SSL_read(ch->ssl, ch->rx_buf + ch->rx_len, (int)(ch->rx_cap - ch->rx_len));
            if (n <= 0) {
                int err = SSL_get_error(ch->ssl, (int)n);
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) break;
                return -1;
            }
            ch->rx_len += (size_t)n;
            continue;
        }
#endif
        n = recv(ch->fd, ch->rx_buf + ch->rx_len, ch->rx_cap - ch->rx_len, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
            return -1;
        }
        if (n == 0) return -1;
        ch->rx_len += (size_t)n;
    }

    int dispatched = 0;
    while (ch->rx_len - ch->rx_pos >= 6u) {
        const uint8_t *hdr = ch->rx_buf + ch->rx_pos;
        uint16_t type = 0u;
        uint32_t msize = 0u;
        (void)spice_usb_chan_parse_mini_hdr(hdr, &type, &msize);
        if (msize > (4u * 1024u * 1024u)) return -1;
        if (ch->rx_len - ch->rx_pos < 6u + (size_t)msize) break;
        const uint8_t *pay = hdr + 6u;

        switch (type) {
        case SPICE_MSG_BASE_SET_ACK:
            if (msize >= 8u) {
                ch->ack_generation = get_le32(pay);
                ch->ack_window = get_le32(pay + 4);
                ch->ack_pending = 0u;
                ch->have_ack = true;
                uint8_t sync[4];
                put_le32(sync, ch->ack_generation);
                (void)send_mini_ctrl(ch, SPICE_MSGC_BASE_ACK_SYNC, sync, 4u);
            }
            break;
        case SPICE_MSG_BASE_PING:
            if (msize >= 12u) {
                (void)send_mini_ctrl(ch, SPICE_MSGC_BASE_PONG, pay, 12u);
            }
            break;
        case SPICE_MSG_BASE_DISCONN:
            ch->rx_pos += 6u + (size_t)msize;
            return -1;
        case SPICE_MSG_VMC_DATA:
            if (on_data) on_data(pay, msize, ctx);
            dispatched++;
            break;
        default:
            break;
        }
        if (ch->have_ack && ch->ack_window > 0u) {
            ch->ack_pending++;
            if (ch->ack_pending >= ch->ack_window) {
                ch->ack_pending = 0u;
                (void)send_mini_ctrl(ch, SPICE_MSGC_BASE_ACK, NULL, 0u);
            }
        }
        ch->rx_pos += 6u + (size_t)msize;
    }
    return dispatched;
}

void spice_usb_chan_close(spice_usb_chan_t *ch) {
    if (!ch) return;
#ifdef HAVE_OPENSSL
    if (ch->ssl) {
        SSL_shutdown(ch->ssl);
        SSL_free(ch->ssl);
        ch->ssl = NULL;
    }
    if (ch->ssl_ctx) {
        SSL_CTX_free(ch->ssl_ctx);
        ch->ssl_ctx = NULL;
    }
#endif
    if (ch->fd >= 0) {
        close(ch->fd);
        ch->fd = -1;
    }
    free(ch->rx_buf);
    ch->rx_buf = NULL;
    ch->rx_len = 0u;
    ch->rx_cap = 0u;
    ch->rx_pos = 0u;
    ch->connected = false;
}
