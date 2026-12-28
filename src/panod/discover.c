#include "discover.h"
#include "log.h"
#include "tnp/codec.h"
#include "tnp/discover.h"
#include "tnp/protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define META_BOARD_ID  (1u << 0)
#define META_FPGA_REV  (1u << 1)
#define META_MAC_HI    (1u << 2)
#define META_MAC_LO    (1u << 3)
#define META_PEER_IP   (1u << 4)
#define META_SERIAL_0  (1u << 5)
#define META_SERIAL_1  (1u << 6)
#define META_SERIAL_2  (1u << 7)
#define META_SERIAL_3  (1u << 8)
#define META_BASE_MASK (META_BOARD_ID | META_FPGA_REV | META_MAC_HI | META_MAC_LO | META_PEER_IP)
#define META_G2_SERIAL (META_SERIAL_0 | META_SERIAL_1 | META_SERIAL_2 | META_SERIAL_3)

#define META_REFRESH_MS 30000u

static uint16_t next_seq(disc_engine_t *d) {
    uint16_t s = d->next_seq;
    d->next_seq = (uint16_t)((s + 1u) & TNP_SEQ_MASK);
    return s;
}

static uint16_t next_tid(disc_engine_t *d) {
    uint16_t t = d->next_tid++;
    if (d->next_tid == 0) {
        d->next_tid = 1;
    }
    return t;
}

static bool iface_selected(const panod_config_t *cfg, const char *name, unsigned flags) {
    if (!(flags & IFF_UP)) {
        return false;
    }
    if (cfg->interfaces_all) {
        return !(flags & IFF_LOOPBACK);
    }
    for (size_t i = 0; i < cfg->interface_count; i++) {
        if (strcmp(cfg->interfaces[i], name) == 0) {
            return true;
        }
    }
    return false;
}

static int open_udp_sock(struct in_addr bind_ip, uint16_t port, bool bcast, const char *ifname) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bcast) {
        (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    }
    if (ifname && ifname[0]) {
        /* SO_BINDTODEVICE may fail without CAP_NET_RAW; ignore gracefully */
        (void)setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t)strlen(ifname));
    }

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr = bind_ip;
    sa.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

int discover_init(disc_engine_t *d, const panod_config_t *cfg,
                  disc_device_cb_t on_device, disc_mem_rsp_cb_t on_mem_rsp, void *ctx) {
    memset(d, 0, sizeof(*d));
    d->cfg = cfg;
    d->unicast_idx = -1;
    d->next_seq = 0x123;
    d->next_tid = 1;
    d->on_device = on_device;
    d->on_mem_rsp = on_mem_rsp;
    d->cb_ctx = ctx;

    /* Primary INADDR_ANY listener on discover_src_port to catch all replies */
    struct in_addr any = { .s_addr = htonl(INADDR_ANY) };
    int primary_fd = open_udp_sock(any, cfg->discover_src_port, true, NULL);
    if (primary_fd < 0) {
        LOG_ERR("failed to bind discovery UDP port %u: %s",
                cfg->discover_src_port, strerror(errno));
        return -1;
    }
    disc_sock_t *ps = &d->socks[d->sock_count++];
    ps->fd = primary_fd;
    ps->local_ip = any;
    ps->bcast_ip.s_addr = htonl(INADDR_BROADCAST);
    snprintf(ps->ifname, sizeof(ps->ifname), "any");
    ps->is_unicast = true;
    d->unicast_idx = 0;

    /* Enumerate matching IPv4 interfaces for directed broadcast probes */
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) == 0) {
        for (struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) {
                continue;
            }
            if (!iface_selected(cfg, ifa->ifa_name, ifa->ifa_flags)) {
                continue;
            }
            if (d->sock_count >= DISC_MAX_SOCKS) {
                LOG_WRN("max discovery sockets (%d) reached", DISC_MAX_SOCKS);
                break;
            }
            struct sockaddr_in *sin = (struct sockaddr_in *)ifa->ifa_addr;
            struct sockaddr_in *msk = (struct sockaddr_in *)ifa->ifa_netmask;
            bool is_lo = (ifa->ifa_flags & IFF_LOOPBACK) != 0;

            struct in_addr bcast;
            if (is_lo) {
                bcast = sin->sin_addr;
            } else if (ifa->ifa_broadaddr && ifa->ifa_broadaddr->sa_family == AF_INET) {
                bcast = ((struct sockaddr_in *)ifa->ifa_broadaddr)->sin_addr;
            } else if (msk) {
                bcast.s_addr = sin->sin_addr.s_addr | ~msk->sin_addr.s_addr;
            } else {
                bcast.s_addr = htonl(INADDR_BROADCAST);
            }

            /* Store interface broadcast target metadata; probes go out from the
             * primary socket bound to discover_src_port (8320). */
            disc_sock_t *s = &d->socks[d->sock_count++];
            s->fd = -1;
            s->local_ip = sin->sin_addr;
            s->bcast_ip = bcast;
            s->is_loopback = is_lo;
            snprintf(s->ifname, sizeof(s->ifname), "%s", ifa->ifa_name);
            char ipbuf[16], bbuf[16];
            inet_ntop(AF_INET, &s->local_ip, ipbuf, sizeof(ipbuf));
            inet_ntop(AF_INET, &s->bcast_ip, bbuf, sizeof(bbuf));
            LOG_INF("discovery iface %s (%s -> %s)", s->ifname, ipbuf, bbuf);
        }
        freeifaddrs(ifaddr);
    } else {
        LOG_WRN("getifaddrs failed: %s; using global broadcast only", strerror(errno));
    }

    return 0;
}

void discover_close(disc_engine_t *d) {
    if (!d) {
        return;
    }
    for (size_t i = 0; i < d->sock_count; i++) {
        if (d->socks[i].fd >= 0) {
            close(d->socks[i].fd);
            d->socks[i].fd = -1;
        }
    }
    d->sock_count = 0;
}

int discover_get_fds(const disc_engine_t *d, int *fds, int max_fds) {
    int n = 0;
    for (size_t i = 0; i < d->sock_count && n < max_fds; i++) {
        if (d->socks[i].fd >= 0) {
            fds[n++] = d->socks[i].fd;
        }
    }
    return n;
}

static void send_pkt(int fd, struct in_addr dst, uint16_t port,
                     const uint8_t *buf, size_t len) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr = dst;
    sa.sin_port = htons(port);
    ssize_t n = sendto(fd, buf, len, 0, (struct sockaddr *)&sa, sizeof(sa));
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != ENETUNREACH) {
        char ipbuf[16];
        inet_ntop(AF_INET, &dst, ipbuf, sizeof(ipbuf));
        LOG_DBG("sendto %s:%u failed: %s", ipbuf, port, strerror(errno));
    }
}

static void send_meta_queries(disc_engine_t *d, disc_probe_t *p, uint64_t now_ms) {
    if (d->unicast_idx < 0) {
        return;
    }
    struct in_addr dst;
    if (inet_pton(AF_INET, p->ip, &dst) != 1) {
        return;
    }
    int fd = d->socks[d->unicast_idx].fd;
    uint32_t regs[5] = {
        TNP_CFG_FPGA_REV, TNP_CFG_MAC_HI, TNP_CFG_MAC_LO, TNP_CFG_PEER_IP,
        TNP_CFG_BOARD_ID
    };
    uint16_t tids[5];
    for (int i = 0; i < 5; i++) {
        tids[i] = next_tid(d);
    }
    uint8_t pkt[256];
    int len = tnp_build_dgram_cfg_reads(pkt, sizeof(pkt), next_seq(d), regs, tids, 4);
    if (len > 0) {
        send_pkt(fd, dst, d->cfg->tnp_port, pkt, (size_t)len);
    }
    /* Also send individually in case firmware only replies to one CfgRead per DGRAM */
    for (int i = 0; i < 4; i++) {
        len = tnp_build_dgram_cfg_read(pkt, sizeof(pkt), next_seq(d), regs[i], next_tid(d));
        if (len > 0) {
            send_pkt(fd, dst, d->cfg->tnp_port, pkt, (size_t)len);
        }
    }
    if (tnp_board_is_g2(p->board_id) && !p->meta_sent_serial) {
        uint32_t sregs[4] = {
            TNP_CFG_SERIAL_0, TNP_CFG_SERIAL_1, TNP_CFG_SERIAL_2, TNP_CFG_SERIAL_3
        };
        for (int i = 0; i < 4; i++) {
            len = tnp_build_dgram_cfg_read(pkt, sizeof(pkt), next_seq(d), sregs[i], next_tid(d));
            if (len > 0) {
                send_pkt(fd, dst, d->cfg->tnp_port, pkt, (size_t)len);
            }
        }
        p->meta_sent_serial = true;
    }
    p->meta_req_ms = now_ms;
}

static disc_probe_t *get_or_add_probe(disc_engine_t *d, const char *ip,
                                      uint32_t ip_host, uint64_t now_ms) {
    disc_probe_t *free_slot = NULL;
    disc_probe_t *oldest = NULL;
    for (size_t i = 0; i < DISC_MAX_PROBES; i++) {
        disc_probe_t *p = &d->probes[i];
        if (p->used) {
            if (p->ip_host == ip_host) {
                return p;
            }
            if (!oldest || p->last_seen_ms < oldest->last_seen_ms) {
                oldest = p;
            }
        } else if (!free_slot) {
            free_slot = p;
        }
    }
    disc_probe_t *slot = free_slot ? free_slot : oldest;
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    slot->ip_host = ip_host;
    snprintf(slot->ip, sizeof(slot->ip), "%s", ip);
    slot->last_seen_ms = now_ms;
    return slot;
}

static void maybe_notify_probe(disc_engine_t *d, disc_probe_t *p, uint64_t now_ms) {
    if ((p->have_mask & META_BASE_MASK) != META_BASE_MASK) {
        return;
    }
    if (tnp_board_is_g2(p->board_id) && (p->have_mask & META_G2_SERIAL) != META_G2_SERIAL) {
        /* Wait briefly for serial words before notifying */
        if (now_ms < p->meta_req_ms + (uint64_t)d->cfg->probe_timeout_ms) {
            return;
        }
    }
    tnp_format_mac_regs(p->mac_hi, p->mac_lo, p->mac);
    if ((p->have_mask & META_G2_SERIAL) == META_G2_SERIAL) {
        if (!tnp_decode_serial_words(p->serial_words, p->serial)) {
            snprintf(p->serial, sizeof(p->serial), "unknown");
        }
    } else if (p->serial[0] == '\0') {
        snprintf(p->serial, sizeof(p->serial), "unknown");
    }
    p->meta_time_ms = now_ms;
    p->notified = true;
    if (d->on_device) {
        d->on_device(p->mac, p->ip, p->board_id, p->fpga_rev,
                     p->peer_ip, p->serial, d->cb_ctx);
    }
}

void discover_handle_fd(disc_engine_t *d, int fd, uint64_t now_ms) {
    uint8_t buf[TNP_MAX_PACKET_SIZE];
    for (int iter = 0; iter < 64; iter++) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        ssize_t n = recvfrom(fd, buf, sizeof(buf), 0,
                             (struct sockaddr *)&from, &from_len);
        if (n <= 0) {
            break;
        }
        tnp_hdr_t h;
        const uint8_t *payload = NULL;
        size_t pay_len = 0;
        if (tnp_unpack_hdr(buf, (size_t)n, &h, &payload, &pay_len) < 0) {
            continue;
        }
        if (!(h.flags & TNP_FLAG_DGRAM)) {
            continue;
        }
        char ip[16];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        uint32_t ip_host = ntohl(from.sin_addr.s_addr);

        size_t off = 0;
        uint8_t ep = 0;
        const uint8_t *ep_pay = NULL;
        size_t ep_len = 0;
        while (tnp_iter_ep_msgs(payload, pay_len, &off, &ep, &ep_pay, &ep_len)) {
            if (ep != TNP_EP_EP0) {
                continue;
            }
            tnp_ep0_msg_t msg;
            if (tnp_ep0_unpack(ep_pay, ep_len, &msg) < 0 || msg.nwords < 1) {
                continue;
            }
            if (msg.op == TNP_EP0_OP_MEM_READ_RSP) {
                if (d->on_mem_rsp) {
                    d->on_mem_rsp(ip, msg.addr, msg.tid, msg.words[0], d->cb_ctx);
                }
                continue;
            }
            if (msg.op != TNP_EP0_OP_CFG_READ_RSP) {
                continue;
            }
            disc_probe_t *p = get_or_add_probe(d, ip, ip_host, now_ms);
            p->last_seen_ms = now_ms;
            uint32_t v = msg.words[0];
            switch (msg.addr) {
            case TNP_CFG_BOARD_ID:
                p->board_id = v;
                p->have_mask |= META_BOARD_ID;
                LOG_DBG("discovery reply from %s: board_id=0x%08x (%s)",
                        ip, v, tnp_board_name(v));
                if (!p->notified || (now_ms - p->meta_time_ms) >= META_REFRESH_MS) {
                    if (now_ms - p->meta_req_ms >= (uint64_t)d->cfg->probe_timeout_ms) {
                        send_meta_queries(d, p, now_ms);
                    }
                }
                break;
            case TNP_CFG_FPGA_REV:
                p->fpga_rev = v;
                p->have_mask |= META_FPGA_REV;
                break;
            case TNP_CFG_MAC_HI:
                p->mac_hi = v;
                p->have_mask |= META_MAC_HI;
                break;
            case TNP_CFG_MAC_LO:
                p->mac_lo = v;
                p->have_mask |= META_MAC_LO;
                break;
            case TNP_CFG_PEER_IP:
                p->peer_ip = v;
                p->have_mask |= META_PEER_IP;
                break;
            case TNP_CFG_SERIAL_0:
                p->serial_words[0] = v;
                p->have_mask |= META_SERIAL_0;
                break;
            case TNP_CFG_SERIAL_1:
                p->serial_words[1] = v;
                p->have_mask |= META_SERIAL_1;
                break;
            case TNP_CFG_SERIAL_2:
                p->serial_words[2] = v;
                p->have_mask |= META_SERIAL_2;
                break;
            case TNP_CFG_SERIAL_3:
                p->serial_words[3] = v;
                p->have_mask |= META_SERIAL_3;
                break;
            default:
                break;
            }
            maybe_notify_probe(d, p, now_ms);
        }
    }
}

void discover_tick(disc_engine_t *d, uint64_t now_ms) {
    /* Flush any completed probes that stopped waiting for optional serial words */
    for (size_t i = 0; i < DISC_MAX_PROBES; i++) {
        disc_probe_t *p = &d->probes[i];
        if (!p->used) {
            continue;
        }
        if ((p->have_mask & META_BASE_MASK) == META_BASE_MASK && !p->notified) {
            maybe_notify_probe(d, p, now_ms);
        }
        if (now_ms - p->last_seen_ms > (uint64_t)d->cfg->offline_timeout_ms * 2u) {
            p->used = false;
        }
    }

    if (now_ms < d->next_poll_ms) {
        return;
    }
    d->next_poll_ms = now_ms + (uint64_t)d->cfg->poll_interval_ms;

    uint8_t probe[32];
    int plen = tnp_build_discover_probe(probe, sizeof(probe), next_seq(d), next_tid(d));
    if (plen < 0) {
        return;
    }

    /* Send one directed broadcast per unique subnet from primary socket (port 8320). */
    uint32_t sent_bcast[DISC_MAX_SOCKS];
    size_t sent_count = 0;
    for (size_t i = 0; i < d->sock_count; i++) {
        disc_sock_t *s = &d->socks[i];
        if (s->is_unicast || s->is_loopback) {
            continue;
        }
        bool dup = false;
        for (size_t j = 0; j < sent_count; j++) {
            if (sent_bcast[j] == s->bcast_ip.s_addr) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        int send_fd = (d->unicast_idx >= 0) ? d->socks[d->unicast_idx].fd : s->fd;
        if (send_fd >= 0) {
            send_pkt(send_fd, s->bcast_ip, d->cfg->tnp_port, probe, (size_t)plen);
            sent_bcast[sent_count++] = s->bcast_ip.s_addr;
        }
    }
    if (d->cfg->interfaces_all && sent_count == 0 && d->unicast_idx >= 0) {
        struct in_addr bcast = { .s_addr = htonl(INADDR_BROADCAST) };
        send_pkt(d->socks[d->unicast_idx].fd, bcast, d->cfg->tnp_port,
                 probe, (size_t)plen);
    }

    /* Send unicast probes to configured targets (paced up to 64 per tick) */
    if (d->cfg->target_count > 0 && d->unicast_idx >= 0) {
        int fd = d->socks[d->unicast_idx].fd;
        size_t batch = d->cfg->target_count < 64u ? d->cfg->target_count : 64u;
        for (size_t i = 0; i < batch; i++) {
            uint32_t ip_h = d->cfg->targets[d->target_cursor % d->cfg->target_count];
            d->target_cursor = (d->target_cursor + 1u) % d->cfg->target_count;
            struct in_addr dst = { .s_addr = htonl(ip_h) };
            send_pkt(fd, dst, d->cfg->tnp_port, probe, (size_t)plen);
        }
    }
}

int discover_next_timeout_ms(const disc_engine_t *d, uint64_t now_ms) {
    if (now_ms >= d->next_poll_ms) {
        return 0;
    }
    uint64_t diff = d->next_poll_ms - now_ms;
    return diff > 1000u ? 1000 : (int)diff;
}

int discover_send_mem_read(disc_engine_t *d, const char *ip, uint32_t addr, uint16_t *out_tid) {
    if (!d || !ip || d->unicast_idx < 0) {
        return -1;
    }
    struct in_addr dst;
    if (inet_pton(AF_INET, ip, &dst) != 1) {
        return -1;
    }
    uint16_t tid = next_tid(d);
    uint8_t pkt[32];
    int len = tnp_build_dgram_mem_read(pkt, sizeof(pkt), next_seq(d), addr, tid);
    if (len < 0) {
        return -1;
    }
    send_pkt(d->socks[d->unicast_idx].fd, dst, d->cfg->tnp_port, pkt, (size_t)len);
    if (out_tid) {
        *out_tid = tid;
    }
    return 0;
}
