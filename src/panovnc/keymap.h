#ifndef PANOVNC_KEYMAP_H
#define PANOVNC_KEYMAP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool shift_l;
    bool shift_r;
    bool ctrl_l;
    bool ctrl_r;
    bool alt_l;
    bool alt_r;
    bool meta_l;
    bool meta_r;
    bool caps_lock;
    bool num_lock;
    bool scroll_lock;
} vnc_kbd_state_t;

/* Update modifier and lock states on key press/release.
 * Returns USB HID boot-keyboard LED bitmask: bit0=Num, bit1=Caps, bit2=Scroll. */
uint8_t vnc_kbd_state_update(vnc_kbd_state_t *st, uint8_t evdev_code, bool down,
                             bool *leds_changed);

/* Map Linux evdev keycode to X11 KeySym (US QWERTY). Returns 0 if unmapped. */
uint32_t vnc_evdev_to_keysym(uint8_t evdev_code, const vnc_kbd_state_t *st);

/* Map Linux evdev keycode to QEMU Extended Key Event XT Set-1 scancode
 * (0xE0-prefixed extended keys are encoded as 0x80 | code). Returns 0 if unmapped. */
uint32_t vnc_evdev_to_xt_keycode(uint8_t evdev_code);

#endif /* PANOVNC_KEYMAP_H */
