/*
 * pano_drv.c — Xorg loadable video DDX driver for stock Pano Logic G1 clients.
 *
 * Targets Xorg 21.1.x (ABI_VIDEODRV_VERSION 25.2) with HW_SKIP_CONSOLE so it
 * can run headless without root/VT access under the Xpano launcher.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <xorg-server.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "xf86.h"
#include "xf86_OSproc.h"
#include "xf86Opt.h"
#include "xf86Cursor.h"
#include "xf86str.h"
#include "mipointer.h"
#include "micmap.h"
#include "fb.h"
#include "damage.h"
#include "dixstruct.h"
#include "cursorstr.h"
#include "regionstr.h"
#include "os.h"

#include "tnp/audio.h"
#include "tnp/audio_ipc.h"
#include "tnp/input_ipc.h"
#include "tnp/protocol.h"
#include "tnp/session.h"
#include "tnp/usb.h"
#include "tnp/video.h"

#define PANO_NAME          "pano"
#define PANO_DRIVER_NAME   "pano"
#define PANO_VERSION_MAJOR 0
#define PANO_VERSION_MINOR 1
#define PANO_VERSION_PATCH 0

#define PANO_DEFAULT_W     1024u
#define PANO_DEFAULT_H     768u
#define PANO_DEFAULT_FPS   60

typedef enum {
    OPTION_PANO_IP,
    OPTION_PANO_PORT,
    OPTION_GEOMETRY,
    OPTION_HW_CURSOR,
    OPTION_FRAME_RATE,
    OPTION_NO_HARDWARE,
    OPTION_USB_INPUT,
    OPTION_KBD_SOCKET,
    OPTION_PTR_SOCKET,
    OPTION_AUDIO,
    OPTION_AUDIO_RATE,
    OPTION_AUDIO_SOCKET,
} PanoOpts;

static const OptionInfoRec PanoOptions[] = {
    { OPTION_PANO_IP,      "PanoIP",      OPTV_STRING,  { 0 }, FALSE },
    { OPTION_PANO_PORT,    "PanoPort",    OPTV_INTEGER, { 0 }, FALSE },
    { OPTION_GEOMETRY,     "Geometry",    OPTV_STRING,  { 0 }, FALSE },
    { OPTION_HW_CURSOR,    "HwCursor",    OPTV_BOOLEAN, { 0 }, FALSE },
    { OPTION_FRAME_RATE,   "FrameRate",   OPTV_INTEGER, { 0 }, FALSE },
    { OPTION_NO_HARDWARE,  "NoHardware",  OPTV_BOOLEAN, { 0 }, FALSE },
    { OPTION_USB_INPUT,    "UsbInput",    OPTV_BOOLEAN, { 0 }, FALSE },
    { OPTION_KBD_SOCKET,   "KbdSocket",   OPTV_STRING,  { 0 }, FALSE },
    { OPTION_PTR_SOCKET,   "PtrSocket",   OPTV_STRING,  { 0 }, FALSE },
    { OPTION_AUDIO,        "Audio",       OPTV_BOOLEAN, { 0 }, FALSE },
    { OPTION_AUDIO_RATE,   "AudioRate",   OPTV_INTEGER, { 0 }, FALSE },
    { OPTION_AUDIO_SOCKET, "AudioSocket", OPTV_STRING,  { 0 }, FALSE },
    { -1,                  NULL,          OPTV_NONE,    { 0 }, FALSE },
};

typedef struct {
    OptionInfoPtr                options;
    tnp_session_t                session;
    tnp_video_timing_t           timing;
    uint32_t                     board_id;
    uint32_t                     fpga_rev;
    char                         ip[64];
    uint16_t                     port;
    Bool                         no_hardware;
    Bool                         hw_cursor;
    Bool                         session_open;
    Bool                         full_damage_pending;
    int                          flush_ms;

    uint32_t                    *fb;
    uint32_t                     fb_w;
    uint32_t                     fb_h;

    DamagePtr                    damage;
    Bool                         damage_registered;
    OsTimerPtr                   flush_timer;
    CreateScreenResourcesProcPtr create_screen_resources;
    CloseScreenProcPtr           close_screen;

    xf86CursorInfoPtr            cursor_info;
    Bool                         cursor_visible;
    int                          cursor_x;
    int                          cursor_y;
    Bool                         cursor_pos_dirty;
    Bool                         cursor_is_2color;
    uint8_t                      cursor_bits[256]; /* 32x32 source (128B) + mask (128B) */
    uint32_t                     cursor_bg;
    uint32_t                     cursor_fg;

    pthread_mutex_t              tnp_lock;
    Bool                         tnp_lock_init;
    pthread_mutex_t              cursor_lock;
    Bool                         cursor_lock_init;
    Bool                         irq_exit_pending;

    Bool                         usb_input;
    Bool                         usb_active;
    tnp_usb_t                    usb;
    OsTimerPtr                   usb_timer;
    int                          ipc_fd;
    struct sockaddr_un           kbd_addr;
    struct sockaddr_un           ptr_addr;
    Bool                         have_kbd_addr;
    Bool                         have_ptr_addr;

    Bool                         audio_enable;
    Bool                         audio_active;
    uint32_t                     audio_rate;
    char                         audio_sock_path[108];
    tnp_audio_t                  audio;
    int                          audio_listen_fd;
    int                          audio_client_fd;
    OsTimerPtr                   audio_timer;
    int8_t                       audio_tx_ring[32768];
    size_t                       audio_tx_head;
    size_t                       audio_tx_tail;
    size_t                       audio_tx_count;
    Bool                         audio_want_tx;
    Bool                         audio_want_rx;
} PanoRec, *PanoPtr;

#define PANO_PTR(p) ((PanoPtr)((p)->driverPrivate))

static Bool PanoProbe(DriverPtr drv, int flags);
static Bool PanoPreInit(ScrnInfoPtr pScrn, int flags);
static Bool PanoScreenInit(ScreenPtr pScreen, int argc, char **argv);
static Bool PanoCloseScreen(ScreenPtr pScreen);
static Bool PanoSwitchMode(ScrnInfoPtr pScrn, DisplayModePtr mode);
static void PanoAdjustFrame(ScrnInfoPtr pScrn, int x, int y);
static Bool PanoEnterVT(ScrnInfoPtr pScrn);
static void PanoLeaveVT(ScrnInfoPtr pScrn);
static void PanoFreeScreen(ScrnInfoPtr pScrn);
static ModeStatus PanoValidMode(ScrnInfoPtr pScrn, DisplayModePtr mode, Bool verbose, int flags);
static Bool PanoDriverFunc(ScrnInfoPtr pScrn, xorgDriverFuncOp op, pointer ptr);
static const OptionInfoRec *PanoAvailableOptions(int chipid, int busid);
static void PanoIdentify(int flags);

_X_EXPORT DriverRec PANO = {
    PANO_VERSION_MAJOR,
    (char *)PANO_DRIVER_NAME,
    PanoIdentify,
    PanoProbe,
    PanoAvailableOptions,
    NULL,
    0,
    PanoDriverFunc,
    NULL,
    NULL,
    NULL,
};

static XF86ModuleVersionInfo PanoVersRec = {
    PANO_DRIVER_NAME,
    MODULEVENDORSTRING,
    MODINFOSTRING1,
    MODINFOSTRING2,
    XORG_VERSION_CURRENT,
    PANO_VERSION_MAJOR,
    PANO_VERSION_MINOR,
    PANO_VERSION_PATCH,
    ABI_CLASS_VIDEODRV,
    ABI_VIDEODRV_VERSION,
    MOD_CLASS_VIDEODRV,
    { 0, 0, 0, 0 },
};

static pointer
PanoSetup(pointer module, pointer opts, int *errmaj, int *errmin)
{
    static Bool setupDone = FALSE;

    (void)opts;
    (void)errmin;
    if (!setupDone) {
        setupDone = TRUE;
        xf86AddDriver(&PANO, module, HaveDriverFuncs);
        return (pointer)1;
    }
    if (errmaj) {
        *errmaj = LDR_ONCEONLY;
    }
    return NULL;
}

_X_EXPORT XF86ModuleData panoModuleData = {
    &PanoVersRec,
    PanoSetup,
    NULL,
};

static void
PanoIdentify(int flags)
{
    (void)flags;
    xf86Msg(X_INFO, "pano: Xorg video driver for stock Pano Logic G1 clients\n");
}

static const OptionInfoRec *
PanoAvailableOptions(int chipid, int busid)
{
    (void)chipid;
    (void)busid;
    return PanoOptions;
}

static Bool
PanoDriverFunc(ScrnInfoPtr pScrn, xorgDriverFuncOp op, pointer ptr)
{
    (void)pScrn;
    switch (op) {
    case GET_REQUIRED_HW_INTERFACES:
        *(CARD32 *)ptr = HW_SKIP_CONSOLE;
        return TRUE;
#ifdef SUPPORTS_SERVER_FDS
    case SUPPORTS_SERVER_FDS:
        return FALSE;
#endif
    default:
        return FALSE;
    }
}

static Bool
PanoProbe(DriverPtr drv, int flags)
{
    GDevPtr *devSections = NULL;
    int numDevSections;
    Bool foundScreen = FALSE;

    if (flags & PROBE_DETECT) {
        return FALSE;
    }

    numDevSections = xf86MatchDevice(PANO_DRIVER_NAME, &devSections);
    if (numDevSections <= 0) {
        return FALSE;
    }

    for (int i = 0; i < numDevSections; i++) {
        int entity = xf86ClaimFbSlot(drv, 0, devSections[i], TRUE);
        ScrnInfoPtr pScrn = xf86ConfigFbEntity(NULL, 0, entity, NULL, NULL, NULL, NULL);
        if (pScrn) {
            foundScreen = TRUE;
            pScrn->driverVersion = PANO_VERSION_MAJOR;
            pScrn->driverName    = (char *)PANO_DRIVER_NAME;
            pScrn->name          = (char *)PANO_NAME;
            pScrn->Probe         = PanoProbe;
            pScrn->PreInit       = PanoPreInit;
            pScrn->ScreenInit    = PanoScreenInit;
            pScrn->SwitchMode    = PanoSwitchMode;
            pScrn->AdjustFrame   = PanoAdjustFrame;
            pScrn->EnterVT       = PanoEnterVT;
            pScrn->LeaveVT       = PanoLeaveVT;
            pScrn->FreeScreen    = PanoFreeScreen;
            pScrn->ValidMode     = PanoValidMode;
        }
    }

    free(devSections);
    return foundScreen;
}

static Bool
PanoParseGeometry(const char *s, uint16_t *w_out, uint16_t *h_out)
{
    if (!s || !w_out || !h_out) {
        return FALSE;
    }
    unsigned w = 0, h = 0;
    char trailing = '\0';
    if (sscanf(s, "%ux%u%c", &w, &h, &trailing) != 2) {
        return FALSE;
    }
    if (w < 640u || w > 1920u || h < 480u || h > 1080u) {
        return FALSE;
    }
    *w_out = (uint16_t)w;
    *h_out = (uint16_t)h;
    return TRUE;
}

static DisplayModePtr
PanoBuildMode(const tnp_video_timing_t *t)
{
    DisplayModePtr m = calloc(1, sizeof(*m));
    if (!m) {
        return NULL;
    }
    char name[32];
    snprintf(name, sizeof(name), "%ux%u", (unsigned)t->hactive, (unsigned)t->vactive);
    m->name       = strdup(name);
    m->type       = M_T_DRIVER | M_T_PREFERRED;
    m->status     = MODE_OK;
    m->Clock      = (int)t->pixclk_khz;
    m->HDisplay   = (int)t->hactive;
    m->HSyncStart = (int)(t->hactive + t->hfp);
    m->HSyncEnd   = (int)(t->hactive + t->hfp + t->hsync);
    m->HTotal     = (int)(t->hactive + t->hblank);
    m->VDisplay   = (int)t->vactive;
    m->VSyncStart = (int)(t->vactive + t->vfp);
    m->VSyncEnd   = (int)(t->vactive + t->vfp + t->vsync);
    m->VTotal     = (int)(t->vactive + t->vblank);
    m->Flags      = (t->hsync_pos ? V_PHSYNC : V_NHSYNC) |
                    (t->vsync_pos ? V_PVSYNC : V_NVSYNC);
    m->VRefresh   = (float)((double)t->pixclk_khz * 1000.0 /
                            ((double)m->HTotal * (double)m->VTotal));
    m->HSync      = (float)((double)t->pixclk_khz / (double)m->HTotal);
    m->prev       = m;
    m->next       = m;
    return m;
}

static void
PanoFreeRec(ScrnInfoPtr pScrn)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano) {
        return;
    }
    if (pPano->session_open) {
        if (pPano->tnp_lock_init) {
            pthread_mutex_lock(&pPano->tnp_lock);
        }
        tnp_session_close(&pPano->session);
        pPano->session_open = FALSE;
        if (pPano->tnp_lock_init) {
            pthread_mutex_unlock(&pPano->tnp_lock);
        }
    }
    if (pPano->cursor_lock_init) {
        pthread_mutex_destroy(&pPano->cursor_lock);
        pPano->cursor_lock_init = FALSE;
    }
    if (pPano->tnp_lock_init) {
        pthread_mutex_destroy(&pPano->tnp_lock);
        pPano->tnp_lock_init = FALSE;
    }
    free(pPano->options);
    free(pPano->fb);
    free(pPano);
    pScrn->driverPrivate = NULL;
}

static void
PanoFlushPendingCursorLocked(PanoPtr pPano)
{
    if (!pPano) {
        return;
    }
    pthread_mutex_lock(&pPano->cursor_lock);
    Bool dirty = pPano->cursor_pos_dirty;
    Bool visible = pPano->cursor_visible;
    int cx = pPano->cursor_x;
    int cy = pPano->cursor_y;
    pPano->cursor_pos_dirty = FALSE;
    pthread_mutex_unlock(&pPano->cursor_lock);

    if (dirty && visible && pPano->session_open) {
        (void)tnp_cursor_move(&pPano->session, cx, cy, 0, 0, 500);
    }
}

static void
PanoOnIrq(uint32_t mask, void *ctx)
{
    ScrnInfoPtr pScrn = (ScrnInfoPtr)ctx;
    PanoPtr pPano = PANO_PTR(pScrn);
    if (pPano && (mask & TNP_IRQ_BUTTON)) {
        pPano->irq_exit_pending = TRUE;
    }
}

static void
PanoTnpNotifyFd(int fd, int ready, void *data)
{
    ScrnInfoPtr pScrn = (ScrnInfoPtr)data;
    PanoPtr pPano = PANO_PTR(pScrn);
    (void)fd;
    (void)ready;
    if (!pPano || !pPano->session_open) {
        return;
    }
    pthread_mutex_lock(&pPano->tnp_lock);
    int rc = pPano->session_open ? tnp_session_poll(&pPano->session, 0) : 0;
    Bool irq_exit = pPano->irq_exit_pending;
    pthread_mutex_unlock(&pPano->tnp_lock);
    if (irq_exit) {
        xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                   "Pano button press IRQ received; exiting\n");
        GiveUp(0);
    } else if (rc < 0) {
        xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                   "TNP session closed or reset by peer; exiting\n");
        GiveUp(0);
    }
}

static Bool
PanoPreInit(ScrnInfoPtr pScrn, int flags)
{
    if (flags & PROBE_DETECT) {
        return FALSE;
    }
    if (pScrn->numEntities != 1) {
        return FALSE;
    }

    PanoPtr pPano = calloc(1, sizeof(*pPano));
    if (!pPano) {
        return FALSE;
    }
    pScrn->driverPrivate = pPano;
    if (pthread_mutex_init(&pPano->tnp_lock, NULL) != 0) {
        free(pPano);
        pScrn->driverPrivate = NULL;
        return FALSE;
    }
    pPano->tnp_lock_init = TRUE;
    if (pthread_mutex_init(&pPano->cursor_lock, NULL) != 0) {
        pthread_mutex_destroy(&pPano->tnp_lock);
        pPano->tnp_lock_init = FALSE;
        free(pPano);
        pScrn->driverPrivate = NULL;
        return FALSE;
    }
    pPano->cursor_lock_init = TRUE;
    pPano->hw_cursor = TRUE;
    pPano->usb_input = TRUE;
    pPano->ipc_fd = -1;
    pPano->audio_enable = TRUE;
    pPano->audio_rate = TNP_AUDIO_DEFAULT_RATE;
    pPano->audio_listen_fd = -1;
    pPano->audio_client_fd = -1;
    pPano->port = TNP_STREAM_PORT;
    pPano->flush_ms = 16;
    tnp_session_init(&pPano->session);

    pScrn->monitor = pScrn->confScreen->monitor;
    pScrn->progClock = TRUE;
    pScrn->rgbBits = 8;

    rgb zeros = { 0, 0, 0 };
    if (!xf86SetDepthBpp(pScrn, 24, 32, 32, Support32bppFb)) {
        PanoFreeRec(pScrn);
        return FALSE;
    }
    if (pScrn->depth != 24 || pScrn->bitsPerPixel != 32) {
        xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                   "Unsupported depth/bpp %d/%d (expected 24/32)\n",
                   pScrn->depth, pScrn->bitsPerPixel);
        PanoFreeRec(pScrn);
        return FALSE;
    }
    xf86PrintDepthBpp(pScrn);

    if (!xf86SetWeight(pScrn, zeros, zeros)) {
        PanoFreeRec(pScrn);
        return FALSE;
    }
    if (!xf86SetDefaultVisual(pScrn, -1)) {
        PanoFreeRec(pScrn);
        return FALSE;
    }
    Gamma gzeros = { 0.0, 0.0, 0.0 };
    if (!xf86SetGamma(pScrn, gzeros)) {
        PanoFreeRec(pScrn);
        return FALSE;
    }

    xf86CollectOptions(pScrn, NULL);
    pPano->options = malloc(sizeof(PanoOptions));
    if (!pPano->options) {
        PanoFreeRec(pScrn);
        return FALSE;
    }
    memcpy(pPano->options, PanoOptions, sizeof(PanoOptions));
    xf86ProcessOptions(pScrn->scrnIndex, pScrn->options, pPano->options);

    const char *ip_opt = xf86GetOptValString(pPano->options, OPTION_PANO_IP);
    if (!ip_opt || !*ip_opt) {
        ip_opt = getenv("PANO_IP");
    }
    if (ip_opt && *ip_opt) {
        snprintf(pPano->ip, sizeof(pPano->ip), "%s", ip_opt);
    }

    int port_val = 0;
    if (xf86GetOptValInteger(pPano->options, OPTION_PANO_PORT, &port_val) &&
        port_val > 0 && port_val <= 65535) {
        pPano->port = (uint16_t)port_val;
    } else {
        const char *env_port = getenv("PANO_TNP_PORT");
        if (env_port && *env_port) {
            int p = atoi(env_port);
            if (p > 0 && p <= 65535) {
                pPano->port = (uint16_t)p;
            }
        }
    }

    Bool opt_bool = FALSE;
    if (xf86GetOptValBool(pPano->options, OPTION_HW_CURSOR, &opt_bool)) {
        pPano->hw_cursor = opt_bool;
    }
    if (xf86GetOptValBool(pPano->options, OPTION_NO_HARDWARE, &opt_bool)) {
        pPano->no_hardware = opt_bool;
    }
    if (xf86GetOptValBool(pPano->options, OPTION_USB_INPUT, &opt_bool)) {
        pPano->usb_input = opt_bool;
    }
    const char *kbd_sock = xf86GetOptValString(pPano->options, OPTION_KBD_SOCKET);
    if (kbd_sock && *kbd_sock && strlen(kbd_sock) < sizeof(pPano->kbd_addr.sun_path)) {
        memset(&pPano->kbd_addr, 0, sizeof(pPano->kbd_addr));
        pPano->kbd_addr.sun_family = AF_UNIX;
        snprintf(pPano->kbd_addr.sun_path, sizeof(pPano->kbd_addr.sun_path), "%s", kbd_sock);
        pPano->have_kbd_addr = TRUE;
    }
    const char *ptr_sock = xf86GetOptValString(pPano->options, OPTION_PTR_SOCKET);
    if (ptr_sock && *ptr_sock && strlen(ptr_sock) < sizeof(pPano->ptr_addr.sun_path)) {
        memset(&pPano->ptr_addr, 0, sizeof(pPano->ptr_addr));
        pPano->ptr_addr.sun_family = AF_UNIX;
        snprintf(pPano->ptr_addr.sun_path, sizeof(pPano->ptr_addr.sun_path), "%s", ptr_sock);
        pPano->have_ptr_addr = TRUE;
    }
    if (xf86GetOptValBool(pPano->options, OPTION_AUDIO, &opt_bool)) {
        pPano->audio_enable = opt_bool;
    }
    int arate = 0;
    if (xf86GetOptValInteger(pPano->options, OPTION_AUDIO_RATE, &arate) && arate > 0) {
        pPano->audio_rate = (uint32_t)arate;
    }
    const char *aud_sock = xf86GetOptValString(pPano->options, OPTION_AUDIO_SOCKET);
    if (aud_sock && *aud_sock && strlen(aud_sock) < sizeof(pPano->audio_sock_path)) {
        snprintf(pPano->audio_sock_path, sizeof(pPano->audio_sock_path), "%s", aud_sock);
    }

    int fps = PANO_DEFAULT_FPS;
    if (xf86GetOptValInteger(pPano->options, OPTION_FRAME_RATE, &fps) && fps >= 5 && fps <= 120) {
        pPano->flush_ms = 1000 / fps;
        if (pPano->flush_ms < 4) {
            pPano->flush_ms = 4;
        }
    }

    if (!pPano->no_hardware) {
        if (!pPano->ip[0]) {
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                       "Missing PanoIP option / PANO_IP environment variable\n");
            PanoFreeRec(pScrn);
            return FALSE;
        }
        xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                   "Connecting to Pano client at %s:%u\n",
                   pPano->ip, (unsigned)pPano->port);
        if (tnp_session_connect(&pPano->session, pPano->ip, pPano->port, 3000) < 0) {
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                       "Failed to connect TNP session to %s:%u (%s)\n",
                       pPano->ip, (unsigned)pPano->port, strerror(errno));
            PanoFreeRec(pScrn);
            return FALSE;
        }
        pPano->session_open = TRUE;

        (void)tnp_session_cfg_write(&pPano->session, TNP_CFG_WATCHDOG, 0u, 1000);
        if (tnp_session_cfg_read(&pPano->session, TNP_CFG_BOARD_ID, &pPano->board_id, 1000) < 0 ||
            tnp_session_cfg_read(&pPano->session, TNP_CFG_FPGA_REV, &pPano->fpga_rev, 1000) < 0) {
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR, "Failed to read Pano identity registers\n");
            PanoFreeRec(pScrn);
            return FALSE;
        }

        xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                   "Connected: %s (board_id=0x%08x, fpga=%s rev=%u.%u)\n",
                   tnp_board_name(pPano->board_id),
                   (unsigned)pPano->board_id,
                   tnp_board_fpga(pPano->board_id),
                   (unsigned)((pPano->fpga_rev >> 16) & 0xFFFFu),
                   (unsigned)(pPano->fpga_rev & 0xFFFFu));

        if (pPano->board_id != TNP_BOARD_G1 && !tnp_board_is_g2(pPano->board_id)) {
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                       "Unsupported board_id 0x%08x (Xpano supports stock G1 0x%08x and G2 family only)\n",
                       (unsigned)pPano->board_id, (unsigned)TNP_BOARD_G1);
            PanoFreeRec(pScrn);
            return FALSE;
        }
        if (tnp_board_is_g2(pPano->board_id)) {
            pPano->hw_cursor = FALSE;
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "G2 detected: using software cursor (EP5 HW cursor register TBD) and skipping G1 ISP1760 USB\n");
        }
    } else {
        xf86DrvMsg(pScrn->scrnIndex, X_INFO, "Running in NoHardware offline mode\n");
    }

    const char *geom_opt = xf86GetOptValString(pPano->options, OPTION_GEOMETRY);
    Bool have_timing = FALSE;
    if (geom_opt && *geom_opt) {
        uint16_t gw = 0, gh = 0;
        if (!PanoParseGeometry(geom_opt, &gw, &gh) ||
            !tnp_video_preset_timing(gw, gh, &pPano->timing)) {
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                       "Invalid Geometry '%s' (supported 640x480..1920x1080, width mult of 8)\n",
                       geom_opt);
            PanoFreeRec(pScrn);
            return FALSE;
        }
        have_timing = TRUE;
        xf86DrvMsg(pScrn->scrnIndex, X_CONFIG,
                   "Using Geometry override %ux%u (%.1f MHz)\n",
                   (unsigned)gw, (unsigned)gh, (double)pPano->timing.pixclk_khz / 1000.0);
    } else if (!pPano->no_hardware) {
        uint8_t edid[128];
        if (tnp_edid_read(&pPano->session, edid, 2000) == 0 &&
            tnp_edid_validate(edid) &&
            tnp_edid_parse_preferred(edid, &pPano->timing)) {
            const tnp_video_timing_t *t = &pPano->timing;
            if (t->hactive >= 640u && t->hactive <= 1920u &&
                t->vactive >= 480u && t->vactive <= 1080u &&
                t->pixclk_khz >= 25000u && t->pixclk_khz <= 165000u) {
                have_timing = TRUE;
                xf86DrvMsg(pScrn->scrnIndex, X_PROBED,
                           "Using EDID preferred mode %ux%u (%.2f MHz)\n",
                           (unsigned)t->hactive, (unsigned)t->vactive,
                           (double)t->pixclk_khz / 1000.0);
            } else {
                xf86DrvMsg(pScrn->scrnIndex, X_WARNING,
                           "EDID mode %ux%u (%.2f MHz) out of G1 limits; falling back to %ux%u\n",
                           (unsigned)t->hactive, (unsigned)t->vactive,
                           (double)t->pixclk_khz / 1000.0, PANO_DEFAULT_W, PANO_DEFAULT_H);
            }
        } else {
            xf86DrvMsg(pScrn->scrnIndex, X_WARNING,
                       "Failed to read/parse EDID; falling back to %ux%u\n",
                       PANO_DEFAULT_W, PANO_DEFAULT_H);
        }
    }

    if (!have_timing) {
        tnp_video_preset_timing(PANO_DEFAULT_W, PANO_DEFAULT_H, &pPano->timing);
    }

    pPano->fb_w = pPano->timing.hactive;
    pPano->fb_h = pPano->timing.vactive;

    DisplayModePtr mode = PanoBuildMode(&pPano->timing);
    if (!mode) {
        PanoFreeRec(pScrn);
        return FALSE;
    }

    pScrn->virtualX = (int)pPano->fb_w;
    pScrn->virtualY = (int)pPano->fb_h;
    pScrn->displayWidth = (int)pPano->fb_w;
    pScrn->modes = mode;
    pScrn->currentMode = mode;
    pScrn->modePool = NULL;

    xf86SetDpi(pScrn, 96, 96);
    xf86PrintModes(pScrn);

    if (!xf86LoadSubModule(pScrn, "fb")) {
        xf86DrvMsg(pScrn->scrnIndex, X_WARNING,
                   "xf86LoadSubModule(fb) failed; continuing with built-in fb symbols\n");
    }

    return TRUE;
}

static void
PanoFlushRegion(ScrnInfoPtr pScrn, RegionPtr reg)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano || !pPano->session_open || !pPano->fb || !reg) {
        return;
    }
    int nboxes = RegionNumRects(reg);
    BoxPtr boxes = RegionRects(reg);
    for (int i = 0; i < nboxes; i++) {
        int x1 = boxes[i].x1;
        int y1 = boxes[i].y1;
        int x2 = boxes[i].x2;
        int y2 = boxes[i].y2;
        if (x1 < 0) x1 = 0;
        if (y1 < 0) y1 = 0;
        if (x2 > (int)pPano->fb_w) x2 = (int)pPano->fb_w;
        if (y2 > (int)pPano->fb_h) y2 = (int)pPano->fb_h;
        if (x2 <= x1 || y2 <= y1) {
            continue;
        }
        pthread_mutex_lock(&pPano->tnp_lock);
        int rc = pPano->session_open
                     ? tnp_vdc_send_rect_xrgb32(&pPano->session, pPano->fb, pPano->fb_w,
                                                (uint16_t)pPano->fb_w, (uint16_t)pPano->fb_h,
                                                (uint16_t)x1, (uint16_t)y1,
                                                (uint16_t)(x2 - x1), (uint16_t)(y2 - y1),
                                                2000)
                     : 0;
        int saved_errno = errno;
        if (rc >= 0 && pPano->session_open) {
            PanoFlushPendingCursorLocked(pPano);
        }
        Bool irq_exit = pPano->irq_exit_pending;
        pthread_mutex_unlock(&pPano->tnp_lock);

        if (rc < 0) {
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
                       "VDC rect flush failed (%d,%d %dx%d): %s; exiting\n",
                       x1, y1, x2 - x1, y2 - y1, strerror(saved_errno));
            GiveUp(0);
            return;
        }
        if (irq_exit) {
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "Pano button press IRQ received; exiting\n");
            GiveUp(0);
            return;
        }
    }
}

static CARD32
PanoFlushTimer(OsTimerPtr timer, CARD32 now, pointer arg)
{
    ScrnInfoPtr pScrn = (ScrnInfoPtr)arg;
    PanoPtr pPano = PANO_PTR(pScrn);
    (void)timer;
    (void)now;

    if (!pPano) {
        return 0;
    }

    if (pPano->full_damage_pending) {
        pPano->full_damage_pending = FALSE;
        BoxRec full = { 0, 0, (short)pPano->fb_w, (short)pPano->fb_h };
        RegionRec rgn;
        RegionInit(&rgn, &full, 1);
        PanoFlushRegion(pScrn, &rgn);
        RegionUninit(&rgn);
    }

    if (pPano->damage) {
        RegionPtr reg = DamageRegion(pPano->damage);
        if (reg && RegionNotEmpty(reg)) {
            PanoFlushRegion(pScrn, reg);
            DamageEmpty(pPano->damage);
        }
    }
    return 0; /* one-shot until next damage report */
}

static void
PanoDamageReport(DamagePtr pDamage, RegionPtr pRegion, void *closure)
{
    ScrnInfoPtr pScrn = (ScrnInfoPtr)closure;
    PanoPtr pPano = PANO_PTR(pScrn);
    (void)pDamage;
    (void)pRegion;

    if (!pPano || !pPano->session_open) {
        return;
    }
    pPano->flush_timer = TimerSet(pPano->flush_timer, 0,
                                  (CARD32)pPano->flush_ms,
                                  PanoFlushTimer, pScrn);
}

static Bool
PanoCreateScreenResources(ScreenPtr pScreen)
{
    ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
    PanoPtr pPano = PANO_PTR(pScrn);
    Bool ret;

    pScreen->CreateScreenResources = pPano->create_screen_resources;
    ret = pScreen->CreateScreenResources(pScreen);
    pScreen->CreateScreenResources = PanoCreateScreenResources;

    if (!ret) {
        return FALSE;
    }

    PixmapPtr root = pScreen->GetScreenPixmap(pScreen);
    if (root && !pPano->damage) {
        pPano->damage = DamageCreate(PanoDamageReport, NULL,
                                     DamageReportNonEmpty, TRUE,
                                     pScreen, pScrn);
        if (pPano->damage) {
            DamageRegister(&root->drawable, pPano->damage);
            pPano->damage_registered = TRUE;
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "Damage tracking registered on %dx%d root pixmap\n",
                       root->drawable.width, root->drawable.height);
        }
    }

    if (pPano->session_open) {
        pPano->full_damage_pending = TRUE;
        pPano->flush_timer = TimerSet(pPano->flush_timer, 0,
                                      (CARD32)pPano->flush_ms,
                                      PanoFlushTimer, pScrn);
    }

    return TRUE;
}

/* --- Hardware Cursor (G1 EP5 + mem[0x3021]) --- */

static Bool
PanoUseHWCursor(ScreenPtr pScreen, CursorPtr pCurs)
{
    (void)pScreen;
    return pCurs && pCurs->bits && pCurs->bits->width <= 32 && pCurs->bits->height <= 32;
}

static Bool
PanoUseHWCursorARGB(ScreenPtr pScreen, CursorPtr pCurs)
{
    (void)pScreen;
    return pCurs && pCurs->bits && pCurs->bits->argb &&
           pCurs->bits->width <= 32 && pCurs->bits->height <= 32;
}

static void
PanoPush2ColorCursor(ScrnInfoPtr pScrn)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano || !pPano->session_open) {
        return;
    }
    uint32_t argb[32 * 32];
    const uint8_t *src = pPano->cursor_bits;
    const uint8_t *msk = pPano->cursor_bits + 128;

    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            int byte_idx = y * 4 + (x >> 3);
            uint8_t bit = (uint8_t)(1u << (x & 7));
            if (msk[byte_idx] & bit) {
                uint32_t col = (src[byte_idx] & bit) ? pPano->cursor_fg : pPano->cursor_bg;
                argb[y * 32 + x] = 0xFF000000u | (col & 0x00FFFFFFu);
            } else {
                argb[y * 32 + x] = 0x00000000u;
            }
        }
    }
    pthread_mutex_lock(&pPano->tnp_lock);
    int rc = pPano->session_open
                 ? tnp_cursor_set_argb32(&pPano->session, argb, 32u, 32u, 0, 0, 1000)
                 : 0;
    pthread_mutex_unlock(&pPano->tnp_lock);
    if (rc < 0) {
        xf86DrvMsg(pScrn->scrnIndex, X_WARNING, "Failed to upload 2-color HW cursor\n");
    }
}

static void
PanoLoadCursorImage(ScrnInfoPtr pScrn, unsigned char *bits)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano || !bits) {
        return;
    }
    memcpy(pPano->cursor_bits, bits, sizeof(pPano->cursor_bits));
    pPano->cursor_is_2color = TRUE;
    PanoPush2ColorCursor(pScrn);
}

static void
PanoSetCursorColors(ScrnInfoPtr pScrn, int bg, int fg)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano) {
        return;
    }
    pPano->cursor_bg = (uint32_t)bg & 0x00FFFFFFu;
    pPano->cursor_fg = (uint32_t)fg & 0x00FFFFFFu;
    if (pPano->cursor_is_2color) {
        PanoPush2ColorCursor(pScrn);
    }
}

static void
PanoLoadCursorARGB(ScrnInfoPtr pScrn, CursorPtr pCurs)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano || !pCurs || !pCurs->bits || !pCurs->bits->argb) {
        return;
    }
    pPano->cursor_is_2color = FALSE;
    if (!pPano->session_open) {
        return;
    }
    uint16_t cw = (uint16_t)(pCurs->bits->width > 32 ? 32 : pCurs->bits->width);
    uint16_t ch = (uint16_t)(pCurs->bits->height > 32 ? 32 : pCurs->bits->height);
    pthread_mutex_lock(&pPano->tnp_lock);
    int rc = pPano->session_open
                 ? tnp_cursor_set_argb32(&pPano->session, pCurs->bits->argb, cw, ch,
                                         pCurs->bits->xhot, pCurs->bits->yhot, 1000)
                 : 0;
    pthread_mutex_unlock(&pPano->tnp_lock);
    if (rc < 0) {
        xf86DrvMsg(pScrn->scrnIndex, X_WARNING, "Failed to upload ARGB HW cursor\n");
    }
}

static void
PanoSetCursorPosition(ScrnInfoPtr pScrn, int x, int y)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano) {
        return;
    }
    pthread_mutex_lock(&pPano->cursor_lock);
    pPano->cursor_x = x;
    pPano->cursor_y = y;
    pPano->cursor_pos_dirty = TRUE;
    pthread_mutex_unlock(&pPano->cursor_lock);

    /* xf86HWCurs already subtracted HotX/HotY before calling SetCursorPosition.
     * Use trylock so InputThread never blocks behind Main Thread TNP I/O. */
    if (pthread_mutex_trylock(&pPano->tnp_lock) == 0) {
        PanoFlushPendingCursorLocked(pPano);
        pthread_mutex_unlock(&pPano->tnp_lock);
    }
}

static void
PanoHideCursor(ScrnInfoPtr pScrn)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano) {
        return;
    }
    pthread_mutex_lock(&pPano->cursor_lock);
    pPano->cursor_visible = FALSE;
    pPano->cursor_pos_dirty = FALSE;
    pthread_mutex_unlock(&pPano->cursor_lock);

    pthread_mutex_lock(&pPano->tnp_lock);
    if (pPano->session_open) {
        (void)tnp_cursor_hide(&pPano->session, 500);
    }
    pthread_mutex_unlock(&pPano->tnp_lock);
}

static void
PanoShowCursor(ScrnInfoPtr pScrn)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    if (!pPano) {
        return;
    }
    pthread_mutex_lock(&pPano->cursor_lock);
    pPano->cursor_visible = TRUE;
    pPano->cursor_pos_dirty = FALSE;
    int cx = pPano->cursor_x;
    int cy = pPano->cursor_y;
    pthread_mutex_unlock(&pPano->cursor_lock);

    pthread_mutex_lock(&pPano->tnp_lock);
    if (pPano->session_open) {
        (void)tnp_cursor_move(&pPano->session, cx, cy, 0, 0, 500);
    }
    pthread_mutex_unlock(&pPano->tnp_lock);
}

#define PANO_USB_BATCH_MAX 32

typedef struct {
    pano_input_ev_t evs[PANO_USB_BATCH_MAX];
    size_t          count;
} PanoUsbBatch;

static void
PanoOnUsbEvent(const pano_input_ev_t *ev, void *ctx)
{
    PanoUsbBatch *batch = (PanoUsbBatch *)ctx;
    if (!batch || !ev || batch->count >= PANO_USB_BATCH_MAX) {
        return;
    }
    batch->evs[batch->count++] = *ev;
}

static void
PanoLogUsbSlots(ScrnInfoPtr pScrn)
{
    PanoPtr pPano = PANO_PTR(pScrn);
    for (size_t h = 0; h < TNP_USB_MAX_HUBS; h++) {
        if (pPano->usb.hubs[h].active) {
            const tnp_usb_hub_t *hb = &pPano->usb.hubs[h];
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "USB hub[%u]: VID:PID=%04x:%04x addr=%u parent=%u:%u ports=%u present_mask=0x%x\n",
                       (unsigned)h,
                       (unsigned)hb->vid, (unsigned)hb->pid,
                       (unsigned)hb->dev_addr,
                       (unsigned)hb->parent_hub_idx, (unsigned)hb->parent_port,
                       (unsigned)hb->nports, (unsigned)hb->port_present_mask);
        }
    }
    int nslots = 0;
    for (size_t i = 0; i < TNP_USB_MAX_SLOTS; i++) {
        if (pPano->usb.slots[i].active) {
            const tnp_usb_hid_slot_t *sl = &pPano->usb.slots[i];
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "USB HID slot %u: %s VID:PID=%04x:%04x hub=%u port=%u tt=%u:%u addr=%u ep=%u mps=%u speed=%u\n",
                       (unsigned)i,
                       (sl->kind == TNP_HID_KBD) ? "Keyboard" : "Mouse",
                       (unsigned)sl->vid, (unsigned)sl->pid,
                       (unsigned)sl->hub_idx, (unsigned)sl->hub_port,
                       (unsigned)sl->tt_hub_addr, (unsigned)sl->tt_port,
                       (unsigned)sl->dev_addr,
                       (unsigned)sl->ep_num, (unsigned)sl->max_packet,
                       (unsigned)sl->speed);
            nslots++;
        }
    }
    if (nslots == 0) {
        xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                   "USB HID: no boot keyboard/mouse attached yet (hotplug scan active, present_mask=0x%x)\n",
                   (unsigned)pPano->usb.port_present_mask);
    }
}

static void
PanoAudioTxPush(PanoPtr pPano, const int8_t *samples, size_t n)
{
    size_t cap = sizeof(pPano->audio_tx_ring);
    for (size_t i = 0; i < n; i++) {
        if (pPano->audio_tx_count >= cap) {
            pPano->audio_tx_tail = (pPano->audio_tx_tail + 1u) % cap;
            pPano->audio_tx_count--;
        }
        pPano->audio_tx_ring[pPano->audio_tx_head] = samples[i];
        pPano->audio_tx_head = (pPano->audio_tx_head + 1u) % cap;
        pPano->audio_tx_count++;
    }
}

static size_t
PanoAudioTxPop(PanoPtr pPano, int8_t *out, size_t max_n)
{
    size_t cap = sizeof(pPano->audio_tx_ring);
    size_t n = (pPano->audio_tx_count < max_n) ? pPano->audio_tx_count : max_n;
    for (size_t i = 0; i < n; i++) {
        out[i] = pPano->audio_tx_ring[pPano->audio_tx_tail];
        pPano->audio_tx_tail = (pPano->audio_tx_tail + 1u) % cap;
        pPano->audio_tx_count--;
    }
    return n;
}

static void
PanoAudioCloseClient(PanoPtr pPano)
{
    if (pPano->audio_client_fd >= 0) {
        RemoveNotifyFd(pPano->audio_client_fd);
        close(pPano->audio_client_fd);
        pPano->audio_client_fd = -1;
    }
    pPano->audio_want_tx = FALSE;
    pPano->audio_want_rx = FALSE;
    pPano->audio_tx_head = 0u;
    pPano->audio_tx_tail = 0u;
    pPano->audio_tx_count = 0u;
    if (pPano->audio_active && pPano->session_open) {
        pthread_mutex_lock(&pPano->tnp_lock);
        if (pPano->session_open) {
            (void)tnp_audio_set_stream(&pPano->audio, false, false, 500);
        }
        pthread_mutex_unlock(&pPano->tnp_lock);
    }
}

static void
PanoAudioClientFd(int fd, int ready, void *data)
{
    ScrnInfoPtr pScrn = (ScrnInfoPtr)data;
    PanoPtr pPano = PANO_PTR(pScrn);
    (void)ready;
    if (!pPano || fd != pPano->audio_client_fd) {
        return;
    }

    uint8_t buf[sizeof(pano_audio_msg_hdr_t) + PANO_AUDIO_IPC_MAX_PAYLOAD];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                break;
            }
            PanoAudioCloseClient(pPano);
            break;
        }
        if (n == 0) {
            PanoAudioCloseClient(pPano);
            break;
        }
        if ((size_t)n < sizeof(pano_audio_msg_hdr_t)) {
            continue;
        }
        pano_audio_msg_hdr_t hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        if (!pano_audio_hdr_valid(&hdr, (size_t)n)) {
            continue;
        }
        const uint8_t *pay = buf + sizeof(hdr);

        switch (hdr.type) {
        case PANO_AUD_MSG_PLAYBACK: {
            unsigned ch = hdr.arg0 ? (unsigned)hdr.arg0 : 2u;
            size_t frame_bytes = ch * sizeof(int16_t);
            if (frame_bytes == 0u || hdr.payload_len < frame_bytes) {
                break;
            }
            size_t nframes = hdr.payload_len / frame_bytes;
            if (nframes > 2048u) {
                nframes = 2048u;
            }
            int16_t pcm[4096];
            int8_t s8[2048];
            memcpy(pcm, pay, nframes * frame_bytes);
            size_t ns = tnp_audio_s16_to_s8(pcm, nframes, ch, s8, &pPano->audio.tx_err_state);
            PanoAudioTxPush(pPano, s8, ns);
            break;
        }
        case PANO_AUD_MSG_STREAM_CTL: {
            Bool tx = (hdr.arg0 != 0u);
            Bool rx = (hdr.arg1 != 0u);
            pPano->audio_want_tx = tx;
            pPano->audio_want_rx = rx;
            if (!tx) {
                pPano->audio_tx_head = 0u;
                pPano->audio_tx_tail = 0u;
                pPano->audio_tx_count = 0u;
            }
            if (pPano->audio_active && pPano->session_open) {
                unsigned long tx_pkts = 0ul, rx_pkts = 0ul;
                pthread_mutex_lock(&pPano->tnp_lock);
                if (pPano->session_open) {
                    (void)tnp_audio_set_stream(&pPano->audio, tx, rx, 500);
                    tx_pkts = (unsigned long)pPano->audio.tx_packets;
                    rx_pkts = (unsigned long)pPano->audio.rx_packets;
                }
                pthread_mutex_unlock(&pPano->tnp_lock);
                xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                           "Audio stream: tx=%d rx=%d (tx_pkts=%lu rx_pkts=%lu)\n",
                           tx ? 1 : 0, rx ? 1 : 0, tx_pkts, rx_pkts);
            }
            break;
        }
        case PANO_AUD_MSG_VOL_CTL: {
            uint8_t dir = hdr.arg0;
            uint8_t pct = (hdr.arg1 > 100u) ? 100u : hdr.arg1;
            bool muted = (hdr.flags != 0u);
            if (pPano->audio_active && pPano->session_open) {
                pthread_mutex_lock(&pPano->tnp_lock);
                if (pPano->session_open) {
                    if (dir == 0u) {
                        (void)tnp_audio_set_playback_vol(&pPano->audio, pct, muted, 500);
                    } else {
                        (void)tnp_audio_set_capture_vol(&pPano->audio, pct, muted, 500);
                    }
                }
                pthread_mutex_unlock(&pPano->tnp_lock);
            }
            break;
        }
        default:
            break;
        }
    }
}

static void
PanoAudioListenFd(int fd, int ready, void *data)
{
    ScrnInfoPtr pScrn = (ScrnInfoPtr)data;
    PanoPtr pPano = PANO_PTR(pScrn);
    (void)ready;
    if (!pPano || fd != pPano->audio_listen_fd) {
        return;
    }

    int cfd = accept(fd, NULL, NULL);
    if (cfd < 0) {
        return;
    }
    int fl = fcntl(cfd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
    }

    if (pPano->audio_client_fd >= 0) {
        PanoAudioCloseClient(pPano);
    }
    pPano->audio_client_fd = cfd;
    SetNotifyFd(cfd, PanoAudioClientFd, X_NOTIFY_READ, pScrn);

    pano_audio_hello_t hello = {
        .sample_rate = pPano->audio_rate,
        .tx_channels = 2u,
        .rx_channels = 1u,
        .reserved = 0u,
    };
    uint8_t msg[sizeof(pano_audio_msg_hdr_t) + sizeof(hello)];
    size_t mlen = pano_audio_pack_msg(msg, sizeof(msg), PANO_AUD_MSG_HELLO,
                                      0u, 0u, 0u, &hello, (uint32_t)sizeof(hello));
    if (mlen > 0u) {
        (void)send(cfd, msg, mlen, MSG_DONTWAIT | MSG_NOSIGNAL);
    }
}

static CARD32
PanoAudioTimer(OsTimerPtr timer, CARD32 now, pointer arg)
{
    ScrnInfoPtr pScrn = (ScrnInfoPtr)arg;
    PanoPtr pPano = PANO_PTR(pScrn);
    (void)timer;
    (void)now;
    if (!pPano || !pPano->audio_active || !pPano->session_open) {
        return 0;
    }

    int16_t rx_buf[2048];
    size_t rx_n = 0u;
    Bool irq_exit = FALSE;

    pthread_mutex_lock(&pPano->tnp_lock);
    if (pPano->session_open) {
        if (pPano->audio.tx_enabled) {
            (void)tnp_audio_poll_status(&pPano->audio, NULL, NULL, NULL, 200);
            while (pPano->audio_tx_count > 0u &&
                   pPano->audio.fifo_est_bytes < (int32_t)TNP_AUDIO_TX_TARGET_BYTES) {
                int32_t room = (int32_t)TNP_AUDIO_TX_TARGET_BYTES - pPano->audio.fifo_est_bytes;
                if (room > (int32_t)TNP_AUDIO_MAX_TX_PKT) {
                    room = (int32_t)TNP_AUDIO_MAX_TX_PKT;
                }
                int8_t pkt[TNP_AUDIO_MAX_TX_PKT];
                size_t got = PanoAudioTxPop(pPano, pkt, (size_t)room);
                if (got == 0u) {
                    break;
                }
                if (tnp_audio_send_s8(&pPano->audio, pkt, got, 250) < 0) {
                    break;
                }
            }
        }
        if (pPano->audio.rx_enabled) {
            for (int poll_i = 0; poll_i < 16; poll_i++) {
                if (tnp_session_poll(&pPano->session, 0) <= 0) {
                    break;
                }
            }
            rx_n = tnp_audio_pop_rx(&pPano->audio, rx_buf, 2048u);
        }
        irq_exit = pPano->irq_exit_pending;
    }
    pthread_mutex_unlock(&pPano->tnp_lock);

    if (rx_n > 0u && pPano->audio_client_fd >= 0) {
        size_t off = 0u;
        while (off < rx_n) {
            size_t chunk = rx_n - off;
            if (chunk > 1024u) {
                chunk = 1024u;
            }
            uint8_t msg[sizeof(pano_audio_msg_hdr_t) + 2048u];
            size_t mlen = pano_audio_pack_msg(msg, sizeof(msg), PANO_AUD_MSG_CAPTURE,
                                              1u, 0u, 0u, rx_buf + off,
                                              (uint32_t)(chunk * sizeof(int16_t)));
            if (mlen > 0u) {
                (void)send(pPano->audio_client_fd, msg, mlen, MSG_DONTWAIT | MSG_NOSIGNAL);
            }
            off += chunk;
        }
    }

    if (irq_exit) {
        xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                   "Pano button press IRQ received; exiting\n");
        GiveUp(0);
        return 0;
    }
    return 10; /* repeat every 10 ms */
}

static CARD32
PanoUsbPollTimer(OsTimerPtr timer, CARD32 now, pointer arg)
{
    ScrnInfoPtr pScrn = (ScrnInfoPtr)arg;
    PanoPtr pPano = PANO_PTR(pScrn);
    (void)timer;
    (void)now;
    if (!pPano || !pPano->usb_active || !pPano->session_open) {
        return 0;
    }
    PanoUsbBatch batch;
    batch.count = 0;

    pthread_mutex_lock(&pPano->tnp_lock);
    uint32_t prev_seq = pPano->usb.topology_seq;
    if (pPano->session_open) {
        (void)tnp_usb_poll_hid(&pPano->usb, PanoOnUsbEvent, &batch, 250);
        PanoFlushPendingCursorLocked(pPano);
    }
    uint32_t new_seq = pPano->usb.topology_seq;
    Bool irq_exit = pPano->irq_exit_pending;
    pthread_mutex_unlock(&pPano->tnp_lock);

    if (pPano->ipc_fd >= 0) {
        for (size_t i = 0; i < batch.count; i++) {
            const pano_input_ev_t *ev = &batch.evs[i];
            const struct sockaddr_un *dst = NULL;
            if (ev->type == PANO_EV_KEY && pPano->have_kbd_addr) {
                dst = &pPano->kbd_addr;
            } else if (ev->type != PANO_EV_KEY && pPano->have_ptr_addr) {
                dst = &pPano->ptr_addr;
            }
            if (dst) {
                (void)sendto(pPano->ipc_fd, ev, sizeof(*ev), MSG_DONTWAIT,
                             (const struct sockaddr *)dst, sizeof(*dst));
            }
        }
    }
    if (new_seq != prev_seq) {
        xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                   "USB topology changed: seq=%u -> %u\n",
                   (unsigned)prev_seq, (unsigned)new_seq);
        PanoLogUsbSlots(pScrn);
    }
    if (irq_exit) {
        xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                   "Pano button press IRQ received; exiting\n");
        GiveUp(0);
        return 0;
    }
    return 4; /* repeat every 4 ms */
}

static Bool
PanoScreenInit(ScreenPtr pScreen, int argc, char **argv)
{
    ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
    PanoPtr pPano = PANO_PTR(pScrn);

    (void)argc;
    (void)argv;

    pPano->fb = calloc((size_t)pPano->fb_w * (size_t)pPano->fb_h, sizeof(uint32_t));
    if (!pPano->fb) {
        xf86DrvMsg(pScrn->scrnIndex, X_ERROR, "Failed to allocate %ux%u framebuffer\n",
                   (unsigned)pPano->fb_w, (unsigned)pPano->fb_h);
        return FALSE;
    }

    miClearVisualTypes();
    if (!miSetVisualTypes(pScrn->depth, miGetDefaultVisualMask(pScrn->depth),
                          pScrn->rgbBits, pScrn->defaultVisual)) {
        return FALSE;
    }
    if (!miSetPixmapDepths()) {
        return FALSE;
    }

    if (!fbScreenInit(pScreen, pPano->fb,
                      (int)pPano->fb_w, (int)pPano->fb_h,
                      96, 96, (int)pPano->fb_w, pScrn->bitsPerPixel)) {
        xf86DrvMsg(pScrn->scrnIndex, X_ERROR, "fbScreenInit failed\n");
        return FALSE;
    }

    if (pScrn->bitsPerPixel > 8) {
        VisualPtr visual = pScreen->visuals + pScreen->numVisuals;
        while (--visual >= pScreen->visuals) {
            if ((visual->class | DynamicClass) == DirectColor) {
                visual->offsetRed   = pScrn->offset.red;
                visual->offsetGreen = pScrn->offset.green;
                visual->offsetBlue  = pScrn->offset.blue;
                visual->redMask     = pScrn->mask.red;
                visual->greenMask   = pScrn->mask.green;
                visual->blueMask    = pScrn->mask.blue;
            }
        }
    }

    if (!fbPictureInit(pScreen, NULL, 0)) {
        xf86DrvMsg(pScrn->scrnIndex, X_WARNING, "fbPictureInit failed\n");
    }

    xf86SetBlackWhitePixels(pScreen);
    xf86SetBackingStore(pScreen);
    pScrn->silkenMouse = FALSE;
    miDCInitialize(pScreen, xf86GetPointerScreenFuncs());

    pScrn->vtSema = TRUE;

    if (pPano->session_open) {
        if (tnp_board_is_g2(pPano->board_id) && tnp_video_clamp_timing(&pPano->timing)) {
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "Clamped video timing to %ux%u (%.1f MHz) for G2 CH7301C\n",
                       (unsigned)pPano->timing.hactive, (unsigned)pPano->timing.vactive,
                       (double)pPano->timing.pixclk_khz / 1000.0);
            pPano->fb_w = pPano->timing.hactive;
            pPano->fb_h = pPano->timing.vactive;
        }
        xf86DrvMsg(pScrn->scrnIndex, X_INFO, "Initializing %s memory and video timing...\n",
                   tnp_board_name(pPano->board_id));
        if (tnp_ddr_init(&pPano->session, 3000) < 0) {
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR, "tnp_ddr_init failed: %s\n", strerror(errno));
            return FALSE;
        }
        if (tnp_video_init(&pPano->session, &pPano->timing, 3000) < 0) {
            xf86DrvMsg(pScrn->scrnIndex, X_ERROR, "tnp_video_init failed: %s\n", strerror(errno));
            return FALSE;
        }
        (void)tnp_led_set_blue(&pPano->session, TNP_LED_STATE_CONNECTED, 1000);

        uint8_t clear_cmd[12];
        int clen = tnp_vdc_fill_rect(clear_cmd, sizeof(clear_cmd),
                                     0, 0, (uint16_t)pPano->fb_w, (uint16_t)pPano->fb_h,
                                     0, 0, 0);
        if (clen > 0) {
            (void)tnp_session_ep_send(&pPano->session, TNP_EP_VIDEO,
                                      clear_cmd, (size_t)clen, 2000);
        }
        if (pPano->hw_cursor) {
            (void)tnp_cursor_hide(&pPano->session, 1000);
        }

        tnp_session_set_irq_cb(&pPano->session, PanoOnIrq, pScrn);
        SetNotifyFd(tnp_session_fd(&pPano->session), PanoTnpNotifyFd, X_NOTIFY_READ, pScrn);

        if (pPano->board_id == TNP_BOARD_G1 &&
            pPano->usb_input && (pPano->have_kbd_addr || pPano->have_ptr_addr)) {
            int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
            if (fd >= 0) {
                int fl = fcntl(fd, F_GETFL, 0);
                if (fl >= 0) {
                    (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
                }
                pPano->ipc_fd = fd;
            }
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "Initializing G1 ISP1760 USB host controller (EP4)...\n");
            if (tnp_usb_init_g1(&pPano->usb, &pPano->session, 1500) == 0) {
                pPano->usb_active = TRUE;
                xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                           "USB ISP1760 ready: CHIP_ID=0x%08x PORTSC1=0x%08x\n",
                           (unsigned)pPano->usb.chip_id, (unsigned)pPano->usb.portsc1);
                if (pPano->usb.hub_found) {
                    xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                               "USB root hub enumerated: VID:PID=%04x:%04x ports=%u present_mask=0x%x\n",
                               (unsigned)pPano->usb.hub_vid,
                               (unsigned)pPano->usb.hub_pid,
                               (unsigned)pPano->usb.hub_nports,
                               (unsigned)pPano->usb.port_present_mask);
                }
                PanoLogUsbSlots(pScrn);
                pPano->usb_timer = TimerSet(pPano->usb_timer, 0, 4, PanoUsbPollTimer, pScrn);
            } else {
                xf86DrvMsg(pScrn->scrnIndex, X_WARNING,
                           "USB ISP1760 init failed (%s); continuing video-only\n",
                           strerror(errno));
            }
        } else if (tnp_board_is_g2(pPano->board_id) && pPano->usb_input) {
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "G2 USB HID (EP7) not yet implemented; continuing without USB input\n");
        }

        if (pPano->audio_enable && pPano->audio_sock_path[0]) {
            xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                       "Initializing %s WM8750BL audio (EP3, %u Hz)...\n",
                       tnp_board_name(pPano->board_id), (unsigned)pPano->audio_rate);
            pthread_mutex_lock(&pPano->tnp_lock);
            int arc = tnp_audio_init(&pPano->audio, &pPano->session,
                                     pPano->audio_rate, 1500);
            int aerr = errno;
            pthread_mutex_unlock(&pPano->tnp_lock);
            if (arc == 0) {
                int lfd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
                if (lfd >= 0) {
                    struct sockaddr_un addr;
                    memset(&addr, 0, sizeof(addr));
                    addr.sun_family = AF_UNIX;
                    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", pPano->audio_sock_path);
                    unlink(pPano->audio_sock_path);
                    if (bind(lfd, (const struct sockaddr *)&addr, sizeof(addr)) == 0 &&
                        listen(lfd, 2) == 0) {
                        int fl = fcntl(lfd, F_GETFL, 0);
                        if (fl >= 0) {
                            (void)fcntl(lfd, F_SETFL, fl | O_NONBLOCK);
                        }
                        pPano->audio_listen_fd = lfd;
                        pPano->audio_active = TRUE;
                        SetNotifyFd(lfd, PanoAudioListenFd, X_NOTIFY_READ, pScrn);
                        pPano->audio_timer = TimerSet(NULL, 0, 10, PanoAudioTimer, pScrn);
                        xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                                   "Audio IPC listening on %s (%u Hz S8 mono EP3)\n",
                                   pPano->audio_sock_path, (unsigned)pPano->audio_rate);
                    } else {
                        xf86DrvMsg(pScrn->scrnIndex, X_WARNING,
                                   "Audio IPC bind/listen %s failed (%s); disabling audio\n",
                                   pPano->audio_sock_path, strerror(errno));
                        close(lfd);
                        pthread_mutex_lock(&pPano->tnp_lock);
                        tnp_audio_shutdown(&pPano->audio);
                        pthread_mutex_unlock(&pPano->tnp_lock);
                    }
                }
            } else {
                xf86DrvMsg(pScrn->scrnIndex, X_WARNING,
                           "G1 audio init failed (%s); continuing without audio\n",
                           strerror(aerr));
            }
        }
    }

    if (pPano->hw_cursor) {
        xf86CursorInfoPtr c = xf86CreateCursorInfoRec();
        if (c) {
            c->MaxWidth          = 32;
            c->MaxHeight         = 32;
            c->Flags             = HARDWARE_CURSOR_SOURCE_MASK_NOT_INTERLEAVED |
                                   HARDWARE_CURSOR_ARGB;
            c->UseHWCursor       = PanoUseHWCursor;
            c->UseHWCursorARGB   = PanoUseHWCursorARGB;
            c->LoadCursorImage   = PanoLoadCursorImage;
            c->SetCursorColors   = PanoSetCursorColors;
            c->LoadCursorARGB    = PanoLoadCursorARGB;
            c->SetCursorPosition = PanoSetCursorPosition;
            c->HideCursor        = PanoHideCursor;
            c->ShowCursor        = PanoShowCursor;
            if (xf86InitCursor(pScreen, c)) {
                pPano->cursor_info = c;
                xf86DrvMsg(pScrn->scrnIndex, X_INFO,
                           "Hardware cursor enabled (32x32 ARGB + 2-color via EP5/0x3021)\n");
            } else {
                xf86DrvMsg(pScrn->scrnIndex, X_WARNING,
                           "xf86InitCursor failed; falling back to SW cursor\n");
                xf86DestroyCursorInfoRec(c);
            }
        }
    }

    if (!miCreateDefColormap(pScreen)) {
        return FALSE;
    }

    pPano->create_screen_resources = pScreen->CreateScreenResources;
    pScreen->CreateScreenResources = PanoCreateScreenResources;

    pPano->close_screen = pScreen->CloseScreen;
    pScreen->CloseScreen = PanoCloseScreen;

    return TRUE;
}

static Bool
PanoCloseScreen(ScreenPtr pScreen)
{
    ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
    PanoPtr pPano = PANO_PTR(pScrn);

    if (pPano) {
        if (pPano->audio_timer) {
            TimerCancel(pPano->audio_timer);
            TimerFree(pPano->audio_timer);
            pPano->audio_timer = NULL;
        }
        if (pPano->audio_client_fd >= 0) {
            RemoveNotifyFd(pPano->audio_client_fd);
            close(pPano->audio_client_fd);
            pPano->audio_client_fd = -1;
        }
        if (pPano->audio_listen_fd >= 0) {
            RemoveNotifyFd(pPano->audio_listen_fd);
            close(pPano->audio_listen_fd);
            pPano->audio_listen_fd = -1;
            if (pPano->audio_sock_path[0]) {
                unlink(pPano->audio_sock_path);
            }
        }
        if (pPano->usb_timer) {
            TimerCancel(pPano->usb_timer);
            TimerFree(pPano->usb_timer);
            pPano->usb_timer = NULL;
        }
        if (pPano->flush_timer) {
            TimerCancel(pPano->flush_timer);
            TimerFree(pPano->flush_timer);
            pPano->flush_timer = NULL;
        }
        if (pPano->session_open) {
            RemoveNotifyFd(tnp_session_fd(&pPano->session));
        }
        pthread_mutex_lock(&pPano->tnp_lock);
        if (pPano->audio_active) {
            tnp_audio_shutdown(&pPano->audio);
            pPano->audio_active = FALSE;
        }
        if (pPano->usb_active) {
            tnp_usb_shutdown(&pPano->usb);
            pPano->usb_active = FALSE;
        }
        if (pPano->session_open) {
            (void)tnp_cursor_hide(&pPano->session, 500);
            (void)tnp_session_mem_write(&pPano->session, TNP_MEM_VGA_CTRL, 0u, 500);
            tnp_session_close(&pPano->session);
            pPano->session_open = FALSE;
        }
        pthread_mutex_unlock(&pPano->tnp_lock);
        if (pPano->ipc_fd >= 0) {
            close(pPano->ipc_fd);
            pPano->ipc_fd = -1;
        }
        if (pPano->damage) {
            if (pPano->damage_registered) {
                DamageUnregister(pPano->damage);
                pPano->damage_registered = FALSE;
            }
            DamageDestroy(pPano->damage);
            pPano->damage = NULL;
        }
        if (pPano->cursor_info) {
            xf86DestroyCursorInfoRec(pPano->cursor_info);
            pPano->cursor_info = NULL;
        }
        free(pPano->fb);
        pPano->fb = NULL;
        if (pPano->create_screen_resources) {
            pScreen->CreateScreenResources = pPano->create_screen_resources;
            pPano->create_screen_resources = NULL;
        }
        if (pPano->close_screen) {
            pScreen->CloseScreen = pPano->close_screen;
            pPano->close_screen = NULL;
            return (*pScreen->CloseScreen)(pScreen);
        }
    }
    return TRUE;
}

static Bool
PanoSwitchMode(ScrnInfoPtr pScrn, DisplayModePtr mode)
{
    (void)pScrn;
    (void)mode;
    return TRUE;
}

static void
PanoAdjustFrame(ScrnInfoPtr pScrn, int x, int y)
{
    (void)pScrn;
    (void)x;
    (void)y;
}

static Bool
PanoEnterVT(ScrnInfoPtr pScrn)
{
    pScrn->vtSema = TRUE;
    return TRUE;
}

static void
PanoLeaveVT(ScrnInfoPtr pScrn)
{
    pScrn->vtSema = FALSE;
}

static void
PanoFreeScreen(ScrnInfoPtr pScrn)
{
    PanoFreeRec(pScrn);
}

static ModeStatus
PanoValidMode(ScrnInfoPtr pScrn, DisplayModePtr mode, Bool verbose, int flags)
{
    (void)pScrn;
    (void)mode;
    (void)verbose;
    (void)flags;
    return MODE_OK;
}
