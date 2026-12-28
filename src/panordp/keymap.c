#include "keymap.h"

/* Linux evdev keycodes (input-event-codes.h) */
enum {
    EV_CAPSLOCK   = 58,
    EV_NUMLOCK    = 69,
    EV_SCROLLLOCK = 70,
    EV_KPENTER    = 96,
    EV_RIGHTCTRL  = 97,
    EV_KPSLASH    = 98,
    EV_SYSRQ      = 99,
    EV_RIGHTALT   = 100,
    EV_HOME       = 102,
    EV_UP         = 103,
    EV_PAGEUP     = 104,
    EV_LEFT       = 105,
    EV_RIGHT      = 106,
    EV_END        = 107,
    EV_DOWN       = 108,
    EV_PAGEDOWN   = 109,
    EV_INSERT     = 110,
    EV_DELETE     = 111,
    EV_LEFTMETA   = 125,
    EV_RIGHTMETA  = 126,
    EV_COMPOSE    = 127
};

#define RDP_EXT_FLAG 0x0100u

uint32_t rdp_evdev_to_scancode(uint8_t evdev_code) {
    /* Standard XT Set-1 scancodes match Linux evdev directly for 0x01..0x58. */
    if (evdev_code >= 0x01u && evdev_code <= 0x58u) {
        return (uint32_t)evdev_code;
    }

    switch (evdev_code) {
    case EV_KPENTER:   return RDP_EXT_FLAG | 0x1Cu;
    case EV_RIGHTCTRL: return RDP_EXT_FLAG | 0x1Du;
    case EV_KPSLASH:   return RDP_EXT_FLAG | 0x35u;
    case EV_SYSRQ:     return RDP_EXT_FLAG | 0x37u;
    case EV_RIGHTALT:  return RDP_EXT_FLAG | 0x38u;
    case EV_HOME:      return RDP_EXT_FLAG | 0x47u;
    case EV_UP:        return RDP_EXT_FLAG | 0x48u;
    case EV_PAGEUP:    return RDP_EXT_FLAG | 0x49u;
    case EV_LEFT:      return RDP_EXT_FLAG | 0x4Bu;
    case EV_RIGHT:     return RDP_EXT_FLAG | 0x4Du;
    case EV_END:       return RDP_EXT_FLAG | 0x4Fu;
    case EV_DOWN:      return RDP_EXT_FLAG | 0x50u;
    case EV_PAGEDOWN:  return RDP_EXT_FLAG | 0x51u;
    case EV_INSERT:    return RDP_EXT_FLAG | 0x52u;
    case EV_DELETE:    return RDP_EXT_FLAG | 0x53u;
    case EV_LEFTMETA:  return RDP_EXT_FLAG | 0x5Bu;
    case EV_RIGHTMETA: return RDP_EXT_FLAG | 0x5Cu;
    case EV_COMPOSE:   return RDP_EXT_FLAG | 0x5Du;
    default:           return 0u;
    }
}

static uint8_t hid_led_mask(const rdp_kbd_state_t *st) {
    return (uint8_t)((st->num_lock    ? 0x01u : 0x00u) |
                     (st->caps_lock   ? 0x02u : 0x00u) |
                     (st->scroll_lock ? 0x04u : 0x00u));
}

uint8_t rdp_kbd_state_update(rdp_kbd_state_t *st, uint8_t evdev_code, bool down,
                             bool *leds_changed) {
    if (leds_changed) {
        *leds_changed = false;
    }
    if (!st) {
        return 0u;
    }

    uint8_t before = hid_led_mask(st);
    if (down) {
        switch (evdev_code) {
        case EV_CAPSLOCK:   st->caps_lock   = !st->caps_lock;   break;
        case EV_NUMLOCK:    st->num_lock    = !st->num_lock;    break;
        case EV_SCROLLLOCK: st->scroll_lock = !st->scroll_lock; break;
        default: break;
        }
    }
    uint8_t after = hid_led_mask(st);
    if (leds_changed && after != before) {
        *leds_changed = true;
    }
    return after;
}

uint32_t rdp_kbd_sync_flags(const rdp_kbd_state_t *st) {
    if (!st) {
        return 0u;
    }
    /* Match FreeRDP KBD_SYNC_SCROLL_LOCK (1), NUM_LOCK (2), CAPS_LOCK (4). */
    return (st->scroll_lock ? 0x01u : 0x00u) |
           (st->num_lock    ? 0x02u : 0x00u) |
           (st->caps_lock   ? 0x04u : 0x00u);
}
