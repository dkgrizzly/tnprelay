#include "tnp/usb.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_ep4_codecs(void) {
    uint8_t buf[64];

    /* ReadRequest: CHIP_ID (0x304), seq=0x1234, len=4 */
    int n = tnp_isp_pack_read_req(buf, sizeof(buf), ISP_REG_CHIP_ID, 0x1234u, 4u);
    assert(n == 6);
    assert(buf[0] == 0x31u);
    assert(buf[1] == 0x00u && buf[2] == 0x01u && buf[3] == 0x82u); /* 0x304 >> 1 = 0x182 */
    assert(buf[4] == 0x12u && buf[5] == 0x34u);

    /* Reject out-of-range read length */
    assert(tnp_isp_pack_read_req(buf, sizeof(buf), 0x304u, 1u, 0u) == -1);
    assert(tnp_isp_pack_read_req(buf, sizeof(buf), 0x304u, 1u, 64u) == -1);

    /* Write: payload RAM 0x1000, 2 words */
    uint32_t wr[2] = { 0x12345678u, 0xDEADBEEFu };
    n = tnp_isp_pack_write(buf, sizeof(buf), ISP_PAYLOAD_RAM_BASE, wr, 2u);
    assert(n == 14);
    assert(buf[0] == 0x40u);
    assert(buf[1] == 0x00u && buf[2] == 0x08u && buf[3] == 0x00u); /* 0x1000 >> 1 = 0x800 */
    assert(buf[4] == 0x00u && buf[5] == 0x00u);
    assert(buf[6] == 0x12u && buf[9] == 0x78u);
    assert(buf[10] == 0xDEu && buf[13] == 0xEFu);

    /* ReadResponse unpack */
    uint8_t rsp[10] = { 0x51u, 0x00u, 0x01u, 0x82u, 0x12u, 0x34u, 0x00u, 0x01u, 0x17u, 0x61u };
    uint32_t baddr = 0, word = 0;
    uint16_t seq = 0;
    int nw = tnp_isp_unpack_read_rsp(rsp, sizeof(rsp), &baddr, &seq, &word, 1u);
    assert(nw == 1);
    assert(baddr == ISP_REG_CHIP_ID);
    assert(seq == 0x1234u);
    assert(word == ISP_EXPECTED_CHIP_ID);
}

static void test_ptd_builder(void) {
    /* HS Control SETUP to addr 0, 8 bytes at 0x1000 */
    tnp_isp_ptd_cfg_t hs = {
        .dev_addr     = 0u,
        .ep           = 0u,
        .ep_type      = ISP_EP_TYPE_CTRL,
        .token        = ISP_TOKEN_SETUP,
        .toggle       = 0u,
        .max_packet   = 64u,
        .nr_bytes     = 8u,
        .payload_addr = 0x1000u,
        .speed        = TNP_USB_SPEED_HS,
    };
    uint32_t dw[8];
    tnp_isp_build_ptd(&hs, dw);
    assert((dw[0] & 1u) == 1u);                  /* V=1 */
    assert(((dw[0] >> 3) & 0x7FFFu) == 8u);      /* NrBytes=8 */
    assert(((dw[0] >> 18) & 0x7FFu) == 64u);     /* MaxPacket=64 */
    assert(((dw[0] >> 29) & 3u) == 1u);          /* Multi=1 (HS) */
    assert(((dw[1] >> 10) & 3u) == ISP_TOKEN_SETUP);
    assert(((dw[1] >> 14) & 1u) == 0u);          /* S=0 (not split) */
    assert(((dw[2] >> 8) & 0xFFFFu) == ((0x1000u - 0x0400u) >> 3));
    assert(((dw[2] >> 25) & 0xFu) == 0xFu);      /* RL=15 */
    assert((dw[3] & 0x80000000u) != 0u);         /* Active=1 */

    /* LS Split INT IN on hub 1 port 2, EP1, 8 bytes at 0x2000 */
    tnp_isp_ptd_cfg_t ls = {
        .dev_addr      = 3u,
        .ep            = 1u,
        .ep_type       = ISP_EP_TYPE_INT,
        .token         = ISP_TOKEN_IN,
        .toggle        = 1u,
        .tt_hub_addr   = 1u,
        .tt_port       = 2u,
        .max_packet    = 8u,
        .nr_bytes      = 8u,
        .payload_addr  = 0x2000u,
        .speed         = TNP_USB_SPEED_LS,
        .uframe_period = 0x40u,
        .usa           = 0x01u,
        .uscs          = 0x1Cu,
    };
    tnp_isp_build_ptd(&ls, dw);
    assert((dw[0] & 0x80000000u) != 0u);         /* EP[0]=1 */
    assert(((dw[0] >> 29) & 3u) == 1u);          /* Multi=1 (always >=1 on ISP1760) */
    assert(((dw[1] >> 3) & 0x7Fu) == 3u);        /* dev_addr=3 */
    assert(((dw[1] >> 12) & 3u) == ISP_EP_TYPE_INT);
    assert(((dw[1] >> 14) & 1u) == 1u);          /* S=1 (split) */
    assert(((dw[1] >> 16) & 3u) == 2u);          /* SE=2 (LS) */
    assert(((dw[1] >> 18) & 0x7Fu) == 2u);       /* tt_port=2 */
    assert(((dw[1] >> 25) & 0x7Fu) == 1u);       /* tt_hub=1 */
    assert((dw[2] & 0xFFu) == 0x40u);            /* uFrame period */
    assert(((dw[2] >> 25) & 0xFu) == 0u);        /* RL=0 for split/INT */
    assert(((dw[3] >> 25) & 1u) == 1u);          /* toggle=1 */
    assert(dw[4] == 0x01u && dw[5] == 0x1Cu);    /* uSA / uSCS */
}

static void test_hid_decoders(void) {
    /* Keyboard: press LShift + 'A', then release 'A' leaving LShift, then phantom rollover */
    uint8_t prev[8] = { 0 };
    pano_input_ev_t evs[16];

    uint8_t r1[8] = { 0x02, 0x00, 0x04, 0, 0, 0, 0, 0 }; /* LShift + A */
    size_t n = tnp_hid_decode_kbd_report(prev, r1, 8, evs, 16);
    assert(n == 2);
    assert(evs[0].magic == PANO_INPUT_MAGIC && evs[0].type == PANO_EV_KEY && evs[0].code == 42 && evs[0].value == 1);
    assert(evs[1].type == PANO_EV_KEY && evs[1].code == 30 && evs[1].value == 1);

    uint8_t r2[8] = { 0x02, 0x00, 0x05, 0, 0, 0, 0, 0 }; /* LShift held, A up, B down */
    n = tnp_hid_decode_kbd_report(prev, r2, 8, evs, 16);
    assert(n == 2);
    assert(evs[0].code == 30 && evs[0].value == 0);
    assert(evs[1].code == 48 && evs[1].value == 1);

    uint8_t r3[8] = { 0x02, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01 }; /* Phantom rollover */
    n = tnp_hid_decode_kbd_report(prev, r3, 8, evs, 16);
    assert(n == 0);
    assert(prev[2] == 0x05); /* prev key array preserved */

    /* Mouse: move (+12, -5), wheel +1, Left+Right pressed */
    uint8_t pbtn = 0;
    uint8_t mr1[4] = { 0x03, 12, (uint8_t)(int8_t)-5, 1 };
    n = tnp_hid_decode_mouse_report(&pbtn, mr1, 4, evs, 16);
    assert(n == 4);
    assert(evs[0].type == PANO_EV_REL_MOTION && evs[0].dx == 12 && evs[0].dy == -5);
    assert(evs[1].type == PANO_EV_SCROLL && evs[1].dy == 1);
    assert(evs[2].type == PANO_EV_BUTTON && evs[2].code == 1 && evs[2].value == 1); /* Left */
    assert(evs[3].type == PANO_EV_BUTTON && evs[3].code == 3 && evs[3].value == 1); /* Right */

    /* Release Right, press Middle */
    uint8_t mr2[4] = { 0x05, 0, 0, 0 };
    n = tnp_hid_decode_mouse_report(&pbtn, mr2, 4, evs, 16);
    assert(n == 2);
    assert(evs[0].type == PANO_EV_BUTTON && evs[0].code == 3 && evs[0].value == 0); /* Right up */
    assert(evs[1].type == PANO_EV_BUTTON && evs[1].code == 2 && evs[1].value == 1); /* Middle down */
}

static void test_general_usb_helpers(void) {
    /* PTD dw3 status decoder */
    uint8_t tog = 0u;
    assert(tnp_usb_ptd_decode_status(0x02000040u, &tog) == TNP_USB_XFER_OK && tog == 1u);
    assert(tnp_usb_ptd_decode_status(0x00000008u, &tog) == TNP_USB_XFER_OK && tog == 0u);
    assert(tnp_usb_ptd_decode_status(0x40000000u, &tog) == TNP_USB_XFER_STALL);
    assert(tnp_usb_ptd_decode_status(0x20000000u, &tog) == TNP_USB_XFER_BABBLE);
    assert(tnp_usb_ptd_decode_status(0x10000000u, &tog) == TNP_USB_XFER_IOERR);
    assert(tnp_usb_ptd_decode_status(0x80000000u, &tog) == TNP_USB_XFER_TIMEOUT);

    /* Composite config descriptor: MSC Bulk-Only (interface 0) + HID Boot Kbd (interface 1) */
    uint8_t cfg[] = {
        /* Config desc (9) */
        9, 0x02, 50, 0, 2, 1, 0, 0x80, 50,
        /* Interface 0: Mass Storage (0x08/0x06/0x50) */
        9, 0x04, 0, 0, 2, 0x08, 0x06, 0x50, 0,
        /* EP 0x81 Bulk IN, MPS=512 */
        7, 0x05, 0x81, 0x02, 0x00, 0x02, 0,
        /* EP 0x02 Bulk OUT, MPS=512 */
        7, 0x05, 0x02, 0x02, 0x00, 0x02, 0,
        /* Interface 1: HID Boot Keyboard (0x03/0x01/0x01) */
        9, 0x04, 1, 0, 1, 0x03, 0x01, 0x01, 0,
        /* EP 0x83 Interrupt IN, MPS=8, interval=10 */
        7, 0x05, 0x83, 0x03, 0x08, 0x00, 10,
    };
    tnp_usb_ep_info_t eps[8];
    bool is_boot = false;
    size_t n = tnp_usb_parse_config_desc(cfg, sizeof(cfg), eps, 8u, &is_boot);
    assert(n == 3u && is_boot);
    assert(eps[0].ep_addr == 0x81u && (eps[0].bm_attr & 3u) == 2u && eps[0].max_packet == 512u && eps[0].iface_num == 0u);
    assert(eps[1].ep_addr == 0x02u && (eps[1].bm_attr & 3u) == 2u && eps[1].max_packet == 512u && eps[1].iface_num == 0u);
    assert(eps[2].ep_addr == 0x83u && (eps[2].bm_attr & 3u) == 3u && eps[2].max_packet == 8u && eps[2].interval == 10u && eps[2].iface_num == 1u);

    /* Non-HID config descriptor */
    size_t n_msc = tnp_usb_parse_config_desc(cfg, 9u + 9u + 7u + 7u, eps, 8u, &is_boot);
    assert(n_msc == 2u && !is_boot);
}

int main(void) {
    test_ep4_codecs();
    test_ptd_builder();
    test_hid_decoders();
    test_general_usb_helpers();
    printf("test_usb: PASS\n");
    return 0;
}
