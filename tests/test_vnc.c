#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef HAVE_ZLIB
#include <zlib.h>
#endif

#ifdef HAVE_OPENSSL
#include <openssl/bn.h>
#include <openssl/evp.h>
#endif

#include "../src/panovnc/des.h"
#include "../src/panovnc/keymap.h"
#include "../src/panovnc/rfb.h"

typedef struct {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
} mem_io_t;

static int mem_read(void *ctx, uint8_t *buf, size_t len) {
    mem_io_t *io = (mem_io_t *)ctx;
    if (io->pos + len > io->len) {
        return -1;
    }
    memcpy(buf, io->data + io->pos, len);
    io->pos += len;
    return (int)len;
}

typedef struct {
    mem_io_t rx;
    uint8_t  tx[512];
    size_t   tx_len;
} mem_rw_t;

static int mem_rw_read(void *ctx, uint8_t *buf, size_t len) {
    return mem_read(&((mem_rw_t *)ctx)->rx, buf, len);
}

static int mem_rw_write(void *ctx, const uint8_t *buf, size_t len) {
    mem_rw_t *rw = (mem_rw_t *)ctx;
    if (rw->tx_len + len <= sizeof(rw->tx)) {
        memcpy(rw->tx + rw->tx_len, buf, len);
    }
    rw->tx_len += len;
    return 0;
}

typedef struct {
    bool     got_copy;
    uint16_t csx, csy, cdx, cdy, cw, ch;
    bool     got_cursor;
    uint16_t cur_w, cur_h, cur_hx, cur_hy;
    uint32_t cur_px[4];
    bool     got_resize;
    uint16_t rz_w, rz_h;
    bool     rz_ext;
    bool     got_audio_ready;
    int      audio_ctl_events;
    bool     audio_active;
    size_t   audio_bytes;
    uint8_t  audio_sample[16];
} cb_state_t;

static void test_copy_cb(rfb_client_t *c, uint16_t sx, uint16_t sy,
                         uint16_t dx, uint16_t dy, uint16_t w, uint16_t h, void *ctx) {
    (void)c;
    cb_state_t *st = (cb_state_t *)ctx;
    st->got_copy = true;
    st->csx = sx; st->csy = sy; st->cdx = dx; st->cdy = dy; st->cw = w; st->ch = h;
}

static void test_cursor_cb(rfb_client_t *c, const uint32_t *argb,
                           uint16_t w, uint16_t h, uint16_t hx, uint16_t hy, void *ctx) {
    (void)c;
    cb_state_t *st = (cb_state_t *)ctx;
    st->got_cursor = true;
    st->cur_w = w; st->cur_h = h; st->cur_hx = hx; st->cur_hy = hy;
    for (int i = 0; i < 4 && i < (int)w * (int)h; i++) {
        st->cur_px[i] = argb[i];
    }
}

static void test_resize_cb(rfb_client_t *c, uint16_t w, uint16_t h, bool ext, void *ctx) {
    (void)c;
    cb_state_t *st = (cb_state_t *)ctx;
    st->got_resize = true;
    st->rz_w = w; st->rz_h = h; st->rz_ext = ext;
}

static void test_qa_ready(rfb_client_t *c, void *ctx) {
    (void)c;
    ((cb_state_t *)ctx)->got_audio_ready = true;
}

static void test_qa_ctl(rfb_client_t *c, bool active, void *ctx) {
    (void)c;
    cb_state_t *st = (cb_state_t *)ctx;
    st->audio_ctl_events++;
    st->audio_active = active;
}

static void test_qa_data(rfb_client_t *c, const uint8_t *pcm, size_t len, void *ctx) {
    (void)c;
    cb_state_t *st = (cb_state_t *)ctx;
    st->audio_bytes += len;
    if (len <= sizeof(st->audio_sample)) {
        memcpy(st->audio_sample, pcm, len);
    }
}

static void test_des_and_pw(void) {
    /* Standard FIPS 46-3 / textbook DES vector */
    const uint8_t key[8] = { 0x13, 0x34, 0x57, 0x79, 0x9B, 0xBC, 0xDF, 0xF1 };
    const uint8_t pt[8]  = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
    const uint8_t exp[8] = { 0x85, 0xE8, 0x13, 0x54, 0x0F, 0x0A, 0xB4, 0x05 };
    uint8_t ct[8], dt[8];
    vnc_des_encrypt_block(key, pt, ct);
    assert(memcmp(ct, exp, 8) == 0);
    vnc_des_decrypt_block(key, ct, dt);
    assert(memcmp(dt, pt, 8) == 0);

    /* RFC 6143 VNCAuth deterministic check */
    const uint8_t chal[16] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };
    uint8_t r1[16], r2[16];
    vnc_rfb_auth_response("testpw", chal, r1);
    vnc_rfb_auth_response("testpw", chal, r2);
    assert(memcmp(r1, r2, 16) == 0);
    assert(memcmp(r1, chal, 16) != 0);

    /* Password file: vncpasswd obfuscated */
    char path[] = "/tmp/test_vnc_pw_XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    uint8_t obf[8];
    vnc_obfuscate_password("panopw!", obf);
    assert(write(fd, obf, 8) == 8);
    close(fd);
    char loaded[64];
    assert(vnc_load_password_file(path, loaded, sizeof(loaded)) == 0);
    assert(strcmp(loaded, "panopw!") == 0);

    /* Password file: plaintext with newline */
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fputs("abcdef\n", fp);
    fclose(fp);
    assert(vnc_load_password_file(path, loaded, sizeof(loaded)) == 0);
    assert(strcmp(loaded, "abcdef") == 0);
    unlink(path);
}

static void test_keymap(void) {
    vnc_kbd_state_t st;
    memset(&st, 0, sizeof(st));
    bool ch = false;
    assert(vnc_evdev_to_keysym(30, &st) == 'a'); /* EV_A */
    assert(vnc_evdev_to_keysym(2, &st) == '1');  /* EV_1 */
    vnc_kbd_state_update(&st, 42, true, &ch);    /* LShift down */
    assert(!ch);
    assert(vnc_evdev_to_keysym(30, &st) == 'A');
    assert(vnc_evdev_to_keysym(2, &st) == '!');
    vnc_kbd_state_update(&st, 42, false, &ch);
    uint8_t leds = vnc_kbd_state_update(&st, 58, true, &ch); /* CapsLock */
    assert(ch && leds == 0x02u);
    assert(vnc_evdev_to_keysym(30, &st) == 'A');
    assert(vnc_evdev_to_keysym(2, &st) == '1');  /* CapsLock does not shift digits */
    leds = vnc_kbd_state_update(&st, 69, true, &ch); /* NumLock */
    assert(ch && leds == 0x03u);
    assert(vnc_evdev_to_keysym(79, &st) == 0xFFB1u); /* KP_1 */
    /* XT scancodes */
    assert(vnc_evdev_to_xt_keycode(1) == 0x01u);     /* Esc */
    assert(vnc_evdev_to_xt_keycode(103) == (0x80u | 0x48u)); /* Up */
    assert(vnc_evdev_to_xt_keycode(97) == (0x80u | 0x1Du));  /* RightCtrl */
}

static void test_host_parse(void) {
    char host[64];
    uint16_t port = 0;
    assert(rfb_parse_host_spec("127.0.0.1:2", host, sizeof(host), &port, false) == 0);
    assert(strcmp(host, "127.0.0.1") == 0 && port == 5902);
    port = 0;
    assert(rfb_parse_host_spec("vnc.example::5955", host, sizeof(host), &port, false) == 0);
    assert(strcmp(host, "vnc.example") == 0 && port == 5955);
}

static void test_decoders(void) {
    rfb_client_t c;
    cb_state_t st;
    memset(&st, 0, sizeof(st));
    rfb_init(&c);
    c.on_copyrect = test_copy_cb;
    c.on_cursor = test_cursor_cb;
    c.on_resize = test_resize_cb;
    c.cb_ctx = &st;
    assert(rfb_fb_alloc(&c, 8, 8) == 0);

    /* 1. Raw 2x1 */
    uint8_t raw_msg[] = {
        0x11, 0x22, 0x33, 0x00, /* B=11 G=22 R=33 -> 0x332211 */
        0x44, 0x55, 0x66, 0x00, /* 0x665544 */
    };
    mem_io_t io = { raw_msg, sizeof(raw_msg), 0 };
    c.read_fn = mem_read; c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 0, 0, 2, 1, RFB_ENC_RAW, NULL) == 0);
    assert(c.fb[0] == 0x00332211u && c.fb[1] == 0x00665544u);

    /* 2. CopyRect overlapping right+down */
    uint8_t cr_msg[] = { 0, 0, 0, 0 }; /* src (0,0) -> dst (1,0) */
    io = (mem_io_t){ cr_msg, sizeof(cr_msg), 0 };
    c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 1, 0, 2, 1, RFB_ENC_COPYRECT, NULL) == 0);
    assert(st.got_copy && c.fb[1] == 0x00332211u && c.fb[2] == 0x00665544u);

    /* 3. RRE */
    uint8_t rre_msg[] = {
        0,0,0,1, 0x00,0x00,0xFF,0x00, /* nsub=1, bg=red */
        0x00,0xFF,0x00,0x00, 0,1, 0,1, 0,2, 0,2 /* green at (1,1) 2x2 */
    };
    io = (mem_io_t){ rre_msg, sizeof(rre_msg), 0 };
    c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 0, 2, 4, 4, RFB_ENC_RRE, NULL) == 0);
    assert(c.fb[2 * 8 + 0] == 0x00FF0000u);
    assert(c.fb[3 * 8 + 1] == 0x0000FF00u);

    /* 4. Hextile (bg + 1 coloured subrect) */
    uint8_t hex_msg[] = {
        0x02 | 0x08 | 0x10,          /* bg + subrects + coloured */
        0x10,0x20,0x30,0x00,         /* bg = 0x302010 */
        1,                           /* nsub=1 */
        0xAA,0xBB,0xCC,0x00,         /* sub color = 0xCCBBAA */
        0x11, 0x00                   /* x=1 y=1 w=1 h=1 */
    };
    io = (mem_io_t){ hex_msg, sizeof(hex_msg), 0 };
    c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 4, 0, 4, 4, RFB_ENC_HEXTILE, NULL) == 0);
    assert(c.fb[0 * 8 + 4] == 0x00302010u);
    assert(c.fb[1 * 8 + 5] == 0x00CCBBAAu);

#ifdef HAVE_ZLIB
    /* 5. ZRLE (solid tile) */
    uint8_t zrle_plain[] = { 1, 0x05, 0x06, 0x07 }; /* solid B=5 G=6 R=7 */
    uint8_t zbuf[128];
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    assert(deflateInit(&zs, Z_DEFAULT_COMPRESSION) == Z_OK);
    zs.next_in = zrle_plain; zs.avail_in = sizeof(zrle_plain);
    zs.next_out = zbuf + 4; zs.avail_out = sizeof(zbuf) - 4;
    assert(deflate(&zs, Z_SYNC_FLUSH) == Z_OK);
    uint32_t zlen = (uint32_t)(sizeof(zbuf) - 4 - zs.avail_out);
    deflateEnd(&zs);
    rfb_put_be32(zbuf, zlen);
    io = (mem_io_t){ zbuf, 4 + zlen, 0 };
    c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 0, 0, 4, 4, RFB_ENC_ZRLE, NULL) == 0);
    assert(c.fb[0] == 0x00070605u && c.fb[3 * 8 + 3] == 0x00070605u);

    /* 6. Tight (FillCompression) */
    uint8_t tfill[] = { 0x80, 0x12, 0x34, 0x56 }; /* R=12 G=34 B=56 */
    io = (mem_io_t){ tfill, sizeof(tfill), 0 };
    c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 4, 4, 4, 4, RFB_ENC_TIGHT, NULL) == 0);
    assert(c.fb[4 * 8 + 4] == 0x00123456u);

    /* 7. Tight (PaletteFilter 2-color raw < 12B) */
    uint8_t tpal[] = {
        0x40, 0x01, 0x01,       /* Basic+filter, PaletteFilter, ncol=2 */
        0x00, 0x00, 0xFF,       /* pal[0] = blue */
        0xFF, 0x00, 0x00,       /* pal[1] = red */
        0xA0, 0x40              /* 2 rows, 4px wide: 1010, 0100 */
    };
    io = (mem_io_t){ tpal, sizeof(tpal), 0 };
    c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 0, 0, 4, 2, RFB_ENC_TIGHT, NULL) == 0);
    assert(c.fb[0] == 0x00FF0000u && c.fb[1] == 0x000000FFu);
    assert(c.fb[8 + 0] == 0x000000FFu && c.fb[8 + 1] == 0x00FF0000u);
#endif

    /* 8. RichCursor 2x1 */
    uint8_t cur_msg[] = {
        0x11, 0x22, 0x33, 0x00,
        0x44, 0x55, 0x66, 0x00,
        0x80 /* pixel 0 opaque, pixel 1 transparent */
    };
    io = (mem_io_t){ cur_msg, sizeof(cur_msg), 0 };
    c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 1, 0, 2, 1, RFB_ENC_CURSOR, NULL) == 0);
    assert(st.got_cursor && st.cur_hx == 1 && st.cur_px[0] == 0xFF332211u && st.cur_px[1] == 0u);

    /* 9. ExtendedDesktopSize */
    uint8_t eds_msg[20] = {
        1, 0, 0, 0,
        0, 0, 0, 42, /* id=42 */
        0, 0, 0, 0,
        0, 16, 0, 12, /* 16x12 */
        0, 0, 0, 0
    };
    io = (mem_io_t){ eds_msg, sizeof(eds_msg), 0 };
    c.io_ctx = &io;
    assert(rfb_decode_rect(&c, 0, 0, 16, 12, RFB_ENC_EXT_DESKTOP_SZ, NULL) == 0);
    assert(c.ext_desktop_size && c.fb_w == 16 && c.fb_h == 12);
    assert(c.have_screen && c.primary_screen.id == 42u);
    assert(st.got_resize && st.rz_ext && st.rz_w == 16 && st.rz_h == 12);

    rfb_close(&c);
}

static void test_qemu_audio(void) {
    rfb_client_t c;
    cb_state_t st;
    memset(&st, 0, sizeof(st));
    rfb_init(&c);
    c.on_qemu_audio_ready = test_qa_ready;
    c.on_qemu_audio_ctl = test_qa_ctl;
    c.on_qemu_audio_data = test_qa_data;
    c.cb_ctx = &st;

    assert(rfb_decode_rect(&c, 0, 0, 0, 0, RFB_ENC_QEMU_AUDIO, NULL) == 0);
    assert(c.qemu_audio_supported && st.got_audio_ready);

    uint8_t qa_stream[] = {
        255, 1, 0, 1, /* Begin */
        255, 1, 0, 2, 0, 0, 0, 4, 0x11, 0x22, 0x33, 0x44, /* Data 4B */
        255, 1, 0, 0  /* End */
    };
    mem_io_t io = { qa_stream, sizeof(qa_stream), 0 };
    c.read_fn = mem_read;
    c.io_ctx = &io;
    assert(rfb_process_server_msg(&c) == 0 && st.audio_active && st.audio_ctl_events == 1);
    assert(rfb_process_server_msg(&c) == 0 && st.audio_bytes == 4u &&
           st.audio_sample[0] == 0x11 && st.audio_sample[3] == 0x44);
    assert(rfb_process_server_msg(&c) == 0 && !st.audio_active && st.audio_ctl_events == 2);
    rfb_close(&c);
}

#ifdef HAVE_OPENSSL
static void test_ard_roundtrip(void) {
    /* RFC 3526 / standard 1024-bit safe prime prefix is fine; use a generated 1024-bit prime */
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *p = BN_new();
    BIGNUM *g = BN_new();
    BIGNUM *a = BN_new();
    BIGNUM *A = BN_new();
    BIGNUM *B = BN_new();
    BIGNUM *S = BN_new();
    assert(ctx && p && g && a && A && B && S);
    assert(BN_generate_prime_ex2(p, 1024, 0, NULL, NULL, NULL, ctx) == 1);
    assert(BN_set_word(g, 5) == 1);
    assert(BN_rand_range(a, p) == 1);
    assert(BN_mod_exp(A, g, a, p, ctx) == 1);

    uint8_t prime_b[128], srv_pub[128], cli_pub[128], cipher[128], shared[128];
    assert(BN_bn2binpad(p, prime_b, 128) == 128);
    assert(BN_bn2binpad(A, srv_pub, 128) == 128);

    assert(vnc_ard_compute_response(prime_b, srv_pub, 5, 128,
                                    "alice", "s3cr3t", cipher, cli_pub) == 0);

    assert(BN_bin2bn(cli_pub, 128, B) != NULL);
    assert(BN_mod_exp(S, B, a, p, ctx) == 1);
    assert(BN_bn2binpad(S, shared, 128) == 128);

    uint8_t md5_key[16];
    unsigned int md_len = 0;
    assert(EVP_Digest(shared, 128, md5_key, &md_len, EVP_md5(), NULL) == 1 && md_len == 16);

    uint8_t plain[128];
    int outl1 = 0, outl2 = 0;
    EVP_CIPHER_CTX *dctx = EVP_CIPHER_CTX_new();
    assert(dctx);
    assert(EVP_DecryptInit_ex(dctx, EVP_aes_128_ecb(), NULL, md5_key, NULL) == 1);
    assert(EVP_CIPHER_CTX_set_padding(dctx, 0) == 1);
    assert(EVP_DecryptUpdate(dctx, plain, &outl1, cipher, 128) == 1);
    assert(EVP_DecryptFinal_ex(dctx, plain + outl1, &outl2) == 1);
    assert(outl1 + outl2 == 128);
    assert(strcmp((char *)plain, "alice") == 0);
    assert(strcmp((char *)(plain + 64), "s3cr3t") == 0);

    EVP_CIPHER_CTX_free(dctx);
    BN_free(S); BN_free(B); BN_free(A); BN_free(a); BN_free(g); BN_free(p);
    BN_CTX_free(ctx);
}
#endif

static void test_rfb_auth_probes(void) {
    rfb_client_t c;
    rfb_connect_opts_t opts = {
        .host = "127.0.0.1",
        .port = 5900,
        .shared = true,
        .timeout_ms = 1000,
    };

    /* 1. RFB 3.8 VncAuth with empty password -> RFB_RC_NEED_PASSWORD, no 16B response sent */
    static const uint8_t vnc_probe[] = {
        'R','F','B',' ','0','0','3','.','0','0','8','\n',
        1, RFB_SEC_VNCAUTH
    };
    mem_rw_t rw = { .rx = { vnc_probe, sizeof(vnc_probe), 0 }, .tx_len = 0 };
    rfb_init(&c);
    c.read_fn = mem_rw_read; c.write_fn = mem_rw_write; c.io_ctx = &rw;
    opts.user = NULL; opts.password = "";
    assert(rfb_connect(&c, &opts) == RFB_RC_NEED_PASSWORD);
    assert(c.auth_type == RFB_SEC_VNCAUTH);
    assert(rw.tx_len == 12u); /* only version reply written; sec choice not sent */
    rfb_close(&c);

    /* 2. RFB 3.8 VncAuth with wrong password -> RFB_RC_AUTH_FAILED + clean auth_err */
    const char *reason = "Authentication failure";
    uint8_t vnc_fail[12 + 2 + 16 + 4 + 4 + 22];
    size_t p = 0;
    memcpy(vnc_fail + p, "RFB 003.008\n", 12); p += 12;
    vnc_fail[p++] = 1; vnc_fail[p++] = RFB_SEC_VNCAUTH;
    memset(vnc_fail + p, 0x5Au, 16); p += 16; /* challenge */
    rfb_put_be32(vnc_fail + p, 1u); p += 4;  /* SecurityResult = failed */
    rfb_put_be32(vnc_fail + p, 22u); p += 4; /* reason length */
    memcpy(vnc_fail + p, reason, 22); p += 22;
    rw = (mem_rw_t){ .rx = { vnc_fail, p, 0 }, .tx_len = 0 };
    rfb_init(&c);
    c.read_fn = mem_rw_read; c.write_fn = mem_rw_write; c.io_ctx = &rw;
    opts.password = "wrongpw";
    assert(rfb_connect(&c, &opts) == RFB_RC_AUTH_FAILED);
    assert(strcmp(c.auth_err, "Authentication failure") == 0);
    assert(rw.tx_len == 12u + 1u + 16u);
    rfb_close(&c);

    /* 3. RFB 3.8 Tight (VncAuth only) with empty password -> RFB_RC_NEED_PASSWORD */
    uint8_t tight_probe[12 + 2 + 4 + 4 + 16];
    p = 0;
    memcpy(tight_probe + p, "RFB 003.008\n", 12); p += 12;
    tight_probe[p++] = 1; tight_probe[p++] = RFB_SEC_TIGHT;
    rfb_put_be32(tight_probe + p, 0u); p += 4; /* 0 tunnels */
    rfb_put_be32(tight_probe + p, 1u); p += 4; /* 1 auth cap */
    rfb_put_be32(tight_probe + p, RFB_SEC_VNCAUTH); p += 4;
    memset(tight_probe + p, 0, 12); p += 12;
    rw = (mem_rw_t){ .rx = { tight_probe, p, 0 }, .tx_len = 0 };
    rfb_init(&c);
    c.read_fn = mem_rw_read; c.write_fn = mem_rw_write; c.io_ctx = &rw;
    opts.password = "";
    assert(rfb_connect(&c, &opts) == RFB_RC_NEED_PASSWORD);
    assert(c.auth_type == RFB_SEC_TIGHT);
    rfb_close(&c);

    /* 4. RFB 3.8 VeNCrypt PLAIN with missing creds -> RFB_RC_NEED_USER_PASS */
    uint8_t ve_plain[12 + 2 + 2 + 1 + 1 + 4];
    p = 0;
    memcpy(ve_plain + p, "RFB 003.008\n", 12); p += 12;
    ve_plain[p++] = 1; ve_plain[p++] = RFB_SEC_VENCRYPT;
    ve_plain[p++] = 0; ve_plain[p++] = 2; /* VeNCrypt 0.2 */
    ve_plain[p++] = 0;                    /* ack ok */
    ve_plain[p++] = 1;                    /* 1 subtype */
    rfb_put_be32(ve_plain + p, VENCRYPT_SUB_PLAIN); p += 4;
    rw = (mem_rw_t){ .rx = { ve_plain, p, 0 }, .tx_len = 0 };
    rfb_init(&c);
    c.read_fn = mem_rw_read; c.write_fn = mem_rw_write; c.io_ctx = &rw;
    opts.user = NULL; opts.password = "";
    assert(rfb_connect(&c, &opts) == RFB_RC_NEED_USER_PASS);
    assert(c.vencrypt_sub == VENCRYPT_SUB_PLAIN);
    rfb_close(&c);

#ifdef HAVE_OPENSSL
    /* 5. RFB 3.8 VeNCrypt TLS_VNC with empty password -> RFB_RC_NEED_PASSWORD */
    uint8_t ve_tlsvnc[12 + 2 + 2 + 1 + 1 + 4];
    p = 0;
    memcpy(ve_tlsvnc + p, "RFB 003.008\n", 12); p += 12;
    ve_tlsvnc[p++] = 1; ve_tlsvnc[p++] = RFB_SEC_VENCRYPT;
    ve_tlsvnc[p++] = 0; ve_tlsvnc[p++] = 2;
    ve_tlsvnc[p++] = 0;
    ve_tlsvnc[p++] = 1;
    rfb_put_be32(ve_tlsvnc + p, VENCRYPT_SUB_TLS_VNC); p += 4;
    rw = (mem_rw_t){ .rx = { ve_tlsvnc, p, 0 }, .tx_len = 0 };
    rfb_init(&c);
    c.read_fn = mem_rw_read; c.write_fn = mem_rw_write; c.io_ctx = &rw;
    opts.user = NULL; opts.password = "";
    assert(rfb_connect(&c, &opts) == RFB_RC_NEED_PASSWORD);
    assert(c.vencrypt_sub == VENCRYPT_SUB_TLS_VNC);
    rfb_close(&c);

    /* 6. RFB 3.8 ARD with missing creds -> RFB_RC_NEED_USER_PASS */
    static const uint8_t ard_probe[] = {
        'R','F','B',' ','0','0','3','.','0','0','8','\n',
        1, RFB_SEC_ARD
    };
    rw = (mem_rw_t){ .rx = { ard_probe, sizeof(ard_probe), 0 }, .tx_len = 0 };
    rfb_init(&c);
    c.read_fn = mem_rw_read; c.write_fn = mem_rw_write; c.io_ctx = &rw;
    opts.user = NULL; opts.password = "";
    assert(rfb_connect(&c, &opts) == RFB_RC_NEED_USER_PASS);
    assert(c.auth_type == RFB_SEC_ARD);
    rfb_close(&c);
#endif
}

int main(void) {
    test_des_and_pw();
    test_keymap();
    test_host_parse();
    test_decoders();
    test_qemu_audio();
    test_rfb_auth_probes();
#ifdef HAVE_OPENSSL
    test_ard_roundtrip();
#endif
    puts("test_vnc: PASS");
    return 0;
}
