#include "../src/panordp/keymap.h"
#include "../src/panordp/util.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void test_keymap(void) {
    /* Standard XT Set-1 scancodes match evdev 0x01..0x58 */
    assert(rdp_evdev_to_scancode(1u) == 0x01u);    /* ESC */
    assert(rdp_evdev_to_scancode(30u) == 0x1Eu);   /* A */
    assert(rdp_evdev_to_scancode(28u) == 0x1Cu);   /* ENTER */
    assert(rdp_evdev_to_scancode(88u) == 0x58u);   /* F12 */

    /* Extended keys carry 0x0100 flag */
    assert(rdp_evdev_to_scancode(96u) == 0x011Cu);  /* KP_ENTER */
    assert(rdp_evdev_to_scancode(97u) == 0x011Du);  /* RCTRL */
    assert(rdp_evdev_to_scancode(98u) == 0x0135u);  /* KP_SLASH */
    assert(rdp_evdev_to_scancode(100u) == 0x0138u); /* RALT */
    assert(rdp_evdev_to_scancode(102u) == 0x0147u); /* HOME */
    assert(rdp_evdev_to_scancode(103u) == 0x0148u); /* UP */
    assert(rdp_evdev_to_scancode(105u) == 0x014Bu); /* LEFT */
    assert(rdp_evdev_to_scancode(106u) == 0x014Du); /* RIGHT */
    assert(rdp_evdev_to_scancode(108u) == 0x0150u); /* DOWN */
    assert(rdp_evdev_to_scancode(111u) == 0x0153u); /* DELETE */
    assert(rdp_evdev_to_scancode(125u) == 0x015Bu); /* LMETA */
    assert(rdp_evdev_to_scancode(126u) == 0x015Cu); /* RMETA */

    /* Unmapped */
    assert(rdp_evdev_to_scancode(0u) == 0u);
    assert(rdp_evdev_to_scancode(200u) == 0u);

    /* Lock state LED mask vs RDP KBD_SYNC flags */
    rdp_kbd_state_t st;
    memset(&st, 0, sizeof(st));
    bool changed = false;

    /* Num Lock: HID bit0 (0x01), RDP KBD_SYNC_NUM_LOCK (0x02) */
    assert(rdp_kbd_state_update(&st, 69u, true, &changed) == 0x01u);
    assert(changed);
    assert(rdp_kbd_sync_flags(&st) == 0x02u);

    /* Key release does not toggle */
    assert(rdp_kbd_state_update(&st, 69u, false, &changed) == 0x01u);
    assert(!changed);

    /* Caps Lock: HID bit1 (0x02), RDP KBD_SYNC_CAPS_LOCK (0x04) */
    assert(rdp_kbd_state_update(&st, 58u, true, &changed) == 0x03u);
    assert(changed);
    assert(rdp_kbd_sync_flags(&st) == 0x06u);

    /* Scroll Lock: HID bit2 (0x04), RDP KBD_SYNC_SCROLL_LOCK (0x01) */
    assert(rdp_kbd_state_update(&st, 70u, true, &changed) == 0x07u);
    assert(changed);
    assert(rdp_kbd_sync_flags(&st) == 0x07u);

    /* Toggle Caps Lock off */
    assert(rdp_kbd_state_update(&st, 58u, true, &changed) == 0x05u);
    assert(changed);
    assert(rdp_kbd_sync_flags(&st) == 0x03u);

    printf("  test_keymap: OK\n");
}

static void test_host_spec(void) {
    char host[128];
    uint16_t port = 0u;

    assert(rdp_parse_host_spec("rdp.example.com", 3389u, false, host, sizeof(host), &port) == 0);
    assert(strcmp(host, "rdp.example.com") == 0 && port == 3389u);

    assert(rdp_parse_host_spec("rdp.example.com:3390", 3389u, false, host, sizeof(host), &port) == 0);
    assert(strcmp(host, "rdp.example.com") == 0 && port == 3390u);

    assert(rdp_parse_host_spec("rdp.example.com:3390", 13389u, true, host, sizeof(host), &port) == 0);
    assert(strcmp(host, "rdp.example.com") == 0 && port == 13389u);

    assert(rdp_parse_host_spec("[::1]:4489", 3389u, false, host, sizeof(host), &port) == 0);
    assert(strcmp(host, "::1") == 0 && port == 4489u);

    assert(rdp_parse_host_spec("[::1]", 3389u, false, host, sizeof(host), &port) == 0);
    assert(strcmp(host, "::1") == 0 && port == 3389u);

    assert(rdp_parse_host_spec("fe80::1", 3389u, false, host, sizeof(host), &port) == 0);
    assert(strcmp(host, "fe80::1") == 0 && port == 3389u);

    /* Error cases */
    assert(rdp_parse_host_spec("", 3389u, false, host, sizeof(host), &port) < 0);
    assert(rdp_parse_host_spec(":3389", 3389u, false, host, sizeof(host), &port) < 0);
    assert(rdp_parse_host_spec("host:0", 3389u, false, host, sizeof(host), &port) < 0);
    assert(rdp_parse_host_spec("host:99999", 3389u, false, host, sizeof(host), &port) < 0);
    assert(rdp_parse_host_spec("host:abc", 3389u, false, host, sizeof(host), &port) < 0);
    assert(rdp_parse_host_spec("[::1", 3389u, false, host, sizeof(host), &port) < 0);
    assert(rdp_parse_host_spec("[]", 3389u, false, host, sizeof(host), &port) < 0);

    printf("  test_host_spec: OK\n");
}

static void test_password_file(void) {
    char path[] = "/tmp/test_rdp_pw_XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    const char *raw = "s3cr3t!pass\r\n";
    ssize_t wr = write(fd, raw, strlen(raw));
    assert(wr == (ssize_t)strlen(raw));
    close(fd);

    char pw[64];
    int n = rdp_load_password_file(path, pw, sizeof(pw));
    unlink(path);
    assert(n == 11);
    assert(strcmp(pw, "s3cr3t!pass") == 0);

    assert(rdp_load_password_file("/tmp/nonexistent_panordp_pw_12345", pw, sizeof(pw)) < 0);

    printf("  test_password_file: OK\n");
}

static void test_pointer_crop(void) {
    /* Small 16x16 cursor placed at top-left, padded with transparent pixels */
    uint32_t small[16u * 16u];
    for (size_t i = 0; i < 16u * 16u; i++) {
        small[i] = 0xFF112233u;
    }
    uint32_t dst[32u * 32u];
    int hx = -1, hy = -1;
    rdp_pointer_crop_32x32(small, 16u, 16u, 3, 5, dst, &hx, &hy);
    assert(hx == 3 && hy == 5);
    assert(dst[0] == 0xFF112233u);
    assert(dst[15u * 32u + 15u] == 0xFF112233u);
    assert(dst[15u * 32u + 16u] == 0x00000000u);
    assert(dst[16u * 32u + 0u] == 0x00000000u);

    /* Large 64x64 cursor with hotspot at (50, 40) shifts window so hotspot fits */
    uint32_t big[64u * 64u];
    for (uint32_t y = 0; y < 64u; y++) {
        for (uint32_t x = 0; x < 64u; x++) {
            big[y * 64u + x] = 0xFF000000u | (y << 8) | x;
        }
    }
    rdp_pointer_crop_32x32(big, 64u, 64u, 50, 40, dst, &hx, &hy);
    assert(hx >= 0 && hx < 32);
    assert(hy >= 0 && hy < 32);
    /* The pixel at output hotspot must match the source pixel at (50, 40) */
    assert(dst[(size_t)hy * 32u + (size_t)hx] == big[40u * 64u + 50u]);

    printf("  test_pointer_crop: OK\n");
}

int main(void) {
    printf("test_rdp:\n");
    test_keymap();
    test_host_spec();
    test_password_file();
    test_pointer_crop();
    printf("test_rdp: ALL PASSED\n");
    return 0;
}
