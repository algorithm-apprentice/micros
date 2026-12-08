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

int ioctl(int fd, unsigned long request, ...);

#endif
