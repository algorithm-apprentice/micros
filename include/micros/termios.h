#ifndef TERMIOS_H
#define TERMIOS_H

#include <stddef.h>
#include <stdint.h>

enum {
    TERMIOS_NCCS = 20,
    TERMIOS_VDISABLE = 0,

    /* c_cc indices */
    TERMIOS_VEOF = 0,
    TERMIOS_VEOL = 1,
    TERMIOS_VERASE = 2,
    TERMIOS_VINTR = 3,
    TERMIOS_VKILL = 4,
    TERMIOS_VMIN = 5,
    TERMIOS_VQUIT = 6,
    TERMIOS_VSTART = 7,
    TERMIOS_VSTOP = 8,
    TERMIOS_VSUSP = 9,
    TERMIOS_VTIME = 10,

    /* c_iflag */
    TERMIOS_IGNBRK = 0x0001U,
    TERMIOS_BRKINT = 0x0002U,
    TERMIOS_IGNPAR = 0x0004U,
    TERMIOS_PARMRK = 0x0008U,
    TERMIOS_INPCK = 0x0010U,
    TERMIOS_ISTRIP = 0x0020U,
    TERMIOS_INLCR = 0x0040U,
    TERMIOS_IGNCR = 0x0080U,
    TERMIOS_ICRNL = 0x0100U,
    TERMIOS_IXON = 0x0400U,
    TERMIOS_IXANY = 0x0800U,
    TERMIOS_IXOFF = 0x1000U,

    /* c_oflag */
    TERMIOS_OPOST = 0x0001U,
    TERMIOS_ONLCR = 0x0004U,
    TERMIOS_OCRNL = 0x0008U,
    TERMIOS_ONOCR = 0x0010U,
    TERMIOS_ONLRET = 0x0020U,

    /* c_cflag */
    TERMIOS_CS5 = 0x0000U,
    TERMIOS_CS6 = 0x0010U,
    TERMIOS_CS7 = 0x0020U,
    TERMIOS_CS8 = 0x0030U,
    TERMIOS_CSIZE = 0x0030U,
    TERMIOS_CSTOPB = 0x0040U,
    TERMIOS_CREAD = 0x0080U,
    TERMIOS_PARENB = 0x0100U,
    TERMIOS_PARODD = 0x0200U,
    TERMIOS_HUPCL = 0x0400U,
    TERMIOS_CLOCAL = 0x0800U,

    /* c_lflag */
    TERMIOS_ISIG = 0x0001U,
    TERMIOS_ICANON = 0x0002U,
    TERMIOS_ECHO = 0x0008U,
    TERMIOS_ECHOE = 0x0010U,
    TERMIOS_ECHOK = 0x0020U,
    TERMIOS_ECHONL = 0x0040U,
    TERMIOS_NOFLSH = 0x0080U,
    TERMIOS_TOSTOP = 0x0100U,
    TERMIOS_IEXTEN = 0x8000U,

    /* Baud rates */
    TERMIOS_B0 = 0U,
    TERMIOS_B50 = 1U,
    TERMIOS_B75 = 2U,
    TERMIOS_B110 = 3U,
    TERMIOS_B134 = 4U,
    TERMIOS_B150 = 5U,
    TERMIOS_B200 = 6U,
    TERMIOS_B300 = 7U,
    TERMIOS_B600 = 8U,
    TERMIOS_B1200 = 9U,
    TERMIOS_B1800 = 10U,
    TERMIOS_B2400 = 11U,
    TERMIOS_B4800 = 12U,
    TERMIOS_B9600 = 13U,
    TERMIOS_B19200 = 14U,
    TERMIOS_B38400 = 15U,
    TERMIOS_B57600 = 16U,
    TERMIOS_B115200 = 17U,

    /* tcsetattr actions */
    TERMIOS_TCSANOW = 0,
    TERMIOS_TCSADRAIN = 1,
    TERMIOS_TCSAFLUSH = 2,

    /* tcflush queue selectors */
    TERMIOS_TCIFLUSH = 0,
    TERMIOS_TCOFLUSH = 1,
    TERMIOS_TCIOFLUSH = 2,

    /* tcflow actions */
    TERMIOS_TCOOFF = 0,
    TERMIOS_TCOON = 1,
    TERMIOS_TCIOFF = 2,
    TERMIOS_TCION = 3,
};

#define TERMIOS_DEFAULT_OFLAG (TERMIOS_OPOST | TERMIOS_ONLCR)
/* QEMU virt increments the hardware time counter at 10 MHz. */
#define TTY_TICKS_PER_DECISECOND UINT64_C(1000000)

enum vfs_tty_ioctl_command {
    VFS_TTY_IOCTL_TCGETS = 1,
    VFS_TTY_IOCTL_TCSETS = 2,
    VFS_TTY_IOCTL_TCSETSW = 3,
    VFS_TTY_IOCTL_TCSETSF = 4,
    VFS_TTY_IOCTL_TCFLSH = 5,
    VFS_TTY_IOCTL_TCDRAIN = 6,
    VFS_TTY_IOCTL_GRANTPT = 7,
    VFS_TTY_IOCTL_TIOCGWINSZ = 9,
    VFS_TTY_IOCTL_TIOCSWINSZ = 10,
    VFS_TTY_IOCTL_TCFLOW = 11,
    VFS_TTY_IOCTL_TCSBRK = 12,
    VFS_TTY_IOCTL_UNLOCKPT = 14,
    VFS_TTY_IOCTL_PTSNAME = 15,
    VFS_TTY_IOCTL_TTYNAME = 16,
    VFS_TTY_IOCTL_TCGETSID = 18,
    VFS_TTY_IOCTL_VT_GETSTATE = 19,
    VFS_TTY_IOCTL_VT_ACTIVATE = 20,
    VFS_TTY_IOCTL_VT_WAITACTIVE = 21,
    VFS_TTY_IOCTL_FB_GET_FIX = 22,
    VFS_TTY_IOCTL_FB_GET_VAR = 23,
    VFS_TTY_IOCTL_FB_PUT_VAR = 24,
    VFS_TTY_IOCTL_EV_GET_NAME = 25,
};

struct termios_wire {
    uint32_t c_iflag;
    uint32_t c_oflag;
    uint32_t c_cflag;
    uint32_t c_lflag;
    uint32_t c_ispeed;
    uint32_t c_ospeed;
    uint8_t c_cc[TERMIOS_NCCS];
};

struct tty_winsize_wire {
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
};

/* Read timing uses a 16-bit MIN/TIME value, with TIME in deciseconds. */
static inline uint32_t termios_read_timing(uint8_t minimum, uint8_t time)
{
    return ((uint32_t)minimum << 8) | time;
}

static inline uint64_t tty_winsize_pack(const struct tty_winsize_wire *window)
{
    return (uint64_t)window->ws_row | ((uint64_t)window->ws_col << 16)
        | ((uint64_t)window->ws_xpixel << 32) | ((uint64_t)window->ws_ypixel << 48);
}

static inline struct tty_winsize_wire tty_winsize_unpack(uint64_t packed)
{
    return (struct tty_winsize_wire){
        .ws_row = (uint16_t)packed, .ws_col = (uint16_t)(packed >> 16),
        .ws_xpixel = (uint16_t)(packed >> 32), .ws_ypixel = (uint16_t)(packed >> 48),
    };
}

_Static_assert(sizeof(struct termios_wire) == 44, "wire termios size");
_Static_assert(sizeof(struct tty_winsize_wire) == 8, "wire winsize size");

#endif
