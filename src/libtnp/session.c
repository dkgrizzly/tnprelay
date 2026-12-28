#include "tnp/session.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TNP_RETRY_INTERVAL_MS 250

uint64_t tnp_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000u);
}

void tnp_session_init(tnp_session_t *s) {
    if (!s) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->fd = -1;
    s->next_tid = 1;
}

int tnp_session_fd(const tnp_session_t *s) {
    return s ? s->fd : -1;
}

void tnp_session_set_irq_cb(tnp_session_t *s, tnp_irq_cb_t cb, void *ctx) {
    if (!s) {
        return;
    }
    s->on_irq = cb;
    s->irq_ctx = ctx;
}

void tnp_session_set_ep_cb(tnp_session_t *s, tnp_ep_cb_t cb, void *ctx) {
    if (!s) {
        return;
    }
    s->on_ep_msg = cb;
    s->ep_ctx = ctx;
}

static int send_ctrl(tnp_session_t *s, uint8_t flags, uint16_t seq, uint16_t ack) {
    uint8_t pkt[TNP_HDR_SIZE];
    tnp_hdr_t h = {
        .version = TNP_VERSION,
        .flags = flags,
        .seq = seq,
        .ack = ack,
        .security_param = 0,
    };
    if (tnp_pack_hdr(pkt, sizeof(pkt), &h) < 0) {
        return -1;
    }
    ssize_t n = sendto(s->fd, pkt, sizeof(pkt), 0,
                       (const struct sockaddr *)&s->peer, sizeof(s->peer));
    return (n == (ssize_t)sizeof(pkt)) ? 0 : -1;
}

static void stash_push(tnp_session_t *s, uint8_t ep, const uint8_t *data, size_t len) {
    if (len > sizeof(s->stash[0].data)) {
        if (s->on_ep_msg) {
            s->on_ep_msg(ep, data, len, s->ep_ctx);
        }
        return;
    }
    if (s->stash_count >= TNP_STASH_CAP) {
        /* Drop oldest to avoid deadlock */
        memmove(&s->stash[0], &s->stash[1], (TNP_STASH_CAP - 1) * sizeof(s->stash[0]));
        s->stash_count = TNP_STASH_CAP - 1;
    }
    tnp_stash_item_t *it = &s->stash[s->stash_count++];
    it->ep = ep;
    it->len = (uint16_t)len;
    if (len > 0) {
        memcpy(it->data, data, len);
    }
}

static bool stash_take_ep0_rsp(tnp_session_t *s, uint16_t tid, uint32_t *val) {
    for (size_t i = 0; i < s->stash_count; i++) {
        tnp_stash_item_t *it = &s->stash[i];
        if (it->ep != TNP_EP_EP0) {
            continue;
        }
        tnp_ep0_msg_t msg;
        if (tnp_ep0_unpack(it->data, it->len, &msg) < 0) {
            continue;
        }
        if (msg.tid == tid &&
            (msg.op == TNP_EP0_OP_CFG_READ_RSP || msg.op == TNP_EP0_OP_MEM_READ_RSP)) {
            if (val && msg.nwords >= 1) {
                *val = msg.words[0];
            }
            if (i + 1 < s->stash_count) {
                memmove(&s->stash[i], &s->stash[i + 1],
                        (s->stash_count - i - 1) * sizeof(s->stash[0]));
            }
            s->stash_count--;
            return true;
        }
    }
    return false;
}

static void dispatch_rx_msg(tnp_session_t *s, uint8_t ep, const uint8_t *data, size_t len,
                            bool allow_stash) {
    if (ep == TNP_EP_EP0) {
        tnp_ep0_msg_t msg;
        if (tnp_ep0_unpack(data, len, &msg) == 0 && msg.op == TNP_EP0_OP_INTERRUPT) {
            if (s->on_irq && msg.nwords >= 1) {
                s->on_irq(msg.words[0], s->irq_ctx);
            }
            return;
        }
        if (allow_stash) {
            stash_push(s, ep, data, len);
        }
        return;
    }
    if (s->on_ep_msg) {
        s->on_ep_msg(ep, data, len, s->ep_ctx);
    } else if (allow_stash) {
        stash_push(s, ep, data, len);
    }
}

static int recv_step(tnp_session_t *s, int wait_ms, bool has_pending_seq,
                     uint16_t pending_seq, bool *acked,
                     bool *retransmit_req, bool allow_stash) {
    if (s->fd < 0) {
        return -1;
    }
    struct pollfd pfd = { .fd = s->fd, .events = POLLIN, .revents = 0 };
    int pr = poll(&pfd, 1, wait_ms);
    if (pr < 0) {
        if (errno == EINTR) {
            return 0;
        }
        return -1;
    }
    if (pr == 0 || !(pfd.revents & POLLIN)) {
        return 0;
    }

    uint8_t buf[TNP_MAX_PACKET_SIZE + 512];
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);
    ssize_t n = recvfrom(s->fd, buf, sizeof(buf), MSG_DONTWAIT,
                         (struct sockaddr *)&from, &from_len);
    if (n <= 0) {
        return (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) ? 0 : -1;
    }
    /* Ignore packets from unexpected peer */
    if (from.sin_addr.s_addr != s->peer.sin_addr.s_addr) {
        return 0;
    }

    tnp_hdr_t h;
    const uint8_t *payload = NULL;
    size_t pay_len = 0;
    if (tnp_unpack_hdr(buf, (size_t)n, &h, &payload, &pay_len) < 0) {
        return 0;
    }
    if (h.flags & TNP_FLAG_DGRAM) {
        return 0;
    }
    if (h.flags & TNP_FLAG_RST) {
        s->connected = false;
        s->peer_reset = true;
        errno = ECONNRESET;
        return -1;
    }
    if (has_pending_seq && acked && !(*acked)) {
        if ((h.flags & TNP_FLAG_ACK) && tnp_seq_sub(h.ack, pending_seq) >= 0) {
            *acked = true;
        } else if ((h.flags & TNP_FLAG_NACK) && retransmit_req &&
                   tnp_seq_sub(h.ack, pending_seq) <= 0) {
            *retransmit_req = true;
        }
    }
    if (pay_len == 0) {
        return 1;
    }

    int diff = tnp_seq_sub(h.seq, s->rx_seq);
    if (diff == 1) {
        s->rx_seq = h.seq;
        (void)send_ctrl(s, TNP_FLAG_ACK, s->tx_seq, s->rx_seq);
        size_t off = 0;
        uint8_t ep = 0;
        const uint8_t *ep_pay = NULL;
        size_t ep_len = 0;
        while (tnp_iter_ep_msgs(payload, pay_len, &off, &ep, &ep_pay, &ep_len)) {
            dispatch_rx_msg(s, ep, ep_pay, ep_len, allow_stash);
        }
    } else if (diff <= 0) {
        /* Duplicate packet: re-ACK last contiguous rx_seq */
        (void)send_ctrl(s, TNP_FLAG_ACK, s->tx_seq, s->rx_seq);
    } else {
        /* Out-of-order: request retransmission starting after rx_seq */
        uint16_t miss = (uint16_t)((s->rx_seq + 1u) & TNP_SEQ_MASK);
        (void)send_ctrl(s, TNP_FLAG_NACK, s->tx_seq, miss);
    }
    return 1;
}

int tnp_session_connect(tnp_session_t *s, const char *ip, uint16_t port, int timeout_ms) {
    if (!s || !ip) {
        return -1;
    }
    if (s->fd >= 0) {
        tnp_session_close(s);
    }

    memset(&s->peer, 0, sizeof(s->peer));
    s->peer.sin_family = AF_INET;
    s->peer.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &s->peer.sin_addr) != 1) {
        return -1;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -1;
    }
    s->fd = fd;
    s->tx_seq = 0;
    s->rx_seq = 0;
    s->next_tid = 1;
    s->connected = false;
    s->peer_reset = false;
    s->stash_count = 0;

    uint16_t syn_seq = s->tx_seq;
    bool saw_syn_nack = false;
    int rst_count = 0;
    uint64_t deadline = tnp_monotonic_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 2000);
    uint64_t next_tx = 0;

    while (tnp_monotonic_ms() < deadline) {
        uint64_t now = tnp_monotonic_ms();
        if (now >= next_tx) {
            if (send_ctrl(s, TNP_FLAG_SYN, syn_seq, 0) < 0) {
                close(s->fd);
                s->fd = -1;
                return -1;
            }
            next_tx = now + TNP_RETRY_INTERVAL_MS;
        }
        uint64_t wait_until = (next_tx < deadline) ? next_tx : deadline;
        int wait_ms = (int)(wait_until > now ? (wait_until - now) : 0);

        struct pollfd pfd = { .fd = s->fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, wait_ms);
        if (pr <= 0 || !(pfd.revents & POLLIN)) {
            continue;
        }

        uint8_t buf[TNP_MAX_PACKET_SIZE];
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        ssize_t n = recvfrom(s->fd, buf, sizeof(buf), MSG_DONTWAIT,
                             (struct sockaddr *)&from, &from_len);
        if (n < (ssize_t)TNP_HDR_SIZE) {
            continue;
        }
        if (from.sin_addr.s_addr != s->peer.sin_addr.s_addr) {
            continue;
        }

        tnp_hdr_t h;
        if (tnp_unpack_hdr(buf, (size_t)n, &h, NULL, NULL) < 0) {
            continue;
        }
        if (h.flags & TNP_FLAG_DGRAM) {
            continue;
        }
        if ((h.flags & (TNP_FLAG_SYN | TNP_FLAG_ACK)) == (TNP_FLAG_SYN | TNP_FLAG_ACK)) {
            s->tx_seq = (uint16_t)((syn_seq + 1u) & TNP_SEQ_MASK);
            s->rx_seq = h.seq;
            if (send_ctrl(s, TNP_FLAG_ACK, s->tx_seq, s->rx_seq) < 0) {
                close(s->fd);
                s->fd = -1;
                return -1;
            }
            s->connected = true;
            return 0;
        }
        if ((h.flags & (TNP_FLAG_SYN | TNP_FLAG_NACK)) == (TNP_FLAG_SYN | TNP_FLAG_NACK)) {
            saw_syn_nack = true;
            (void)send_ctrl(s, TNP_FLAG_RST, syn_seq, 0);
            next_tx = tnp_monotonic_ms() + 50u;
            continue;
        }
        if (h.flags & TNP_FLAG_RST) {
            if (saw_syn_nack || rst_count < 2) {
                rst_count++;
                saw_syn_nack = false;
                next_tx = tnp_monotonic_ms() + 50u;
                continue;
            }
            s->peer_reset = true;
            close(s->fd);
            s->fd = -1;
            errno = ECONNRESET;
            return -1;
        }
        /* Clear stale session state and re-send SYN immediately */
        (void)send_ctrl(s, TNP_FLAG_RST, syn_seq, 0);
        next_tx = 0;
    }

    close(s->fd);
    s->fd = -1;
    errno = saw_syn_nack ? EBUSY : ETIMEDOUT;
    return -1;
}

void tnp_session_close(tnp_session_t *s) {
    if (!s) {
        return;
    }
    if (s->fd >= 0) {
        if (s->connected) {
            (void)send_ctrl(s, TNP_FLAG_RST, s->tx_seq, s->rx_seq);
        }
        close(s->fd);
        s->fd = -1;
    }
    s->connected = false;
    s->stash_count = 0;
}

static int send_reliable_and_wait(tnp_session_t *s, const uint8_t *ep_bytes, size_t ep_len,
                                  bool want_ep0_rsp, uint16_t rsp_tid,
                                  uint32_t *rsp_val, int timeout_ms) {
    if (!s || !s->connected || s->fd < 0) {
        errno = ENOTCONN;
        return -1;
    }
    if (TNP_HDR_SIZE + ep_len > TNP_MAX_UDP_PAYLOAD) {
        errno = EMSGSIZE;
        return -1;
    }

    uint16_t seq = s->tx_seq;
    s->tx_seq = (uint16_t)((seq + 1u) & TNP_SEQ_MASK);

    uint8_t pkt[TNP_MAX_PACKET_SIZE];
    tnp_hdr_t h = {
        .version = TNP_VERSION,
        .flags = TNP_FLAG_ACK,
        .seq = seq,
        .ack = s->rx_seq,
        .security_param = 0,
    };
    if (tnp_pack_hdr(pkt, sizeof(pkt), &h) < 0) {
        return -1;
    }
    memcpy(pkt + TNP_HDR_SIZE, ep_bytes, ep_len);
    size_t pkt_len = TNP_HDR_SIZE + ep_len;

    bool acked = false;
    bool got_rsp = !want_ep0_rsp;
    uint32_t captured_val = 0;
    uint64_t deadline = tnp_monotonic_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 2000);
    uint64_t next_tx = 0;

    while (tnp_monotonic_ms() < deadline) {
        if (want_ep0_rsp && !got_rsp) {
            if (stash_take_ep0_rsp(s, rsp_tid, &captured_val)) {
                got_rsp = true;
            }
        }
        if (acked && got_rsp) {
            if (want_ep0_rsp && rsp_val) {
                *rsp_val = captured_val;
            }
            return 0;
        }

        uint64_t now = tnp_monotonic_ms();
        if (!acked && now >= next_tx) {
            /* Refresh ACK field on retransmit so rx_seq stays current */
            tnp_hdr_t rh = h;
            rh.ack = s->rx_seq;
            (void)tnp_pack_hdr(pkt, sizeof(pkt), &rh);
            if (sendto(s->fd, pkt, pkt_len, 0,
                       (const struct sockaddr *)&s->peer, sizeof(s->peer)) < 0) {
                return -1;
            }
            next_tx = now + TNP_RETRY_INTERVAL_MS;
        }

        uint64_t wait_until = (!acked && next_tx < deadline) ? next_tx : deadline;
        int wait_ms = (int)(wait_until > now ? (wait_until - now) : 0);
        if (wait_ms > 50) {
            wait_ms = 50;
        }

        bool retx = false;
        int r = recv_step(s, wait_ms, true, seq, &acked, &retx, true);
        if (r < 0) {
            return -1;
        }
        if (retx) {
            next_tx = 0;
        }
    }

    if (want_ep0_rsp && !got_rsp) {
        if (stash_take_ep0_rsp(s, rsp_tid, &captured_val)) {
            got_rsp = true;
        }
    }
    if (acked && got_rsp) {
        if (want_ep0_rsp && rsp_val) {
            *rsp_val = captured_val;
        }
        return 0;
    }
    errno = ETIMEDOUT;
    return -1;
}

static int ep0_op(tnp_session_t *s, uint8_t op, uint32_t addr,
                  uint32_t wr_val, uint32_t *rd_val, bool want_rsp, int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    uint16_t tid = s->next_tid++;
    if (s->next_tid == 0) {
        s->next_tid = 1;
    }
    tnp_ep0_msg_t msg = {
        .op = op,
        .nwords = 1,
        .addr = addr,
        .tid = tid,
        .words = { wr_val },
    };
    uint8_t ep0_buf[32];
    int ep0_len = tnp_ep0_pack(ep0_buf, sizeof(ep0_buf), &msg);
    if (ep0_len < 0) {
        return -1;
    }
    uint8_t ep_buf[64];
    int ep_len = tnp_pack_ep_msg(ep_buf, sizeof(ep_buf), TNP_EP_EP0, ep0_buf, (size_t)ep0_len);
    if (ep_len < 0) {
        return -1;
    }
    return send_reliable_and_wait(s, ep_buf, (size_t)ep_len, want_rsp, tid, rd_val, timeout_ms);
}

int tnp_session_cfg_read(tnp_session_t *s, uint32_t reg, uint32_t *val, int timeout_ms) {
    return ep0_op(s, TNP_EP0_OP_CFG_READ, reg, 0, val, true, timeout_ms);
}

int tnp_session_cfg_write(tnp_session_t *s, uint32_t reg, uint32_t val, int timeout_ms) {
    return ep0_op(s, TNP_EP0_OP_CFG_WRITE, reg, val, NULL, false, timeout_ms);
}

int tnp_session_mem_read(tnp_session_t *s, uint32_t addr, uint32_t *val, int timeout_ms) {
    return ep0_op(s, TNP_EP0_OP_MEM_READ, addr, 0, val, true, timeout_ms);
}

int tnp_session_mem_write(tnp_session_t *s, uint32_t addr, uint32_t val, int timeout_ms) {
    return ep0_op(s, TNP_EP0_OP_MEM_WRITE, addr, val, NULL, false, timeout_ms);
}

int tnp_session_mem_write_batch(tnp_session_t *s, const tnp_reg_write_t *writes,
                                size_t count, int timeout_ms) {
    if (!s || !s->connected || (!writes && count > 0)) {
        return -1;
    }
    size_t idx = 0;
    while (idx < count) {
        uint8_t ep_buf[TNP_MAX_UDP_PAYLOAD - TNP_HDR_SIZE];
        size_t pos = 0;
        while (idx < count && pos + 12u <= sizeof(ep_buf)) {
            uint16_t tid = s->next_tid++;
            if (s->next_tid == 0) {
                s->next_tid = 1;
            }
            tnp_ep0_msg_t msg = {
                .op = TNP_EP0_OP_MEM_WRITE,
                .nwords = 1,
                .addr = writes[idx].addr,
                .tid = tid,
                .words = { writes[idx].value },
            };
            uint8_t ep0_buf[16];
            int ep0_len = tnp_ep0_pack(ep0_buf, sizeof(ep0_buf), &msg);
            if (ep0_len < 0) {
                return -1;
            }
            int wlen = tnp_pack_ep_msg(ep_buf + pos, sizeof(ep_buf) - pos,
                                       TNP_EP_EP0, ep0_buf, (size_t)ep0_len);
            if (wlen < 0) {
                break;
            }
            pos += (size_t)wlen;
            idx++;
        }
        if (pos == 0) {
            return -1;
        }
        if (send_reliable_and_wait(s, ep_buf, pos, false, 0, NULL, timeout_ms) < 0) {
            return -1;
        }
    }
    return 0;
}

int tnp_session_ep_send(tnp_session_t *s, uint8_t ep, const uint8_t *payload,
                        size_t len, int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    uint8_t ep_buf[TNP_MAX_UDP_PAYLOAD - TNP_HDR_SIZE];
    int ep_len = tnp_pack_ep_msg(ep_buf, sizeof(ep_buf), ep, payload, len);
    if (ep_len < 0) {
        errno = EMSGSIZE;
        return -1;
    }
    return send_reliable_and_wait(s, ep_buf, (size_t)ep_len, false, 0, NULL, timeout_ms);
}

int tnp_session_ep_send_batch(tnp_session_t *s, uint8_t ep,
                              const uint8_t *const *msgs, const size_t *lens,
                              size_t count, int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    if (count == 0) {
        return 0;
    }
    if (!msgs || !lens) {
        errno = EINVAL;
        return -1;
    }

    const size_t max_pay = TNP_MAX_UDP_PAYLOAD - TNP_HDR_SIZE;
    uint8_t ep_buf[TNP_MAX_UDP_PAYLOAD - TNP_HDR_SIZE];
    size_t pos = 0;

    for (size_t i = 0; i < count; i++) {
        size_t mlen = lens[i];
        if (!msgs[i] || mlen > 0x7FFu || TNP_EP_HDR_SIZE + mlen > max_pay) {
            errno = EMSGSIZE;
            return -1;
        }
        if (pos > 0 && pos + TNP_EP_HDR_SIZE + mlen > max_pay) {
            if (send_reliable_and_wait(s, ep_buf, pos, false, 0, NULL, timeout_ms) < 0) {
                return -1;
            }
            pos = 0;
        }
        int wlen = tnp_pack_ep_msg(ep_buf + pos, max_pay - pos, ep, msgs[i], mlen);
        if (wlen < 0) {
            errno = EMSGSIZE;
            return -1;
        }
        pos += (size_t)wlen;
    }

    if (pos > 0) {
        if (send_reliable_and_wait(s, ep_buf, pos, false, 0, NULL, timeout_ms) < 0) {
            return -1;
        }
    }
    return 0;
}

int tnp_session_poll(tnp_session_t *s, int timeout_ms) {
    if (!s || !s->connected) {
        return -1;
    }
    return recv_step(s, timeout_ms, false, 0, NULL, NULL, false);
}
