#include "lib/posix/posix_internal.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "micros/grant.h"
#include "micros/termios.h"

_Static_assert(sizeof(struct termios) == sizeof(struct termios_wire), "termios wire size");
_Static_assert(offsetof(struct termios, c_cc) == offsetof(struct termios_wire, c_cc), "termios wire layout");
_Static_assert(NCCS == TERMIOS_NCCS && VMIN == TERMIOS_VMIN && VTIME == TERMIOS_VTIME,
               "termios control indices");
_Static_assert(sizeof(struct winsize) == sizeof(struct tty_winsize_wire), "winsize wire size");

static int terminal_operation(
    int fd, uint32_t command, uint64_t argument, const void *input, void *output, size_t size,
    uint64_t *position
)
{
    struct app_vfs_result result;
    struct app_client *client = NULL;
    int slot;
    sig_atomic_t signal_epoch = plibc_signal_epoch;

    if (fd < 0 || fd >= SPAWN_DESCRIPTOR_CAPACITY) {
        return plibc_set_errno(EBADF);
    }
    if (size != 0) {
        client = plibc_acquire_client(&slot);
        if (client == NULL) {
            return -1;
        }
        if (input != NULL) {
            memcpy(client->page, input, size);
        }
    }
    enum app_client_error error;
    bool retrying = false;

    for (;;) {
        if (retrying && signal_epoch != plibc_signal_epoch) {
            if (client != NULL) {
                plibc_release_client(slot);
            }
            return plibc_set_errno(EINTR);
        }
        error = app_tty_ioctl(
            client, (uint32_t)fd, command, argument, size,
            input != NULL ? GRANT_PERMISSION_READ : GRANT_PERMISSION_WRITE, &result
        );
        if (error != APP_CLIENT_OK || result.result != VFS_RESULT_TRY_DRAIN) {
            break;
        }
        const struct timespec pause = {.tv_nsec = 5000000L};

        if (signal_epoch != plibc_signal_epoch || nanosleep(&pause, NULL) != 0) {
            if (client != NULL) {
                plibc_release_client(slot);
            }
            return signal_epoch != plibc_signal_epoch ? plibc_set_errno(EINTR) : -1;
        }
        retrying = true;
    }
    if (error == APP_CLIENT_OK && result.result == VFS_RESULT_OK) {
        if (output != NULL) {
            bool string = command == VFS_TTY_IOCTL_TTYNAME
                || command == VFS_TTY_IOCTL_PTSNAME
                || command == VFS_TTY_IOCTL_EV_GET_NAME;

            if (result.count == 0 || result.count > size || result.position != 0
                || (string ? client->page[result.count - 1] != 0 : result.count != size)) {
                error = APP_CLIENT_ERROR_PROTOCOL;
            } else {
                memcpy(output, client->page, result.count);
            }
        } else if (position != NULL) {
            *position = result.position;
        }
    }
    if (client != NULL) {
        plibc_release_client(slot);
    }
    return error == APP_CLIENT_OK && result.result == VFS_RESULT_OK
        ? 0 : plibc_fail_vfs(error, error == APP_CLIENT_OK ? result.result : VFS_RESULT_IO);
}

int tcgetattr(int fd, struct termios *attributes)
{
    if (attributes == NULL) {
        return plibc_set_errno(EFAULT);
    }
    return terminal_operation(fd, VFS_TTY_IOCTL_TCGETS, 0, NULL, attributes, sizeof(*attributes), NULL);
}

int tcsetattr(int fd, int action, const struct termios *attributes)
{
    int base = action & ~TCSASOFT;

    if (base < TCSANOW || base > TCSAFLUSH) {
        return plibc_set_errno(EINVAL);
    }
    if (attributes == NULL) {
        return plibc_set_errno(EFAULT);
    }
    return terminal_operation(fd, VFS_TTY_IOCTL_TCSETS + (uint32_t)base, 0,
                              attributes, NULL, sizeof(*attributes), NULL);
}

int tcdrain(int fd)
{
    return terminal_operation(fd, VFS_TTY_IOCTL_TCDRAIN, 0, NULL, NULL, 0, NULL);
}

int tcflush(int fd, int queue)
{
    if (queue < TCIFLUSH || queue > TCIOFLUSH) {
        return plibc_set_errno(EINVAL);
    }
    return terminal_operation(fd, VFS_TTY_IOCTL_TCFLSH, (uint32_t)queue, NULL, NULL, 0, NULL);
}

int tcflow(int fd, int action)
{
    if (action < TCOOFF || action > TCION) {
        return plibc_set_errno(EINVAL);
    }
    return terminal_operation(fd, VFS_TTY_IOCTL_TCFLOW, (uint32_t)action, NULL, NULL, 0, NULL);
}

int tcsendbreak(int fd, int duration)
{
    return terminal_operation(fd, VFS_TTY_IOCTL_TCSBRK, duration != 0 ? 1U : 0U, NULL, NULL, 0, NULL);
}

int tcgetwinsize(int fd, struct winsize *winsize)
{
    if (winsize == NULL) {
        return plibc_set_errno(EFAULT);
    }
    return terminal_operation(fd, VFS_TTY_IOCTL_TIOCGWINSZ, 0, NULL, winsize, sizeof(*winsize), NULL);
}

int tcsetwinsize(int fd, const struct winsize *winsize)
{
    if (winsize == NULL) {
        return plibc_set_errno(EFAULT);
    }
    return terminal_operation(fd, VFS_TTY_IOCTL_TIOCSWINSZ, 0, winsize, NULL, sizeof(*winsize), NULL);
}

pid_t tcgetsid(int fd)
{
    uint64_t sid;

    if (terminal_operation(fd, VFS_TTY_IOCTL_TCGETSID, 0, NULL, NULL, 0, &sid) != 0) {
        return (pid_t)-1;
    }
    return (pid_t)sid;
}

speed_t cfgetispeed(const struct termios *attributes)
{
    return attributes->c_ispeed;
}

speed_t cfgetospeed(const struct termios *attributes)
{
    return attributes->c_ospeed;
}

int cfsetispeed(struct termios *attributes, speed_t speed)
{
    if (speed > B115200) {
        return plibc_set_errno(EINVAL);
    }
    attributes->c_ispeed = speed == B0 ? attributes->c_ospeed : speed;
    return 0;
}

int cfsetospeed(struct termios *attributes, speed_t speed)
{
    if (speed > B115200) {
        return plibc_set_errno(EINVAL);
    }
    attributes->c_ospeed = speed;
    return 0;
}

void cfmakeraw(struct termios *attributes)
{
    attributes->c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    attributes->c_oflag &= ~OPOST;
    attributes->c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    attributes->c_cflag &= ~(CSIZE | PARENB);
    attributes->c_cflag |= CS8;
    attributes->c_cc[VMIN] = 1;
    attributes->c_cc[VTIME] = 0;
}

static int terminal_name(int fd, uint32_t command, char *name, size_t size)
{
    int saved_errno = errno;
    int rc;

    if (name == NULL) {
        return EINVAL;
    }
    if (size == 0) {
        return ERANGE;
    }
    if (size > VFS_TRANSFER_MAX) {
        size = VFS_TRANSFER_MAX;
    }
    rc = terminal_operation(fd, command, 0, NULL, name, size, NULL);
    int error = rc == 0 ? 0 : errno;

    errno = saved_errno;
    return error;
}

int ttyname_r(int fd, char *name, size_t size)
{
    return terminal_name(fd, VFS_TTY_IOCTL_TTYNAME, name, size);
}

char *ttyname(int fd)
{
    static char name[32];
    int result = ttyname_r(fd, name, sizeof(name));

    if (result != 0) {
        errno = result;
        return NULL;
    }
    return name;
}

int posix_openpt(int flags)
{
    if ((flags & O_ACCMODE) != O_RDWR
        || (flags & ~(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC | O_CLOFORK)) != 0) {
        return plibc_set_errno(EINVAL);
    }
    return open("/dev/ptmx", flags);
}

int grantpt(int fd)
{
    return terminal_operation(fd, VFS_TTY_IOCTL_GRANTPT, 0, NULL, NULL, 0, NULL);
}

int unlockpt(int fd)
{
    return terminal_operation(fd, VFS_TTY_IOCTL_UNLOCKPT, 0, NULL, NULL, 0, NULL);
}

int ptsname_r(int fd, char *name, size_t size)
{
    return terminal_name(fd, VFS_TTY_IOCTL_PTSNAME, name, size);
}

char *ptsname(int fd)
{
    static char name[32];
    int error = ptsname_r(fd, name, sizeof(name));

    if (error != 0) {
        errno = error;
        return NULL;
    }
    return name;
}

int ioctl(int fd, unsigned long request, ...)
{
    va_list arguments;

    if (fd < 0 || fd >= SPAWN_DESCRIPTOR_CAPACITY) {
        return plibc_set_errno(EBADF);
    }

    switch (request) {
    case TIOCSCTTY: {
        va_start(arguments, request);
        int flag = va_arg(arguments, int);
        va_end(arguments);
        if (flag != 0) {
            return plibc_set_errno(EINVAL);
        }
        struct app_pm_result result = {0};

        enum app_client_error error = app_tiocsctty((uint32_t)fd, &result);
        return error == APP_CLIENT_OK && result.result == PM_RESULT_OK
            ? 0 : plibc_fail_pm(error, result.result);
    }
    case TIOCGWINSZ:
    case TIOCSWINSZ: {
        va_start(arguments, request);
        struct winsize *window = va_arg(arguments, struct winsize *);
        va_end(arguments);
        return request == TIOCGWINSZ ? tcgetwinsize(fd, window) : tcsetwinsize(fd, window);
    }
    case TIOCGPGRP:
    case TIOCSPGRP: {
        va_start(arguments, request);
        pid_t *group = va_arg(arguments, pid_t *);
        va_end(arguments);
        if (group == NULL) {
            return plibc_set_errno(EFAULT);
        }
        if (request == TIOCSPGRP) {
            return tcsetpgrp(fd, *group);
        }
        pid_t pid = tcgetpgrp(fd);

        if (pid == (pid_t)-1) {
            return -1;
        }
        *group = pid;
        return 0;
    }
    case TIOCGLINED:
    case TIOCSLINED: {
        struct termios t;

        va_start(arguments, request);
        char *ldisc = va_arg(arguments, char *);
        va_end(arguments);
        if (ldisc == NULL) {
            return plibc_set_errno(EFAULT);
        }
        if (tcgetattr(fd, &t) != 0) {
            return -1;
        }
        if (request == TIOCGLINED) {
            static const char k_ldisc[] = "termios";
            for (size_t i = 0U; i < sizeof(k_ldisc); ++i) {
                ldisc[i] = k_ldisc[i];
            }
        }
        return 0;
    }
    case TIOCGQSIZE:
    case TIOCSQSIZE: {
        struct termios t;

        va_start(arguments, request);
        int *qsize = va_arg(arguments, int *);
        va_end(arguments);
        if (qsize == NULL) {
            return plibc_set_errno(EFAULT);
        }
        if (tcgetattr(fd, &t) != 0) {
            return -1;
        }
        if (request == TIOCGQSIZE) {
            *qsize = 1024;
        }
        return 0;
    }
    case VT_GETSTATE: {
        va_start(arguments, request);
        struct vt_stat *st = va_arg(arguments, struct vt_stat *);
        va_end(arguments);
        if (st == NULL) {
            return plibc_set_errno(EFAULT);
        }
        return terminal_operation(fd, VFS_TTY_IOCTL_VT_GETSTATE, 0, NULL, st, sizeof(*st), NULL);
    }
    case VT_ACTIVATE:
    case VT_WAITACTIVE: {
        va_start(arguments, request);
        int vt_num = va_arg(arguments, int);
        va_end(arguments);
        if (vt_num <= 0) {
            return plibc_set_errno(EINVAL);
        }
        return terminal_operation(
            fd,
            request == VT_ACTIVATE ? VFS_TTY_IOCTL_VT_ACTIVATE : VFS_TTY_IOCTL_VT_WAITACTIVE,
            (uint64_t)(unsigned int)vt_num,
            NULL,
            NULL,
            0,
            NULL
        );
    }
    case FBIOGET_FSCREENINFO: {
        va_start(arguments, request);
        struct fb_fix_screeninfo *fix = va_arg(arguments, struct fb_fix_screeninfo *);
        va_end(arguments);
        if (fix == NULL) {
            return plibc_set_errno(EFAULT);
        }
        return terminal_operation(fd, VFS_TTY_IOCTL_FB_GET_FIX, 0, NULL, fix, sizeof(*fix), NULL);
    }
    case FBIOGET_VSCREENINFO: {
        va_start(arguments, request);
        struct fb_var_screeninfo *var = va_arg(arguments, struct fb_var_screeninfo *);
        va_end(arguments);
        if (var == NULL) {
            return plibc_set_errno(EFAULT);
        }
        return terminal_operation(fd, VFS_TTY_IOCTL_FB_GET_VAR, 0, NULL, var, sizeof(*var), NULL);
    }
    case FBIOPUT_VSCREENINFO: {
        va_start(arguments, request);
        const struct fb_var_screeninfo *var = va_arg(arguments, const struct fb_var_screeninfo *);
        va_end(arguments);
        if (var == NULL) {
            return plibc_set_errno(EFAULT);
        }
        return terminal_operation(fd, VFS_TTY_IOCTL_FB_PUT_VAR, 0, var, NULL, sizeof(*var), NULL);
    }
    case EVIOCGNAME_64: {
        va_start(arguments, request);
        char *buf = va_arg(arguments, char *);
        va_end(arguments);
        if (buf == NULL) {
            return plibc_set_errno(EFAULT);
        }
        return terminal_operation(fd, VFS_TTY_IOCTL_EV_GET_NAME, 0, NULL, buf, 64U, NULL);
    }
    default:
        return plibc_set_errno(ENOTTY);
    }
}

int openpty(
    int *amaster,
    int *aslave,
    char *name,
    const struct termios *termp,
    const struct winsize *winp
);

int openpty(
    int *amaster,
    int *aslave,
    char *name,
    const struct termios *termp,
    const struct winsize *winp
)
{
    char slave_name[32];
    int master;
    int slave;
    int rc;

    if (amaster == NULL || aslave == NULL) {
        return plibc_set_errno(EFAULT);
    }
    master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) {
        return -1;
    }
    if (grantpt(master) != 0 || unlockpt(master) != 0) {
        int saved = errno;
        (void)close(master);
        return plibc_set_errno(saved);
    }
    rc = ptsname_r(master, slave_name, sizeof(slave_name));
    if (rc != 0) {
        (void)close(master);
        return plibc_set_errno(rc);
    }
    slave = open(slave_name, O_RDWR | O_NOCTTY);
    if (slave < 0) {
        int saved = errno;
        (void)close(master);
        return plibc_set_errno(saved);
    }
    if (termp != NULL) {
        (void)tcsetattr(slave, TCSANOW, termp);
    }
    if (winp != NULL) {
        (void)tcsetwinsize(slave, winp);
    }
    if (name != NULL) {
        strcpy(name, slave_name);
    }
    *amaster = master;
    *aslave = slave;
    return 0;
}
