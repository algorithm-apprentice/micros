#ifndef MICROS_VT_H
#define MICROS_VT_H

#include <stdint.h>

/*
 * Multi-VT console (/dev/tty0, /dev/tty1..tty4, /dev/vtm0..vtm4, /proc/vt)
 * ABI (ADR-0272).
 */
enum {
    VT_COUNT = 4,
    VT_COLS = 80,
    VT_ROWS = 25,
};

#define VT_GETSTATE 0x5603UL
#define VT_ACTIVATE 0x5606UL
#define VT_WAITACTIVE 0x5607UL

#ifndef _MICROS_VT_STAT_DEFINED
#define _MICROS_VT_STAT_DEFINED
struct vt_stat {
    uint16_t v_active;
    uint16_t v_signal;
    uint16_t v_state;
};
#endif

_Static_assert(sizeof(struct vt_stat) == 6U, "vt_stat ABI");

#endif
