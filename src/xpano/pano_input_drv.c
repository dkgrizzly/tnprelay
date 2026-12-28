/*
 * pano_input_drv.c — Native Xorg XInput DDX driver for Pano Logic input events.
 *
 * Receives 16-byte pano_input_ev_t datagrams over a local AF_UNIX SOCK_DGRAM
 * socket (fed by pano_drv's G1 ISP1760 USB HID poller or test injectors) and
 * posts events directly via xf86PostKeyboardEvent / xf86PostMotionEvent /
 * xf86PostButtonEvent with zero XTEST roundtrips.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <xorg-server.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "xf86.h"
#include "xf86Xinput.h"
#include "xf86Opt.h"
#include "exevents.h"
#include "input.h"
#include "xkbsrv.h"
#include "xserver-properties.h"
#include "xorgVersion.h"

#include "tnp/input_ipc.h"

#define PANO_INPUT_NAME          "panoinput"
#define PANO_INPUT_VERSION_MAJOR 0
#define PANO_INPUT_VERSION_MINOR 1
#define PANO_INPUT_VERSION_PATCH 0

typedef struct {
    Bool is_keyboard;
    char socket_path[108];
} PanoInputRec, *PanoInputPtr;

static int  PanoInputPreInit(InputDriverPtr drv, InputInfoPtr pInfo, int flags);
static void PanoInputUnInit(InputDriverPtr drv, InputInfoPtr pInfo, int flags);
static int  PanoInputControl(DeviceIntPtr dev, int what);
static void PanoInputReadInput(InputInfoPtr pInfo);

static InputDriverRec PANO_INPUT = {
    1,
    PANO_INPUT_NAME,
    NULL,
    PanoInputPreInit,
    PanoInputUnInit,
    NULL,
    NULL,
    0,
};

static XF86ModuleVersionInfo PanoInputVersRec = {
    PANO_INPUT_NAME,
    MODULEVENDORSTRING,
    MODINFOSTRING1,
    MODINFOSTRING2,
    XORG_VERSION_CURRENT,
    PANO_INPUT_VERSION_MAJOR,
    PANO_INPUT_VERSION_MINOR,
    PANO_INPUT_VERSION_PATCH,
    ABI_CLASS_XINPUT,
    ABI_XINPUT_VERSION,
    MOD_CLASS_XINPUT,
    { 0, 0, 0, 0 },
};

static pointer
PanoInputSetup(pointer module, pointer opts, int *errmaj, int *errmin)
{
    static Bool setupDone = FALSE;

    (void)opts;
    (void)errmin;
    if (!setupDone) {
        setupDone = TRUE;
        xf86AddInputDriver(&PANO_INPUT, module, 0);
        return (pointer)1;
    }
    if (errmaj) {
        *errmaj = LDR_ONCEONLY;
    }
    return NULL;
}

_X_EXPORT XF86ModuleData panoinputModuleData = {
    &PanoInputVersRec,
    PanoInputSetup,
    NULL,
};

static void
PanoPtrCtrl(DeviceIntPtr dev, PtrCtrl *ctl)
{
    (void)dev;
    (void)ctl;
}

static int
PanoInputPreInit(InputDriverPtr drv, InputInfoPtr pInfo, int flags)
{
    (void)drv;
    (void)flags;

    PanoInputPtr priv = calloc(1, sizeof(*priv));
    if (!priv) {
        return BadAlloc;
    }

    char *dev_type = xf86SetStrOption(pInfo->options, "DeviceType", "keyboard");
    char *sock_path = xf86SetStrOption(pInfo->options, "SocketPath", NULL);

    if (!sock_path || !*sock_path || strlen(sock_path) >= sizeof(priv->socket_path)) {
        xf86IDrvMsg(pInfo, X_ERROR, "pano_input: missing or invalid SocketPath option\n");
        free(dev_type);
        free(sock_path);
        free(priv);
        return BadValue;
    }

    priv->is_keyboard = (strcmp(dev_type, "keyboard") == 0);
    snprintf(priv->socket_path, sizeof(priv->socket_path), "%s", sock_path);
    free(dev_type);
    free(sock_path);

    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        xf86IDrvMsg(pInfo, X_ERROR, "pano_input: socket() failed: %s\n", strerror(errno));
        free(priv);
        return BadImplementation;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }

    struct sockaddr_un sun;
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", priv->socket_path);
    unlink(priv->socket_path);
    if (bind(fd, (struct sockaddr *)&sun, sizeof(sun)) < 0) {
        xf86IDrvMsg(pInfo, X_ERROR, "pano_input: bind(%s) failed: %s\n",
                    priv->socket_path, strerror(errno));
        close(fd);
        free(priv);
        return BadImplementation;
    }

    pInfo->private        = priv;
    pInfo->fd             = fd;
    pInfo->type_name      = priv->is_keyboard ? XI_KEYBOARD : XI_MOUSE;
    pInfo->device_control = PanoInputControl;
    pInfo->read_input     = PanoInputReadInput;
    pInfo->control_proc   = NULL;
    pInfo->switch_mode    = NULL;

    xf86IDrvMsg(pInfo, X_INFO, "pano_input: bound %s socket %s\n",
                priv->is_keyboard ? "keyboard" : "pointer",
                priv->socket_path);
    return Success;
}

static void
PanoInputUnInit(InputDriverPtr drv, InputInfoPtr pInfo, int flags)
{
    (void)drv;
    (void)flags;

    PanoInputPtr priv = (PanoInputPtr)pInfo->private;
    if (pInfo->fd >= 0) {
        close(pInfo->fd);
        pInfo->fd = -1;
    }
    if (priv) {
        if (priv->socket_path[0]) {
            unlink(priv->socket_path);
        }
        free(priv);
        pInfo->private = NULL;
    }
    xf86DeleteInput(pInfo, 0);
}

static int
PanoInputControl(DeviceIntPtr dev, int what)
{
    InputInfoPtr pInfo = (InputInfoPtr)dev->public.devicePrivate;
    PanoInputPtr priv = (PanoInputPtr)pInfo->private;

    switch (what) {
    case DEVICE_INIT:
        if (priv->is_keyboard) {
            XkbRMLVOSet rmlvo = { 0 };
            XkbRMLVOSet defaults = { 0 };
            XkbGetRulesDflts(&defaults);
            rmlvo.rules   = xf86SetStrOption(pInfo->options, "xkb_rules", defaults.rules);
            rmlvo.model   = xf86SetStrOption(pInfo->options, "xkb_model", defaults.model);
            rmlvo.layout  = xf86SetStrOption(pInfo->options, "xkb_layout", defaults.layout);
            rmlvo.variant = xf86SetStrOption(pInfo->options, "xkb_variant", defaults.variant);
            rmlvo.options = xf86SetStrOption(pInfo->options, "xkb_options", defaults.options);
            Bool ok = InitKeyboardDeviceStruct(dev, &rmlvo, NULL, NULL);
            free(rmlvo.rules);
            free(rmlvo.model);
            free(rmlvo.layout);
            free(rmlvo.variant);
            free(rmlvo.options);
            if (!ok) {
                return BadImplementation;
            }
        } else {
            unsigned char btnmap[10] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
            Atom btnlabels[9];
            btnlabels[0] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_LEFT);
            btnlabels[1] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_MIDDLE);
            btnlabels[2] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_RIGHT);
            btnlabels[3] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_WHEEL_UP);
            btnlabels[4] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_WHEEL_DOWN);
            btnlabels[5] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_HWHEEL_LEFT);
            btnlabels[6] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_HWHEEL_RIGHT);
            btnlabels[7] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_SIDE);
            btnlabels[8] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_EXTRA);

            Atom axislabels[2];
            axislabels[0] = XIGetKnownProperty(AXIS_LABEL_PROP_REL_X);
            axislabels[1] = XIGetKnownProperty(AXIS_LABEL_PROP_REL_Y);

            if (!InitPointerDeviceStruct((DevicePtr)dev, btnmap, 9, btnlabels,
                                         PanoPtrCtrl, GetMotionHistorySize(),
                                         2, axislabels)) {
                return BadImplementation;
            }
            xf86InitValuatorAxisStruct(dev, 0, axislabels[0], -1, -1, 0, 0, 0, Relative);
            xf86InitValuatorAxisStruct(dev, 1, axislabels[1], -1, -1, 0, 0, 0, Relative);
        }
        return Success;

    case DEVICE_ON:
        if (!dev->public.on) {
            xf86AddEnabledDevice(pInfo);
            dev->public.on = TRUE;
        }
        return Success;

    case DEVICE_OFF:
        if (dev->public.on) {
            xf86RemoveEnabledDevice(pInfo);
            dev->public.on = FALSE;
        }
        return Success;

    case DEVICE_CLOSE:
        if (dev->public.on) {
            xf86RemoveEnabledDevice(pInfo);
            dev->public.on = FALSE;
        }
        if (pInfo->fd >= 0) {
            close(pInfo->fd);
            pInfo->fd = -1;
        }
        if (priv && priv->socket_path[0]) {
            unlink(priv->socket_path);
        }
        return Success;

    default:
        return BadValue;
    }
}

static void
PanoInputReadInput(InputInfoPtr pInfo)
{
    PanoInputPtr priv = (PanoInputPtr)pInfo->private;
    if (!priv || !pInfo->dev || pInfo->fd < 0) {
        return;
    }

    pano_input_ev_t ev;
    for (;;) {
        ssize_t n = recv(pInfo->fd, &ev, sizeof(ev), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if ((size_t)n != sizeof(ev) || ev.magic != PANO_INPUT_MAGIC) {
            continue;
        }

        if (priv->is_keyboard && ev.type == PANO_EV_KEY) {
            /* evdev keycode -> X11 keycode (+8 offset) */
            xf86PostKeyboardEvent(pInfo->dev, (unsigned int)ev.code + 8u, ev.value ? 1 : 0);
        } else if (!priv->is_keyboard) {
            if (ev.type == PANO_EV_REL_MOTION) {
                xf86PostMotionEvent(pInfo->dev, FALSE, 0, 2, ev.dx, ev.dy);
            } else if (ev.type == PANO_EV_BUTTON && ev.code >= 1 && ev.code <= 9) {
                xf86PostButtonEvent(pInfo->dev, FALSE, ev.code, ev.value ? 1 : 0, 0, 0);
            } else if (ev.type == PANO_EV_SCROLL && ev.dy != 0) {
                int btn = (ev.dy > 0) ? 4 : 5;
                int steps = (ev.dy > 0) ? ev.dy : -ev.dy;
                if (steps > 10) {
                    steps = 10;
                }
                for (int i = 0; i < steps; i++) {
                    xf86PostButtonEvent(pInfo->dev, FALSE, btn, 1, 0, 0);
                    xf86PostButtonEvent(pInfo->dev, FALSE, btn, 0, 0, 0);
                }
            }
        }
    }
}
