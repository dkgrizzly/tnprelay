#include "keymap.h"

#include <stddef.h>

/* Linux evdev keycodes (input-event-codes.h) */
enum {
    EV_1 = 2, EV_2, EV_3, EV_4, EV_5, EV_6, EV_7, EV_8, EV_9, EV_0,
    EV_MINUS, EV_EQUAL,
    EV_Q = 16, EV_W, EV_E, EV_R, EV_T, EV_Y, EV_U, EV_I, EV_O, EV_P,
    EV_LEFTBRACE, EV_RIGHTBRACE,
    EV_LEFTCTRL = 29,
    EV_A = 30, EV_S, EV_D, EV_F, EV_G, EV_H, EV_J, EV_K, EV_L,
    EV_SEMICOLON, EV_APOSTROPHE, EV_GRAVE, EV_LEFTSHIFT, EV_BACKSLASH,
    EV_Z, EV_X, EV_C, EV_V, EV_B, EV_N, EV_M,
    EV_COMMA, EV_DOT, EV_SLASH, EV_RIGHTSHIFT, EV_KPASTERISK,
    EV_SPACE = 57,
    EV_CAPSLOCK   = 58,
    EV_NUMLOCK    = 69,
    EV_SCROLLLOCK = 70,
    EV_KP7 = 71, EV_KP8, EV_KP9, EV_KPMINUS,
    EV_KP4, EV_KP5, EV_KP6, EV_KPPLUS,
    EV_KP1, EV_KP2, EV_KP3, EV_KP0, EV_KPDOT,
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
    switch (evdev_code) {
    case EV_LEFTSHIFT:  st->shift_l = down; break;
    case EV_RIGHTSHIFT: st->shift_r = down; break;
    case EV_LEFTCTRL:   st->ctrl_l  = down; break;
    case EV_RIGHTCTRL:  st->ctrl_r  = down; break;
    case EV_CAPSLOCK:
        if (down) st->caps_lock = !st->caps_lock;
        break;
    case EV_NUMLOCK:
        if (down) st->num_lock = !st->num_lock;
        break;
    case EV_SCROLLLOCK:
        if (down) st->scroll_lock = !st->scroll_lock;
        break;
    default:
        break;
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

typedef struct {
    uint8_t evdev;
    char    normal;
    char    shifted;
    bool    is_alpha;
} ascii_map_t;

static const ascii_map_t g_ascii_map[] = {
    { EV_1, '1', '!', false }, { EV_2, '2', '@', false }, { EV_3, '3', '#', false },
    { EV_4, '4', '$', false }, { EV_5, '5', '%', false }, { EV_6, '6', '^', false },
    { EV_7, '7', '&', false }, { EV_8, '8', '*', false }, { EV_9, '9', '(', false },
    { EV_0, '0', ')', false },
    { EV_MINUS, '-', '_', false }, { EV_EQUAL, '=', '+', false },
    { EV_LEFTBRACE, '[', '{', false }, { EV_RIGHTBRACE, ']', '}', false },
    { EV_SEMICOLON, ';', ':', false }, { EV_APOSTROPHE, '\'', '"', false },
    { EV_GRAVE, '`', '~', false }, { EV_BACKSLASH, '\\', '|', false },
    { EV_COMMA, ',', '<', false }, { EV_DOT, '.', '>', false },
    { EV_SLASH, '/', '?', false }, { EV_SPACE, ' ', ' ', false },

    { EV_Q, 'q', 'Q', true }, { EV_W, 'w', 'W', true }, { EV_E, 'e', 'E', true },
    { EV_R, 'r', 'R', true }, { EV_T, 't', 'T', true }, { EV_Y, 'y', 'Y', true },
    { EV_U, 'u', 'U', true }, { EV_I, 'i', 'I', true }, { EV_O, 'o', 'O', true },
    { EV_P, 'p', 'P', true },
    { EV_A, 'a', 'A', true }, { EV_S, 's', 'S', true }, { EV_D, 'd', 'D', true },
    { EV_F, 'f', 'F', true }, { EV_G, 'g', 'G', true }, { EV_H, 'h', 'H', true },
    { EV_J, 'j', 'J', true }, { EV_K, 'k', 'K', true }, { EV_L, 'l', 'L', true },
    { EV_Z, 'z', 'Z', true }, { EV_X, 'x', 'X', true }, { EV_C, 'c', 'C', true },
    { EV_V, 'v', 'V', true }, { EV_B, 'b', 'B', true }, { EV_N, 'n', 'N', true },
    { EV_M, 'm', 'M', true },
};

char rdp_evdev_to_ascii(uint8_t evdev_code, const rdp_kbd_state_t *st) {
    bool shift = st && (st->shift_l || st->shift_r);
    bool caps  = st && st->caps_lock;
    bool num   = st && st->num_lock;

    for (size_t i = 0u; i < sizeof(g_ascii_map) / sizeof(g_ascii_map[0]); i++) {
        if (g_ascii_map[i].evdev == evdev_code) {
            bool use_shift = g_ascii_map[i].is_alpha ? (shift ^ caps) : shift;
            return use_shift ? g_ascii_map[i].shifted : g_ascii_map[i].normal;
        }
    }

    switch (evdev_code) {
    case EV_KPASTERISK: return '*';
    case EV_KPMINUS:    return '-';
    case EV_KPPLUS:     return '+';
    case EV_KPSLASH:    return '/';
    case EV_KP0:        return num ? '0' : 0;
    case EV_KP1:        return num ? '1' : 0;
    case EV_KP2:        return num ? '2' : 0;
    case EV_KP3:        return num ? '3' : 0;
    case EV_KP4:        return num ? '4' : 0;
    case EV_KP5:        return num ? '5' : 0;
    case EV_KP6:        return num ? '6' : 0;
    case EV_KP7:        return num ? '7' : 0;
    case EV_KP8:        return num ? '8' : 0;
    case EV_KP9:        return num ? '9' : 0;
    case EV_KPDOT:      return num ? '.' : 0;
    default:            return 0;
    }
}
