#include "tnp/codec.h"
#include "tnp/protocol.h"
#include "tnp/session.h"

#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    const char *bind_ip;
    uint16_t    port;
    uint32_t    board_id;
    uint32_t    fpga_rev;
    uint32_t    mac_hi;
    uint32_t    mac_lo;
    uint32_t    serial_words[4];
    bool        allow_dgram_mem;
    const char *stats_file;

    /* Live state */
    int                fd;
    uint8_t            edid[128];
    uint32_t           i2c_addr;
    uint32_t           i2c_offset;
    uint32_t           i2c_ctrl;
    uint32_t           vdc_ctrl;
    uint32_t           vga_ctrl;
    uint32_t           watchdog;
    uint32_t           button_cnt;

    /* Stream session state */
    bool               sess_open;
    struct sockaddr_in peer;
    uint16_t           tx_seq;
    uint16_t           rx_seq;
    uint16_t           irq_tid;

    /* Stats */
    uint64_t           stat_discover;
    uint64_t           stat_sessions;
    uint64_t           stat_rst;
    uint64_t           stat_edid_reads;
    uint64_t           stat_led_writes;
    uint64_t           stat_pattern_writes;
    uint64_t           stat_vdc_cmds;
    uint64_t           stat_irqs_sent;
} sim_t;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_btn = 0;

static void on_term(int sig) { (void)sig; g_stop = 1; }
static void on_usr1(int sig) { (void)sig; g_btn = 1; }

static void build_sample_edid(uint8_t edid[128]) {
    memset(edid, 0, 128);
    /* Magic header */
    const uint8_t hdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    memcpy(edid, hdr, 8);
    edid[8] = 0x41; edid[9] = 0x2E; /* mfg "PNL" */
    edid[18] = 1;   edid[19] = 3;   /* EDID 1.3 */
    /* DTD at offset 54: 1920x1200 @ 60Hz RB (154.00 MHz, 2080x1235 total) */
    uint8_t *d = edid + 54;
    d[0] = 0x28; d[1] = 0x3C; /* 15400 * 10kHz = 154.00 MHz */
    d[2] = 0x80; /* hactive low = 0x80 (1920 = 0x780) */
    d[3] = 0xA0; /* hblank low = 0xA0 (160 = 0x0A0) */
    d[4] = 0x70; /* hactive[11:8]=7, hblank[11:8]=0 */
    d[5] = 0xB0; /* vactive low = 0xB0 (1200 = 0x4B0) */
    d[6] = 0x23; /* vblank low = 0x23 (35 = 0x023) */
    d[7] = 0x40; /* vactive[11:8]=4, vblank[11:8]=0 */
    d[8] = 0x30; /* hfp = 48 */
    d[9] = 0x20; /* hsync = 32 */
    d[10] = 0x36; /* vfp = 3, vsync = 6 */
    d[11] = 0x00;
    d[17] = 0x1A; /* digital, +hsync, -vsync */
    /* Valid checksum */
    uint8_t sum = 0;
    for (int i = 0; i < 127; i++) {
        sum = (uint8_t)(sum + edid[i]);
    }
    edid[127] = (uint8_t)(0u - sum);
}

static void encode_serial_words(const char *s, uint32_t out[4]) {
    uint8_t raw[16];
    memset(raw, 0, sizeof(raw));
    if (s) {
        size_t n = strlen(s);
        if (n > 16) n = 16;
        memcpy(raw, s, n);
    }
    for (int i = 0; i < 4; i++) {
        /* Reversed bytes per word to match factory format */
        out[i] = (uint32_t)raw[i * 4 + 0] |
                 ((uint32_t)raw[i * 4 + 1] << 8) |
                 ((uint32_t)raw[i * 4 + 2] << 16) |
                 ((uint32_t)raw[i * 4 + 3] << 24);
    }
}

static bool parse_mac(const char *s, uint32_t *hi, uint32_t *lo) {
    unsigned b[6];
    if (sscanf(s, "%02x:%02x:%02x:%02x:%02x:%02x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    *hi = ((uint32_t)b[0] << 8) | (uint32_t)b[1];
    *lo = ((uint32_t)b[2] << 24) | ((uint32_t)b[3] << 16) |
          ((uint32_t)b[4] << 8) | (uint32_t)b[5];
    return true;
}

static void write_stats(const sim_t *sim) {
    if (!sim->stats_file || !sim->stats_file[0]) {
        return;
    }
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s.tmp", sim->stats_file);
    FILE *fp = fopen(tmp, "w");
    if (!fp) {
        return;
    }
    fprintf(fp,
            "discover=%llu\n"
            "sessions=%llu\n"
            "rst=%llu\n"
            "edid_reads=%llu\n"
            "led_writes=%llu\n"
            "pattern_writes=%llu\n"
            "vdc_cmds=%llu\n"
            "irqs_sent=%llu\n"
            "button_cnt=%u\n",
            (unsigned long long)sim->stat_discover,
            (unsigned long long)sim->stat_sessions,
            (unsigned long long)sim->stat_rst,
            (unsigned long long)sim->stat_edid_reads,
            (unsigned long long)sim->stat_led_writes,
            (unsigned long long)sim->stat_pattern_writes,
            (unsigned long long)sim->stat_vdc_cmds,
            (unsigned long long)sim->stat_irqs_sent,
            sim->button_cnt);
    fclose(fp);
    rename(tmp, sim->stats_file);
}

static bool read_cfg(const sim_t *sim, uint32_t reg, uint32_t *val) {
    switch (reg) {
    case TNP_CFG_BOARD_ID: *val = sim->board_id; return true;
    case TNP_CFG_FPGA_REV: *val = sim->fpga_rev; return true;
    case TNP_CFG_SERIAL_0: *val = sim->serial_words[0]; return true;
    case TNP_CFG_SERIAL_1: *val = sim->serial_words[1]; return true;
    case TNP_CFG_SERIAL_2: *val = sim->serial_words[2]; return true;
    case TNP_CFG_SERIAL_3: *val = sim->serial_words[3]; return true;
    case TNP_CFG_MAC_HI:   *val = sim->mac_hi; return true;
    case TNP_CFG_MAC_LO:   *val = sim->mac_lo; return true;
    case TNP_CFG_IP_ADDR:  *val = 0x7F000001u; return true;
    case TNP_CFG_NETMASK:  *val = 0xFF000000u; return true;
    case TNP_CFG_GATEWAY:  *val = 0x00000000u; return true;
    case TNP_CFG_PEER_IP:  *val = sim->sess_open ? ntohl(sim->peer.sin_addr.s_addr) : 0u; return true;
    case TNP_CFG_WATCHDOG: *val = sim->watchdog; return true;
    default:               *val = 0u; return true;
    }
}

static uint32_t read_mem(sim_t *sim, uint32_t addr) {
    switch (addr) {
    case TNP_MEM_BUTTON_CNT: return sim->button_cnt;
    case TNP_MEM_VDC_CTRL:   return sim->vdc_ctrl;
    case TNP_MEM_VGA_CTRL:   return sim->vga_ctrl;
    case TNP_MEM_I2C_ADDR:   return sim->i2c_addr;
    case TNP_MEM_I2C_OFFSET: return sim->i2c_offset;
    case TNP_MEM_I2C_CTRL:   return sim->i2c_ctrl;
    case TNP_MEM_I2C_STATUS: return 1u;
    case TNP_MEM_I2C_DATA:
        if (sim->i2c_addr == TNP_I2C_ADDR_EDID) {
            uint32_t off = (sim->i2c_offset >> 8) & 0xFCu;
            if (off + 4u <= sizeof(sim->edid)) {
                sim->stat_edid_reads++;
                return (uint32_t)sim->edid[off + 0] |
                       ((uint32_t)sim->edid[off + 1] << 8) |
                       ((uint32_t)sim->edid[off + 2] << 16) |
                       ((uint32_t)sim->edid[off + 3] << 24);
            }
        }
        return 0u;
    default:
        return 0u;
    }
}

static void write_mem(sim_t *sim, uint32_t addr, uint32_t val) {
    if (addr >= TNP_MEM_LED_ENABLE && addr <= 0x808Du) {
        sim->stat_led_writes++;
        return;
    }
    switch (addr) {
    case TNP_MEM_VDC_CTRL:   sim->vdc_ctrl = val; break;
    case TNP_MEM_VGA_CTRL:
        sim->vga_ctrl = val;
        if (val == 2u || val == 3u) {
            sim->stat_pattern_writes++;
        }
        break;
    case TNP_MEM_I2C_ADDR:   sim->i2c_addr = val; break;
    case TNP_MEM_I2C_OFFSET: sim->i2c_offset = val; break;
    case TNP_MEM_I2C_CTRL:   sim->i2c_ctrl = val; break;
    default: break;
    }
}

static void send_pkt(int fd, const struct sockaddr_in *dst, const uint8_t *buf, size_t len) {
    (void)sendto(fd, buf, len, 0, (const struct sockaddr *)dst, sizeof(*dst));
}

static void send_ctrl(sim_t *sim, const struct sockaddr_in *dst, uint8_t flags,
                      uint16_t seq, uint16_t ack) {
    uint8_t pkt[TNP_HDR_SIZE];
    tnp_hdr_t h = {
        .version = TNP_VERSION,
        .flags = flags,
        .seq = seq,
        .ack = ack,
        .security_param = 0,
    };
    if (tnp_pack_hdr(pkt, sizeof(pkt), &h) > 0) {
        send_pkt(sim->fd, dst, pkt, sizeof(pkt));
    }
}

static void handle_dgram(sim_t *sim, const struct sockaddr_in *from,
                         const tnp_hdr_t *h, const uint8_t *pay, size_t pay_len) {
    uint8_t rsp[TNP_MAX_PACKET_SIZE];
    tnp_hdr_t rh = {
        .version = TNP_VERSION,
        .flags = TNP_FLAG_DGRAM,
        .seq = h->seq,
        .ack = 0,
        .security_param = 0,
    };
    int rlen = tnp_pack_hdr(rsp, sizeof(rsp), &rh);
    if (rlen < 0) {
        return;
    }
    size_t rpos = (size_t)rlen;
    bool have_rsp = false;

    size_t off = 0;
    uint8_t ep = 0;
    const uint8_t *ep_pay = NULL;
    size_t ep_len = 0;
    while (tnp_iter_ep_msgs(pay, pay_len, &off, &ep, &ep_pay, &ep_len)) {
        if (ep != TNP_EP_EP0) {
            continue;
        }
        tnp_ep0_msg_t req;
        if (tnp_ep0_unpack(ep_pay, ep_len, &req) < 0) {
            continue;
        }
        uint32_t val = 0;
        uint8_t rop = 0;
        if (req.op == TNP_EP0_OP_CFG_READ) {
            if (req.addr == TNP_CFG_BOARD_ID) {
                sim->stat_discover++;
            }
            (void)read_cfg(sim, req.addr, &val);
            rop = TNP_EP0_OP_CFG_READ_RSP;
        } else if (req.op == TNP_EP0_OP_MEM_READ) {
            if (!sim->allow_dgram_mem) {
                continue; /* simulate stock firmware ignoring DGRAM MemRead */
            }
            val = read_mem(sim, req.addr);
            rop = TNP_EP0_OP_MEM_READ_RSP;
        } else {
            continue;
        }
        tnp_ep0_msg_t em = {
            .op = rop,
            .nwords = 1,
            .addr = req.addr,
            .tid = req.tid,
            .words = { val },
        };
        uint8_t eb[16];
        int el = tnp_ep0_pack(eb, sizeof(eb), &em);
        if (el > 0) {
            int ml = tnp_pack_ep_msg(rsp + rpos, sizeof(rsp) - rpos, TNP_EP_EP0, eb, (size_t)el);
            if (ml > 0) {
                rpos += (size_t)ml;
                have_rsp = true;
            }
        }
    }
    if (have_rsp) {
        send_pkt(sim->fd, from, rsp, rpos);
    }
}

static void handle_stream(sim_t *sim, const struct sockaddr_in *from,
                          const tnp_hdr_t *h, const uint8_t *pay, size_t pay_len) {
    if (h->flags & TNP_FLAG_RST) {
        if (sim->sess_open &&
            from->sin_addr.s_addr == sim->peer.sin_addr.s_addr &&
            from->sin_port == sim->peer.sin_port) {
            sim->sess_open = false;
            sim->stat_rst++;
            write_stats(sim);
        }
        return;
    }
    if (h->flags & TNP_FLAG_SYN) {
        sim->sess_open = true;
        sim->peer = *from;
        sim->rx_seq = h->seq;
        sim->tx_seq = 0x100;
        sim->stat_sessions++;
        send_ctrl(sim, from, TNP_FLAG_SYN | TNP_FLAG_ACK, sim->tx_seq, sim->rx_seq);
        write_stats(sim);
        return;
    }
    if (!sim->sess_open ||
        from->sin_addr.s_addr != sim->peer.sin_addr.s_addr ||
        from->sin_port != sim->peer.sin_port) {
        send_ctrl(sim, from, TNP_FLAG_RST, 0, h->seq);
        return;
    }
    if (pay_len == 0) {
        return;
    }

    int diff = tnp_seq_sub(h->seq, sim->rx_seq);
    if (diff <= 0) {
        send_ctrl(sim, from, TNP_FLAG_ACK, sim->tx_seq, sim->rx_seq);
        return;
    }
    sim->rx_seq = h->seq;

    uint8_t rsp_ep[TNP_MAX_PACKET_SIZE - TNP_HDR_SIZE];
    size_t rsp_pos = 0;

    size_t off = 0;
    uint8_t ep = 0;
    const uint8_t *ep_pay = NULL;
    size_t ep_len = 0;
    while (tnp_iter_ep_msgs(pay, pay_len, &off, &ep, &ep_pay, &ep_len)) {
        if (ep == TNP_EP_VIDEO) {
            sim->stat_vdc_cmds++;
            continue;
        }
        if (ep != TNP_EP_EP0) {
            continue;
        }
        tnp_ep0_msg_t req;
        if (tnp_ep0_unpack(ep_pay, ep_len, &req) < 0) {
            continue;
        }
        if (req.op == TNP_EP0_OP_CFG_READ) {
            uint32_t v = 0;
            (void)read_cfg(sim, req.addr, &v);
            tnp_ep0_msg_t em = {
                .op = TNP_EP0_OP_CFG_READ_RSP,
                .nwords = 1,
                .addr = req.addr,
                .tid = req.tid,
                .words = { v },
            };
            uint8_t eb[16];
            int el = tnp_ep0_pack(eb, sizeof(eb), &em);
            if (el > 0) {
                int ml = tnp_pack_ep_msg(rsp_ep + rsp_pos, sizeof(rsp_ep) - rsp_pos,
                                         TNP_EP_EP0, eb, (size_t)el);
                if (ml > 0) rsp_pos += (size_t)ml;
            }
        } else if (req.op == TNP_EP0_OP_CFG_WRITE && req.nwords >= 1) {
            if (req.addr == TNP_CFG_WATCHDOG) {
                sim->watchdog = req.words[0];
            }
        } else if (req.op == TNP_EP0_OP_MEM_READ) {
            uint32_t v = read_mem(sim, req.addr);
            tnp_ep0_msg_t em = {
                .op = TNP_EP0_OP_MEM_READ_RSP,
                .nwords = 1,
                .addr = req.addr,
                .tid = req.tid,
                .words = { v },
            };
            uint8_t eb[16];
            int el = tnp_ep0_pack(eb, sizeof(eb), &em);
            if (el > 0) {
                int ml = tnp_pack_ep_msg(rsp_ep + rsp_pos, sizeof(rsp_ep) - rsp_pos,
                                         TNP_EP_EP0, eb, (size_t)el);
                if (ml > 0) rsp_pos += (size_t)ml;
            }
        } else if (req.op == TNP_EP0_OP_MEM_WRITE && req.nwords >= 1) {
            write_mem(sim, req.addr, req.words[0]);
        }
    }

    if (rsp_pos > 0) {
        sim->tx_seq = (uint16_t)((sim->tx_seq + 1u) & TNP_SEQ_MASK);
        uint8_t pkt[TNP_MAX_PACKET_SIZE];
        tnp_hdr_t rh = {
            .version = TNP_VERSION,
            .flags = TNP_FLAG_ACK,
            .seq = sim->tx_seq,
            .ack = sim->rx_seq,
            .security_param = 0,
        };
        int hl = tnp_pack_hdr(pkt, sizeof(pkt), &rh);
        if (hl > 0) {
            memcpy(pkt + hl, rsp_ep, rsp_pos);
            send_pkt(sim->fd, from, pkt, (size_t)hl + rsp_pos);
        }
    } else {
        send_ctrl(sim, from, TNP_FLAG_ACK, sim->tx_seq, sim->rx_seq);
    }
    write_stats(sim);
}

static void send_button_irq(sim_t *sim) {
    sim->button_cnt++;
    if (sim->sess_open) {
        sim->tx_seq = (uint16_t)((sim->tx_seq + 1u) & TNP_SEQ_MASK);
        tnp_ep0_msg_t em = {
            .op = TNP_EP0_OP_INTERRUPT,
            .nwords = 1,
            .addr = 0,
            .tid = sim->irq_tid++,
            .words = { TNP_IRQ_BUTTON },
        };
        uint8_t eb[16], pkt[64];
        int el = tnp_ep0_pack(eb, sizeof(eb), &em);
        tnp_hdr_t rh = {
            .version = TNP_VERSION,
            .flags = TNP_FLAG_ACK,
            .seq = sim->tx_seq,
            .ack = sim->rx_seq,
            .security_param = 0,
        };
        int hl = tnp_pack_hdr(pkt, sizeof(pkt), &rh);
        if (el > 0 && hl > 0) {
            int ml = tnp_pack_ep_msg(pkt + hl, sizeof(pkt) - (size_t)hl,
                                     TNP_EP_EP0, eb, (size_t)el);
            if (ml > 0) {
                send_pkt(sim->fd, &sim->peer, pkt, (size_t)(hl + ml));
                sim->stat_irqs_sent++;
            }
        }
    }
    write_stats(sim);
}

int main(int argc, char **argv) {
    sim_t sim;
    memset(&sim, 0, sizeof(sim));
    sim.bind_ip = "127.0.0.1";
    sim.port = 18321;
    sim.board_id = TNP_BOARD_G2_REV_B;
    sim.fpga_rev = (3u << 16) | 14u;
    sim.allow_dgram_mem = true;
    sim.irq_tid = 0x8000;
    (void)parse_mac("00:1c:02:11:22:33", &sim.mac_hi, &sim.mac_lo);
    encode_serial_words("PANO-SIM-001", sim.serial_words);
    build_sample_edid(sim.edid);

    static const struct option long_opts[] = {
        { "bind",         required_argument, NULL, 'b' },
        { "port",         required_argument, NULL, 'p' },
        { "mac",          required_argument, NULL, 'm' },
        { "board-id",     required_argument, NULL, 'B' },
        { "serial",       required_argument, NULL, 's' },
        { "no-dgram-mem", no_argument,       NULL, 'N' },
        { "stats-file",   required_argument, NULL, 'S' },
        { NULL, 0, NULL, 0 }
    };

    int c;
    while ((c = getopt_long(argc, argv, "b:p:m:s:", long_opts, NULL)) != -1) {
        switch (c) {
        case 'b': sim.bind_ip = optarg; break;
        case 'p': sim.port = (uint16_t)atoi(optarg); break;
        case 'm':
            if (!parse_mac(optarg, &sim.mac_hi, &sim.mac_lo)) {
                fprintf(stderr, "panosim: invalid MAC '%s'\n", optarg);
                return 2;
            }
            break;
        case 'B': sim.board_id = (uint32_t)strtoul(optarg, NULL, 0); break;
        case 's': encode_serial_words(optarg, sim.serial_words); break;
        case 'N': sim.allow_dgram_mem = false; break;
        case 'S': sim.stats_file = optarg; break;
        default:  return 2;
        }
    }

    sim.fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sim.fd < 0) {
        perror("socket");
        return 1;
    }
    int one = 1;
    (void)setsockopt(sim.fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(sim.port);
    if (inet_pton(AF_INET, sim.bind_ip, &sa.sin_addr) != 1) {
        fprintf(stderr, "panosim: invalid bind IP '%s'\n", sim.bind_ip);
        return 2;
    }
    if (bind(sim.fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        perror("bind");
        return 1;
    }

    struct sigaction st, su;
    memset(&st, 0, sizeof(st));
    st.sa_handler = on_term;
    sigaction(SIGTERM, &st, NULL);
    sigaction(SIGINT, &st, NULL);
    memset(&su, 0, sizeof(su));
    su.sa_handler = on_usr1;
    sigaction(SIGUSR1, &su, NULL);

    write_stats(&sim);
    printf("panosim listening on %s:%u (board=0x%08x, dgram_mem=%s)\n",
           sim.bind_ip, sim.port, sim.board_id,
           sim.allow_dgram_mem ? "yes" : "no");
    fflush(stdout);

    while (!g_stop) {
        if (g_btn) {
            g_btn = 0;
            send_button_irq(&sim);
        }
        struct pollfd pfd = { .fd = sim.fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 100);
        if (pr <= 0 || !(pfd.revents & POLLIN)) {
            continue;
        }
        uint8_t buf[TNP_MAX_PACKET_SIZE];
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        ssize_t n = recvfrom(sim.fd, buf, sizeof(buf), 0,
                             (struct sockaddr *)&from, &from_len);
        if (n < (ssize_t)TNP_HDR_SIZE) {
            continue;
        }
        tnp_hdr_t h;
        const uint8_t *pay = NULL;
        size_t pay_len = 0;
        if (tnp_unpack_hdr(buf, (size_t)n, &h, &pay, &pay_len) < 0) {
            continue;
        }
        if (h.flags & TNP_FLAG_DGRAM) {
            handle_dgram(&sim, &from, &h, pay, pay_len);
        } else {
            handle_stream(&sim, &from, &h, pay, pay_len);
        }
    }

    write_stats(&sim);
    close(sim.fd);
    return 0;
}
