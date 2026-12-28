#ifndef PANORDP_KEYMAP_H
#define PANORDP_KEYMAP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool caps_lock;
    bool num_lock;
    bool scroll_lock;
} rdp_kbd_state_t;

/* Map Linux evdev keycode to RDP XT Set-1 scancode.
 * Standard keys return 0x01..0x58.
 * Extended (0xE0-prefixed) keys return 0x0100u | xt_code (matching
 * FreeRDP RDP_SCANCODE_* / freerdp_input_send_keyboard_event_ex).
 * Returns 0 if unmapped. */
uint32_t rdp_evdev_to_scancode(uint8_t evdev_code);

/* Update lock states on key press/release.
 * Returns USB HID boot-keyboard LED bitmask:
 *   bit0 = Num Lock, bit1 = Caps Lock, bit2 = Scroll Lock. */
uint8_t rdp_kbd_state_update(rdp_kbd_state_t *st, uint8_t evdev_code, bool down,
                             bool *leds_changed);

/* Convert lock state into RDP KBD_SYNC_* flags:
 *   bit0 = Scroll Lock (0x01), bit1 = Num Lock (0x02), bit2 = Caps Lock (0x04). */
uint32_t rdp_kbd_sync_flags(const rdp_kbd_state_t *st);

#endif /* PANORDP_KEYMAP_H */
