#ifndef _MICROS_POSIX_TERMIOS_H
#define _MICROS_POSIX_TERMIOS_H

#include <stdint.h>
#include <sys/types.h>

typedef uint8_t cc_t;
typedef uint32_t speed_t;
typedef uint32_t tcflag_t;
typedef char linedn_t[32];

#define NCCS 20
#define VEOF 0
#define VEOL 1
#define VERASE 2
#define VINTR 3
#define VKILL 4
#define VMIN 5
#define VQUIT 6
#define VSTART 7
#define VSTOP 8
#define VSUSP 9
#define VTIME 10
#define VDISCARD 11
#define VDSUSP 12
#define VWERASE 13
#define VREPRINT 14
#define VLNEXT 15
#define VSTATUS 16
#define VEOL2 17
#define VERASE2 18

#ifndef _POSIX_VDISABLE
#define _POSIX_VDISABLE 0
#endif

#define IGNBRK 0x0001U
#define BRKINT 0x0002U
#define IGNPAR 0x0004U
#define PARMRK 0x0008U
#define INPCK 0x0010U
#define ISTRIP 0x0020U
#define INLCR 0x0040U
#define IGNCR 0x0080U
#define ICRNL 0x0100U
#define IXON 0x0400U
#define IXANY 0x0800U
#define IXOFF 0x1000U
#define IMAXBEL 0x2000U

#define OPOST 0x0001U
#define ONLCR 0x0004U
#define OCRNL 0x0008U
#define ONOCR 0x0010U
#define ONLRET 0x0020U
#define OXTABS 0x0040U
#define ONOEOT 0x0080U

#define CS5 0x0000U
#define CS6 0x0010U
#define CS7 0x0020U
#define CS8 0x0030U
#define CSIZE 0x0030U
#define CSTOPB 0x0040U
#define CREAD 0x0080U
#define PARENB 0x0100U
#define PARODD 0x0200U
#define HUPCL 0x0400U
#define CLOCAL 0x0800U
#define CRTSCTS 0x10000U
#define CDTRCTS 0x20000U
#define MDMBUF 0x100000U
#define CIGNORE 0x0001U

#define ISIG 0x0001U
#define ICANON 0x0002U
#define ECHO 0x0008U
#define ECHOE 0x0010U
#define ECHOK 0x0020U
#define ECHONL 0x0040U
#define NOFLSH 0x0080U
#define TOSTOP 0x0100U
#define ECHOCTL 0x0200U
#define ECHOPRT 0x0400U
#define ECHOKE 0x0800U
#define FLUSHO 0x1000U
#define PENDIN 0x2000U
#define ALTWERASE 0x4000U
#define IEXTEN 0x8000U
#define EXTPROC 0x10000U
#define NOKERNINFO 0x20000U

#define TCSASOFT 0x10
#define TTYDISC 0

#define B0 0U
#define B50 1U
#define B75 2U
#define B110 3U
#define B134 4U
#define B150 5U
#define B200 6U
#define B300 7U
#define B600 8U
#define B1200 9U
#define B1800 10U
#define B2400 11U
#define B4800 12U
#define B9600 13U
#define B19200 14U
#define B38400 15U
#define B57600 16U
#define B115200 17U

#define TCSANOW 0
#define TCSADRAIN 1
#define TCSAFLUSH 2

#define TCIFLUSH 0
#define TCOFLUSH 1
#define TCIOFLUSH 2

#define TCOOFF 0
#define TCOON 1
#define TCIOFF 2
#define TCION 3

#ifndef _MICROS_POSIX_WINSIZE_DEFINED
#define _MICROS_POSIX_WINSIZE_DEFINED
struct winsize {
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
};
#endif

struct termios {
    tcflag_t c_iflag;
    tcflag_t c_oflag;
    tcflag_t c_cflag;
    tcflag_t c_lflag;
    speed_t c_ispeed;
    speed_t c_ospeed;
    cc_t c_cc[NCCS];
};

int tcgetattr(int fd, struct termios *attributes);
int tcsetattr(int fd, int action, const struct termios *attributes);
int tcdrain(int fd);
int tcflush(int fd, int queue);
int tcflow(int fd, int action);
int tcsendbreak(int fd, int duration);
int tcgetwinsize(int fd, struct winsize *winsize);
int tcsetwinsize(int fd, const struct winsize *winsize);
pid_t tcgetsid(int fd);
speed_t cfgetispeed(const struct termios *attributes);
speed_t cfgetospeed(const struct termios *attributes);
int cfsetispeed(struct termios *attributes, speed_t speed);
int cfsetospeed(struct termios *attributes, speed_t speed);
int cfsetspeed(struct termios *attributes, speed_t speed);
void cfmakeraw(struct termios *attributes);

#endif
