#include "rfb.h"
#include "des.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef HAVE_OPENSSL
#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>
#endif

static void rfb_set_err(rfb_client_t *c, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->err, sizeof(c->err), fmt, ap);
    va_end(ap);
}

void rfb_init(rfb_client_t *c) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->port = 5900u;
    c->timeout_ms = 10000;
}

int rfb_fd(const rfb_client_t *c) {
    return c ? c->fd : -1;
}

bool rfb_has_pending_rx(const rfb_client_t *c) {
    if (!c) {
        return false;
    }
    if (c->rx_pos < c->rx_len) {
        return true;
    }
#ifdef HAVE_OPENSSL
    if (c->ssl && SSL_pending(c->ssl) > 0) {
        return true;
    }
#endif
    return false;
}

static int raw_read(rfb_client_t *c, uint8_t *buf, size_t len) {
    if (c->read_fn) {
        return c->read_fn(c->io_ctx, buf, len);
    }
#ifdef HAVE_OPENSSL
    if (c->ssl) {
        int r = SSL_read(c->ssl, buf, (int)len);
        if (r > 0) {
            return r;
        }
        int ssl_err = SSL_get_error(c->ssl, r);
        if (ssl_err == SSL_ERROR_ZERO_RETURN) {
            return 0;
        }
        if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE) {
            errno = EAGAIN;
            return -1;
        }
        return -1;
    }
#endif
    ssize_t r = recv(c->fd, buf, len, 0);
    return (int)r;
}

int rfb_read_exact(rfb_client_t *c, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        if (c->rx_pos < c->rx_len) {
            size_t avail = c->rx_len - c->rx_pos;
            size_t take = (avail < (len - got)) ? avail : (len - got);
            memcpy(buf + got, c->rxbuf + c->rx_pos, take);
            c->rx_pos += take;
            got += take;
            continue;
        }
        if (c->read_fn) {
            int r = c->read_fn(c->io_ctx, buf + got, len - got);
            if (r <= 0) {
                rfb_set_err(c, "RFB stream EOF/error");
                return -1;
            }
            got += (size_t)r;
            continue;
        }
        if (len - got >= sizeof(c->rxbuf)) {
            int r = raw_read(c, buf + got, len - got);
            if (r < 0 && (errno == EINTR || errno == EAGAIN)) {
                struct pollfd pfd = { .fd = c->fd, .events = POLLIN, .revents = 0 };
                if (poll(&pfd, 1, c->timeout_ms > 0 ? c->timeout_ms : 10000) <= 0) {
                    rfb_set_err(c, "RFB read timeout");
                    return -1;
                }
                continue;
            }
            if (r <= 0) {
                rfb_set_err(c, "RFB connection closed by peer");
                return -1;
            }
            got += (size_t)r;
        } else {
            int r = raw_read(c, c->rxbuf, sizeof(c->rxbuf));
            if (r < 0 && (errno == EINTR || errno == EAGAIN)) {
                struct pollfd pfd = { .fd = c->fd, .events = POLLIN, .revents = 0 };
                if (poll(&pfd, 1, c->timeout_ms > 0 ? c->timeout_ms : 10000) <= 0) {
                    rfb_set_err(c, "RFB read timeout");
                    return -1;
                }
                continue;
            }
            if (r <= 0) {
                rfb_set_err(c, "RFB connection closed by peer");
                return -1;
            }
            c->rx_pos = 0;
            c->rx_len = (size_t)r;
        }
    }
    return 0;
}

int rfb_skip_bytes(rfb_client_t *c, size_t len) {
    uint8_t tmp[512];
    while (len > 0) {
        size_t chunk = (len > sizeof(tmp)) ? sizeof(tmp) : len;
        if (rfb_read_exact(c, tmp, chunk) < 0) {
            return -1;
        }
        len -= chunk;
    }
    return 0;
}

int rfb_write_all(rfb_client_t *c, const uint8_t *buf, size_t len) {
    if (c->write_fn) {
        return c->write_fn(c->io_ctx, buf, len);
    }
    size_t sent = 0;
    while (sent < len) {
#ifdef HAVE_OPENSSL
        if (c->ssl) {
            int r = SSL_write(c->ssl, buf + sent, (int)(len - sent));
            if (r <= 0) {
                int ssl_err = SSL_get_error(c->ssl, r);
                if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE) {
                    continue;
                }
                rfb_set_err(c, "TLS write failed");
                return -1;
            }
            sent += (size_t)r;
            continue;
        }
#endif
        ssize_t r = send(c->fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            rfb_set_err(c, "TCP write failed: %s", strerror(errno));
            return -1;
        }
        if (r == 0) {
            rfb_set_err(c, "TCP connection closed on write");
            return -1;
        }
        sent += (size_t)r;
    }
    return 0;
}

int rfb_parse_host_spec(const char *spec, char *host_out, size_t host_cap,
                        uint16_t *port_out, bool port_explicit) {
    if (!spec || !*spec || !host_out || host_cap < 2) {
        return -1;
    }
    if (port_explicit) {
        snprintf(host_out, host_cap, "%s", spec);
        return 0;
    }
    const char *dbl = strstr(spec, "::");
    if (dbl) {
        size_t hlen = (size_t)(dbl - spec);
        if (hlen == 0 || hlen + 1 > host_cap) {
            return -1;
        }
        memcpy(host_out, spec, hlen);
        host_out[hlen] = '\0';
        int p = atoi(dbl + 2);
        if (p <= 0 || p > 65535) {
            return -1;
        }
        if (port_out) *port_out = (uint16_t)p;
        return 0;
    }
    const char *col = strrchr(spec, ':');
    /* Avoid splitting bare IPv6 literals */
    if (col && strchr(spec, ':') == col && spec[0] != '[') {
        size_t hlen = (size_t)(col - spec);
        if (hlen == 0 || hlen + 1 > host_cap) {
            return -1;
        }
        memcpy(host_out, spec, hlen);
        host_out[hlen] = '\0';
        int val = atoi(col + 1);
        if (val < 0 || val > 65535) {
            return -1;
        }
        uint16_t p = (val < 100) ? (uint16_t)(5900 + val) : (uint16_t)val;
        if (port_out) *port_out = p;
        return 0;
    }
    snprintf(host_out, host_cap, "%s", spec);
    if (port_out && *port_out == 0) {
        *port_out = 5900u;
    }
    return 0;
}

static int tcp_connect(rfb_client_t *c, const char *host, uint16_t port) {
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    int gr = getaddrinfo(host, port_str, &hints, &res);
    if (gr != 0) {
        rfb_set_err(c, "resolve %s:%u failed: %s", host, (unsigned)port, gai_strerror(gr));
        return -1;
    }

    int fd = -1;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            int one = 1;
            (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        rfb_set_err(c, "connect %s:%u failed: %s", host, (unsigned)port, strerror(errno));
        return -1;
    }
    c->fd = fd;
    return 0;
}

static int check_security_result(rfb_client_t *c) {
    uint8_t res[4];
    if (rfb_read_exact(c, res, 4) < 0) {
        return RFB_RC_ERROR;
    }
    uint32_t status = rfb_get_be32(res);
    if (status == 0u) {
        return RFB_RC_OK;
    }
    if (c->minor >= 8u) {
        uint8_t len_b[4];
        if (rfb_read_exact(c, len_b, 4) == 0) {
            uint32_t rlen = rfb_get_be32(len_b);
            if (rlen > 0 && rlen < 1024u) {
                char msg[1024];
                if (rfb_read_exact(c, (uint8_t *)msg, rlen) == 0) {
                    msg[rlen] = '\0';
                    size_t take = rlen < sizeof(c->auth_err) - 1u ? rlen : sizeof(c->auth_err) - 1u;
                    memcpy(c->auth_err, msg, take);
                    c->auth_err[take] = '\0';
                    rfb_set_err(c, "VNC auth failed: %s", msg);
                    return RFB_RC_AUTH_FAILED;
                }
            }
        }
    }
    snprintf(c->auth_err, sizeof(c->auth_err), "Invalid password");
    rfb_set_err(c, "VNC auth failed (status=%u)", (unsigned)status);
    return RFB_RC_AUTH_FAILED;
}

static int do_vnc_auth(rfb_client_t *c, const char *password) {
    if (!password || !*password) {
        return RFB_RC_NEED_PASSWORD;
    }
    uint8_t challenge[16];
    uint8_t response[16];
    if (rfb_read_exact(c, challenge, 16) < 0) {
        return RFB_RC_ERROR;
    }
    vnc_rfb_auth_response(password, challenge, response);
    if (rfb_write_all(c, response, 16) < 0) {
        return RFB_RC_ERROR;
    }
    memset(response, 0, sizeof(response));
    return check_security_result(c);
}

static int do_plain_auth(rfb_client_t *c, const char *user, const char *password) {
    if (!user || !*user || !password || !*password) {
        return RFB_RC_NEED_USER_PASS;
    }
    uint32_t ulen = (uint32_t)strlen(user);
    uint32_t plen = (uint32_t)strlen(password);
    uint8_t hdr[8];
    rfb_put_be32(hdr, ulen);
    rfb_put_be32(hdr + 4, plen);
    if (rfb_write_all(c, hdr, 8) < 0 ||
        rfb_write_all(c, (const uint8_t *)user, ulen) < 0 ||
        rfb_write_all(c, (const uint8_t *)password, plen) < 0) {
        return RFB_RC_ERROR;
    }
    return check_security_result(c);
}

#ifdef HAVE_OPENSSL
static int do_tls_handshake(rfb_client_t *c, const rfb_connect_opts_t *opts, bool is_x509) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        rfb_set_err(c, "SSL_CTX_new failed");
        return -1;
    }

    if (is_x509) {
        if (opts->tls_insecure) {
            SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
        } else {
            if (SSL_CTX_set_default_verify_paths(ctx) != 1) {
                SSL_CTX_free(ctx);
                rfb_set_err(c, "SSL_CTX_set_default_verify_paths failed");
                return -1;
            }
            if (opts->ca_file && *opts->ca_file) {
                if (SSL_CTX_load_verify_locations(ctx, opts->ca_file, NULL) != 1) {
                    SSL_CTX_free(ctx);
                    rfb_set_err(c, "failed to load CA file %s", opts->ca_file);
                    return -1;
                }
            }
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
        }
    } else {
        /* Anonymous DH/ECDH TLS (TLSNone/TLSVnc/TLSPlain) used by TigerVNC/QEMU */
        SSL_CTX_set_security_level(ctx, 0);
        if (SSL_CTX_set_cipher_list(ctx, "ALL:aNULL:@SECLEVEL=0") != 1) {
            SSL_CTX_free(ctx);
            rfb_set_err(c, "failed to set anonymous TLS ciphers");
            return -1;
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
    }

    SSL *ssl = SSL_new(ctx);
    if (!ssl) {
        SSL_CTX_free(ctx);
        rfb_set_err(c, "SSL_new failed");
        return -1;
    }

    if (is_x509 && !opts->tls_insecure && opts->host && *opts->host) {
        struct in_addr ip4;
        struct in6_addr ip6;
        X509_VERIFY_PARAM *param = SSL_get0_param(ssl);
        if (inet_pton(AF_INET, opts->host, &ip4) == 1 ||
            inet_pton(AF_INET6, opts->host, &ip6) == 1) {
            (void)X509_VERIFY_PARAM_set1_ip_asc(param, opts->host);
        } else {
            (void)X509_VERIFY_PARAM_set1_host(param, opts->host, 0);
            (void)SSL_set_tlsext_host_name(ssl, opts->host);
        }
    }

    SSL_set_fd(ssl, c->fd);
    if (SSL_connect(ssl) != 1) {
        unsigned long e = ERR_get_error();
        char ebuf[192];
        ERR_error_string_n(e, ebuf, sizeof(ebuf));
        long vr = SSL_get_verify_result(ssl);
        if (is_x509 && !opts->tls_insecure && vr != X509_V_OK) {
            rfb_set_err(c, "TLS certificate verification failed: %s",
                        X509_verify_cert_error_string(vr));
        } else {
            rfb_set_err(c, "TLS handshake failed: %s", ebuf);
        }
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        return -1;
    }

    c->ssl_ctx = ctx;
    c->ssl = ssl;
    c->rx_pos = 0;
    c->rx_len = 0;
    return 0;
}
#endif

#ifdef HAVE_OPENSSL
int vnc_ard_compute_response(const uint8_t *prime, const uint8_t *server_pub,
                             uint16_t generator, uint16_t key_len,
                             const char *user, const char *password,
                             uint8_t cipher_out[128], uint8_t *client_pub_out) {
    if (!prime || !server_pub || !cipher_out || !client_pub_out ||
        key_len == 0u || key_len > 1024u) {
        return -1;
    }
    int rc = -1;
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *p = BN_bin2bn(prime, (int)key_len, NULL);
    BIGNUM *g = BN_new();
    BIGNUM *srv_pub = BN_bin2bn(server_pub, (int)key_len, NULL);
    BIGNUM *priv = NULL;
    BIGNUM *cli_pub = BN_new();
    BIGNUM *shared = BN_new();
    uint8_t *priv_bytes = malloc(key_len);
    uint8_t *shared_bytes = malloc(key_len);
    EVP_CIPHER_CTX *ectx = EVP_CIPHER_CTX_new();

    if (!ctx || !p || !g || !srv_pub || !cli_pub || !shared ||
        !priv_bytes || !shared_bytes || !ectx) {
        goto done;
    }
    if (BN_set_word(g, (BN_ULONG)generator) != 1 ||
        RAND_bytes(priv_bytes, (int)key_len) != 1) {
        goto done;
    }
    priv_bytes[0] |= 0x01u;
    priv = BN_bin2bn(priv_bytes, (int)key_len, NULL);
    if (!priv) {
        goto done;
    }
    if (BN_mod_exp(cli_pub, g, priv, p, ctx) != 1 ||
        BN_mod_exp(shared, srv_pub, priv, p, ctx) != 1) {
        goto done;
    }
    if (BN_bn2binpad(cli_pub, client_pub_out, (int)key_len) != (int)key_len ||
        BN_bn2binpad(shared, shared_bytes, (int)key_len) != (int)key_len) {
        goto done;
    }

    uint8_t md5_key[16];
    unsigned int md_len = 0;
    if (EVP_Digest(shared_bytes, key_len, md5_key, &md_len, EVP_md5(), NULL) != 1 ||
        md_len != 16u) {
        goto done;
    }

    uint8_t plain[128];
    memset(plain, 0, sizeof(plain));
    if (user) {
        size_t ulen = strlen(user);
        if (ulen > 63u) ulen = 63u;
        memcpy(plain, user, ulen);
    }
    if (password) {
        size_t plen = strlen(password);
        if (plen > 63u) plen = 63u;
        memcpy(plain + 64u, password, plen);
    }

    int outl1 = 0, outl2 = 0;
    if (EVP_EncryptInit_ex(ectx, EVP_aes_128_ecb(), NULL, md5_key, NULL) != 1 ||
        EVP_CIPHER_CTX_set_padding(ectx, 0) != 1 ||
        EVP_EncryptUpdate(ectx, cipher_out, &outl1, plain, (int)sizeof(plain)) != 1 ||
        EVP_EncryptFinal_ex(ectx, cipher_out + outl1, &outl2) != 1 ||
        (outl1 + outl2) != 128) {
        memset(plain, 0, sizeof(plain));
        memset(md5_key, 0, sizeof(md5_key));
        goto done;
    }
    memset(plain, 0, sizeof(plain));
    memset(md5_key, 0, sizeof(md5_key));
    rc = 0;

done:
    if (priv_bytes) { memset(priv_bytes, 0, key_len); free(priv_bytes); }
    if (shared_bytes) { memset(shared_bytes, 0, key_len); free(shared_bytes); }
    EVP_CIPHER_CTX_free(ectx);
    BN_clear_free(priv);
    BN_clear_free(shared);
    BN_free(cli_pub);
    BN_free(srv_pub);
    BN_free(g);
    BN_free(p);
    BN_CTX_free(ctx);
    return rc;
}

static int do_ard_auth(rfb_client_t *c, const char *user, const char *password) {
    if (!user || !*user || !password || !*password) {
        return RFB_RC_NEED_USER_PASS;
    }
    uint8_t hdr[4];
    if (rfb_read_exact(c, hdr, 4) < 0) {
        return -1;
    }
    uint16_t generator = rfb_get_be16(hdr);
    uint16_t key_len   = rfb_get_be16(hdr + 2);
    if (key_len == 0u || key_len > 1024u) {
        rfb_set_err(c, "ARD auth invalid key_len=%u", (unsigned)key_len);
        return -1;
    }
    uint8_t *prime = malloc(key_len);
    uint8_t *srv_pub = malloc(key_len);
    uint8_t *cli_pub = malloc(key_len);
    if (!prime || !srv_pub || !cli_pub) {
        free(prime); free(srv_pub); free(cli_pub);
        rfb_set_err(c, "ARD auth out of memory");
        return -1;
    }
    int rc = -1;
    if (rfb_read_exact(c, prime, key_len) < 0 ||
        rfb_read_exact(c, srv_pub, key_len) < 0) {
        goto cleanup;
    }
    uint8_t cipher[128];
    if (vnc_ard_compute_response(prime, srv_pub, generator, key_len,
                                 user, password, cipher, cli_pub) < 0) {
        rfb_set_err(c, "ARD auth DH/AES computation failed");
        goto cleanup;
    }
    if (rfb_write_all(c, cipher, sizeof(cipher)) < 0 ||
        rfb_write_all(c, cli_pub, key_len) < 0) {
        goto cleanup;
    }
    rc = check_security_result(c);

cleanup:
    free(prime);
    free(srv_pub);
    free(cli_pub);
    return rc;
}
#endif

static int do_tight_auth(rfb_client_t *c, const char *password, bool *no_sec_result_out) {
    *no_sec_result_out = false;
    uint8_t nb[4];
    if (rfb_read_exact(c, nb, 4) < 0) {
        return -1;
    }
    uint32_t ntunnels = rfb_get_be32(nb);
    if (ntunnels > 256u) {
        rfb_set_err(c, "Tight auth invalid tunnel count %u", (unsigned)ntunnels);
        return -1;
    }
    if (ntunnels > 0u) {
        if (rfb_skip_bytes(c, (size_t)ntunnels * 16u) < 0) {
            return -1;
        }
        uint8_t notunnel[4] = { 0, 0, 0, 0 };
        if (rfb_write_all(c, notunnel, 4) < 0) {
            return -1;
        }
    }

    if (rfb_read_exact(c, nb, 4) < 0) {
        return -1;
    }
    uint32_t nauth = rfb_get_be32(nb);
    if (nauth > 256u) {
        rfb_set_err(c, "Tight auth invalid auth count %u", (unsigned)nauth);
        return -1;
    }
    if (nauth == 0u) {
        *no_sec_result_out = (c->minor < 8u);
        return (c->minor >= 8u) ? check_security_result(c) : 0;
    }

    bool has_none = false, has_vnc = false;
    for (uint32_t i = 0; i < nauth; i++) {
        uint8_t cap[16];
        if (rfb_read_exact(c, cap, 16) < 0) {
            return -1;
        }
        uint32_t code = rfb_get_be32(cap);
        if (code == RFB_SEC_NONE)    has_none = true;
        if (code == RFB_SEC_VNCAUTH) has_vnc  = true;
    }

    bool have_pw = (password && *password);
    uint32_t chosen = 0u;
    if (has_vnc && have_pw)      chosen = RFB_SEC_VNCAUTH;
    else if (has_none)           chosen = RFB_SEC_NONE;
    else if (has_vnc)            chosen = RFB_SEC_VNCAUTH;
    else {
        rfb_set_err(c, "Tight auth offered no supported sub-type");
        return -1;
    }
    uint8_t cb[4];
    rfb_put_be32(cb, chosen);
    if (rfb_write_all(c, cb, 4) < 0) {
        return -1;
    }
    if (c->verbose) {
        fprintf(stderr, "panovnc: Tight auth sub-type %u selected\n", (unsigned)chosen);
    }
    if (chosen == RFB_SEC_VNCAUTH) {
        return do_vnc_auth(c, password);
    }
    return (c->minor >= 8u) ? check_security_result(c) : 0;
}

static bool list_has_u32(const uint32_t *arr, size_t n, uint32_t v) {
    for (size_t i = 0; i < n; i++) {
        if (arr[i] == v) {
            return true;
        }
    }
    return false;
}

static int do_vencrypt_auth(rfb_client_t *c, const rfb_connect_opts_t *opts) {
    uint8_t sver[2];
    if (rfb_read_exact(c, sver, 2) < 0) {
        return -1;
    }
    if (sver[0] != 0u || sver[1] < 2u) {
        rfb_set_err(c, "unsupported VeNCrypt version %u.%u",
                    (unsigned)sver[0], (unsigned)sver[1]);
        return -1;
    }
    uint8_t cver[2] = { 0u, 2u };
    if (rfb_write_all(c, cver, 2) < 0) {
        return -1;
    }
    uint8_t ack = 0;
    if (rfb_read_exact(c, &ack, 1) < 0) {
        return -1;
    }
    if (ack != 0u) {
        rfb_set_err(c, "VeNCrypt version rejected by server");
        return -1;
    }

    uint8_t nsub = 0;
    if (rfb_read_exact(c, &nsub, 1) < 0 || nsub == 0u) {
        rfb_set_err(c, "VeNCrypt server sent no sub-types");
        return -1;
    }
    uint32_t subs[64];
    size_t count = (nsub > 64u) ? 64u : (size_t)nsub;
    for (uint8_t i = 0; i < nsub; i++) {
        uint8_t sb[4];
        if (rfb_read_exact(c, sb, 4) < 0) {
            return -1;
        }
        if (i < count) {
            subs[i] = rfb_get_be32(sb);
        }
    }

    bool have_pw = (opts->password && *opts->password);
    bool have_user = (opts->user && *opts->user);
    uint32_t chosen = 0u;

#ifdef HAVE_OPENSSL
    /* Prefer verified X509 over anonymous TLS, then match credentials */
    static const uint32_t pref_all[] = {
        VENCRYPT_SUB_X509_PLAIN, VENCRYPT_SUB_X509_VNC, VENCRYPT_SUB_X509_NONE,
        VENCRYPT_SUB_TLS_PLAIN,  VENCRYPT_SUB_TLS_VNC,  VENCRYPT_SUB_TLS_NONE,
        VENCRYPT_SUB_PLAIN
    };
    for (size_t i = 0; i < sizeof(pref_all) / sizeof(pref_all[0]); i++) {
        uint32_t st = pref_all[i];
        if (!list_has_u32(subs, count, st)) {
            continue;
        }
        bool need_plain = (st == VENCRYPT_SUB_X509_PLAIN ||
                           st == VENCRYPT_SUB_TLS_PLAIN ||
                           st == VENCRYPT_SUB_PLAIN);
        bool need_vnc   = (st == VENCRYPT_SUB_X509_VNC || st == VENCRYPT_SUB_TLS_VNC);
        if (need_plain && !(have_user && have_pw)) {
            continue;
        }
        if (need_vnc && !have_pw) {
            continue;
        }
        chosen = st;
        break;
    }
    /* Fallback: pick first VNC/None sub-type even if password is empty */
    if (chosen == 0u) {
        for (size_t i = 0; i < sizeof(pref_all) / sizeof(pref_all[0]); i++) {
            if (list_has_u32(subs, count, pref_all[i])) {
                chosen = pref_all[i];
                break;
            }
        }
    }
#else
    (void)have_user;
    if (list_has_u32(subs, count, VENCRYPT_SUB_PLAIN)) {
        chosen = VENCRYPT_SUB_PLAIN;
        if (!(have_user && have_pw)) {
            c->vencrypt_sub = chosen;
            return RFB_RC_NEED_USER_PASS;
        }
    }
#endif

    if (chosen == 0u) {
        rfb_set_err(c, "no mutually supported VeNCrypt sub-type");
        return RFB_RC_ERROR;
    }
    c->vencrypt_sub = chosen;
    if ((chosen == VENCRYPT_SUB_TLS_VNC || chosen == VENCRYPT_SUB_X509_VNC) && !have_pw) {
        return RFB_RC_NEED_PASSWORD;
    }
    if ((chosen == VENCRYPT_SUB_PLAIN || chosen == VENCRYPT_SUB_TLS_PLAIN ||
         chosen == VENCRYPT_SUB_X509_PLAIN) && !(have_user && have_pw)) {
        return RFB_RC_NEED_USER_PASS;
    }
    uint8_t cb[4];
    rfb_put_be32(cb, chosen);
    if (rfb_write_all(c, cb, 4) < 0) {
        return RFB_RC_ERROR;
    }
    uint8_t sub_ok = 0;
    if (rfb_read_exact(c, &sub_ok, 1) < 0) {
        return RFB_RC_ERROR;
    }
    if (sub_ok != 1u) {
        rfb_set_err(c, "VeNCrypt sub-type %u rejected by server", (unsigned)chosen);
        return RFB_RC_ERROR;
    }

    if (c->verbose) {
        fprintf(stderr, "panovnc: VeNCrypt sub-type %u negotiated\n", (unsigned)chosen);
    }

#ifdef HAVE_OPENSSL
    bool is_x509 = (chosen == VENCRYPT_SUB_X509_NONE ||
                    chosen == VENCRYPT_SUB_X509_VNC ||
                    chosen == VENCRYPT_SUB_X509_PLAIN);
    bool is_tls = is_x509 || (chosen == VENCRYPT_SUB_TLS_NONE ||
                              chosen == VENCRYPT_SUB_TLS_VNC ||
                              chosen == VENCRYPT_SUB_TLS_PLAIN);
    if (is_tls) {
        if (do_tls_handshake(c, opts, is_x509) < 0) {
            return -1;
        }
    }
#endif

    switch (chosen) {
    case VENCRYPT_SUB_TLS_NONE:
    case VENCRYPT_SUB_X509_NONE:
        return (c->minor >= 8u) ? check_security_result(c) : 0;
    case VENCRYPT_SUB_TLS_VNC:
    case VENCRYPT_SUB_X509_VNC:
        return do_vnc_auth(c, opts->password);
    case VENCRYPT_SUB_PLAIN:
    case VENCRYPT_SUB_TLS_PLAIN:
    case VENCRYPT_SUB_X509_PLAIN:
        return do_plain_auth(c, opts->user, opts->password);
    default:
        rfb_set_err(c, "unhandled VeNCrypt sub-type %u", (unsigned)chosen);
        return -1;
    }
}

int rfb_connect(rfb_client_t *c, const rfb_connect_opts_t *opts) {
    if (!c || !opts || !opts->host || !*opts->host) {
        return RFB_RC_ERROR;
    }
    c->auth_err[0] = '\0';
    snprintf(c->host, sizeof(c->host), "%s", opts->host);
    c->port = opts->port ? opts->port : 5900u;
    c->timeout_ms = (opts->timeout_ms > 0) ? opts->timeout_ms : 10000;
    c->verbose = opts->verbose;
    c->enable_qemu_audio = opts->enable_qemu_audio;

    if (!c->read_fn) {
        if (tcp_connect(c, c->host, c->port) < 0) {
            return RFB_RC_ERROR;
        }
    }

    /* 1. ProtocolVersion */
    char ver_buf[13];
    if (rfb_read_exact(c, (uint8_t *)ver_buf, 12) < 0) {
        return -1;
    }
    ver_buf[12] = '\0';
    unsigned maj = 0, min = 0;
    if (sscanf(ver_buf, "RFB %u.%u", &maj, &min) != 2 || maj != 3u) {
        rfb_set_err(c, "invalid RFB server banner: %.12s", ver_buf);
        return -1;
    }
    c->major = 3u;
    c->minor = (min >= 8u) ? 8u : ((min >= 7u) ? 7u : 3u);
    char reply[16];
    snprintf(reply, sizeof(reply), "RFB 003.%03u\n", (unsigned)c->minor);
    if (rfb_write_all(c, (const uint8_t *)reply, 12) < 0) {
        return -1;
    }

    /* 2. Security handshake */
    uint8_t chosen_sec = RFB_SEC_INVALID;
    if (c->minor == 3u) {
        uint8_t sb[4];
        if (rfb_read_exact(c, sb, 4) < 0) {
            return -1;
        }
        uint32_t st = rfb_get_be32(sb);
        if (st == 0u) {
            rfb_set_err(c, "RFB 3.3 server rejected connection");
            return -1;
        }
        chosen_sec = (uint8_t)st;
    } else {
        uint8_t nsec = 0;
        if (rfb_read_exact(c, &nsec, 1) < 0) {
            return -1;
        }
        if (nsec == 0u) {
            uint8_t len_b[4];
            if (rfb_read_exact(c, len_b, 4) == 0) {
                uint32_t rlen = rfb_get_be32(len_b);
                if (rlen > 0 && rlen < 1024u) {
                    char msg[1024];
                    if (rfb_read_exact(c, (uint8_t *)msg, rlen) == 0) {
                        msg[rlen] = '\0';
                        rfb_set_err(c, "RFB server rejected: %s", msg);
                        return -1;
                    }
                }
            }
            rfb_set_err(c, "RFB server sent 0 security types");
            return -1;
        }
        uint8_t secs[256];
        if (rfb_read_exact(c, secs, nsec) < 0) {
            return -1;
        }
        bool has_none = false, has_vnc = false, has_vencrypt = false;
        bool has_tight = false, has_ard = false;
        for (uint8_t i = 0; i < nsec; i++) {
            if (secs[i] == RFB_SEC_NONE)     has_none = true;
            if (secs[i] == RFB_SEC_VNCAUTH)  has_vnc = true;
            if (secs[i] == RFB_SEC_TIGHT)    has_tight = true;
            if (secs[i] == RFB_SEC_VENCRYPT) has_vencrypt = true;
            if (secs[i] == RFB_SEC_ARD)      has_ard = true;
        }
        bool have_pw = (opts->password && *opts->password);
        bool have_user = (opts->user && *opts->user);
        /* Prefer VeNCrypt (encrypted) -> ARD (if creds) -> VNCAuth (if pw) -> Tight -> None */
        if (has_vencrypt) {
            chosen_sec = RFB_SEC_VENCRYPT;
#ifdef HAVE_OPENSSL
        } else if (has_ard && have_user && have_pw) {
            chosen_sec = RFB_SEC_ARD;
#endif
        } else if (has_vnc && have_pw) {
            chosen_sec = RFB_SEC_VNCAUTH;
        } else if (has_tight) {
            chosen_sec = RFB_SEC_TIGHT;
        } else if (has_none) {
            chosen_sec = RFB_SEC_NONE;
        } else if (has_vnc) {
            chosen_sec = RFB_SEC_VNCAUTH;
#ifdef HAVE_OPENSSL
        } else if (has_ard) {
            chosen_sec = RFB_SEC_ARD;
#endif
        } else {
            rfb_set_err(c, "no supported RFB security type offered by server");
            return RFB_RC_ERROR;
        }
        if (chosen_sec == RFB_SEC_VNCAUTH && !have_pw) {
            c->auth_type = chosen_sec;
            return RFB_RC_NEED_PASSWORD;
        }
        if (chosen_sec == RFB_SEC_ARD && !(have_user && have_pw)) {
            c->auth_type = chosen_sec;
            return RFB_RC_NEED_USER_PASS;
        }
        if (rfb_write_all(c, &chosen_sec, 1) < 0) {
            return RFB_RC_ERROR;
        }
    }

    c->auth_type = chosen_sec;
    int arc = RFB_RC_ERROR;
    bool tight_no_res = false;
    switch (chosen_sec) {
    case RFB_SEC_NONE:
        arc = (c->minor >= 8u) ? check_security_result(c) : 0;
        break;
    case RFB_SEC_VNCAUTH:
        arc = do_vnc_auth(c, opts->password);
        break;
    case RFB_SEC_TIGHT:
        arc = do_tight_auth(c, opts->password, &tight_no_res);
        break;
    case RFB_SEC_VENCRYPT:
        arc = do_vencrypt_auth(c, opts);
        break;
#ifdef HAVE_OPENSSL
    case RFB_SEC_ARD:
        arc = do_ard_auth(c, opts->user, opts->password);
        break;
#endif
    default:
        rfb_set_err(c, "unsupported RFB security type %u", (unsigned)chosen_sec);
        return RFB_RC_ERROR;
    }
    (void)tight_no_res;
    if (arc < 0) {
        return arc;
    }

    /* 3. ClientInit & ServerInit */
    uint8_t shared = opts->shared ? 1u : 0u;
    if (rfb_write_all(c, &shared, 1) < 0) {
        return -1;
    }
    uint8_t sinit[24];
    if (rfb_read_exact(c, sinit, 24) < 0) {
        return -1;
    }
    uint16_t w = rfb_get_be16(sinit);
    uint16_t h = rfb_get_be16(sinit + 2);
    uint32_t name_len = rfb_get_be32(sinit + 20);
    if (name_len > 0) {
        size_t take = (name_len < sizeof(c->desktop_name) - 1) ? name_len : (sizeof(c->desktop_name) - 1);
        if (rfb_read_exact(c, (uint8_t *)c->desktop_name, take) < 0) {
            return -1;
        }
        c->desktop_name[take] = '\0';
        if (name_len > take && rfb_skip_bytes(c, name_len - take) < 0) {
            return -1;
        }
    }
    if (rfb_fb_alloc(c, w, h) < 0) {
        rfb_set_err(c, "failed to allocate %ux%u framebuffer", (unsigned)w, (unsigned)h);
        return -1;
    }

    /* Tight security appends capability lists after ServerInit */
    if (c->auth_type == RFB_SEC_TIGHT) {
        uint8_t thdr[8];
        if (rfb_read_exact(c, thdr, 8) < 0) {
            return -1;
        }
        size_t n_s2c = (size_t)rfb_get_be16(thdr);
        size_t n_c2s = (size_t)rfb_get_be16(thdr + 2);
        size_t n_enc = (size_t)rfb_get_be16(thdr + 4);
        if (rfb_skip_bytes(c, (n_s2c + n_c2s + n_enc) * 16u) < 0) {
            return -1;
        }
    }

    /* 4. Request 32-bit LE XRGB8888 pixel format + encodings */
    if (rfb_send_pixel_format_xrgb32(c) < 0 ||
        rfb_send_encodings(c, opts->encodings_csv) < 0) {
        return -1;
    }

    if (c->verbose) {
        fprintf(stderr, "panovnc: connected RFB 3.%u %s:%u \"%s\" %ux%u (sec=%u)\n",
                (unsigned)c->minor, c->host, (unsigned)c->port,
                c->desktop_name, (unsigned)c->fb_w, (unsigned)c->fb_h,
                (unsigned)c->auth_type);
    }
    return 0;
}

void rfb_close(rfb_client_t *c) {
    if (!c) {
        return;
    }
#ifdef HAVE_OPENSSL
    if (c->ssl) {
        (void)SSL_shutdown(c->ssl);
        SSL_free(c->ssl);
        c->ssl = NULL;
    }
    if (c->ssl_ctx) {
        SSL_CTX_free(c->ssl_ctx);
        c->ssl_ctx = NULL;
    }
#endif
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
#ifdef HAVE_ZLIB
    if (c->zrle_init) {
        inflateEnd(&c->zrle_zs);
        c->zrle_init = false;
    }
    for (int i = 0; i < 4; i++) {
        if (c->tight_init[i]) {
            inflateEnd(&c->tight_zs[i]);
            c->tight_init[i] = false;
        }
    }
#endif
    free(c->fb);
    c->fb = NULL;
    c->fb_w = 0;
    c->fb_h = 0;
}

int rfb_send_pixel_format_xrgb32(rfb_client_t *c) {
    uint8_t msg[20] = {
        RFB_C2S_SET_PIXFMT, 0, 0, 0,
        32,   /* bits-per-pixel */
        24,   /* depth */
        0,    /* big-endian-flag = 0 (LE) */
        1,    /* true-colour-flag = 1 */
        0, 255, /* red-max */
        0, 255, /* green-max */
        0, 255, /* blue-max */
        16,   /* red-shift */
        8,    /* green-shift */
        0,    /* blue-shift */
        0, 0, 0
    };
    return rfb_write_all(c, msg, sizeof(msg));
}

static size_t append_enc(int32_t *list, size_t n, size_t cap, int32_t enc) {
    if (n < cap) {
        list[n++] = enc;
    }
    return n;
}

int rfb_send_encodings(rfb_client_t *c, const char *encodings_csv) {
    int32_t encs[32];
    size_t n = 0;

    if (encodings_csv && *encodings_csv) {
        char copy[256];
        snprintf(copy, sizeof(copy), "%s", encodings_csv);
        char *save = NULL;
        for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            if (strcmp(tok, "raw") == 0)          n = append_enc(encs, n, 32, RFB_ENC_RAW);
            else if (strcmp(tok, "copyrect") == 0) n = append_enc(encs, n, 32, RFB_ENC_COPYRECT);
            else if (strcmp(tok, "rre") == 0)      n = append_enc(encs, n, 32, RFB_ENC_RRE);
            else if (strcmp(tok, "hextile") == 0)  n = append_enc(encs, n, 32, RFB_ENC_HEXTILE);
            else if (strcmp(tok, "zrle") == 0) {
#ifdef HAVE_ZLIB
                n = append_enc(encs, n, 32, RFB_ENC_ZRLE);
#endif
            } else if (strcmp(tok, "tight") == 0) {
#ifdef HAVE_ZLIB
                n = append_enc(encs, n, 32, RFB_ENC_TIGHT);
#endif
            }
        }
        /* Always ensure Raw fallback */
        n = append_enc(encs, n, 32, RFB_ENC_RAW);
    } else {
        n = append_enc(encs, n, 32, RFB_ENC_COPYRECT);
#ifdef HAVE_ZLIB
        n = append_enc(encs, n, 32, RFB_ENC_TIGHT);
        n = append_enc(encs, n, 32, RFB_ENC_ZRLE);
#endif
        n = append_enc(encs, n, 32, RFB_ENC_HEXTILE);
        n = append_enc(encs, n, 32, RFB_ENC_RRE);
        n = append_enc(encs, n, 32, RFB_ENC_RAW);
    }

    /* Pseudo-encodings */
#ifdef HAVE_ZLIB
    n = append_enc(encs, n, 32, RFB_ENC_COMPRESS_LVL_0 + 5);
    n = append_enc(encs, n, 32, RFB_ENC_QUALITY_LVL_0 + 7);
#endif
    n = append_enc(encs, n, 32, RFB_ENC_CURSOR);
    n = append_enc(encs, n, 32, RFB_ENC_EXT_DESKTOP_SZ);
    n = append_enc(encs, n, 32, RFB_ENC_DESKTOP_SIZE);
    n = append_enc(encs, n, 32, RFB_ENC_QEMU_EXT_KEY);
    if (c->enable_qemu_audio) {
        n = append_enc(encs, n, 32, RFB_ENC_QEMU_AUDIO);
    }
    n = append_enc(encs, n, 32, RFB_ENC_LAST_RECT);
    n = append_enc(encs, n, 32, RFB_ENC_FENCE);

    uint8_t msg[4 + 32 * 4];
    msg[0] = RFB_C2S_SET_ENCODINGS;
    msg[1] = 0;
    rfb_put_be16(msg + 2, (uint16_t)n);
    for (size_t i = 0; i < n; i++) {
        rfb_put_be32(msg + 4 + i * 4, (uint32_t)encs[i]);
    }
    return rfb_write_all(c, msg, 4 + n * 4);
}

int rfb_send_fb_update_req(rfb_client_t *c, uint16_t x, uint16_t y,
                           uint16_t w, uint16_t h, bool incremental) {
    uint8_t msg[10];
    msg[0] = RFB_C2S_FB_UPDATE_REQ;
    msg[1] = incremental ? 1u : 0u;
    rfb_put_be16(msg + 2, x);
    rfb_put_be16(msg + 4, y);
    rfb_put_be16(msg + 6, w);
    rfb_put_be16(msg + 8, h);
    if (rfb_write_all(c, msg, sizeof(msg)) < 0) {
        return -1;
    }
    c->update_in_flight = true;
    return 0;
}

int rfb_send_key_event(rfb_client_t *c, uint32_t keysym, bool down) {
    uint8_t msg[8];
    msg[0] = RFB_C2S_KEY_EVENT;
    msg[1] = down ? 1u : 0u;
    msg[2] = 0;
    msg[3] = 0;
    rfb_put_be32(msg + 4, keysym);
    return rfb_write_all(c, msg, sizeof(msg));
}

int rfb_send_qemu_key_event(rfb_client_t *c, uint32_t keysym, uint32_t xt_code, bool down) {
    uint8_t msg[12];
    msg[0] = RFB_C2S_QEMU;
    msg[1] = 0u; /* extended key event sub-message */
    rfb_put_be16(msg + 2, down ? 1u : 0u);
    rfb_put_be32(msg + 4, keysym);
    rfb_put_be32(msg + 8, xt_code);
    return rfb_write_all(c, msg, sizeof(msg));
}

int rfb_send_qemu_audio_set_fmt(rfb_client_t *c, uint8_t sample_fmt,
                                uint8_t channels, uint32_t freq) {
    uint8_t msg[10];
    msg[0] = RFB_C2S_QEMU;
    msg[1] = 1u; /* audio sub-message */
    rfb_put_be16(msg + 2, 2u); /* SetFormat */
    msg[4] = sample_fmt;       /* 3 = S16_LE */
    msg[5] = channels;
    rfb_put_be32(msg + 6, freq);
    return rfb_write_all(c, msg, sizeof(msg));
}

int rfb_send_qemu_audio_enable(rfb_client_t *c, bool enable) {
    uint8_t msg[4];
    msg[0] = RFB_C2S_QEMU;
    msg[1] = 1u; /* audio sub-message */
    rfb_put_be16(msg + 2, enable ? 0u : 1u); /* 0=Enable, 1=Disable */
    return rfb_write_all(c, msg, sizeof(msg));
}

int rfb_send_pointer_event(rfb_client_t *c, uint16_t x, uint16_t y, uint8_t btn_mask) {
    uint8_t msg[6];
    msg[0] = RFB_C2S_POINTER_EVENT;
    msg[1] = btn_mask;
    rfb_put_be16(msg + 2, x);
    rfb_put_be16(msg + 4, y);
    return rfb_write_all(c, msg, sizeof(msg));
}

int rfb_send_set_desktop_size(rfb_client_t *c, uint16_t w, uint16_t h) {
    uint8_t msg[24];
    msg[0] = RFB_C2S_SET_DESKTOP_SZ;
    msg[1] = 0;
    rfb_put_be16(msg + 2, w);
    rfb_put_be16(msg + 4, h);
    msg[6] = 1u; /* 1 screen */
    msg[7] = 0;
    uint32_t sid = c->have_screen ? c->primary_screen.id : 0u;
    uint32_t sfl = c->have_screen ? c->primary_screen.flags : 0u;
    rfb_put_be32(msg + 8, sid);
    rfb_put_be16(msg + 12, 0u);
    rfb_put_be16(msg + 14, 0u);
    rfb_put_be16(msg + 16, w);
    rfb_put_be16(msg + 18, h);
    rfb_put_be32(msg + 20, sfl);
    return rfb_write_all(c, msg, sizeof(msg));
}

int rfb_send_fence(rfb_client_t *c, uint32_t flags, const uint8_t *data, uint8_t len) {
    if (len > 64u) {
        len = 64u;
    }
    uint8_t msg[9 + 64];
    msg[0] = RFB_C2S_FENCE;
    msg[1] = 0;
    msg[2] = 0;
    msg[3] = 0;
    rfb_put_be32(msg + 4, flags);
    msg[8] = len;
    if (len > 0 && data) {
        memcpy(msg + 9, data, len);
    }
    return rfb_write_all(c, msg, 9u + len);
}
