#include "../src/panospice/spice_usb_chan.h"
#include "../src/panospice/spice_util.h"
#include "../src/panospice/usb_bridge.h"

#ifdef HAVE_OPENSSL
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void test_usb_mode(void) {
    spice_usb_mode_t m = SPICE_USB_MODE_INPUTS;
    assert(spice_parse_usb_mode("all", &m) && m == SPICE_USB_MODE_ALL);
    assert(spice_parse_usb_mode("NON-HID", &m) && m == SPICE_USB_MODE_NON_HID);
    assert(spice_parse_usb_mode("non_hid", &m) && m == SPICE_USB_MODE_NON_HID);
    assert(spice_parse_usb_mode("inputs", &m) && m == SPICE_USB_MODE_INPUTS);
    assert(!spice_parse_usb_mode("bogus", &m));
    assert(!spice_parse_usb_mode(NULL, &m));
    printf("  test_usb_mode: OK\n");
}

static void test_usb_filter(void) {
    spice_usb_filter_t f;
    memset(&f, 0, sizeof(f));
    /* Empty filter allows everything */
    assert(spice_usb_filter_match(&f, 0x046D, 0xC52B));

    /* Deny only */
    assert(spice_usb_filter_add(&f, "046d:*", false) == 0);
    assert(!spice_usb_filter_match(&f, 0x046D, 0xC52B));
    assert(spice_usb_filter_match(&f, 0x0781, 0x5583));

    /* Invalid rules rejected */
    assert(spice_usb_filter_add(&f, "bad", true) < 0);
    assert(spice_usb_filter_add(&f, "12345:0001", true) < 0);
    assert(spice_usb_filter_add(&f, "01:02:03", true) < 0);

    /* Allow + deny (deny wins) */
    memset(&f, 0, sizeof(f));
    assert(spice_usb_filter_add(&f, "0781:*", true) == 0);
    assert(spice_usb_filter_add(&f, "0781:9999", false) == 0);
    assert(spice_usb_filter_add(&f, "*:1234", true) == 0);
    assert(spice_usb_filter_match(&f, 0x0781, 0x5583));
    assert(!spice_usb_filter_match(&f, 0x0781, 0x9999));
    assert(spice_usb_filter_match(&f, 0xDEAD, 0x1234));
    assert(!spice_usb_filter_match(&f, 0xDEAD, 0xBEEF));
    printf("  test_usb_filter: OK\n");
}

static void test_pixels(void) {
    uint8_t src32[8] = { 0x11, 0x22, 0x33, 0xFF, 0xAA, 0xBB, 0xCC, 0x00 };
    uint32_t dst[2] = { 0, 0 };
    spice_pixel_convert_row(dst, src32, 2u, 32 /* xRGB */);
    assert(dst[0] == 0x00332211u);
    assert(dst[1] == 0x00CCBBAAu);
    spice_pixel_convert_row(dst, src32, 2u, 96 /* ARGB */);
    assert(dst[0] == 0x00332211u);
    assert(dst[1] == 0x00CCBBAAu);

    /* 16-bit 565: pure red (0xF800), pure green (0x07E0) */
    uint8_t src565[4] = { 0x00, 0xF8, 0xE0, 0x07 };
    spice_pixel_convert_row(dst, src565, 2u, 80 /* 16_565 */);
    assert(dst[0] == 0x00FF0000u);
    assert(dst[1] == 0x0000FF00u);

    /* 16-bit 555: pure blue (0x001F), white (0x7FFF) */
    uint8_t src555[4] = { 0x1F, 0x00, 0xFF, 0x7F };
    spice_pixel_convert_row(dst, src555, 2u, 16 /* 16_555 */);
    assert(dst[0] == 0x000000FFu);
    assert(dst[1] == 0x00FFFFFFu);

    /* Positive and negative stride row pointers */
    uint8_t buf[3 * 16];
    assert(spice_surface_row_ptr(buf, 16, 3, 0) == buf);
    assert(spice_surface_row_ptr(buf, 16, 3, 2) == buf + 32);
    assert(spice_surface_row_ptr(buf, -16, 3, 0) == buf + 32);
    assert(spice_surface_row_ptr(buf, -16, 3, 2) == buf);
    assert(spice_surface_row_ptr(buf, 16, 3, 3) == NULL);
    printf("  test_pixels: OK\n");
}

static void test_vol_and_buttons(void) {
    bool muted = false;
    uint16_t vfull[2] = { 65535u, 65535u };
    assert(spice_vol_to_pct(vfull, 2u, false, &muted) == 100u && !muted);
    uint16_t vhalf[2] = { 32768u, 32768u };
    assert(spice_vol_to_pct(vhalf, 2u, false, &muted) == 50u && !muted);
    assert(spice_vol_to_pct(vfull, 2u, true, &muted) == 0u && muted);
    uint16_t vzero[1] = { 0u };
    assert(spice_vol_to_pct(vzero, 1u, false, &muted) == 0u && muted);

    int btn = 0, mask = 0;
    assert(spice_button_from_evdev(1u, &btn, &mask) && btn == 1 && mask == (1 << 0));
    assert(spice_button_from_evdev(2u, &btn, &mask) && btn == 2 && mask == (1 << 1));
    assert(spice_button_from_evdev(3u, &btn, &mask) && btn == 3 && mask == (1 << 2));
    assert(spice_button_from_evdev(8u, &btn, &mask) && btn == 6 && mask == (1 << 5));
    assert(spice_button_from_evdev(9u, &btn, &mask) && btn == 7 && mask == (1 << 6));
    assert(!spice_button_from_evdev(42u, &btn, &mask));
    printf("  test_vol_and_buttons: OK\n");
}

static void test_usb_chan_codecs(void) {
    uint8_t link[64];
    size_t n = spice_usb_chan_pack_link(link, sizeof(link), 0x12345678u, 2u);
    assert(n == 38u);
    assert(link[0] == 'R' && link[1] == 'E' && link[2] == 'D' && link[3] == 'Q');
    assert(link[16] == 0x78u && link[17] == 0x56u && link[18] == 0x34u && link[19] == 0x12u);
    assert(link[20] == SPICE_CHAN_TYPE_USBREDIR);
    assert(link[21] == 2u);

    /* Reply parser */
    uint8_t reply[182];
    memset(reply, 0, sizeof(reply));
    reply[4] = 0x30u; reply[5] = 0x81u;
    reply[166] = 1u; /* num_common_caps */
    reply[174] = 178u; /* caps_offset */
    reply[178] = 0x0Bu; /* AUTH_SELECTION | AUTH_SPICE | MINI_HEADER */
    uint32_t err = 99u, scaps = 0u;
    uint8_t pub[SPICE_PUBKEY_LEN];
    assert(spice_usb_chan_parse_reply(reply, sizeof(reply), &err, pub, &scaps) == 0);
    assert(err == 0u && pub[0] == 0x30u && pub[1] == 0x81u && scaps == 0x0Bu);

    /* Mini header pack & parse */
    uint8_t mini[32];
    const uint8_t payload[5] = { 1, 2, 3, 4, 5 };
    size_t mn = spice_usb_chan_pack_mini(mini, sizeof(mini), SPICE_MSGC_VMC_DATA, payload, 5u);
    assert(mn == 11u);
    uint16_t mt = 0u;
    uint32_t ms = 0u;
    assert(spice_usb_chan_parse_mini_hdr(mini, &mt, &ms) == 0);
    assert(mt == SPICE_MSGC_VMC_DATA && ms == 5u);
    assert(memcmp(mini + 6, payload, 5u) == 0);

#ifdef HAVE_OPENSSL
    /* Generate a 1024-bit RSA keypair and round-trip encrypt/decrypt a SPICE ticket */
    EVP_PKEY *kp = EVP_RSA_gen(1024);
    assert(kp != NULL);
    unsigned char der[SPICE_PUBKEY_LEN];
    unsigned char *dp = der;
    int dlen = i2d_PUBKEY(kp, &dp);
    assert(dlen == (int)SPICE_PUBKEY_LEN);
    uint8_t ticket[SPICE_TICKET_LEN];
    assert(spice_usb_chan_encrypt_ticket(der, "secret!", ticket) == 0);

    EVP_PKEY_CTX *dctx = EVP_PKEY_CTX_new(kp, NULL);
    assert(dctx != NULL);
    unsigned char plain[128];
    size_t plen = sizeof(plain);
    assert(EVP_PKEY_decrypt_init(dctx) > 0);
    assert(EVP_PKEY_CTX_set_rsa_padding(dctx, RSA_PKCS1_OAEP_PADDING) > 0);
    assert(EVP_PKEY_CTX_set_rsa_oaep_md(dctx, EVP_sha1()) > 0);
    assert(EVP_PKEY_CTX_set_rsa_mgf1_md(dctx, EVP_sha1()) > 0);
    assert(EVP_PKEY_decrypt(dctx, plain, &plen, ticket, sizeof(ticket)) > 0);
    assert(plen == 8u && memcmp(plain, "secret!", 8u) == 0);
    EVP_PKEY_CTX_free(dctx);
    EVP_PKEY_free(kp);
#endif
    printf("  test_usb_chan_codecs: OK\n");
}

#ifdef HAVE_USBREDIR
typedef struct {
    spice_usb_chan_t guest_chan;
    const uint8_t   *in_ptr;
    size_t           in_len;
    size_t           in_off;
    bool             guest_got_hello;
    bool             guest_got_cfg_err;
    bool             guest_got_ctrl_rsp;
} mock_guest_t;

static int mg_read(void *priv, uint8_t *d, int n) {
    mock_guest_t *g = (mock_guest_t *)priv;
    if (!g->in_ptr || g->in_off >= g->in_len || n <= 0) return 0;
    size_t avail = g->in_len - g->in_off;
    size_t take = ((size_t)n < avail) ? (size_t)n : avail;
    memcpy(d, g->in_ptr + g->in_off, take);
    g->in_off += take;
    return (int)take;
}
static int mg_write(void *priv, uint8_t *d, int n) {
    mock_guest_t *g = (mock_guest_t *)priv;
    return (spice_usb_chan_send_data(&g->guest_chan, d, (size_t)n) == 0) ? n : -1;
}
static void g_log_cb(void *priv, int level, const char *msg) {
    (void)priv;
    if (level <= usbredirparser_error) {
        fprintf(stderr, "  [guest err] %s\n", msg);
    }
}
static void g_hello(void *priv, struct usb_redir_hello_header *h) {
    (void)h;
    ((mock_guest_t *)priv)->guest_got_hello = true;
}
static void g_cfg_st(void *priv, uint64_t id, struct usb_redir_configuration_status_header *st) {
    (void)id; (void)st;
    ((mock_guest_t *)priv)->guest_got_cfg_err = true;
}
static void g_ctrl(void *priv, uint64_t id, struct usb_redir_control_packet_header *h,
                   uint8_t *data, int len) {
    (void)id; (void)h; (void)data; (void)len;
    ((mock_guest_t *)priv)->guest_got_ctrl_rsp = true;
}
typedef struct {
    mock_guest_t          *mg;
    struct usbredirparser *gp;
} guest_pump_t;

static void on_guest_vmc_pump(const uint8_t *data, size_t len, void *ctx) {
    guest_pump_t *p = (guest_pump_t *)ctx;
    p->mg->in_ptr = data;
    p->mg->in_len = len;
    p->mg->in_off = 0u;
    while (p->mg->in_off < p->mg->in_len) {
        if (usbredirparser_do_read(p->gp) == usbredirparser_read_io_error) break;
    }
    p->mg->in_ptr = NULL;
    p->mg->in_len = 0u;
    p->mg->in_off = 0u;
}

static void test_usbredir_loopback(void) {
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    usb_bridge_t bridge;
    usb_bridge_init(&bridge, NULL, SPICE_USB_MODE_ALL, NULL, false);
    bridge.slots[0].chan.fd = sv[0];
    bridge.slots[0].chan.rx_cap = 65536u;
    bridge.slots[0].chan.rx_buf = (uint8_t *)calloc(1u, 65536u);
    bridge.slots[0].chan.connected = true;
    bridge.slots[0].open = true;
    bridge.slot_count = 1u;

    mock_guest_t mg;
    memset(&mg, 0, sizeof(mg));
    spice_usb_chan_init(&mg.guest_chan);
    mg.guest_chan.fd = sv[1];
    mg.guest_chan.rx_cap = 65536u;
    mg.guest_chan.rx_buf = (uint8_t *)calloc(1u, 65536u);
    mg.guest_chan.connected = true;

    struct usbredirparser *hp = usbredirparser_create();
    struct usbredirparser *gp = usbredirparser_create();
    assert(hp && gp);

    usb_bridge_attach_mock_parser(&bridge.slots[0], hp, 1u);
    gp->priv = &mg;
    gp->log_func = g_log_cb;
    gp->read_func = mg_read;
    gp->write_func = mg_write;
    gp->hello_func = g_hello;
    gp->configuration_status_func = g_cfg_st;
    gp->control_packet_func = g_ctrl;

    uint32_t caps[USB_REDIR_CAPS_SIZE];
    memset(caps, 0, sizeof(caps));
    usbredirparser_caps_set_cap(caps, usb_redir_cap_connect_device_version);
    usbredirparser_caps_set_cap(caps, usb_redir_cap_64bits_ids);

    usbredirparser_init(hp, "host", caps, USB_REDIR_CAPS_SIZE, usbredirparser_fl_usb_host);
    usbredirparser_init(gp, "guest", caps, USB_REDIR_CAPS_SIZE, 0);

    guest_pump_t pump = { .mg = &mg, .gp = gp };

    /* Pump hello both ways over real SPICE mini-header VMC framing */
    (void)usbredirparser_do_write(hp);
    (void)usbredirparser_do_write(gp);
    assert(spice_usb_chan_poll_read(&mg.guest_chan, on_guest_vmc_pump, &pump) >= 0);
    usb_bridge_poll(&bridge);
    assert(mg.guest_got_hello);

    /* Send get_configuration + control_packet from guest -> host bridge -> guest */
    usbredirparser_send_get_configuration(gp, 1u);
    struct usb_redir_control_packet_header ch = { .endpoint = 0x80, .requesttype = 0x80, .request = 0x06, .length = 8 };
    usbredirparser_send_control_packet(gp, 2u, &ch, NULL, 0);
    (void)usbredirparser_do_write(gp);
    usb_bridge_poll(&bridge);
    assert(spice_usb_chan_poll_read(&mg.guest_chan, on_guest_vmc_pump, &pump) >= 0);
    assert(mg.guest_got_cfg_err);
    assert(mg.guest_got_ctrl_rsp);

    usb_bridge_close(&bridge);
    usbredirparser_destroy(gp);
    spice_usb_chan_close(&mg.guest_chan);
    printf("  test_usbredir_loopback: OK\n");
}
#endif

int main(void) {
    printf("test_spice:\n");
    test_usb_mode();
    test_usb_filter();
    test_pixels();
    test_vol_and_buttons();
    test_usb_chan_codecs();
#ifdef HAVE_USBREDIR
    test_usbredir_loopback();
#endif
    printf("test_spice: ALL PASSED\n");
    return 0;
}
