#include "keymap.h"

#include <stddef.h>

/* Linux evdev keycode subset (input-event-codes.h) */
enum {
    EV_ESC = 1, EV_1, EV_2, EV_3, EV_4, EV_5, EV_6, EV_7, EV_8, EV_9, EV_0,
    EV_MINUS, EV_EQUAL, EV_BACKSPACE, EV_TAB,
    EV_Q, EV_W, EV_E, EV_R, EV_T, EV_Y, EV_U, EV_I, EV_O, EV_P,
    EV_LEFTBRACE, EV_RIGHTBRACE, EV_ENTER, EV_LEFTCTRL,
    EV_A, EV_S, EV_D, EV_F, EV_G, EV_H, EV_J, EV_K, EV_L,
    EV_SEMICOLON, EV_APOSTROPHE, EV_GRAVE, EV_LEFTSHIFT, EV_BACKSLASH,
    EV_Z, EV_X, EV_C, EV_V, EV_B, EV_N, EV_M,
    EV_COMMA, EV_DOT, EV_SLASH, EV_RIGHTSHIFT, EV_KPASTERISK, EV_LEFTALT,
    EV_SPACE, EV_CAPSLOCK,
    EV_F1, EV_F2, EV_F3, EV_F4, EV_F5, EV_F6, EV_F7, EV_F8, EV_F9, EV_F10,
    EV_NUMLOCK, EV_SCROLLLOCK,
    EV_KP7, EV_KP8, EV_KP9, EV_KPMINUS,
    EV_KP4, EV_KP5, EV_KP6, EV_KPPLUS,
    EV_KP1, EV_KP2, EV_KP3, EV_KP0, EV_KPDOT,
    EV_F11 = 87, EV_F12 = 88,
    EV_KPENTER = 96, EV_RIGHTCTRL = 97, EV_KPSLASH = 98, EV_SYSRQ = 99,
    EV_RIGHTALT = 100, EV_HOME = 102, EV_UP = 103, EV_PAGEUP = 104,
    EV_LEFT = 105, EV_RIGHT = 106, EV_END = 107, EV_DOWN = 108,
    EV_PAGEDOWN = 109, EV_INSERT = 110, EV_DELETE = 111,
    EV_PAUSE = 119, EV_LEFTMETA = 125, EV_RIGHTMETA = 126, EV_COMPOSE = 127
};

static uint8_t led_mask(const vnc_kbd_state_t *st) {
    return (uint8_t)((st->num_lock    ? 0x01u : 0x00u) |
                     (st->caps_lock   ? 0x02u : 0x00u) |
                     (st->scroll_lock ? 0x04u : 0x00u));
}

uint8_t vnc_kbd_state_update(vnc_kbd_state_t *st, uint8_t evdev_code, bool down,
                             bool *leds_changed) {
    if (leds_changed) {
        *leds_changed = false;
    }
    if (!st) {
        return 0u;
    }
    uint8_t before = led_mask(st);
    switch (evdev_code) {
    case EV_LEFTSHIFT:  st->shift_l = down; break;
    case EV_RIGHTSHIFT: st->shift_r = down; break;
    case EV_LEFTCTRL:   st->ctrl_l  = down; break;
    case EV_RIGHTCTRL:  st->ctrl_r  = down; break;
    case EV_LEFTALT:    st->alt_l   = down; break;
    case EV_RIGHTALT:   st->alt_r   = down; break;
    case EV_LEFTMETA:   st->meta_l  = down; break;
    case EV_RIGHTMETA:  st->meta_r  = down; break;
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
    uint8_t after = led_mask(st);
    if (leds_changed && after != before) {
        *leds_changed = true;
    }
    return after;
}

typedef struct {
    uint8_t  evdev;
    uint32_t normal;
    uint32_t shifted;
    bool     is_alpha;
} key_map_entry_t;

static const key_map_entry_t g_keysym_map[] = {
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

uint32_t vnc_evdev_to_keysym(uint8_t evdev_code, const vnc_kbd_state_t *st) {
    bool shift = st && (st->shift_l || st->shift_r);
    bool caps  = st && st->caps_lock;
    bool num   = st && st->num_lock;

    for (size_t i = 0; i < sizeof(g_keysym_map) / sizeof(g_keysym_map[0]); i++) {
        if (g_keysym_map[i].evdev == evdev_code) {
            bool use_shift = g_keysym_map[i].is_alpha ? (shift ^ caps) : shift;
            return use_shift ? g_keysym_map[i].shifted : g_keysym_map[i].normal;
        }
    }

    switch (evdev_code) {
    case EV_ESC:        return 0xFF1Bu;
    case EV_BACKSPACE:  return 0xFF08u;
    case EV_TAB:        return 0xFF09u;
    case EV_ENTER:      return 0xFF0Du;
    case EV_LEFTCTRL:   return 0xFFE3u;
    case EV_RIGHTCTRL:  return 0xFFE4u;
    case EV_LEFTSHIFT:  return 0xFFE1u;
    case EV_RIGHTSHIFT: return 0xFFE2u;
    case EV_LEFTALT:    return 0xFFE9u;
    case EV_RIGHTALT:   return 0xFFEAu;
    case EV_LEFTMETA:   return 0xFFEBu;
    case EV_RIGHTMETA:  return 0xFFECu;
    case EV_COMPOSE:    return 0xFF67u; /* Menu */
    case EV_CAPSLOCK:   return 0xFFE5u;
    case EV_NUMLOCK:    return 0xFF7Fu;
    case EV_SCROLLLOCK: return 0xFF14u;
    case EV_SYSRQ:      return 0xFF61u; /* Print */
    case EV_PAUSE:      return 0xFF13u;

    case EV_F1:  return 0xFFBEu; case EV_F2:  return 0xFFBFu;
    case EV_F3:  return 0xFFC0u; case EV_F4:  return 0xFFC1u;
    case EV_F5:  return 0xFFC2u; case EV_F6:  return 0xFFC3u;
    case EV_F7:  return 0xFFC4u; case EV_F8:  return 0xFFC5u;
    case EV_F9:  return 0xFFC6u; case EV_F10: return 0xFFC7u;
    case EV_F11: return 0xFFC8u; case EV_F12: return 0xFFC9u;

    case EV_HOME:     return 0xFF50u;
    case EV_LEFT:     return 0xFF51u;
    case EV_UP:       return 0xFF52u;
    case EV_RIGHT:    return 0xFF53u;
    case EV_DOWN:     return 0xFF54u;
    case EV_PAGEUP:   return 0xFF55u;
    case EV_PAGEDOWN: return 0xFF56u;
    case EV_END:      return 0xFF57u;
    case EV_INSERT:   return 0xFF63u;
    case EV_DELETE:   return 0xFFFFu;

    case EV_KPASTERISK: return 0xFFAAu;
    case EV_KPPLUS:     return 0xFFABu;
    case EV_KPMINUS:    return 0xFFADu;
    case EV_KPDOT:      return num ? 0xFFAEu : 0xFF9Fu;
    case EV_KPSLASH:    return 0xFFAFu;
    case EV_KPENTER:    return 0xFF8Du;
    case EV_KP0:        return num ? 0xFFB0u : 0xFF9Eu;
    case EV_KP1:        return num ? 0xFFB1u : 0xFF9Cu;
    case EV_KP2:        return num ? 0xFFB2u : 0xFF99u;
    case EV_KP3:        return num ? 0xFFB3u : 0xFF9Bu;
    case EV_KP4:        return num ? 0xFFB4u : 0xFF96u;
    case EV_KP5:        return num ? 0xFFB5u : 0xFF9Du;
    case EV_KP6:        return num ? 0xFFB6u : 0xFF98u;
    case EV_KP7:        return num ? 0xFFB7u : 0xFF95u;
    case EV_KP8:        return num ? 0xFFB8u : 0xFF97u;
    case EV_KP9:        return num ? 0xFFB9u : 0xFF9Au;
    default:            return 0u;
    }
}

uint32_t vnc_evdev_to_xt_keycode(uint8_t evdev_code) {
    /* Standard XT Set-1 codes match Linux evdev directly for 0x01..0x58 */
    if (evdev_code >= 1u && evdev_code <= 0x58u) {
        return (uint32_t)evdev_code;
    }
    /* Extended 0xE0-prefixed XT Set-1 keys encoded as 0x80 | code for QEMU RFB */
    switch (evdev_code) {
    case EV_KPENTER:   return 0x80u | 0x1Cu;
    case EV_RIGHTCTRL: return 0x80u | 0x1Du;
    case EV_KPSLASH:   return 0x80u | 0x35u;
    case EV_SYSRQ:     return 0x80u | 0x37u;
    case EV_RIGHTALT:  return 0x80u | 0x38u;
    case EV_HOME:      return 0x80u | 0x47u;
    case EV_UP:        return 0x80u | 0x48u;
    case EV_PAGEUP:    return 0x80u | 0x49u;
    case EV_LEFT:      return 0x80u | 0x4Bu;
    case EV_RIGHT:     return 0x80u | 0x4Du;
    case EV_END:       return 0x80u | 0x4Fu;
    case EV_DOWN:      return 0x80u | 0x50u;
    case EV_PAGEDOWN:  return 0x80u | 0x51u;
    case EV_INSERT:    return 0x80u | 0x52u;
    case EV_DELETE:    return 0x80u | 0x53u;
    case EV_LEFTMETA:  return 0x80u | 0x5Bu;
    case EV_RIGHTMETA: return 0x80u | 0x5Cu;
    case EV_COMPOSE:   return 0x80u | 0x5Du;
    case EV_PAUSE:     return 0xC6u; /* Ctrl+Break/Pause legacy fallback */
    default:           return 0u;
    }
}
