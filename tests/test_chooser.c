#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/panochooser/chooser_ui.h"
#include "../src/panochooser/config.h"
#include "../src/panod/argv.h"

static void test_config(void) {
    char path[] = "/tmp/test_chooser_XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    const char *ini =
        "[chooser]\n"
        "title = Lab Hosts\n"
        "gravity = se\n"
        "margin = 20,10\n"
        "no_title = true\n"
        "saver_after = 2m\n"
        "blank_after = 10m\n"
        "\n"
        "[Office RDP]\n"
        "description = Main desktop\n"
        "command = /usr/local/bin/panordp --ip %i --host 10.0.0.11\n"
        "\n"
        "[Disabled Entry]\n"
        "enabled = false\n"
        "command = /bin/false\n"
        "\n"
        "[Lab VNC]\n"
        "command = /usr/local/bin/panovnc --ip %i --mac %m --geometry %g --host 10.0.0.10\n";
    assert(write(fd, ini, strlen(ini)) == (ssize_t)strlen(ini));
    close(fd);

    chooser_cfg_t cfg;
    char err[256];
    assert(chooser_cfg_load(&cfg, path, err, sizeof(err)) == 0);
    unlink(path);

    assert(strcmp(cfg.title, "Lab Hosts") == 0);
    assert(cfg.gravity == UI_GRAV_SE && cfg.margin_x == 20 && cfg.margin_y == 10);
    assert(cfg.no_title && cfg.saver_after_sec == 120u && cfg.blank_after_sec == 600u);
    assert(cfg.count == 2u);
    assert(strcmp(cfg.entries[0].label, "Office RDP") == 0);
    assert(strcmp(cfg.entries[0].description, "Main desktop") == 0);
    assert(strcmp(cfg.entries[1].label, "Lab VNC") == 0);

    assert(chooser_cfg_add_cli_entry(&cfg, "X11|xterm=/usr/local/bin/Xpano --ip %i", err, sizeof(err)) == 0);
    assert(cfg.count == 3u && strcmp(cfg.entries[2].label, "X11") == 0);
    assert(strcmp(cfg.entries[2].description, "xterm") == 0);
    assert(chooser_cfg_add_cli_entry(&cfg, "badentry", err, sizeof(err)) < 0);

    /* Placeholder expansion check */
    pano_unit_info_t info = {
        .ip = "10.0.0.2",
        .mac = "00:1c:02:aa:bb:cc",
        .board_id = 0x00050000u,
        .board_name = "Pano G1",
        .fpga_rev = 0x0004000eu,
        .serial = "TEST",
        .geometry = "1280x720",
        .tnp_port = 8321u,
    };
    char **argv = NULL;
    assert(argv_build(cfg.entries[1].command, &info, &argv, err, sizeof(err)) == 0);
    assert(strcmp(argv[2], "10.0.0.2") == 0);
    assert(strcmp(argv[4], "00:1c:02:aa:bb:cc") == 0);
    assert(strcmp(argv[6], "1280x720") == 0);
    argv_free(argv);

    chooser_cfg_free(&cfg);
    printf("  test_config: OK\n");
}

static void test_chooser_ui(void) {
    chooser_cfg_t cfg;
    chooser_cfg_init(&cfg);
    for (int i = 1; i <= 8; i++) {
        char lbl[32], desc[48];
        snprintf(lbl, sizeof(lbl), "Host %d", i);
        snprintf(desc, sizeof(desc), "Session description %d", i);
        assert(chooser_cfg_add_entry(&cfg, lbl, desc, "true") == 0);
    }

    chooser_ui_t ui;
    chooser_ui_init(&ui, 1024u, 768u, "Select Session", cfg.entries, cfg.count);
    assert(ui.visible_rows == CHOOSER_MAX_VISIBLE);
    assert(ui.selected == 0u && ui.scroll == 0u);

    /* Keyboard Down moves selection and scrolls at bottom */
    for (int i = 0; i < 6; i++) {
        pano_input_ev_t ev = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_KEY, .code = 108u, .value = 1u };
        assert(chooser_ui_handle_input(&ui, &ev, 1000u, NULL, NULL) == CHOOSER_ACT_REDRAW);
    }
    assert(ui.selected == 6u && ui.scroll == 1u);

    /* Home jumps to 0 */
    pano_input_ev_t home = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_KEY, .code = 102u, .value = 1u };
    assert(chooser_ui_handle_input(&ui, &home, 1100u, NULL, NULL) == CHOOSER_ACT_REDRAW);
    assert(ui.selected == 0u && ui.scroll == 0u);

    /* Key '3' selects index 2 */
    pano_input_ev_t k3 = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_KEY, .code = 4u, .value = 1u };
    assert(chooser_ui_handle_input(&ui, &k3, 1200u, NULL, NULL) == CHOOSER_ACT_REDRAW);
    assert(ui.selected == 2u);

    /* Enter launches */
    pano_input_ev_t ent = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_KEY, .code = 28u, .value = 1u };
    assert(chooser_ui_handle_input(&ui, &ent, 1300u, NULL, NULL) == CHOOSER_ACT_LAUNCH);

    /* Double-click row 1 launches */
    int tx = ui.list_rect.x + 20;
    int ty = ui.list_rect.y + ui.row_h + 10;
    pano_input_ev_t mv = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_REL_MOTION,
                           .dx = tx - ui.cursor_x, .dy = ty - ui.cursor_y };
    (void)chooser_ui_handle_input(&ui, &mv, 2000u, NULL, NULL);
    pano_input_ev_t dn = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_BUTTON, .code = 1u, .value = 1u };
    pano_input_ev_t up = { .magic = PANO_INPUT_MAGIC, .type = PANO_EV_BUTTON, .code = 1u, .value = 0u };
    assert(chooser_ui_handle_input(&ui, &dn, 2010u, NULL, NULL) == CHOOSER_ACT_REDRAW);
    assert(ui.selected == 1u);
    (void)chooser_ui_handle_input(&ui, &up, 2050u, NULL, NULL);
    assert(chooser_ui_handle_input(&ui, &dn, 2200u, NULL, NULL) == CHOOSER_ACT_LAUNCH);

    /* Circular launch button press + release launches */
    mv.dx = ui.btn_cx - ui.cursor_x;
    mv.dy = ui.btn_cy - ui.cursor_y;
    (void)chooser_ui_handle_input(&ui, &mv, 3000u, NULL, NULL);
    assert(ui.hover_btn);
    assert(chooser_ui_handle_input(&ui, &dn, 3010u, NULL, NULL) == CHOOSER_ACT_REDRAW);
    assert(ui.btn_pressed);
    assert(chooser_ui_handle_input(&ui, &up, 3060u, NULL, NULL) == CHOOSER_ACT_LAUNCH);

    /* Render smoke check */
    uint32_t *fb = (uint32_t *)calloc(1024u * 768u, sizeof(uint32_t));
    assert(fb != NULL);
    chooser_ui_render(&ui, fb);
    assert(fb[0] == 0x00000000u);
    uint32_t cpx = fb[(size_t)(ui.card.y + 8) * 1024u + (size_t)(ui.card.x + 40)];
    assert((cpx & 0xFFu) > ((cpx >> 16) & 0xFFu));
    free(fb);

    chooser_ui_free(&ui);
    chooser_cfg_free(&cfg);
    printf("  test_chooser_ui: OK\n");
}

int main(void) {
    printf("test_chooser:\n");
    test_config();
    test_chooser_ui();
    printf("test_chooser: ALL PASSED\n");
    return 0;
}
