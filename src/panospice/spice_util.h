#ifndef PANOSPICE_UTIL_H
#define PANOSPICE_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SPICE_USB_MODE_ALL     = 0,
    SPICE_USB_MODE_NON_HID = 1,
    SPICE_USB_MODE_INPUTS  = 2,
} spice_usb_mode_t;

#define SPICE_USB_FILTER_MAX_RULES 32u

typedef struct {
    bool     allow;
    uint16_t vid;
    uint16_t pid;
    bool     any_vid;
    bool     any_pid;
} spice_usb_rule_t;

typedef struct {
    spice_usb_rule_t rules[SPICE_USB_FILTER_MAX_RULES];
    size_t           count;
    bool             has_allow;
} spice_usb_filter_t;

/* Parse --usb-mode value: "all" | "non-hid" | "inputs". */
bool spice_parse_usb_mode(const char *s, spice_usb_mode_t *out);

/* Add a VID:PID filter rule ("XXXX:YYYY", "XXXX:*", "*:YYYY", "*:*").
 * Returns 0 on success, -1 on invalid syntax or full rule table. */
int  spice_usb_filter_add(spice_usb_filter_t *f, const char *spec, bool allow);

/* Match a USB device VID:PID against the filter table.
 * Explicit deny rules always win. If any allow rule is present, the device
 * must match at least one allow rule; otherwise devices are allowed by default. */
bool spice_usb_filter_match(const spice_usb_filter_t *f, uint16_t vid, uint16_t pid);

/* Return pointer to row y (0 = top) of a SPICE primary surface, handling both
 * positive (top-down) and negative (bottom-up) strides. */
const uint8_t *spice_surface_row_ptr(const uint8_t *base, int stride, int height, int y);

/* Convert one scanline from a SPICE primary surface format to XRGB8888.
 * Supports SPICE_SURFACE_FMT_32_xRGB (32), SPICE_SURFACE_FMT_32_ARGB (96),
 * SPICE_SURFACE_FMT_16_565 (80), and SPICE_SURFACE_FMT_16_555 (16). */
void spice_pixel_convert_row(uint32_t *dst_xrgb, const uint8_t *src,
                             uint32_t width, int spice_fmt);

/* Convert SPICE playback/record per-channel uint16 volume array (0..65535)
 * and mute flag to 0..100% percentage. */
uint8_t spice_vol_to_pct(const uint16_t *vol, unsigned nch, bool mute, bool *muted_out);

/* Map Pano/evdev button code (1=Left, 2=Middle, 3=Right, 8=Side, 9=Extra)
 * to SPICE_MOUSE_BUTTON_* enum value and SPICE_MOUSE_BUTTON_MASK_* bit. */
bool spice_button_from_evdev(uint8_t pano_btn, int *spice_btn_out, int *spice_mask_out);

#endif /* PANOSPICE_UTIL_H */
