#include "../src/panordp/audio.h"
#include "../src/panordp/keymap.h"
#include "tnp/login_ui.h"
#include "../src/panordp/util.h"

#include <assert.h>
#include <math.h>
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

static void test_audio_helpers(void) {
    bool muted = false;
    assert(rdp_audio_vol_to_pct(0u, &muted) == 0u && muted);
    assert(rdp_audio_vol_to_pct(0xFFFFFFFFu, &muted) == 100u && !muted);
    assert(rdp_audio_vol_to_pct(0x80008000u, &muted) == 50u && !muted);
    assert(rdp_audio_pct_to_vol(0u, false) == 0u);
    assert(rdp_audio_pct_to_vol(100u, true) == 0u);
    assert(rdp_audio_pct_to_vol(100u, false) == 0xFFFFFFFFu);

    /* Exact mono passthrough */
    rdp_audio_resampler_t rs;
    rdp_audio_resampler_reset(&rs);
    int16_t mono_in[4] = { 100, -200, 300, -400 };
    int16_t mono_out[4] = { 0 };
    assert(rdp_audio_resample_to_mono_s16(&rs, mono_in, 4u, 1u, 48000u, 48000u, mono_out, 4u) == 4u);
    assert(memcmp(mono_in, mono_out, sizeof(mono_in)) == 0);

    /* Stereo -> mono downmix at same rate */
    rdp_audio_resampler_reset(&rs);
    int16_t stereo_in[4] = { 1000, 3000, -2000, 2000 };
    assert(rdp_audio_resample_to_mono_s16(&rs, stereo_in, 2u, 2u, 48000u, 48000u, mono_out, 4u) == 2u);
    assert(mono_out[0] == 2000 && mono_out[1] == 0);

    /* 44100 Hz stereo -> 48000 Hz mono 440 Hz sine wave */
    const double pi = 3.14159265358979323846;
    const size_t n_in = 4410u; /* 0.1 s */
    int16_t st44[4410u * 2u];
    for (size_t i = 0; i < n_in; i++) {
        int16_t s = (int16_t)llround(20000.0 * sin(2.0 * pi * 440.0 * (double)i / 44100.0));
        st44[i * 2u] = s;
        st44[i * 2u + 1u] = s;
    }
    int16_t out48[6000u];
    rdp_audio_resampler_reset(&rs);
    size_t n_out = rdp_audio_resample_to_mono_s16(&rs, st44, n_in, 2u, 44100u, 48000u, out48, 6000u);
    assert(n_out >= 4795u && n_out <= 4805u);

    /* DFT peak check at 440 Hz and amplitude preservation */
    double re = 0.0, im = 0.0, max_abs = 0.0;
    for (size_t i = 0; i < n_out; i++) {
        double a = fabs((double)out48[i]);
        if (a > max_abs) max_abs = a;
        double ang = 2.0 * pi * 440.0 * (double)i / 48000.0;
        re += (double)out48[i] * cos(ang);
        im -= (double)out48[i] * sin(ang);
    }
    double mag440 = hypot(re, im) * 2.0 / (double)n_out;
    assert(max_abs > 18000.0 && max_abs < 20500.0);
    assert(mag440 > 18000.0);

    /* Compare against off-frequency bins (340 Hz, 540 Hz) */
    double re_off = 0.0, im_off = 0.0;
    for (size_t i = 0; i < n_out; i++) {
        double ang = 2.0 * pi * 540.0 * (double)i / 48000.0;
        re_off += (double)out48[i] * cos(ang);
        im_off -= (double)out48[i] * sin(ang);
    }
    double mag540 = hypot(re_off, im_off) * 2.0 / (double)n_out;
    assert(mag440 > mag540 * 20.0);

    /* 48000 Hz mono -> 16000 Hz stereo AUDIN expansion */
    int16_t src48[4800u];
    for (size_t i = 0; i < 4800u; i++) {
        src48[i] = (int16_t)llround(12000.0 * sin(2.0 * pi * 440.0 * (double)i / 48000.0));
    }
    int16_t dst16[2000u * 2u];
    rdp_audio_resampler_reset(&rs);
    size_t n16 = rdp_audio_resample_mono_to_pcm(&rs, src48, 4800u, 48000u, 16000u, 2u, dst16, 2000u);
    assert(n16 >= 1598u && n16 <= 1602u);
    assert(dst16[0] == dst16[1] && dst16[100] == dst16[101]);

    printf("  test_audio_helpers: OK\n");
}

static void send_key(login_ui_t *ui, uint8_t code, uint8_t down, login_action_t *last) {
    pano_input_ev_t ev = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_KEY,
                           .code = code, .value = down };
    login_action_t act = login_ui_handle_input(ui, &ev, NULL, NULL);
    if (last) *last = act;
}

static void test_evdev_ascii(void) {
    rdp_kbd_state_t st;
    memset(&st, 0, sizeof(st));
    assert(rdp_evdev_to_ascii(30u, &st) == 'a'); /* A */
    assert(rdp_evdev_to_ascii(2u, &st) == '1');  /* 1 */
    assert(rdp_evdev_to_ascii(57u, &st) == ' '); /* Space */

    rdp_kbd_state_update(&st, 42u, true, NULL);  /* LShift down */
    assert(rdp_evdev_to_ascii(30u, &st) == 'A');
    assert(rdp_evdev_to_ascii(2u, &st) == '!');

    rdp_kbd_state_update(&st, 58u, true, NULL);  /* Caps Lock ON */
    assert(rdp_evdev_to_ascii(30u, &st) == 'a'); /* Shift XOR Caps */
    assert(rdp_evdev_to_ascii(2u, &st) == '!');  /* Digits ignore Caps */

    rdp_kbd_state_update(&st, 42u, false, NULL); /* LShift up */
    assert(rdp_evdev_to_ascii(30u, &st) == 'A');
    assert(rdp_evdev_to_ascii(2u, &st) == '1');

    assert(rdp_evdev_to_ascii(82u, &st) == 0);   /* KP0 without NumLock */
    rdp_kbd_state_update(&st, 69u, true, NULL);  /* NumLock ON */
    assert(rdp_evdev_to_ascii(82u, &st) == '0');
    assert(rdp_evdev_to_ascii(83u, &st) == '.');
    assert(rdp_evdev_to_ascii(98u, &st) == '/');

    printf("  test_evdev_ascii: OK\n");
}

static void test_login_ui(void) {
    login_ui_t ui;
    login_action_t act = LOGIN_ACT_NONE;

    /* Gravity & margin parsers */
    login_gravity_t g = LOGIN_GRAV_C;
    assert(login_parse_gravity("nw", &g) && g == LOGIN_GRAV_NW);
    assert(login_parse_gravity("N", &g)  && g == LOGIN_GRAV_N);
    assert(login_parse_gravity("ne", &g) && g == LOGIN_GRAV_NE);
    assert(login_parse_gravity("E", &g)  && g == LOGIN_GRAV_E);
    assert(login_parse_gravity("se", &g) && g == LOGIN_GRAV_SE);
    assert(login_parse_gravity("s", &g)  && g == LOGIN_GRAV_S);
    assert(login_parse_gravity("sw", &g) && g == LOGIN_GRAV_SW);
    assert(login_parse_gravity("w", &g)  && g == LOGIN_GRAV_W);
    assert(login_parse_gravity("c", &g)  && g == LOGIN_GRAV_C);
    assert(!login_parse_gravity("center", &g));

    int mx = -1, my = -1;
    assert(login_parse_margin("24", &mx, &my) && mx == 24 && my == 24);
    assert(login_parse_margin("40,18", &mx, &my) && mx == 40 && my == 18);
    assert(!login_parse_margin("-5", &mx, &my));
    assert(!login_parse_margin("10,20,30", &mx, &my));
    assert(!login_parse_margin("abc", &mx, &my));

    uint32_t sec = 0u;
    assert(ui_parse_duration_sec("30", &sec) && sec == 30u);
    assert(ui_parse_duration_sec("45s", &sec) && sec == 45u);
    assert(ui_parse_duration_sec("2m", &sec) && sec == 120u);
    assert(ui_parse_duration_sec("5M", &sec) && sec == 300u);
    assert(ui_parse_duration_sec("0", &sec) && sec == 0u);
    assert(!ui_parse_duration_sec("-1s", &sec));
    assert(!ui_parse_duration_sec("10h", &sec));
    assert(!ui_parse_duration_sec("abc", &sec));

    /* DOMAIN\user splitting */
    char dom[64], usr[64];
    login_ui_split_user("CORP\\alice", dom, sizeof(dom), usr, sizeof(usr));
    assert(strcmp(dom, "CORP") == 0 && strcmp(usr, "alice") == 0);
    login_ui_split_user("alice", dom, sizeof(dom), usr, sizeof(usr));
    assert(strcmp(dom, "") == 0 && strcmp(usr, "alice") == 0);

    /* Positioning check */
    login_ui_init(&ui, 1024u, 768u, "host.example:3389", NULL, NULL);
    assert(ui.focus == LOGIN_FOCUS_USER);
    assert(ui.show_hostname);
    assert(ui.btn_cx - ui.btn_r > ui.user_box.x + ui.user_box.w);
    assert(ui.btn_cx - ui.btn_r > ui.pass_box.x + ui.pass_box.w);
    assert(ui.btn_cy == ui.pass_box.y + ui.pass_box.h / 2);
    login_ui_set_position(&ui, LOGIN_GRAV_NW, 20, 15);
    assert(ui.card.x == 20 && ui.card.y == 15);
    login_ui_set_position(&ui, LOGIN_GRAV_SE, 40, 30);
    assert(ui.card.x == 1024 - ui.card.w - 40 && ui.card.y == 768 - ui.card.h - 30);
    login_ui_set_position(&ui, LOGIN_GRAV_C, 32, 32);
    assert(ui.card.x == (1024 - ui.card.w) / 2 && ui.card.y == (768 - ui.card.h) / 2);

    /* Type "ab", Backspace -> "a", Tab -> Password, type "xy" */
    send_key(&ui, 30u, 1u, &act); send_key(&ui, 30u, 0u, NULL);
    send_key(&ui, 48u, 1u, &act); send_key(&ui, 48u, 0u, NULL);
    assert(strcmp(ui.username, "ab") == 0);
    send_key(&ui, 14u, 1u, &act); send_key(&ui, 14u, 0u, NULL);
    assert(strcmp(ui.username, "a") == 0);
    send_key(&ui, 15u, 1u, &act); send_key(&ui, 15u, 0u, NULL);
    assert(ui.focus == LOGIN_FOCUS_PASS);
    send_key(&ui, 45u, 1u, &act); send_key(&ui, 45u, 0u, NULL);
    send_key(&ui, 21u, 1u, &act); send_key(&ui, 21u, 0u, NULL);
    assert(strcmp(ui.password, "xy") == 0);

    /* Shift+Tab goes back to Username; Enter on Password submits */
    send_key(&ui, 42u, 1u, NULL);
    send_key(&ui, 15u, 1u, &act); send_key(&ui, 15u, 0u, NULL);
    send_key(&ui, 42u, 0u, NULL);
    assert(ui.focus == LOGIN_FOCUS_USER);
    send_key(&ui, 15u, 1u, &act); send_key(&ui, 15u, 0u, NULL);
    assert(ui.focus == LOGIN_FOCUS_PASS);
    send_key(&ui, 28u, 1u, &act);
    assert(act == LOGIN_ACT_SUBMIT);

    /* Pre-fill domain + user combines into DOMAIN\user */
    login_ui_init(&ui, 1024u, 768u, "rdp.example", "CORP", "alice");
    assert(ui.focus == LOGIN_FOCUS_PASS);
    assert(strcmp(ui.username, "CORP\\alice") == 0);
    login_ui_set_status(&ui, "Invalid username or password", true);

    uint32_t *fb = (uint32_t *)calloc(1024u * 768u, sizeof(uint32_t));
    assert(fb != NULL);

    /* --no-hostname hides header/divider and shrinks card height */
    int h_with_host = ui.card.h;
    login_ui_set_show_hostname(&ui, false);
    assert(!ui.show_hostname && ui.card.h < h_with_host);
    login_ui_render(&ui, fb);
    for (int x = ui.card.x + 28; x < ui.card.x + ui.card.w - 28; x++) {
        uint32_t hdr_px = fb[(size_t)(ui.card.y + 18) * 1024u + (size_t)x];
        assert((hdr_px & 0xFFu) > ((hdr_px >> 16) & 0xFFu) + 40u); /* pure card blue, no white text */
    }
    login_ui_set_show_hostname(&ui, true);
    assert(ui.card.h == h_with_host);

    /* State 1: Inactive login button (window blue shows through, white outline & arrow) */
    login_ui_render(&ui, fb);
    assert(fb[0] == 0x00000000u);
    assert(fb[(size_t)ui.card.y * 1024u + (size_t)ui.card.x] == 0x00000000u);
    uint32_t card_px = fb[(size_t)(ui.card.y + 10) * 1024u + (size_t)(ui.card.x + 40)];
    assert((card_px & 0xFFu) > ((card_px >> 16) & 0xFFu));
    uint32_t inact_fill = fb[(size_t)(ui.btn_cy + 14) * 1024u + (size_t)ui.btn_cx];
    assert((inact_fill & 0xFFu) > ((inact_fill >> 16) & 0xFFu)); /* blue shows through */
    uint32_t inact_arr = fb[(size_t)ui.btn_cy * 1024u + (size_t)ui.btn_cx];
    assert(((inact_arr >> 16) & 0xFFu) > 220u && (inact_arr & 0xFFu) > 220u); /* white arrow */

    /* State 2: Hover / focus login button (yellow fill, black arrow) */
    pano_input_ev_t mv = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_REL_MOTION,
                           .dx = ui.btn_cx - ui.cursor_x, .dy = ui.btn_cy - ui.cursor_y };
    assert(login_ui_handle_input(&ui, &mv, NULL, NULL) == LOGIN_ACT_REDRAW);
    assert(ui.hover_btn);
    login_ui_render(&ui, fb);
    uint32_t hov_fill = fb[(size_t)(ui.btn_cy + 14) * 1024u + (size_t)ui.btn_cx];
    assert(((hov_fill >> 16) & 0xFFu) > 220u && ((hov_fill >> 8) & 0xFFu) > 190u && (hov_fill & 0xFFu) < 100u);
    uint32_t hov_arr = fb[(size_t)ui.btn_cy * 1024u + (size_t)ui.btn_cx];
    assert(((hov_arr >> 16) & 0xFFu) < 40u);

    /* State 3: Pressed login button (black fill, yellow outline & arrow) */
    pano_input_ev_t dn = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_BUTTON,
                           .code = 1u, .value = 1u };
    assert(login_ui_handle_input(&ui, &dn, NULL, NULL) == LOGIN_ACT_REDRAW);
    assert(ui.btn_pressed);
    login_ui_render(&ui, fb);
    uint32_t prs_fill = fb[(size_t)(ui.btn_cy + 14) * 1024u + (size_t)ui.btn_cx];
    assert(((prs_fill >> 16) & 0xFFu) < 20u && (prs_fill & 0xFFu) < 20u); /* black fill */
    uint32_t prs_arr = fb[(size_t)ui.btn_cy * 1024u + (size_t)ui.btn_cx];
    assert(((prs_arr >> 16) & 0xFFu) > 220u && ((prs_arr >> 8) & 0xFFu) > 190u && (prs_arr & 0xFFu) < 100u);

    /* Release inside circle submits */
    pano_input_ev_t up = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_BUTTON,
                           .code = 1u, .value = 0u };
    assert(login_ui_handle_input(&ui, &up, NULL, NULL) == LOGIN_ACT_SUBMIT);
    assert(!ui.btn_pressed);

    /* Embedded 1x1 solid red PNG background test */
    static const uint8_t png1x1[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xDE,
        0x00, 0x00, 0x00, 0x0C, 'I', 'D', 'A', 'T',
        0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0x00, 0x00,
        0x03, 0x01, 0x01, 0x00, 0x18, 0xDD, 0x8D, 0xB0,
        0x00, 0x00, 0x00, 0x00, 'I', 'E', 'N', 'D',
        0xAE, 0x42, 0x60, 0x82
    };
    char ppath[] = "/tmp/test_rdp_bg_XXXXXX";
    int fd = mkstemp(ppath);
    assert(fd >= 0);
    assert(write(fd, png1x1, sizeof(png1x1)) == (ssize_t)sizeof(png1x1));
    close(fd);
    assert(login_ui_load_background(&ui, ppath) == 0);
    unlink(ppath);
    login_ui_render(&ui, fb);
    assert(fb[0] == 0x00FF0000u); /* red background outside card */
    free(fb);

    assert(login_ui_load_background(&ui, "/tmp/nonexistent_panordp_bg_999.png") < 0);

    /* Password-only mode (compact card for VncAuth / TLSVnc / X509Vnc) */
    ui.focus = LOGIN_FOCUS_USER;
    login_ui_set_show_username(&ui, false);
    assert(!ui.show_username);
    assert(ui.card.h == 158);
    assert(ui.focus == LOGIN_FOCUS_PASS);
    assert(ui.btn_cy == ui.pass_box.y + ui.pass_box.h / 2);
    /* Tab toggles strictly between Password and Submit */
    send_key(&ui, 15u, 1u, &act); send_key(&ui, 15u, 0u, NULL);
    assert(ui.focus == LOGIN_FOCUS_SUBMIT);
    send_key(&ui, 15u, 1u, &act); send_key(&ui, 15u, 0u, NULL);
    assert(ui.focus == LOGIN_FOCUS_PASS);
    /* Combining --no-hostname with password-only mode */
    login_ui_set_show_hostname(&ui, false);
    assert(ui.card.h == 128);
    assert(ui.btn_cy == ui.pass_box.y + ui.pass_box.h / 2);
    login_ui_set_show_hostname(&ui, true);
    login_ui_set_show_username(&ui, true);
    assert(ui.card.h == 232);

    /* Password clearing zeroes all bytes */
    snprintf(ui.password, sizeof(ui.password), "supersecret");
    login_ui_clear_password(&ui);
    for (size_t i = 0; i < sizeof(ui.password); i++) {
        assert(ui.password[i] == '\0');
    }
    assert(ui.focus == LOGIN_FOCUS_PASS);
    login_ui_free(&ui);
    assert(ui.bg_fb == NULL);

    printf("  test_login_ui: OK\n");
}

int main(void) {
    printf("test_rdp:\n");
    test_keymap();
    test_evdev_ascii();
    test_host_spec();
    test_password_file();
    test_pointer_crop();
    test_audio_helpers();
    test_login_ui();
    printf("test_rdp: ALL PASSED\n");
    return 0;
}
