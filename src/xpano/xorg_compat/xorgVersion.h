#ifndef _XORG_VERSION_H_
#define _XORG_VERSION_H_

#define XORG_VERSION_MAJOR 1
#define XORG_VERSION_MINOR 21
#define XORG_VERSION_PATCH 1
#define XORG_VERSION_SNAP 16

#define XORG_VERSION_NUMERIC(major,minor,patch,snap,dummy) \
    (((major) * 10000000) + ((minor) * 100000) + ((patch) * 1000) + snap)

#ifndef XORG_VERSION_CURRENT
#define XORG_VERSION_CURRENT \
    XORG_VERSION_NUMERIC(XORG_VERSION_MAJOR, XORG_VERSION_MINOR, \
                         XORG_VERSION_PATCH, XORG_VERSION_SNAP, 0)
#endif

#define XORG_DATE "2025-02-25"

#endif /* _XORG_VERSION_H_ */
