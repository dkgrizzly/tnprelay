#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/lightdm-greeter/ldm_proto.h"
#include "../src/lightdm-greeter/sessions.h"

static void append_u32(uint8_t *buf, uint32_t *off, uint32_t v) {
    ldm_put_u32(buf + *off, v);
    *off += 4u;
}

static void append_str(uint8_t *buf, uint32_t *off, const char *s) {
    uint32_t n = (uint32_t)strlen(s);
    append_u32(buf, off, n);
    memcpy(buf + *off, s, n);
    *off += n;
}

static void test_ldm_proto(void) {
    int fds[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

    ldm_conn_t cli;
    ldm_conn_init(&cli, fds[0], fds[0], true);
    int srv = fds[1];

    /* Connect handshake */
    assert(ldm_send_connect(&cli, "lightdm-pano-greeter", false, 1u) == 0);
    uint32_t id = 0u, len = 0u;
    uint8_t *pay = NULL;
    assert(ldm_read_packet(srv, &id, &pay, &len) == 0);
    assert(id == LDM_G2S_CONNECT && len > 8u);
    free(pay);

    /* Server replies CONNECTED_V2 with default-session hint */
    uint8_t buf[256];
    uint32_t off = 0u;
    append_str(buf, &off, "1.32.0");
    append_u32(buf, &off, 1u);
    append_str(buf, &off, "default-session");
    append_str(buf, &off, "xfce");
    assert(ldm_write_packet(srv, LDM_S2G_CONNECTED_V2, buf, off) == 0);
    ldm_msg_t msg;
    assert(ldm_recv_msg(&cli, &msg) == 0);
    assert(msg.id == LDM_S2G_CONNECTED_V2);
    assert(strcmp(msg.version, "1.32.0") == 0);
    assert(strcmp(msg.default_session, "xfce") == 0);

    /* Authenticate -> Prompt -> Continue -> End -> StartSession -> Result */
    assert(ldm_send_authenticate(&cli, 7u, "alice") == 0);
    assert(ldm_read_packet(srv, &id, &pay, &len) == 0);
    assert(id == LDM_G2S_AUTHENTICATE && ldm_get_u32(pay) == 7u);
    free(pay);

    off = 0u;
    append_u32(buf, &off, 7u);
    append_str(buf, &off, "alice");
    append_u32(buf, &off, 1u);
    append_u32(buf, &off, LDM_PAM_PROMPT_ECHO_OFF);
    append_str(buf, &off, "Password: ");
    assert(ldm_write_packet(srv, LDM_S2G_PROMPT_AUTHENTICATION, buf, off) == 0);
    assert(ldm_recv_msg(&cli, &msg) == 0);
    assert(msg.id == LDM_S2G_PROMPT_AUTHENTICATION && msg.n_prompts == 1u);
    assert(msg.prompts[0].style == LDM_PAM_PROMPT_ECHO_OFF);

    const char *secrets[1] = { "s3cr3t" };
    assert(ldm_send_continue_auth(&cli, 1u, secrets) == 0);
    assert(ldm_read_packet(srv, &id, &pay, &len) == 0);
    assert(id == LDM_G2S_CONTINUE_AUTHENTICATION && ldm_get_u32(pay) == 1u);
    free(pay);

    off = 0u;
    append_u32(buf, &off, 7u);
    append_str(buf, &off, "alice");
    append_u32(buf, &off, 0u);
    assert(ldm_write_packet(srv, LDM_S2G_END_AUTHENTICATION, buf, off) == 0);
    assert(ldm_recv_msg(&cli, &msg) == 0);
    assert(msg.id == LDM_S2G_END_AUTHENTICATION && msg.return_code == 0u);

    assert(ldm_send_start_session(&cli, "xfce") == 0);
    assert(ldm_read_packet(srv, &id, &pay, &len) == 0);
    assert(id == LDM_G2S_START_SESSION);
    free(pay);

    off = 0u;
    append_u32(buf, &off, 0u);
    assert(ldm_write_packet(srv, LDM_S2G_SESSION_RESULT, buf, off) == 0);
    assert(ldm_recv_msg(&cli, &msg) == 0);
    assert(msg.id == LDM_S2G_SESSION_RESULT && msg.return_code == 0u);

    ldm_conn_close(&cli);
    close(srv);
    printf("  test_ldm_proto: OK\n");
}

static void test_sessions_and_cfg(void) {
    char dir[] = "/tmp/test_ldm_sess_XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char p1[256], p2[256], p3[256];
    snprintf(p1, sizeof(p1), "%s/xfce.desktop", dir);
    snprintf(p2, sizeof(p2), "%s/hidden.desktop", dir);
    snprintf(p3, sizeof(p3), "%s/openbox.desktop", dir);

    FILE *fp = fopen(p1, "w"); assert(fp);
    fputs("[Desktop Entry]\nName=Xfce Session\nExec=startxfce4\n", fp); fclose(fp);
    fp = fopen(p2, "w"); assert(fp);
    fputs("[Desktop Entry]\nName=Hidden\nExec=/bin/true\nNoDisplay=true\n", fp); fclose(fp);
    fp = fopen(p3, "w"); assert(fp);
    fputs("[Desktop Entry]\nName=Openbox\nExec=openbox-session\n", fp); fclose(fp);

    ldm_session_list_t list;
    ldm_sessions_init(&list);
    assert(ldm_sessions_scan_dir(&list, dir) == 2);
    assert(strcmp(list.items[0].key, "openbox") == 0);
    assert(strcmp(list.items[1].key, "xfce") == 0);
    assert(ldm_sessions_find_key(&list, "xfce") == 1u);
    ldm_sessions_free(&list);

    unlink(p1); unlink(p2); unlink(p3);
    rmdir(dir);

    char cpath[] = "/tmp/test_ldm_cfg_XXXXXX";
    int fd = mkstemp(cpath); assert(fd >= 0);
    const char *ctext =
        "gravity = nw\n"
        "margin = 24,12\n"
        "no_hostname = true\n"
        "default_session = xfce\n";
    assert(write(fd, ctext, strlen(ctext)) == (ssize_t)strlen(ctext));
    close(fd);

    ldm_greeter_cfg_t cfg;
    assert(ldm_greeter_cfg_load(&cfg, cpath) == 0);
    unlink(cpath);
    assert(cfg.gravity == UI_GRAV_NW && cfg.margin_x == 24 && cfg.margin_y == 12);
    assert(cfg.no_hostname && strcmp(cfg.default_session, "xfce") == 0);

    printf("  test_sessions_and_cfg: OK\n");
}

int main(void) {
    printf("test_greeter:\n");
    test_ldm_proto();
    test_sessions_and_cfg();
    printf("test_greeter: ALL PASSED\n");
    return 0;
}
