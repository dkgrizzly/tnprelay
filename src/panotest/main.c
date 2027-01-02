#include "tnp/discover.h"
#include "tnp/protocol.h"
#include "tnp/session.h"
#include "tnp/video.h"

#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef enum {
    MODE_STATUS = 0,
    MODE_PATTERN,
    MODE_VDC_BARS,
    MODE_ALL
} test_mode_t;

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static void on_irq(uint32_t mask, void *ctx) {
    (void)ctx;
    if (mask & TNP_IRQ_BUTTON) {
        printf("[irq] button pressed (mask=0x%08x)\n", mask);
    }
    if (mask & TNP_IRQ_KEYGEN_DONE) {
        printf("[irq] keygen done (mask=0x%08x)\n", mask);
    }
    if (mask & TNP_IRQ_VIDEO_TOKEN) {
        uint32_t tok = (mask >> TNP_IRQ_TOKEN_SHIFT) & TNP_IRQ_TOKEN_MASK;
        printf("[irq] video token=%u (mask=0x%08x)\n", tok, mask);
    }
    fflush(stdout);
}

static void dump_regs(tnp_session_t *s, int timeout_ms) {
    static const uint32_t cfg_regs[] = {
        0x00, 0x01, 0x04, 0x05, 0x06, 0x07,
        0x10, 0x11, 0x12, 0x13, 0x16, 0x18,
        0x27, 0x28, 0x30
    };
    static const uint32_t mem_regs[] = {
        0x00FF,
        0x1001,
        0x2004, 0x2005, 0x2008, 0x2009, 0x2010, 0x201C, 0x2020, 0x2030,
        0x3000, 0x3001, 0x3002, 0x3003, 0x3004, 0x3005, 0x3006, 0x3007,
        0x3008, 0x3009, 0x300A, 0x300B, 0x300C, 0x300D, 0x3020, 0x3021
    };

    printf("--- CFG registers (read-only) ---\n");
    for (size_t i = 0; i < sizeof(cfg_regs) / sizeof(cfg_regs[0]); i++) {
        uint32_t val = 0;
        if (tnp_session_cfg_read(s, cfg_regs[i], &val, timeout_ms) == 0) {
            printf("  cfg[0x%02x] = 0x%08x\n", cfg_regs[i], val);
        } else {
            printf("  cfg[0x%02x] = <timeout/error>\n", cfg_regs[i]);
        }
    }
    printf("--- MEM registers (read-only) ---\n");
    for (size_t i = 0; i < sizeof(mem_regs) / sizeof(mem_regs[0]); i++) {
        uint32_t val = 0;
        if (tnp_session_mem_read(s, mem_regs[i], &val, timeout_ms) == 0) {
            printf("  mem[0x%04x] = 0x%08x\n", mem_regs[i], val);
        } else {
            printf("  mem[0x%04x] = <timeout/error>\n", mem_regs[i]);
        }
    }
    fflush(stdout);
}

static void log_g2_ch7301_status(tnp_session_t *s, int timeout_ms) {
    static const struct {
        uint8_t     addr7;
        const char *label;
    } devs[] = {
        { TNP_CH7301_ADDR_DVI,  "DVI-I" },
        { TNP_CH7301_ADDR_HDMI, "micro-HDMI" },
    };
    for (size_t i = 0; i < sizeof(devs) / sizeof(devs[0]); i++) {
        uint8_t vid = 0, did = 0, det = 0;
        if (tnp_ch7301_read_g2(s, devs[i].addr7, 0x4Au, &vid, timeout_ms) == 0 &&
            tnp_ch7301_read_g2(s, devs[i].addr7, 0x4Bu, &did, timeout_ms) == 0 &&
            tnp_ch7301_read_g2(s, devs[i].addr7, 0x20u, &det, timeout_ms) == 0) {
            printf("CH7301C 0x%02x (%s): VID=0x%02x DID=0x%02x detect=0x%02x\n",
                   devs[i].addr7, devs[i].label, vid, did, det);
        } else {
            printf("CH7301C 0x%02x (%s): <i2c error>\n", devs[i].addr7, devs[i].label);
        }
    }
    fflush(stdout);
}

static int run_vdc_bars(tnp_session_t *s, uint16_t width, uint16_t height, int timeout_ms) {
    /* BGR color bars: white, yellow, cyan, green, magenta, red, blue, black */
    static const uint8_t bars[8][3] = {
        { 0xFF, 0xFF, 0xFF },
        { 0x00, 0xFF, 0xFF },
        { 0xFF, 0xFF, 0x00 },
        { 0x00, 0xFF, 0x00 },
        { 0xFF, 0x00, 0xFF },
        { 0x00, 0x00, 0xFF },
        { 0xFF, 0x00, 0x00 },
        { 0x00, 0x00, 0x00 },
    };

    if (tnp_session_mem_write(s, TNP_MEM_VDC_CTRL, 0x23u, timeout_ms) < 0) {
        fprintf(stderr, "panotest: failed to enable VDC 1.5 (0x1001=0x23)\n");
        return -1;
    }
    if (tnp_session_mem_write(s, TNP_MEM_VGA_CTRL, 0x01u, timeout_ms) < 0) {
        fprintf(stderr, "panotest: failed to enable video scanout (0x3001=1)\n");
        return -1;
    }

    uint16_t bar_w = (uint16_t)(width / 8u);
    for (uint16_t i = 0; i < 8u; i++) {
        uint16_t x = (uint16_t)(i * bar_w);
        uint16_t w = (i == 7u) ? (uint16_t)(width - x) : bar_w;
        uint8_t cmd[32];
        int clen = tnp_vdc_fill_rect(cmd, sizeof(cmd), x, 0, w, height,
                                     bars[i][0], bars[i][1], bars[i][2]);
        if (clen < 0 || tnp_session_ep_send(s, TNP_EP_VIDEO, cmd, (size_t)clen, timeout_ms) < 0) {
            fprintf(stderr, "panotest: failed sending fill_rect bar %u\n", (unsigned)i);
            return -1;
        }
    }

    /* Also send a row of 8x8 RLE solid tiles across the top strip to exercise opcode 0x01 */
    uint8_t max_tiles = (uint8_t)((width / 8u) < 32u ? (width / 8u) : 32u);
    for (uint8_t tx = 0; tx < max_tiles; tx++) {
        const uint8_t *c = bars[tx % 8u];
        uint8_t cmd[16];
        int clen = tnp_vdc_rle_solid_tile(cmd, sizeof(cmd), tx, 0, false, c[0], c[1], c[2]);
        if (clen < 0 || tnp_session_ep_send(s, TNP_EP_VIDEO, cmd, (size_t)clen, timeout_ms) < 0) {
            fprintf(stderr, "panotest: failed sending RLE tile %u\n", (unsigned)tx);
            return -1;
        }
    }

    printf("VDC 1.5 color bars sent (%ux%u: 8 fill rects + %u RLE tiles)\n",
           (unsigned)width, (unsigned)height, (unsigned)max_tiles);
    fflush(stdout);
    return 0;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --ip <addr>           target Pano IP (default: $PANO_IP)\n"
            "  --port <port>         target TNP UDP port (default: $PANO_TNP_PORT or 8321)\n"
            "  --mac <mac>           unit MAC (informational)\n"
            "  --board-id <hex>      unit board ID (informational)\n"
            "  --fpga-rev <rev>      unit FPGA rev (informational)\n"
            "  --mode <m>            status | pattern | vdc-bars | all (default: status)\n"
            "  --dump-regs           read-only dump of CFG/MEM registers\n"
            "  --led-demo            briefly cycle LED colors then restore steady blue\n"
            "  --set-timing          opt-in: program EDID preferred timing (0x0010, 0x3002..0x300c)\n"
            "  --button-watch <sec>  watch button interrupt/counter for N seconds\n"
            "  --hold <sec>          stay connected N seconds (0 = until SIGTERM/SIGINT)\n"
            "  --timeout <ms>        TNP RPC timeout in ms (default: 1500)\n",
            prog);
}

int main(int argc, char **argv) {
    const char *ip = getenv("PANO_IP");
    const char *port_env = getenv("PANO_TNP_PORT");
    uint16_t port = port_env ? (uint16_t)atoi(port_env) : TNP_STREAM_PORT;
    const char *mac_arg = getenv("PANO_MAC");
    test_mode_t mode = MODE_STATUS;
    bool do_dump = false;
    bool do_led = false;
    bool do_set_timing = false;
    int button_watch_sec = 0;
    int hold_sec = -1;
    int timeout_ms = 1500;

    static const struct option long_opts[] = {
        { "ip",           required_argument, NULL, 'i' },
        { "port",         required_argument, NULL, 'p' },
        { "mac",          required_argument, NULL, 'm' },
        { "board-id",     required_argument, NULL, 'b' },
        { "fpga-rev",     required_argument, NULL, 'r' },
        { "mode",         required_argument, NULL, 'M' },
        { "dump-regs",    no_argument,       NULL, 'D' },
        { "led-demo",     no_argument,       NULL, 'L' },
        { "set-timing",   no_argument,       NULL, 'T' },
        { "button-watch", required_argument, NULL, 'B' },
        { "hold",         required_argument, NULL, 'H' },
        { "timeout",      required_argument, NULL, 't' },
        { "help",         no_argument,       NULL, 'h' },
        { NULL, 0, NULL, 0 }
    };

    int c;
    while ((c = getopt_long(argc, argv, "i:p:m:h", long_opts, NULL)) != -1) {
        switch (c) {
        case 'i': ip = optarg; break;
        case 'p': port = (uint16_t)atoi(optarg); break;
        case 'm': mac_arg = optarg; break;
        case 'b': break;
        case 'r': break;
        case 'M':
            if (strcmp(optarg, "status") == 0) mode = MODE_STATUS;
            else if (strcmp(optarg, "pattern") == 0) mode = MODE_PATTERN;
            else if (strcmp(optarg, "vdc-bars") == 0) mode = MODE_VDC_BARS;
            else if (strcmp(optarg, "all") == 0) mode = MODE_ALL;
            else {
                fprintf(stderr, "panotest: unknown mode '%s'\n", optarg);
                return 2;
            }
            break;
        case 'D': do_dump = true; break;
        case 'L': do_led = true; break;
        case 'T': do_set_timing = true; break;
        case 'B': button_watch_sec = atoi(optarg); break;
        case 'H': hold_sec = atoi(optarg); break;
        case 't': timeout_ms = atoi(optarg); break;
        case 'h': usage(argv[0]); return 0;
        default:  usage(argv[0]); return 2;
        }
    }

    if (!ip || !ip[0]) {
        fprintf(stderr, "panotest: --ip (or PANO_IP) is required\n");
        return 2;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    tnp_session_t sess;
    tnp_session_init(&sess);
    tnp_session_set_irq_cb(&sess, on_irq, NULL);

    printf("Connecting to %s:%u%s%s...\n", ip, port,
           mac_arg ? " mac=" : "", mac_arg ? mac_arg : "");
    fflush(stdout);

    if (tnp_session_connect(&sess, ip, port, timeout_ms) < 0) {
        fprintf(stderr, "panotest: failed to connect to %s:%u\n", ip, port);
        return 1;
    }

    (void)tnp_session_cfg_write(&sess, TNP_CFG_WATCHDOG, 0u, timeout_ms);

    uint32_t board_id = 0, fpga_rev = 0, mac_hi = 0, mac_lo = 0, peer_ip = 0;
    (void)tnp_session_cfg_read(&sess, TNP_CFG_BOARD_ID, &board_id, timeout_ms);
    (void)tnp_session_cfg_read(&sess, TNP_CFG_FPGA_REV, &fpga_rev, timeout_ms);
    (void)tnp_session_cfg_read(&sess, TNP_CFG_MAC_HI, &mac_hi, timeout_ms);
    (void)tnp_session_cfg_read(&sess, TNP_CFG_MAC_LO, &mac_lo, timeout_ms);
    (void)tnp_session_cfg_read(&sess, TNP_CFG_PEER_IP, &peer_ip, timeout_ms);

    char mac_str[18], peer_str[16], serial[17] = "unknown";
    tnp_format_mac_regs(mac_hi, mac_lo, mac_str);
    tnp_format_ip(peer_ip, peer_str);

    if (tnp_board_is_g2(board_id)) {
        uint32_t sw[4] = { 0 };
        bool ok = true;
        for (uint32_t i = 0; i < 4; i++) {
            if (tnp_session_cfg_read(&sess, TNP_CFG_SERIAL_0 + i, &sw[i], timeout_ms) < 0) {
                ok = false;
                break;
            }
        }
        if (ok && !tnp_decode_serial_words(sw, serial)) {
            snprintf(serial, sizeof(serial), "unknown");
        }
    }

    printf("Board:  0x%08x (%s, %s)\n", board_id, tnp_board_name(board_id), tnp_board_fpga(board_id));
    printf("Rev:    %u.%u (0x%08x)\n",
           (unsigned)((fpga_rev >> 16) & 0xFFFFu),
           (unsigned)(fpga_rev & 0xFFFFu), fpga_rev);
    printf("MAC:    %s\n", mac_str);
    printf("Serial: %s\n", serial);
    printf("Peer:   %s\n", peer_str);
    fflush(stdout);

    uint8_t edid[128];
    uint16_t disp_w = 800, disp_h = 600;
    tnp_video_timing_t timing;
    bool have_timing = false;

    if (tnp_edid_read(&sess, edid, timeout_ms) == 0 && tnp_edid_parse_preferred(edid, &timing)) {
        have_timing = true;
        disp_w = timing.hactive;
        disp_h = timing.vactive;
        uint32_t total = (uint32_t)(timing.hactive + timing.hblank) *
                         (uint32_t)(timing.vactive + timing.vblank);
        double hz = total ? ((double)timing.pixclk_khz * 1000.0 / (double)total) : 0.0;
        printf("EDID:   preferred %ux%u @ %.1f Hz (pclk %.2f MHz)\n",
               (unsigned)timing.hactive, (unsigned)timing.vactive, hz,
               (double)timing.pixclk_khz / 1000.0);
        if (tnp_board_is_g2(board_id) && tnp_video_clamp_timing(&timing)) {
            disp_w = timing.hactive;
            disp_h = timing.vactive;
            printf("EDID:   clamped to %ux%u (pclk %.2f MHz) for G2 CH7301C single-link DVI\n",
                   (unsigned)timing.hactive, (unsigned)timing.vactive,
                   (double)timing.pixclk_khz / 1000.0);
        }
    } else {
        printf("EDID:   not available or invalid\n");
    }
    fflush(stdout);

    if (do_dump) {
        dump_regs(&sess, timeout_ms);
        if (tnp_board_is_g2(board_id)) {
            log_g2_ch7301_status(&sess, timeout_ms);
        }
    }

    if (do_led) {
        printf("Running LED demo on state %u...\n", TNP_LED_STATE_CONNECTED);
        fflush(stdout);
        (void)tnp_led_set_green(&sess, TNP_LED_STATE_CONNECTED, timeout_ms);
        usleep(200000);
        (void)tnp_led_set_amber(&sess, TNP_LED_STATE_CONNECTED, timeout_ms);
        usleep(200000);
        (void)tnp_led_set_green_blue_blink(&sess, TNP_LED_STATE_CONNECTED, timeout_ms);
        usleep(200000);
        (void)tnp_led_set_blue(&sess, TNP_LED_STATE_CONNECTED, timeout_ms);
    }

    int rc = 0;
    bool g2_video_ready = false;
    if (do_set_timing) {
        if (tnp_board_is_g2(board_id)) {
            if (!have_timing) {
                (void)tnp_video_preset_timing(1024u, 768u, &timing);
                disp_w = timing.hactive;
                disp_h = timing.vactive;
                have_timing = true;
            }
            uint32_t actual_khz = 0u;
            uint32_t clk_reg = tnp_g2_calc_pixclk(timing.pixclk_khz, &actual_khz);
            printf("Initializing G2 video %ux%u (0xa000=0x%04x, pclk %.2f MHz)...\n",
                   (unsigned)timing.hactive, (unsigned)timing.vactive,
                   (unsigned)clk_reg, (double)actual_khz / 1000.0);
            if (tnp_video_init_g2(&sess, &timing, timeout_ms) < 0) {
                fprintf(stderr, "panotest: G2 video init failed (%s)\n", strerror(errno));
                rc = 1;
            } else {
                g2_video_ready = true;
                log_g2_ch7301_status(&sess, timeout_ms);
            }
        } else if (have_timing) {
            uint32_t mhz = (timing.pixclk_khz + 500u) / 1000u;
            uint32_t synth = tnp_calc_clk_synth(mhz);
            printf("Programming clock synth (0x%06x for %u MHz) and VGA timing...\n", synth, mhz);
            (void)tnp_write_clk_synth(&sess, synth, timeout_ms);
            (void)tnp_video_set_timing(&sess, &timing, timeout_ms);
        } else {
            fprintf(stderr, "panotest: --set-timing requested but no valid EDID timing\n");
        }
    }

    if (rc == 0 && tnp_board_is_g2(board_id) && !g2_video_ready &&
        (mode == MODE_PATTERN || mode == MODE_VDC_BARS || mode == MODE_ALL)) {
        tnp_video_timing_t fallback;
        (void)tnp_video_preset_timing(800u, 600u, &fallback);
        disp_w = fallback.hactive;
        disp_h = fallback.vactive;
        if (tnp_video_init_g2(&sess, &fallback, timeout_ms) < 0) {
            fprintf(stderr, "panotest: G2 default 800x600 video init failed (%s)\n", strerror(errno));
            rc = 1;
        } else {
            g2_video_ready = true;
            log_g2_ch7301_status(&sess, timeout_ms);
        }
    }

    if (rc == 0 && (mode == MODE_PATTERN || mode == MODE_ALL)) {
        uint32_t rb = 0;
        if (tnp_session_mem_write(&sess, TNP_MEM_VGA_CTRL, 2u, timeout_ms) < 0 ||
            tnp_session_mem_read(&sess, TNP_MEM_VGA_CTRL, &rb, timeout_ms) < 0 ||
            tnp_session_mem_write(&sess, TNP_MEM_VGA_CTRL, 3u, timeout_ms) < 0) {
            fprintf(stderr, "panotest: hardware pattern test failed\n");
            rc = 1;
        } else {
            if (tnp_board_is_g2(board_id)) {
                (void)tnp_session_mem_write(&sess, TNP_MEM_VGA1_CTRL, 3u, timeout_ms);
            }
            printf("Pattern mode enabled (readback 0x%08x -> wrote 3)\n", rb);
            fflush(stdout);
        }
    }

    if (rc == 0 && (mode == MODE_VDC_BARS || mode == MODE_ALL)) {
        if (run_vdc_bars(&sess, disp_w, disp_h, timeout_ms) < 0) {
            rc = 1;
        }
    }

    if (button_watch_sec > 0) {
        uint32_t last_btn = 0;
        (void)tnp_session_mem_read(&sess, TNP_MEM_BUTTON_CNT, &last_btn, timeout_ms);
        printf("Watching button for %ds (initial counter=0x%08x)...\n",
               button_watch_sec, last_btn);
        fflush(stdout);
        uint64_t end = tnp_monotonic_ms() + (uint64_t)button_watch_sec * 1000u;
        uint64_t next_poll = tnp_monotonic_ms() + 500u;
        while (!g_stop && tnp_monotonic_ms() < end) {
            (void)tnp_session_poll(&sess, 100);
            if (tnp_monotonic_ms() >= next_poll) {
                uint32_t cur = last_btn;
                if (tnp_session_mem_read(&sess, TNP_MEM_BUTTON_CNT, &cur, timeout_ms) == 0 &&
                    cur != last_btn) {
                    printf("[poll] button counter changed: 0x%08x -> 0x%08x\n", last_btn, cur);
                    fflush(stdout);
                    last_btn = cur;
                }
                next_poll = tnp_monotonic_ms() + 500u;
            }
        }
    }

    if (hold_sec == 0) {
        printf("Holding session until signal...\n");
        fflush(stdout);
        while (!g_stop) {
            if (tnp_session_poll(&sess, 200) < 0) {
                break;
            }
        }
    } else if (hold_sec > 0) {
        uint64_t end = tnp_monotonic_ms() + (uint64_t)hold_sec * 1000u;
        while (!g_stop && tnp_monotonic_ms() < end) {
            if (tnp_session_poll(&sess, 100) < 0) {
                break;
            }
        }
    }

    tnp_session_close(&sess);
    printf("Disconnected cleanly.\n");
    return rc;
}
