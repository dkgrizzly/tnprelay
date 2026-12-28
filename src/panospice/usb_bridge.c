#include "usb_bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_USBREDIR

static int map_xfer_status(tnp_usb_xfer_status_t st) {
    switch (st) {
    case TNP_USB_XFER_OK:      return usb_redir_success;
    case TNP_USB_XFER_STALL:   return usb_redir_stall;
    case TNP_USB_XFER_BABBLE:  return usb_redir_babble;
    case TNP_USB_XFER_TIMEOUT: return usb_redir_timeout;
    case TNP_USB_XFER_NODEV:   return usb_redir_ioerror;
    case TNP_USB_XFER_IOERR:
    default:                   return usb_redir_ioerror;
    }
}

static uint8_t map_usb_speed(tnp_usb_speed_t sp) {
    switch (sp) {
    case TNP_USB_SPEED_LS: return usb_redir_speed_low;
    case TNP_USB_SPEED_FS: return usb_redir_speed_full;
    case TNP_USB_SPEED_HS:
    default:               return usb_redir_speed_high;
    }
}

static int ur_read_cb(void *priv, uint8_t *data, int count) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    if (!sl->in_ptr || sl->in_off >= sl->in_len || count <= 0) {
        return 0;
    }
    size_t avail = sl->in_len - sl->in_off;
    size_t n = ((size_t)count < avail) ? (size_t)count : avail;
    memcpy(data, sl->in_ptr + sl->in_off, n);
    sl->in_off += n;
    return (int)n;
}

static int ur_write_cb(void *priv, uint8_t *data, int count) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    if (!sl->chan.connected || count <= 0) return 0;
    if (spice_usb_chan_send_data(&sl->chan, data, (size_t)count) < 0) {
        return -1;
    }
    return count;
}

static void ur_log_cb(void *priv, int level, const char *msg) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    if (sl && sl->parent && sl->parent->verbose && level <= usbredirparser_warning) {
        fprintf(stderr, "panospice[usb#%u]: %s\n", (unsigned)sl->channel_id, msg);
    }
}

static void send_dev_iface_and_ep_info(usb_bridge_slot_t *sl, const tnp_usb_dev_t *dev) {
    struct usb_redir_interface_info_header ii;
    struct usb_redir_ep_info_header ei;
    memset(&ii, 0, sizeof(ii));
    memset(&ei, 0, sizeof(ei));
    memset(ei.type, usb_redir_type_invalid, sizeof(ei.type));

    /* Populate EP0 OUT (0) and EP0 IN (16) as control endpoints */
    uint16_t ep0_mps = dev->ep0_max_packet ? dev->ep0_max_packet : 8u;
    ei.type[0]  = usb_redir_type_control;
    ei.max_packet_size[0]  = ep0_mps;
    ei.type[16] = usb_redir_type_control;
    ei.max_packet_size[16] = ep0_mps;

    /* Populate interface info from config descriptor (alt setting 0 per interface) */
    for (size_t off = 0u; off + 2u <= dev->cfg_desc_len;) {
        uint8_t dlen = dev->cfg_desc[off];
        uint8_t dtype = dev->cfg_desc[off + 1u];
        if (dlen < 2u || off + dlen > dev->cfg_desc_len) break;
        if (dtype == 0x04u /* INTERFACE */ && dlen >= 9u) {
            uint8_t ifn = dev->cfg_desc[off + 2u];
            uint8_t alt = dev->cfg_desc[off + 3u];
            if (alt == 0u && ifn < 32u && ii.interface_count < 32u) {
                ii.interface[ii.interface_count] = ifn;
                ii.interface_class[ii.interface_count] = dev->cfg_desc[off + 5u];
                ii.interface_subclass[ii.interface_count] = dev->cfg_desc[off + 6u];
                ii.interface_protocol[ii.interface_count] = dev->cfg_desc[off + 7u];
                ii.interface_count++;
            }
        }
        off += dlen;
    }

    for (uint8_t i = 0u; i < dev->num_eps; i++) {
        const tnp_usb_ep_info_t *ep = &dev->eps[i];
        int idx = (ep->ep_addr & 0x0Fu) + ((ep->ep_addr & 0x80u) ? 16 : 0);
        if (idx >= 0 && idx < 32) {
            ei.type[idx] = (uint8_t)(ep->bm_attr & 0x03u);
            ei.interval[idx] = ep->interval;
            ei.interface[idx] = ep->iface_num;
            ei.max_packet_size[idx] = ep->max_packet;
        }
    }

    usbredirparser_send_interface_info(sl->parser, &ii);
    usbredirparser_send_ep_info(sl->parser, &ei);
}

static void ur_hello_cb(void *priv, struct usb_redir_hello_header *hello) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    sl->peer_ready = true;
    if (sl->parent && sl->parent->verbose) {
        fprintf(stderr, "panospice[usb#%u]: usbredir peer hello '%s'\n",
                (unsigned)sl->channel_id, hello ? hello->version : "");
    }
}

static void ur_reset_cb(void *priv) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    if (sl->attached && sl->parent && sl->parent->usb) {
        (void)tnp_usb_reset_dev(sl->parent->usb, sl->dev_id, 1000);
    }
}

static void ur_get_config_cb(void *priv, uint64_t id) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_configuration_status_header st;
    memset(&st, 0, sizeof(st));
    const tnp_usb_dev_t *dev = (sl->attached && sl->parent && sl->parent->usb)
                                   ? tnp_usb_find_dev(sl->parent->usb, sl->dev_id)
                                   : NULL;
    if (!dev) {
        st.status = usb_redir_ioerror;
    } else {
        st.status = usb_redir_success;
        st.configuration = dev->cur_config;
    }
    usbredirparser_send_configuration_status(sl->parser, id, &st);
}

static void ur_set_config_cb(void *priv, uint64_t id,
                             struct usb_redir_set_configuration_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_configuration_status_header st;
    memset(&st, 0, sizeof(st));
    const tnp_usb_dev_t *dev = (sl->attached && sl->parent && sl->parent->usb)
                                   ? tnp_usb_find_dev(sl->parent->usb, sl->dev_id)
                                   : NULL;
    if (!dev || !hdr) {
        st.status = usb_redir_ioerror;
    } else {
        tnp_usb_xfer_status_t xst = tnp_usb_ctrl_xfer(
            sl->parent->usb, sl->dev_id, 0x00u, 0x09u /* SET_CONFIG */,
            hdr->configuration, 0u, NULL, 0u, NULL, 1000);
        st.status = (uint8_t)map_xfer_status(xst);
        st.configuration = hdr->configuration;
        if (xst == TNP_USB_XFER_OK) {
            send_dev_iface_and_ep_info(sl, dev);
        }
    }
    usbredirparser_send_configuration_status(sl->parser, id, &st);
}

static void ur_get_alt_cb(void *priv, uint64_t id,
                          struct usb_redir_get_alt_setting_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_alt_setting_status_header st;
    memset(&st, 0, sizeof(st));
    if (!sl->attached || !sl->parent || !sl->parent->usb || !hdr) {
        st.status = usb_redir_ioerror;
    } else {
        uint8_t alt = 0u;
        size_t got = 0u;
        tnp_usb_xfer_status_t xst = tnp_usb_ctrl_xfer(
            sl->parent->usb, sl->dev_id, 0x81u, 0x0Au /* GET_INTERFACE */,
            0u, hdr->interface, &alt, 1u, &got, 1000);
        st.status = (uint8_t)map_xfer_status(xst);
        st.interface = hdr->interface;
        st.alt = alt;
    }
    usbredirparser_send_alt_setting_status(sl->parser, id, &st);
}

static void ur_set_alt_cb(void *priv, uint64_t id,
                          struct usb_redir_set_alt_setting_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_alt_setting_status_header st;
    memset(&st, 0, sizeof(st));
    if (!sl->attached || !sl->parent || !sl->parent->usb || !hdr) {
        st.status = usb_redir_ioerror;
    } else {
        tnp_usb_xfer_status_t xst = tnp_usb_ctrl_xfer(
            sl->parent->usb, sl->dev_id, 0x01u, 0x0Bu /* SET_INTERFACE */,
            hdr->alt, hdr->interface, NULL, 0u, NULL, 1000);
        st.status = (uint8_t)map_xfer_status(xst);
        st.interface = hdr->interface;
        st.alt = hdr->alt;
    }
    usbredirparser_send_alt_setting_status(sl->parser, id, &st);
}

static void ur_start_int_cb(void *priv, uint64_t id,
                            struct usb_redir_start_interrupt_receiving_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_interrupt_receiving_status_header st;
    memset(&st, 0, sizeof(st));
    if (!sl->attached || !sl->parent || !sl->parent->usb || !hdr) {
        st.status = usb_redir_ioerror;
    } else {
        int rc = tnp_usb_raw_int_start(sl->parent->usb, sl->dev_id, hdr->endpoint, 500);
        st.status = (rc == 0) ? usb_redir_success : usb_redir_ioerror;
        st.endpoint = hdr->endpoint;
    }
    usbredirparser_send_interrupt_receiving_status(sl->parser, id, &st);
}

static void ur_stop_int_cb(void *priv, uint64_t id,
                           struct usb_redir_stop_interrupt_receiving_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_interrupt_receiving_status_header st;
    memset(&st, 0, sizeof(st));
    if (sl->attached && sl->parent && sl->parent->usb && hdr) {
        (void)tnp_usb_raw_int_stop(sl->parent->usb, sl->dev_id, hdr->endpoint, 500);
        st.endpoint = hdr->endpoint;
    }
    st.status = usb_redir_success;
    usbredirparser_send_interrupt_receiving_status(sl->parser, id, &st);
}

static void ur_start_iso_cb(void *priv, uint64_t id,
                            struct usb_redir_start_iso_stream_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_iso_stream_status_header st;
    memset(&st, 0, sizeof(st));
    st.status = usb_redir_inval;
    if (hdr) st.endpoint = hdr->endpoint;
    usbredirparser_send_iso_stream_status(sl->parser, id, &st);
}

static void ur_stop_iso_cb(void *priv, uint64_t id,
                           struct usb_redir_stop_iso_stream_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_iso_stream_status_header st;
    memset(&st, 0, sizeof(st));
    st.status = usb_redir_success;
    if (hdr) st.endpoint = hdr->endpoint;
    usbredirparser_send_iso_stream_status(sl->parser, id, &st);
}

static void ur_alloc_streams_cb(void *priv, uint64_t id,
                                struct usb_redir_alloc_bulk_streams_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_bulk_streams_status_header st;
    memset(&st, 0, sizeof(st));
    st.status = usb_redir_inval;
    if (hdr) { st.endpoints = hdr->endpoints; st.no_streams = hdr->no_streams; }
    usbredirparser_send_bulk_streams_status(sl->parser, id, &st);
}

static void ur_free_streams_cb(void *priv, uint64_t id,
                               struct usb_redir_free_bulk_streams_header *hdr) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_bulk_streams_status_header st;
    memset(&st, 0, sizeof(st));
    st.status = usb_redir_success;
    if (hdr) st.endpoints = hdr->endpoints;
    usbredirparser_send_bulk_streams_status(sl->parser, id, &st);
}

static void ur_cancel_cb(void *priv, uint64_t id) {
    (void)priv;
    (void)id;
}

static void ur_filter_filter_cb(void *priv, struct usbredirfilter_rule *rules, int count) {
    (void)priv;
    (void)count;
    free(rules);
}

static void ur_ctrl_pkt_cb(void *priv, uint64_t id,
                           struct usb_redir_control_packet_header *hdr,
                           uint8_t *data, int data_len) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_control_packet_header rsp = *hdr;
    bool is_in = (hdr->requesttype & 0x80u) != 0u;
    uint8_t *rx = NULL;
    uint8_t *xfer_buf = data;
    uint16_t xlen = hdr->length;

    if (is_in && xlen > 0u) {
        rx = (uint8_t *)calloc(1u, xlen);
        xfer_buf = rx;
    } else if (!is_in && data_len > 0) {
        xlen = (uint16_t)data_len;
    }

    size_t actual = 0u;
    tnp_usb_xfer_status_t xst = TNP_USB_XFER_NODEV;
    if (sl->attached && sl->parent && sl->parent->usb) {
        xst = tnp_usb_ctrl_xfer(sl->parent->usb, sl->dev_id,
                                hdr->requesttype, hdr->request,
                                hdr->value, hdr->index,
                                xfer_buf, xlen, &actual, 1000);
    }
    rsp.status = (uint8_t)map_xfer_status(xst);
    rsp.length = (uint16_t)actual;

    if (is_in) {
        usbredirparser_send_control_packet(sl->parser, id, &rsp,
                                           (xst == TNP_USB_XFER_OK && actual > 0u) ? rx : NULL,
                                           (xst == TNP_USB_XFER_OK) ? (int)actual : 0);
        free(rx);
    } else {
        usbredirparser_send_control_packet(sl->parser, id, &rsp, NULL, 0);
    }
    if (data) usbredirparser_free_packet_data(sl->parser, data);
}

static void ur_bulk_pkt_cb(void *priv, uint64_t id,
                           struct usb_redir_bulk_packet_header *hdr,
                           uint8_t *data, int data_len) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_bulk_packet_header rsp = *hdr;
    bool is_in = (hdr->endpoint & 0x80u) != 0u;
    size_t req_len = is_in ? (size_t)hdr->length : (size_t)(data_len > 0 ? data_len : 0);
    uint8_t *rx = NULL;
    uint8_t *xfer_buf = data;

    if (is_in && req_len > 0u) {
        rx = (uint8_t *)calloc(1u, req_len);
        xfer_buf = rx;
    }

    size_t actual = 0u;
    tnp_usb_xfer_status_t xst = TNP_USB_XFER_NODEV;
    if (sl->attached && sl->parent && sl->parent->usb) {
        xst = tnp_usb_bulk_xfer(sl->parent->usb, sl->dev_id,
                                hdr->endpoint, xfer_buf, req_len, &actual, 2000);
    }
    rsp.status = (uint8_t)map_xfer_status(xst);
    rsp.length = (uint16_t)(actual & 0xFFFFu);
    rsp.length_high = (uint16_t)((actual >> 16) & 0xFFFFu);

    if (is_in) {
        usbredirparser_send_bulk_packet(sl->parser, id, &rsp,
                                        (xst == TNP_USB_XFER_OK && actual > 0u) ? rx : NULL,
                                        (xst == TNP_USB_XFER_OK) ? (int)actual : 0);
        free(rx);
    } else {
        usbredirparser_send_bulk_packet(sl->parser, id, &rsp, NULL, 0);
    }
    if (data) usbredirparser_free_packet_data(sl->parser, data);
}

static void ur_int_pkt_cb(void *priv, uint64_t id,
                          struct usb_redir_interrupt_packet_header *hdr,
                          uint8_t *data, int data_len) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)priv;
    struct usb_redir_interrupt_packet_header rsp = *hdr;
    bool is_in = (hdr->endpoint & 0x80u) != 0u;
    size_t req_len = is_in ? (size_t)hdr->length : (size_t)(data_len > 0 ? data_len : 0);
    uint8_t *rx = NULL;
    uint8_t *xfer_buf = data;

    if (is_in && req_len > 0u) {
        rx = (uint8_t *)calloc(1u, req_len);
        xfer_buf = rx;
    }

    size_t actual = 0u;
    tnp_usb_xfer_status_t xst = TNP_USB_XFER_NODEV;
    if (sl->attached && sl->parent && sl->parent->usb) {
        xst = tnp_usb_int_xfer(sl->parent->usb, sl->dev_id,
                               hdr->endpoint, xfer_buf, req_len, &actual, 1000);
    }
    rsp.status = (uint8_t)map_xfer_status(xst);
    rsp.length = (uint16_t)actual;

    if (is_in) {
        usbredirparser_send_interrupt_packet(sl->parser, id, &rsp,
                                             (xst == TNP_USB_XFER_OK && actual > 0u) ? rx : NULL,
                                             (xst == TNP_USB_XFER_OK) ? (int)actual : 0);
        free(rx);
    } else {
        usbredirparser_send_interrupt_packet(sl->parser, id, &rsp, NULL, 0);
    }
    if (data) usbredirparser_free_packet_data(sl->parser, data);
}

static void init_parser_cbs(usb_bridge_slot_t *sl, struct usbredirparser *p) {
    p->priv                           = sl;
    p->log_func                       = ur_log_cb;
    p->read_func                      = ur_read_cb;
    p->write_func                     = ur_write_cb;
    p->hello_func                     = ur_hello_cb;
    p->reset_func                     = ur_reset_cb;
    p->get_configuration_func         = ur_get_config_cb;
    p->set_configuration_func         = ur_set_config_cb;
    p->get_alt_setting_func           = ur_get_alt_cb;
    p->set_alt_setting_func           = ur_set_alt_cb;
    p->start_interrupt_receiving_func = ur_start_int_cb;
    p->stop_interrupt_receiving_func  = ur_stop_int_cb;
    p->start_iso_stream_func          = ur_start_iso_cb;
    p->stop_iso_stream_func           = ur_stop_iso_cb;
    p->alloc_bulk_streams_func        = ur_alloc_streams_cb;
    p->free_bulk_streams_func         = ur_free_streams_cb;
    p->cancel_data_packet_func        = ur_cancel_cb;
    p->filter_filter_func             = ur_filter_filter_cb;
    p->control_packet_func            = ur_ctrl_pkt_cb;
    p->bulk_packet_func               = ur_bulk_pkt_cb;
    p->interrupt_packet_func          = ur_int_pkt_cb;
}

void usb_bridge_attach_mock_parser(usb_bridge_slot_t *sl, struct usbredirparser *parser,
                                   uint32_t dev_id) {
    sl->parser = parser;
    sl->dev_id = dev_id;
    sl->attached = (dev_id != 0u);
    init_parser_cbs(sl, parser);
}

static void on_chan_vmc_data(const uint8_t *data, size_t len, void *ctx) {
    usb_bridge_slot_t *sl = (usb_bridge_slot_t *)ctx;
    if (!sl->parser || len == 0u) return;
    sl->in_ptr = data;
    sl->in_len = len;
    sl->in_off = 0u;
    while (sl->in_off < sl->in_len) {
        int rc = usbredirparser_do_read(sl->parser);
        if (rc == usbredirparser_read_io_error) break;
    }
    sl->in_ptr = NULL;
    sl->in_len = 0u;
    sl->in_off = 0u;
}

static void on_raw_int_report(uint32_t dev_id, uint8_t ep_addr,
                              tnp_usb_xfer_status_t status,
                              const uint8_t *data, size_t len, void *ctx) {
    usb_bridge_t *b = (usb_bridge_t *)ctx;
    for (size_t i = 0u; i < b->slot_count; i++) {
        usb_bridge_slot_t *sl = &b->slots[i];
        if (!sl->open || !sl->attached || !sl->parser || sl->dev_id != dev_id) continue;
        struct usb_redir_interrupt_packet_header hdr;
        memset(&hdr, 0, sizeof(hdr));
        hdr.endpoint = ep_addr;
        hdr.status = (uint8_t)map_xfer_status(status);
        hdr.length = (uint16_t)len;
        usbredirparser_send_interrupt_packet(sl->parser, 0u, &hdr,
                                             (uint8_t *)data, (int)len);
        (void)usbredirparser_do_write(sl->parser);
        break;
    }
}

static void detach_slot(usb_bridge_slot_t *sl) {
    if (!sl->attached) return;
    if (sl->parser) {
        usbredirparser_send_device_disconnect(sl->parser);
        (void)usbredirparser_do_write(sl->parser);
    }
    if (sl->parent && sl->parent->usb) {
        (void)tnp_usb_release_raw(sl->parent->usb, sl->dev_id, 500);
    }
    sl->attached = false;
    sl->dev_id = 0u;
}

static void attach_slot(usb_bridge_slot_t *sl, const tnp_usb_dev_t *dev) {
    if (!sl->open || !sl->peer_ready || sl->attached || !sl->parser || !dev) return;
    if (tnp_usb_claim_raw(sl->parent->usb, dev->id, 500) < 0) return;

    send_dev_iface_and_ep_info(sl, dev);
    struct usb_redir_device_connect_header dc;
    memset(&dc, 0, sizeof(dc));
    dc.speed = map_usb_speed(dev->speed);
    dc.device_class = dev->dev_class;
    dc.device_subclass = dev->dev_subclass;
    dc.device_protocol = dev->dev_proto;
    dc.vendor_id = dev->vid;
    dc.product_id = dev->pid;
    dc.device_version_bcd = dev->bcd_device;
    usbredirparser_send_device_connect(sl->parser, &dc);
    (void)usbredirparser_do_write(sl->parser);

    sl->dev_id = dev->id;
    sl->attached = true;
    if (sl->parent->verbose) {
        fprintf(stderr, "panospice[usb#%u]: attached G1 dev#%u %04x:%04x\n",
                (unsigned)sl->channel_id, (unsigned)dev->id,
                (unsigned)dev->vid, (unsigned)dev->pid);
    }
}

static void reconcile_devices(usb_bridge_t *b) {
    if (!b->usb || b->slot_count == 0u || b->mode == SPICE_USB_MODE_INPUTS) return;

    /* Detach any unplugged devices */
    for (size_t i = 0u; i < b->slot_count; i++) {
        usb_bridge_slot_t *sl = &b->slots[i];
        if (sl->attached && !tnp_usb_find_dev(b->usb, sl->dev_id)) {
            if (b->verbose) {
                fprintf(stderr, "panospice[usb#%u]: G1 dev#%u unplugged\n",
                        (unsigned)sl->channel_id, (unsigned)sl->dev_id);
            }
            detach_slot(sl);
        }
    }

    /* Attach eligible unclaimed devices to free ready slots */
    for (size_t d = 0u; d < TNP_USB_MAX_DEVS; d++) {
        const tnp_usb_dev_t *dev = &b->usb->devs[d];
        if (!dev->active || dev->claimed_raw) continue;
        if (b->mode == SPICE_USB_MODE_NON_HID && dev->is_boot_hid) continue;
        if (b->filter && !spice_usb_filter_match(b->filter, dev->vid, dev->pid)) continue;
        if (usb_bridge_is_redirected(b, dev->id)) continue;

        for (size_t i = 0u; i < b->slot_count; i++) {
            usb_bridge_slot_t *sl = &b->slots[i];
            if (sl->open && sl->peer_ready && !sl->attached) {
                attach_slot(sl, dev);
                break;
            }
        }
    }
    b->last_topology_seq = b->usb->topology_seq;
}

#endif /* HAVE_USBREDIR */

void usb_bridge_init(usb_bridge_t *b, tnp_usb_t *usb, spice_usb_mode_t mode,
                     const spice_usb_filter_t *filter, bool verbose) {
    if (!b) return;
    memset(b, 0, sizeof(*b));
    b->usb = usb;
    b->mode = mode;
    b->filter = filter;
    b->verbose = verbose;
    for (size_t i = 0u; i < USB_BRIDGE_MAX_SLOTS; i++) {
        b->slots[i].parent = b;
        spice_usb_chan_init(&b->slots[i].chan);
    }
}

int usb_bridge_add_channel(usb_bridge_t *b, const char *host, uint16_t port,
                           bool use_tls, const char *ca_file, bool tls_insecure,
                           uint32_t connection_id, uint8_t channel_id,
                           const char *password, int timeout_ms) {
#ifdef HAVE_USBREDIR
    if (!b || b->slot_count >= USB_BRIDGE_MAX_SLOTS) return -1;
    usb_bridge_slot_t *sl = &b->slots[b->slot_count];
    sl->parent = b;
    sl->channel_id = channel_id;
    if (spice_usb_chan_connect(&sl->chan, host, port, use_tls, ca_file, tls_insecure,
                               connection_id, channel_id, password, timeout_ms) < 0) {
        return -1;
    }
    struct usbredirparser *p = usbredirparser_create();
    if (!p) {
        spice_usb_chan_close(&sl->chan);
        return -1;
    }
    init_parser_cbs(sl, p);
    uint32_t caps[USB_REDIR_CAPS_SIZE];
    memset(caps, 0, sizeof(caps));
    usbredirparser_caps_set_cap(caps, usb_redir_cap_connect_device_version);
    usbredirparser_caps_set_cap(caps, usb_redir_cap_ep_info_max_packet_size);
    usbredirparser_caps_set_cap(caps, usb_redir_cap_64bits_ids);
    usbredirparser_caps_set_cap(caps, usb_redir_cap_32bits_bulk_length);
    usbredirparser_init(p, "panospice", caps, USB_REDIR_CAPS_SIZE, usbredirparser_fl_usb_host);

    sl->parser = p;
    sl->open = true;
    (void)usbredirparser_do_write(p);
    b->slot_count++;
    return 0;
#else
    (void)b; (void)host; (void)port; (void)use_tls; (void)ca_file;
    (void)tls_insecure; (void)connection_id; (void)channel_id;
    (void)password; (void)timeout_ms;
    return -1;
#endif
}

void usb_bridge_poll(usb_bridge_t *b) {
#ifdef HAVE_USBREDIR
    if (!b || b->slot_count == 0u) return;
    for (size_t i = 0u; i < b->slot_count; i++) {
        usb_bridge_slot_t *sl = &b->slots[i];
        if (!sl->open) continue;
        if (spice_usb_chan_poll_read(&sl->chan, on_chan_vmc_data, sl) < 0) {
            if (b->verbose) {
                fprintf(stderr, "panospice[usb#%u]: channel closed\n", (unsigned)sl->channel_id);
            }
            detach_slot(sl);
            if (sl->parser) {
                usbredirparser_destroy(sl->parser);
                sl->parser = NULL;
            }
            spice_usb_chan_close(&sl->chan);
            sl->open = false;
            continue;
        }
        if (sl->parser && usbredirparser_has_data_to_write(sl->parser) > 0) {
            (void)usbredirparser_do_write(sl->parser);
        }
    }
    if (b->usb) {
        (void)tnp_usb_poll_raw_int(b->usb, on_raw_int_report, b, 100);
        reconcile_devices(b);
    }
#else
    (void)b;
#endif
}

void usb_bridge_close(usb_bridge_t *b) {
#ifdef HAVE_USBREDIR
    if (!b) return;
    for (size_t i = 0u; i < b->slot_count; i++) {
        usb_bridge_slot_t *sl = &b->slots[i];
        if (sl->attached) {
            detach_slot(sl);
        }
        if (sl->parser) {
            usbredirparser_destroy(sl->parser);
            sl->parser = NULL;
        }
        spice_usb_chan_close(&sl->chan);
        sl->open = false;
        sl->peer_ready = false;
    }
    b->slot_count = 0u;
#else
    (void)b;
#endif
}

bool usb_bridge_has_channels(const usb_bridge_t *b) {
    if (!b) return false;
    for (size_t i = 0u; i < b->slot_count; i++) {
        if (b->slots[i].open) return true;
    }
    return false;
}

bool usb_bridge_is_redirected(const usb_bridge_t *b, uint32_t dev_id) {
    if (!b || dev_id == 0u) return false;
    for (size_t i = 0u; i < b->slot_count; i++) {
        if (b->slots[i].open && b->slots[i].attached && b->slots[i].dev_id == dev_id) {
            return true;
        }
    }
    return false;
}
