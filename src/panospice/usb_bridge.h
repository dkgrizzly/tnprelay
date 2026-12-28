#ifndef PANOSPICE_USB_BRIDGE_H
#define PANOSPICE_USB_BRIDGE_H

#include "spice_usb_chan.h"
#include "spice_util.h"
#include "tnp/usb.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USB_BRIDGE_MAX_SLOTS 8u

#ifdef HAVE_USBREDIR
#include <usbredirparser.h>
#endif

typedef struct usb_bridge usb_bridge_t;

typedef struct {
    usb_bridge_t        *parent;
    bool                 open;
    bool                 peer_ready;
    bool                 attached;
    uint8_t              channel_id;
    uint32_t             dev_id;
    spice_usb_chan_t     chan;
#ifdef HAVE_USBREDIR
    struct usbredirparser *parser;
#endif
    /* Staging buffer for incoming SPICEVMC_DATA -> usbredirparser_read */
    const uint8_t       *in_ptr;
    size_t               in_len;
    size_t               in_off;
} usb_bridge_slot_t;

struct usb_bridge {
    tnp_usb_t           *usb;
    spice_usb_mode_t     mode;
    const spice_usb_filter_t *filter;
    bool                 verbose;
    uint32_t             last_topology_seq;
    usb_bridge_slot_t    slots[USB_BRIDGE_MAX_SLOTS];
    size_t               slot_count;
};

void usb_bridge_init(usb_bridge_t *b, tnp_usb_t *usb, spice_usb_mode_t mode,
                     const spice_usb_filter_t *filter, bool verbose);

/* Open a SPICE USBREDIR channel slot and attach a usbredirparser host instance. */
int  usb_bridge_add_channel(usb_bridge_t *b, const char *host, uint16_t port,
                            bool use_tls, const char *ca_file, bool tls_insecure,
                            uint32_t connection_id, uint8_t channel_id,
                            const char *password, int timeout_ms);

/* Poll all open USBREDIR channels, drain G1 raw INT reports, and reconcile hotplug. */
void usb_bridge_poll(usb_bridge_t *b);

/* Detach all redirected devices, release them back to libtnp (restoring local HID),
 * and close all SPICE USBREDIR channels. */
void usb_bridge_close(usb_bridge_t *b);

/* Returns true if at least one USBREDIR slot is open and active. */
bool usb_bridge_has_channels(const usb_bridge_t *b);

/* Returns true if dev_id is currently redirected via this bridge. */
bool usb_bridge_is_redirected(const usb_bridge_t *b, uint32_t dev_id);

#ifdef HAVE_USBREDIR
/* Helper exported for in-process unit tests (populates parser host callbacks). */
void usb_bridge_attach_mock_parser(usb_bridge_slot_t *sl, struct usbredirparser *parser,
                                   uint32_t dev_id);
#endif

#endif /* PANOSPICE_USB_BRIDGE_H */
