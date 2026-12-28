#include "../src/panospice/spice_util.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_usb_mode(void) {
    spice_usb_mode_t m = SPICE_USB_MODE_INPUTS;
    assert(spice_parse_usb_mode("all", &m) && m == SPICE_USB_MODE_ALL);
    assert(spice_parse_usb_mode("NON-HID", &m) && m == SPICE_USB_MODE_NON_HID);
    assert(spice_parse_usb_mode("non_hid", &m) && m == SPICE_USB_MODE_NON_HID);
    assert(spice_parse_usb_mode("inputs", &m) && m == SPICE_USB_MODE_INPUTS);
    assert(!spice_parse_usb_mode("bogus", &m));
    assert(!spice_parse_usb_mode(NULL, &m));
    printf("  test_usb_mode: OK\n");
}

static void test_usb_filter(void) {
    spice_usb_filter_t f;
    memset(&f, 0, sizeof(f));
    /* Empty filter allows everything */
    assert(spice_usb_filter_match(&f, 0x046D, 0xC52B));

    /* Deny only */
    assert(spice_usb_filter_add(&f, "046d:*", false) == 0);
    assert(!spice_usb_filter_match(&f, 0x046D, 0xC52B));
    assert(spice_usb_filter_match(&f, 0x0781, 0x5583));

    /* Invalid rules rejected */
    assert(spice_usb_filter_add(&f, "bad", true) < 0);
    assert(spice_usb_filter_add(&f, "12345:0001", true) < 0);
    assert(spice_usb_filter_add(&f, "01:02:03", true) < 0);

    /* Allow + deny (deny wins) */
    memset(&f, 0, sizeof(f));
    assert(spice_usb_filter_add(&f, "0781:*", true) == 0);
    assert(spice_usb_filter_add(&f, "0781:9999", false) == 0);
    assert(spice_usb_filter_add(&f, "*:1234", true) == 0);
    assert(spice_usb_filter_match(&f, 0x0781, 0x5583));
    assert(!spice_usb_filter_match(&f, 0x0781, 0x9999));
    assert(spice_usb_filter_match(&f, 0xDEAD, 0x1234));
    assert(!spice_usb_filter_match(&f, 0xDEAD, 0xBEEF));
    printf("  test_usb_filter: OK\n");
}

static void test_pixels(void) {
    uint8_t src32[8] = { 0x11, 0x22, 0x33, 0xFF, 0xAA, 0xBB, 0xCC, 0x00 };
    uint32_t dst[2] = { 0, 0 };
    spice_pixel_convert_row(dst, src32, 2u, 32 /* xRGB */);
    assert(dst[0] == 0x00332211u);
    assert(dst[1] == 0x00CCBBAAu);
    spice_pixel_convert_row(dst, src32, 2u, 96 /* ARGB */);
    assert(dst[0] == 0x00332211u);
    assert(dst[1] == 0x00CCBBAAu);

    /* 16-bit 565: pure red (0xF800), pure green (0x07E0) */
    uint8_t src565[4] = { 0x00, 0xF8, 0xE0, 0x07 };
    spice_pixel_convert_row(dst, src565, 2u, 80 /* 16_565 */);
    assert(dst[0] == 0x00FF0000u);
    assert(dst[1] == 0x0000FF00u);

    /* 16-bit 555: pure blue (0x001F), white (0x7FFF) */
    uint8_t src555[4] = { 0x1F, 0x00, 0xFF, 0x7F };
    spice_pixel_convert_row(dst, src555, 2u, 16 /* 16_555 */);
    assert(dst[0] == 0x000000FFu);
    assert(dst[1] == 0x00FFFFFFu);

    /* Positive and negative stride row pointers */
    uint8_t buf[3 * 16];
    assert(spice_surface_row_ptr(buf, 16, 3, 0) == buf);
    assert(spice_surface_row_ptr(buf, 16, 3, 2) == buf + 32);
    assert(spice_surface_row_ptr(buf, -16, 3, 0) == buf + 32);
    assert(spice_surface_row_ptr(buf, -16, 3, 2) == buf);
    assert(spice_surface_row_ptr(buf, 16, 3, 3) == NULL);
    printf("  test_pixels: OK\n");
}

static void test_vol_and_buttons(void) {
    bool muted = false;
    uint16_t vfull[2] = { 65535u, 65535u };
    assert(spice_vol_to_pct(vfull, 2u, false, &muted) == 100u && !muted);
    uint16_t vhalf[2] = { 32768u, 32768u };
    assert(spice_vol_to_pct(vhalf, 2u, false, &muted) == 50u && !muted);
    assert(spice_vol_to_pct(vfull, 2u, true, &muted) == 0u && muted);
    uint16_t vzero[1] = { 0u };
    assert(spice_vol_to_pct(vzero, 1u, false, &muted) == 0u && muted);

    int btn = 0, mask = 0;
    assert(spice_button_from_evdev(1u, &btn, &mask) && btn == 1 && mask == (1 << 0));
    assert(spice_button_from_evdev(2u, &btn, &mask) && btn == 2 && mask == (1 << 1));
    assert(spice_button_from_evdev(3u, &btn, &mask) && btn == 3 && mask == (1 << 2));
    assert(spice_button_from_evdev(8u, &btn, &mask) && btn == 6 && mask == (1 << 5));
    assert(spice_button_from_evdev(9u, &btn, &mask) && btn == 7 && mask == (1 << 6));
    assert(!spice_button_from_evdev(42u, &btn, &mask));
    printf("  test_vol_and_buttons: OK\n");
}

int main(void) {
    printf("test_spice:\n");
    test_usb_mode();
    test_usb_filter();
    test_pixels();
    test_vol_and_buttons();
    printf("test_spice: ALL PASSED\n");
    return 0;
}
