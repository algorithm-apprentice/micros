#ifndef _MICROS_POSIX_SYS_IOCTL_H
#define _MICROS_POSIX_SYS_IOCTL_H

#include <stdint.h>

#ifndef _MICROS_POSIX_WINSIZE_DEFINED
#define _MICROS_POSIX_WINSIZE_DEFINED
struct winsize {
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
};
#endif

#define TIOCGWINSZ 0x5413UL
#define TIOCSWINSZ 0x5414UL
#define TIOCGPGRP 0x540fUL
#define TIOCSPGRP 0x5410UL
#define TIOCSCTTY 0x540eUL
#define TIOCGETD 0x5424UL
#define TIOCSETD 0x5423UL
#define TIOCOUTQ 0x5411UL
#define TIOCFLUSH 0x540bUL
#define TIOCSTART 0x540cUL
#define TIOCSTOP 0x540dUL
#define TIOCDRAIN 0x5415UL
#define TIOCNOTTY 0x5422UL
#define TIOCGQSIZE 0x5425UL
#define TIOCSQSIZE 0x5426UL
#define TIOCGLINED 0x5427UL
#define TIOCSLINED 0x5428UL
#define FIONREAD 0x541bUL

/* Framebuffer, evdev Input, and Multi-VT ioctls (ADR-0272) */
#define FBIOGET_VSCREENINFO 0x4600UL
#define FBIOPUT_VSCREENINFO 0x4601UL
#define FBIOGET_FSCREENINFO 0x4602UL
#define EVIOCGNAME_64 0x80404506UL
#define VT_GETSTATE 0x5603UL
#define VT_ACTIVATE 0x5606UL
#define VT_WAITACTIVE 0x5607UL

#ifndef _MICROS_FB_SCREENINFO_DEFINED
#define _MICROS_FB_SCREENINFO_DEFINED
struct fb_bitfield {
    uint32_t offset;
    uint32_t length;
    uint32_t msb_right;
};

struct fb_fix_screeninfo {
    char id[16];
    uint64_t smem_start;
    uint32_t smem_len;
    uint32_t type;
    uint32_t visual;
    uint32_t line_length;
    uint32_t reserved[2];
};

struct fb_var_screeninfo {
    uint32_t xres;
    uint32_t yres;
    uint32_t xres_virtual;
    uint32_t yres_virtual;
    uint32_t xoffset;
    uint32_t yoffset;
    uint32_t bits_per_pixel;
    uint32_t grayscale;
    struct fb_bitfield red;
    struct fb_bitfield green;
    struct fb_bitfield blue;
    struct fb_bitfield transp;
};
#endif

#ifndef _MICROS_INPUT_EVENT_DEFINED
#define _MICROS_INPUT_EVENT_DEFINED
struct input_event {
    int64_t tv_sec;
    int64_t tv_usec;
    uint16_t type;
    uint16_t code;
    int32_t value;
};
#endif

#ifndef _MICROS_VT_STAT_DEFINED
#define _MICROS_VT_STAT_DEFINED
struct vt_stat {
    uint16_t v_active;
    uint16_t v_signal;
    uint16_t v_state;
};
#endif

int ioctl(int fd, unsigned long request, ...);

#endif
