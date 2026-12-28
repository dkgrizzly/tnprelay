/* Minimal xorg-server.h matching Debian xorg-server 2:21.1.16 (x86_64) */
#ifndef _XORG_SERVER_H_
#define _XORG_SERVER_H_

#ifdef HAVE_XORG_CONFIG_H
#error Include xorg-config.h when building the X server
#endif

#define BIGREQS 1
#define COMPOSITE 1
#define DAMAGE 1
#define DPMSExtension 1
#define DRI2 1
#define DRI3 1
#define GLXEXT 1
#define HASXDMAUTH 1
#define HAS_SHM 1
#define HAVE_REALLOCARRAY 1
#define HAVE_STRCASECMP 1
#define HAVE_STRCASESTR 1
#define HAVE_STRNCASECMP 1
#define HAVE_STRNDUP 1
#define IPv6 1
#define MITSHM 1
#define PANORAMIX 1
#define PRESENT 1
#define RANDR 1
#define RENDER 1
#define RES 1
#define SCREENSAVER 1
#define SHAPE 1
#define TCPCONN 1
#define UNIXCONN 1
#define XCMISC 1
#define XDMCP 1
#define XF86BIGFONT 1
#define XF86VIDMODE 1
#define XFreeXDGA 1
#define XINERAMA 1
#define XINPUT 1
#define XKB_DFLT_RULES "evdev"
#define XF86DRI 1
#define XORGSERVER 1
#define XORG_VERSION_CURRENT (((1) * 10000000) + ((21) * 100000) + ((1) * 1000) + 16)
#define XvExtension 1
#define XSYNC 1
#define XTEST 1
#define XV 1
#define XVENDORNAME "The X.Org Foundation"
#define __VENDORDWEBSUPPORT__ "http://wiki.x.org"
#define XCONFIGFILE "xorg.conf"
#define __XSERVERNAME__ "Xorg"
#define WITH_VGAHW 1
#define XFree86LOADER 1
#define XSERVER_LIBPCIACCESS 1
#define XACE 1
#define XSERVER_PLATFORM_BUS 1
#define PIXPRIV 1

#ifdef _LP64
#define _XSERVER64 1
#endif

#define HAVE_XSHMFENCE 1
#define XTRANS_SEND_FDS 1
#define FONT_PATH_ELEMENT_NAME_CONST 1
#define X_BYTE_ORDER X_LITTLE_ENDIAN

#endif /* _XORG_SERVER_H_ */
