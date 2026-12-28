#ifndef TNP_USB_H
#define TNP_USB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tnp/input_ipc.h"
#include "tnp/session.h"

/* ISP1760 registers (verified against stock G1) */
#define ISP_REG_CAPLENGTH         0x000u
#define ISP_REG_HCSPARAMS         0x004u
#define ISP_REG_HCCPARAMS         0x008u
#define ISP_REG_USBCMD            0x020u
#define ISP_REG_USBSTS            0x024u
#define ISP_REG_FRINDEX           0x02Cu
#define ISP_REG_CONFIGFLAG        0x060u
#define ISP_REG_PORTSC1           0x064u

#define ISP_REG_ISO_PTD_DONEMAP   0x130u
#define ISP_REG_ISO_PTD_SKIPMAP   0x134u
#define ISP_REG_ISO_PTD_LAST      0x138u
#define ISP_REG_INT_PTD_DONEMAP   0x140u
#define ISP_REG_INT_PTD_SKIPMAP   0x144u
#define ISP_REG_INT_PTD_LAST      0x148u
#define ISP_REG_ATL_PTD_DONEMAP   0x150u
#define ISP_REG_ATL_PTD_SKIPMAP   0x154u
#define ISP_REG_ATL_PTD_LAST      0x158u

#define ISP_REG_HW_MODE_CTRL      0x300u
#define ISP_REG_CHIP_ID           0x304u
#define ISP_REG_SCRATCH           0x308u
#define ISP_REG_SW_RESET          0x30Cu
#define ISP_REG_INTERRUPT         0x310u
#define ISP_REG_INTERRUPT_EN      0x314u
#define ISP_REG_ISO_IRQ_MASK_OR   0x318u
#define ISP_REG_INT_IRQ_MASK_OR   0x31Cu
#define ISP_REG_ATL_IRQ_MASK_OR   0x320u
#define ISP_REG_ISO_IRQ_MASK_AND  0x324u
#define ISP_REG_INT_IRQ_MASK_AND  0x328u
#define ISP_REG_ATL_IRQ_MASK_AND  0x32Cu
#define ISP_REG_BUFFER_STATUS     0x334u
#define ISP_REG_POWER_DOWN        0x354u
#define ISP_REG_PORT1_CTRL        0x374u

#define ISP_INT_PTD_BASE          0x0800u
#define ISP_ATL_PTD_BASE          0x0C00u
#define ISP_PAYLOAD_RAM_BASE      0x1000u
#define ISP_EXPECTED_CHIP_ID      0x00011761u

/* EP4 ISP1760 opcodes (high nibble of byte 0) */
#define ISP_OP_READ_REQ           0x3u
#define ISP_OP_WRITE              0x4u
#define ISP_OP_READ_RSP           0x5u

/* USB token / endpoint types for PTD dw[1] */
#define ISP_TOKEN_OUT             0u
#define ISP_TOKEN_IN              1u
#define ISP_TOKEN_SETUP           2u

#define ISP_EP_TYPE_CTRL          0u
#define ISP_EP_TYPE_ISO           1u
#define ISP_EP_TYPE_BULK          2u
#define ISP_EP_TYPE_INT           3u

typedef enum {
    TNP_USB_SPEED_HS = 0,
    TNP_USB_SPEED_FS = 1,
    TNP_USB_SPEED_LS = 2,
} tnp_usb_speed_t;

typedef struct {
    uint8_t         dev_addr;
    uint8_t         ep;
    uint8_t         ep_type;
    uint8_t         token;
    uint8_t         toggle;
    uint8_t         tt_hub_addr;
    uint8_t         tt_port;
    uint16_t        max_packet;
    uint16_t        nr_bytes;
    uint16_t        payload_addr;
    tnp_usb_speed_t speed;
    uint8_t         uframe_period;
    uint8_t         usa;
    uint8_t         uscs;
} tnp_isp_ptd_cfg_t;

typedef enum {
    TNP_HID_NONE  = 0,
    TNP_HID_KBD   = 1,
    TNP_HID_MOUSE = 2,
} tnp_hid_kind_t;

#define TNP_USB_MAX_SLOTS    16u
#define TNP_USB_MAX_HUBS     8u
#define TNP_USB_MAX_HUB_PORT 8u
#define TNP_USB_RX_RING_CAP  16u
#define TNP_USB_MAX_DEVS     16u
#define TNP_USB_MAX_CFG_DESC 1024u
#define TNP_USB_MAX_EPS      32u

#define ISP_ATL_BULK_PAYLOAD   0x3000u
#define ISP_ATL_BULK_MAX_CHUNK 4096u

typedef enum {
    TNP_USB_XFER_OK      = 0,
    TNP_USB_XFER_STALL   = 1,
    TNP_USB_XFER_BABBLE  = 2,
    TNP_USB_XFER_TIMEOUT = 3,
    TNP_USB_XFER_IOERR   = 4,
    TNP_USB_XFER_NODEV   = 5,
} tnp_usb_xfer_status_t;

typedef struct {
    uint8_t  ep_addr;     /* full address incl. 0x80 IN bit */
    uint8_t  bm_attr;     /* bits 1:0 = transfer type */
    uint16_t max_packet;
    uint8_t  interval;
    uint8_t  iface_num;
    uint8_t  alt_setting;
    uint8_t  toggle;
} tnp_usb_ep_info_t;

typedef struct {
    bool              active;
    uint32_t          id;           /* monotonic non-zero device ID */
    uint8_t           hub_idx;
    uint8_t           hub_port;
    uint8_t           tt_hub_addr;
    uint8_t           tt_port;
    uint8_t           dev_addr;
    tnp_usb_speed_t   speed;
    uint16_t          ep0_max_packet;
    uint16_t          vid;
    uint16_t          pid;
    uint8_t           dev_class;
    uint8_t           dev_subclass;
    uint8_t           dev_proto;
    uint16_t          bcd_device;
    uint8_t           num_configs;
    uint8_t           cur_config;
    uint8_t           dev_desc[18];
    uint8_t           cfg_desc[TNP_USB_MAX_CFG_DESC];
    uint16_t          cfg_desc_len;
    tnp_usb_ep_info_t eps[TNP_USB_MAX_EPS];
    uint8_t           num_eps;
    bool              is_boot_hid;
    bool              claimed_raw;
} tnp_usb_dev_t;

typedef struct {
    bool            active;
    uint8_t         dev_addr;
    uint8_t         parent_hub_idx;
    uint8_t         parent_port;
    tnp_usb_speed_t speed;
    uint8_t         tt_hub_addr;
    uint8_t         tt_port;
    uint16_t        ep0_max_packet;
    uint16_t        vid;
    uint16_t        pid;
    uint8_t         nports;
    uint32_t        port_present_mask;
} tnp_usb_hub_t;

typedef struct {
    bool            active;
    bool            is_raw;
    uint32_t        dev_id;
    tnp_hid_kind_t  kind;
    uint8_t         hub_idx;
    uint8_t         hub_port;
    uint8_t         tt_hub_addr;
    uint8_t         tt_port;
    uint8_t         dev_addr;
    uint8_t         iface_num;
    uint8_t         ep_num;
    uint8_t         toggle;
    uint16_t        max_packet;
    uint16_t        ep0_max_packet;
    uint16_t        vid;
    uint16_t        pid;
    uint16_t        payload_addr;
    tnp_usb_speed_t speed;
    uint8_t         err_count;
    uint8_t         prev_kbd[8];
    uint8_t         prev_btn;
} tnp_usb_hid_slot_t;

typedef void (*tnp_usb_raw_int_cb_t)(uint32_t dev_id, uint8_t ep_addr,
                                     tnp_usb_xfer_status_t status,
                                     const uint8_t *data, size_t len, void *ctx);

typedef struct {
    uint16_t len;
    uint8_t  data[128];
} tnp_usb_rx_item_t;

typedef void (*tnp_usb_input_cb_t)(const pano_input_ev_t *ev, void *ctx);

typedef struct {
    tnp_session_t     *session;
    tnp_ep_cb_t        prev_ep_cb;
    void              *prev_ep_ctx;
    bool               initialized;
    uint16_t           isp_seq;
    uint32_t           chip_id;
    uint32_t           portsc1;
    bool               hub_found;
    uint16_t           hub_vid;
    uint16_t           hub_pid;
    uint8_t            hub_nports;
    uint8_t            hub_addr;
    uint8_t            next_addr;
    uint32_t           next_dev_id;
    bool               disable_auto_hid;
    uint32_t           port_present_mask;
    uint32_t           topology_seq;
    uint32_t           int_skipmap;
    uint32_t           pending_int_donemap;
    uint64_t           last_scan_ms;
    tnp_usb_hub_t      hubs[TNP_USB_MAX_HUBS];
    tnp_usb_dev_t      devs[TNP_USB_MAX_DEVS];
    tnp_usb_hid_slot_t slots[TNP_USB_MAX_SLOTS];
    tnp_usb_rx_item_t  rx_ring[TNP_USB_RX_RING_CAP];
    size_t             rx_head;
    size_t             rx_tail;
    size_t             rx_count;
} tnp_usb_t;

/* Pure EP4 wire codecs (exported for unit tests) */
int  tnp_isp_pack_read_req(uint8_t *buf, size_t cap, uint32_t byte_addr,
                           uint16_t seq_num, size_t byte_len);
int  tnp_isp_pack_write(uint8_t *buf, size_t cap, uint32_t byte_addr,
                        const uint32_t *words, size_t nwords);
int  tnp_isp_unpack_read_rsp(const uint8_t *buf, size_t len,
                             uint32_t *byte_addr_out, uint16_t *seq_out,
                             uint32_t *words_out, size_t max_words);

/* Pure ISP1760 PTD builder & status decoder (exported for unit tests) */
void tnp_isp_build_ptd(const tnp_isp_ptd_cfg_t *cfg, uint32_t dw[8]);
tnp_usb_xfer_status_t tnp_usb_ptd_decode_status(uint32_t dw3, uint8_t *next_toggle_out);

/* Pure USB configuration descriptor parser (exported for unit tests) */
size_t tnp_usb_parse_config_desc(const uint8_t *cfg, size_t cfg_len,
                                 tnp_usb_ep_info_t *eps, size_t max_eps,
                                 bool *is_boot_hid_out);

/* Pure USB HID boot-protocol report decoders (exported for unit tests) */
size_t tnp_hid_decode_kbd_report(uint8_t prev[8], const uint8_t cur[8], size_t len,
                                 pano_input_ev_t *out, size_t max_out);
size_t tnp_hid_decode_mouse_report(uint8_t *prev_buttons, const uint8_t *cur, size_t len,
                                   pano_input_ev_t *out, size_t max_out);

/* G1 ISP1760 lifecycle (strictly guarded by cfg[0x00] == TNP_BOARD_G1) */
int  tnp_usb_init_g1(tnp_usb_t *u, tnp_session_t *s, int timeout_ms);
int  tnp_usb_scan_hub_ports(tnp_usb_t *u, int timeout_ms);
int  tnp_usb_poll_hid(tnp_usb_t *u, tnp_usb_input_cb_t cb, void *ctx, int timeout_ms);
int  tnp_usb_set_kbd_leds(tnp_usb_t *u, uint8_t led_mask, int timeout_ms);
void tnp_usb_shutdown(tnp_usb_t *u);

/* General-purpose G1 ISP1760 host API (for USB redirection / usbredir) */
void tnp_usb_set_auto_hid(tnp_usb_t *u, bool enable);
const tnp_usb_dev_t *tnp_usb_find_dev(const tnp_usb_t *u, uint32_t dev_id);
int  tnp_usb_claim_raw(tnp_usb_t *u, uint32_t dev_id, int timeout_ms);
int  tnp_usb_release_raw(tnp_usb_t *u, uint32_t dev_id, int timeout_ms);
int  tnp_usb_reset_dev(tnp_usb_t *u, uint32_t dev_id, int timeout_ms);
tnp_usb_xfer_status_t tnp_usb_ctrl_xfer(tnp_usb_t *u, uint32_t dev_id,
                                        uint8_t req_type, uint8_t req,
                                        uint16_t val, uint16_t idx,
                                        uint8_t *data, uint16_t len,
                                        size_t *actual_out, int timeout_ms);
tnp_usb_xfer_status_t tnp_usb_bulk_xfer(tnp_usb_t *u, uint32_t dev_id,
                                        uint8_t ep_addr, uint8_t *data, size_t len,
                                        size_t *actual_out, int timeout_ms);
tnp_usb_xfer_status_t tnp_usb_int_xfer(tnp_usb_t *u, uint32_t dev_id,
                                       uint8_t ep_addr, uint8_t *data, size_t len,
                                       size_t *actual_out, int timeout_ms);
int  tnp_usb_raw_int_start(tnp_usb_t *u, uint32_t dev_id, uint8_t ep_addr, int timeout_ms);
int  tnp_usb_raw_int_stop(tnp_usb_t *u, uint32_t dev_id, uint8_t ep_addr, int timeout_ms);
int  tnp_usb_poll_raw_int(tnp_usb_t *u, tnp_usb_raw_int_cb_t cb, void *ctx, int timeout_ms);

#endif /* TNP_USB_H */
