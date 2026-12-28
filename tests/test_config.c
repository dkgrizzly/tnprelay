#include "../src/panod/argv.h"
#include "../src/panod/config.h"
#include "../src/panod/devices.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void write_tmp(const char *path, const char *content) {
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fputs(content, fp);
    fclose(fp);
}

static void test_discovery_conf(void) {
    const char *path = "/tmp/test_pano_discovery.conf";
    write_tmp(path,
              "[discovery]\n"
              "devices = /tmp/my_devices.conf\n"
              "interfaces = lo, eth0\n"
              "targets = 10.20.0.5, 10.20.1.0/30\n"
              "discover_src_port = 18320\n"
              "tnp_port = 18321\n"
              "poll_interval_ms = 500\n"
              "watch_devices = false\n"
              "log_level = debug\n");

    panod_config_t cfg;
    char err[256];
    assert(panod_config_load(&cfg, path, err, sizeof(err)) == 0);
    assert(strcmp(cfg.devices_path, "/tmp/my_devices.conf") == 0);
    assert(!cfg.interfaces_all && cfg.interface_count == 2);
    assert(strcmp(cfg.interfaces[0], "lo") == 0);
    assert(strcmp(cfg.interfaces[1], "eth0") == 0);
    assert(cfg.target_count == 3); /* 10.20.0.5 + 10.20.1.1 + 10.20.1.2 */
    assert(cfg.discover_src_port == 18320);
    assert(cfg.tnp_port == 18321);
    assert(cfg.poll_interval_ms == 500);
    assert(!cfg.watch_devices);
    assert(cfg.log_level == PANOD_LOG_DEBUG);

    /* Reject unknown key */
    write_tmp(path, "[discovery]\nbogus_key = 123\n");
    assert(panod_config_load(&cfg, path, err, sizeof(err)) == -1);
    unlink(path);
}

static void test_devices_strict_lookup(void) {
    const char *path = "/tmp/test_pano_devices.conf";
    write_tmp(path,
              "[default]\n"
              "enabled = true\n"
              "autoconnect = false\n"
              "user = nobody\n"
              "command = /usr/local/bin/default-relay --ip %i\n"
              "\n"
              "[00:1C:02:11:22:33]\n"
              "# Deliberately omit autoconnect and user: MUST NOT inherit from [default]\n"
              "command = /usr/local/bin/special --ip %i --mac %m\n"
              "\n"
              "[00-1c-02-aa-bb-cc]\n"
              "enabled = false\n");

    devices_cfg_t dc;
    char err[256];
    assert(devices_cfg_load(&dc, path, err, sizeof(err)) == 0);
    assert(dc.has_default);
    assert(dc.count == 2);

    /* Unknown MAC falls back to [default] */
    const device_entry_t *e_def = devices_lookup(&dc, "00:1c:02:99:88:77");
    assert(e_def != NULL && e_def->is_default);
    assert(e_def->autoconnect == false);
    assert(strcmp(e_def->user, "nobody") == 0);

    /* Exact MAC matches case-insensitively and does NOT inherit from [default] */
    const device_entry_t *e_mac = devices_lookup(&dc, "00:1c:02:11:22:33");
    assert(e_mac != NULL && !e_mac->is_default);
    assert(e_mac->enabled == true);
    assert(e_mac->autoconnect == true);    /* built-in default, NOT false from [default]! */
    assert(e_mac->user[0] == '\0');        /* empty, NOT "nobody" from [default]! */
    assert(strcmp(e_mac->command, "/usr/local/bin/special --ip %i --mac %m") == 0);

    /* Explicitly disabled MAC stays disabled despite [default] */
    const device_entry_t *e_dis = devices_lookup(&dc, "00:1C:02:AA:BB:CC");
    assert(e_dis != NULL && !e_dis->enabled);

    /* Invalid MAC rejected */
    write_tmp(path, "[not-a-mac]\ncommand = /bin/true\n");
    assert(devices_cfg_load(&dc, path, err, sizeof(err)) == -1);

    /* Enabled section missing command rejected */
    write_tmp(path, "[00:1c:02:00:00:01]\nenabled = true\n");
    assert(devices_cfg_load(&dc, path, err, sizeof(err)) == -1);

    devices_cfg_free(&dc);
    unlink(path);
}

static void test_argv_expansion(void) {
    pano_unit_info_t info = {
        .ip = "192.0.2.10",
        .mac = "00:1c:02:1a:2b:3c",
        .board_id = 0x08010000u,
        .board_name = "Pano G2 Rev B",
        .fpga_rev = (3u << 16) | 14u,
        .serial = "SN-42",
        .tnp_port = 8321,
    };
    char **argv = NULL;
    char err[256];
    assert(argv_build("/usr/bin/relay --ip %i --mac %m --id %M --board %b "
                      "--name \"%B\" --rev %r --sn %s --pct 100%% 'hello world'",
                      &info, &argv, err, sizeof(err)) == 0);
    assert(strcmp(argv[0], "/usr/bin/relay") == 0);
    assert(strcmp(argv[2], "192.0.2.10") == 0);
    assert(strcmp(argv[4], "00:1c:02:1a:2b:3c") == 0);
    assert(strcmp(argv[6], "001C021A2B3C") == 0);
    assert(strcmp(argv[8], "0x08010000") == 0);
    assert(strcmp(argv[10], "Pano G2 Rev B") == 0);
    assert(strcmp(argv[12], "3.14") == 0);
    assert(strcmp(argv[14], "SN-42") == 0);
    assert(strcmp(argv[16], "100%") == 0);
    assert(strcmp(argv[17], "hello world") == 0);
    assert(argv[18] == NULL);
    argv_free(argv);

    /* Unclosed quote rejected */
    assert(argv_build("/bin/echo \"unterminated", &info, &argv, err, sizeof(err)) == -1);
    /* Unknown placeholder rejected */
    assert(argv_build("/bin/echo %z", &info, &argv, err, sizeof(err)) == -1);
}

int main(void) {
    test_discovery_conf();
    test_devices_strict_lookup();
    test_argv_expansion();
    printf("test_config: PASS\n");
    return 0;
}
