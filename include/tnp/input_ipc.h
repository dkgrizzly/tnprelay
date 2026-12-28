#ifndef TNP_INPUT_IPC_H
#define TNP_INPUT_IPC_H

#include <stdint.h>

#define PANO_INPUT_MAGIC 0x504E4950u /* "PNIP" */

enum {
    PANO_EV_KEY        = 1,
    PANO_EV_REL_MOTION = 2,
    PANO_EV_BUTTON     = 3,
    PANO_EV_SCROLL     = 4,
};

/* 16-byte datagram sent over local AF_UNIX SOCK_DGRAM between pano_drv and pano_input_drv */
typedef struct {
    uint32_t magic;
    uint8_t  type;
    uint8_t  code;  /* Linux evdev keycode for KEY; X11 button 1..9 for BUTTON */
    uint8_t  value; /* 1=press, 0=release */
    uint8_t  pad;
    int32_t  dx;    /* relative X or horizontal scroll */
    int32_t  dy;    /* relative Y or vertical scroll (+up, -down) */
} pano_input_ev_t;

#endif /* TNP_INPUT_IPC_H */
