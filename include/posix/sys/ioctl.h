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

int ioctl(int fd, unsigned long request, ...);

#endif
