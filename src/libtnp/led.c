#include "tnp/session.h"

int tnp_led_set_state(tnp_session_t *s, uint8_t state, uint32_t pattern,
                      uint32_t off_rgb, uint32_t on_rgb, int timeout_ms) {
    if (!s || state > 6) {
        return -1;
    }
    tnp_reg_write_t w[3] = {
        { TNP_MEM_LED_COLOR_BASE + (uint32_t)(state * 2u),      off_rgb },
        { TNP_MEM_LED_COLOR_BASE + (uint32_t)(state * 2u + 1u), on_rgb  },
        { TNP_MEM_LED_PATTERN_BASE + (uint32_t)state,           pattern },
    };
    return tnp_session_mem_write_batch(s, w, 3, timeout_ms);
}

int tnp_led_set_blue(tnp_session_t *s, uint8_t state, int timeout_ms) {
    return tnp_led_set_state(s, state, 0x0u,
                             TNP_LED_RGB(0, 0, 0, 0, 7, 255),
                             TNP_LED_RGB(0, 0, 0, 0, 0, 0),
                             timeout_ms);
}

int tnp_led_set_green(tnp_session_t *s, uint8_t state, int timeout_ms) {
    return tnp_led_set_state(s, state, 0x0u,
                             TNP_LED_RGB(0, 0, 7, 127, 0, 0),
                             TNP_LED_RGB(0, 0, 0, 0, 0, 0),
                             timeout_ms);
}

int tnp_led_set_amber(tnp_session_t *s, uint8_t state, int timeout_ms) {
    return tnp_led_set_state(s, state, 0x0u,
                             TNP_LED_RGB(7, 99, 7, 127, 0, 0),
                             TNP_LED_RGB(0, 0, 0, 0, 0, 0),
                             timeout_ms);
}

int tnp_led_set_red(tnp_session_t *s, uint8_t state, int timeout_ms) {
    return tnp_led_set_state(s, state, 0x0u,
                             TNP_LED_RGB(7, 255, 0, 0, 0, 0),
                             TNP_LED_RGB(0, 0, 0, 0, 0, 0),
                             timeout_ms);
}

int tnp_led_set_green_blue_blink(tnp_session_t *s, uint8_t state, int timeout_ms) {
    return tnp_led_set_state(s, state, 0xCu,
                             TNP_LED_RGB(0, 0, 0, 0, 7, 255),
                             TNP_LED_RGB(0, 0, 7, 127, 0, 0),
                             timeout_ms);
}
