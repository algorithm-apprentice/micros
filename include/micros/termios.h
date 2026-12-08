#ifndef MICROS_TERMIOS_H
#define MICROS_TERMIOS_H

#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_TERMIOS_NCCS = 20,
    MICROS_TERMIOS_VDISABLE = 0,

    /* c_cc indices */
    MICROS_TERMIOS_VEOF = 0,
    MICROS_TERMIOS_VEOL = 1,
    MICROS_TERMIOS_VERASE = 2,
    MICROS_TERMIOS_VINTR = 3,
    MICROS_TERMIOS_VKILL = 4,
    MICROS_TERMIOS_VMIN = 5,
    MICROS_TERMIOS_VQUIT = 6,
    MICROS_TERMIOS_VSTART = 7,
    MICROS_TERMIOS_VSTOP = 8,
    MICROS_TERMIOS_VSUSP = 9,
    MICROS_TERMIOS_VTIME = 10,

    /* c_iflag */
    MICROS_TERMIOS_IGNBRK = 0x0001U,
    MICROS_TERMIOS_BRKINT = 0x0002U,
    MICROS_TERMIOS_IGNPAR = 0x0004U,
    MICROS_TERMIOS_PARMRK = 0x0008U,
    MICROS_TERMIOS_INPCK = 0x0010U,
    MICROS_TERMIOS_ISTRIP = 0x0020U,
    MICROS_TERMIOS_INLCR = 0x0040U,
    MICROS_TERMIOS_IGNCR = 0x0080U,
    MICROS_TERMIOS_ICRNL = 0x0100U,
    MICROS_TERMIOS_IXON = 0x0400U,
    MICROS_TERMIOS_IXANY = 0x0800U,
    MICROS_TERMIOS_IXOFF = 0x1000U,

    /* c_oflag */
    MICROS_TERMIOS_OPOST = 0x0001U,
    MICROS_TERMIOS_ONLCR = 0x0004U,
    MICROS_TERMIOS_OCRNL = 0x0008U,
    MICROS_TERMIOS_ONOCR = 0x0010U,
    MICROS_TERMIOS_ONLRET = 0x0020U,

    /* c_cflag */
    MICROS_TERMIOS_CS5 = 0x0000U,
    MICROS_TERMIOS_CS6 = 0x0010U,
    MICROS_TERMIOS_CS7 = 0x0020U,
    MICROS_TERMIOS_CS8 = 0x0030U,
    MICROS_TERMIOS_CSIZE = 0x0030U,
    MICROS_TERMIOS_CSTOPB = 0x0040U,
    MICROS_TERMIOS_CREAD = 0x0080U,
    MICROS_TERMIOS_PARENB = 0x0100U,
    MICROS_TERMIOS_PARODD = 0x0200U,
    MICROS_TERMIOS_HUPCL = 0x0400U,
    MICROS_TERMIOS_CLOCAL = 0x0800U,

    /* c_lflag */
    MICROS_TERMIOS_ISIG = 0x0001U,
    MICROS_TERMIOS_ICANON = 0x0002U,
    MICROS_TERMIOS_ECHO = 0x0008U,
    MICROS_TERMIOS_ECHOE = 0x0010U,
    MICROS_TERMIOS_ECHOK = 0x0020U,
    MICROS_TERMIOS_ECHONL = 0x0040U,
    MICROS_TERMIOS_NOFLSH = 0x0080U,
    MICROS_TERMIOS_TOSTOP = 0x0100U,
    MICROS_TERMIOS_IEXTEN = 0x8000U,

    /* Baud rates */
    MICROS_TERMIOS_B0 = 0U,
    MICROS_TERMIOS_B50 = 1U,
    MICROS_TERMIOS_B75 = 2U,
    MICROS_TERMIOS_B110 = 3U,
    MICROS_TERMIOS_B134 = 4U,
    MICROS_TERMIOS_B150 = 5U,
    MICROS_TERMIOS_B200 = 6U,
    MICROS_TERMIOS_B300 = 7U,
    MICROS_TERMIOS_B600 = 8U,
    MICROS_TERMIOS_B1200 = 9U,
    MICROS_TERMIOS_B1800 = 10U,
    MICROS_TERMIOS_B2400 = 11U,
    MICROS_TERMIOS_B4800 = 12U,
    MICROS_TERMIOS_B9600 = 13U,
    MICROS_TERMIOS_B19200 = 14U,
    MICROS_TERMIOS_B38400 = 15U,
    MICROS_TERMIOS_B57600 = 16U,
    MICROS_TERMIOS_B115200 = 17U,

    /* tcsetattr actions */
    MICROS_TERMIOS_TCSANOW = 0,
    MICROS_TERMIOS_TCSADRAIN = 1,
    MICROS_TERMIOS_TCSAFLUSH = 2,

    /* tcflush queue selectors */
    MICROS_TERMIOS_TCIFLUSH = 0,
    MICROS_TERMIOS_TCOFLUSH = 1,
    MICROS_TERMIOS_TCIOFLUSH = 2,

    /* tcflow actions */
    MICROS_TERMIOS_TCOOFF = 0,
    MICROS_TERMIOS_TCOON = 1,
    MICROS_TERMIOS_TCIOFF = 2,
    MICROS_TERMIOS_TCION = 3,
};

#define MICROS_TERMIOS_DEFAULT_OFLAG (MICROS_TERMIOS_OPOST | MICROS_TERMIOS_ONLCR)
/* QEMU virt increments the hardware time counter at 10 MHz. */
#define MICROS_TTY_TICKS_PER_DECISECOND UINT64_C(1000000)

enum micros_vfs_tty_ioctl_command {
    MICROS_VFS_TTY_IOCTL_TCGETS = 1,
    MICROS_VFS_TTY_IOCTL_TCSETS = 2,
    MICROS_VFS_TTY_IOCTL_TCSETSW = 3,
    MICROS_VFS_TTY_IOCTL_TCSETSF = 4,
    MICROS_VFS_TTY_IOCTL_TCFLSH = 5,
    MICROS_VFS_TTY_IOCTL_TCDRAIN = 6,
    MICROS_VFS_TTY_IOCTL_GRANTPT = 7,
    MICROS_VFS_TTY_IOCTL_TIOCGWINSZ = 9,
    MICROS_VFS_TTY_IOCTL_TIOCSWINSZ = 10,
    MICROS_VFS_TTY_IOCTL_TCFLOW = 11,
    MICROS_VFS_TTY_IOCTL_TCSBRK = 12,
    MICROS_VFS_TTY_IOCTL_UNLOCKPT = 14,
    MICROS_VFS_TTY_IOCTL_PTSNAME = 15,
    MICROS_VFS_TTY_IOCTL_TTYNAME = 16,
    MICROS_VFS_TTY_IOCTL_TCGETSID = 18,
};

struct micros_termios_wire {
    uint32_t c_iflag;
    uint32_t c_oflag;
    uint32_t c_cflag;
    uint32_t c_lflag;
    uint32_t c_ispeed;
    uint32_t c_ospeed;
    uint8_t c_cc[MICROS_TERMIOS_NCCS];
};

struct micros_winsize_wire {
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
};

/* Read timing uses a 16-bit MIN/TIME value, with TIME in deciseconds. */
static inline uint32_t micros_termios_read_timing(uint8_t minimum, uint8_t time)
{
    return ((uint32_t)minimum << 8) | time;
}

static inline uint64_t micros_winsize_pack(const struct micros_winsize_wire *window)
{
    return (uint64_t)window->ws_row | ((uint64_t)window->ws_col << 16)
        | ((uint64_t)window->ws_xpixel << 32) | ((uint64_t)window->ws_ypixel << 48);
}

static inline struct micros_winsize_wire micros_winsize_unpack(uint64_t packed)
{
    return (struct micros_winsize_wire){
        .ws_row = (uint16_t)packed, .ws_col = (uint16_t)(packed >> 16),
        .ws_xpixel = (uint16_t)(packed >> 32), .ws_ypixel = (uint16_t)(packed >> 48),
    };
}

_Static_assert(sizeof(struct micros_termios_wire) == 44, "wire termios size");
_Static_assert(sizeof(struct micros_winsize_wire) == 8, "wire winsize size");

#endif
