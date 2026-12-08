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

_Static_assert(sizeof(struct termios) == sizeof(struct micros_termios_wire), "termios wire size");
_Static_assert(offsetof(struct termios, c_cc) == offsetof(struct micros_termios_wire, c_cc), "termios wire layout");
_Static_assert(NCCS == MICROS_TERMIOS_NCCS && VMIN == MICROS_TERMIOS_VMIN && VTIME == MICROS_TERMIOS_VTIME,
               "termios control indices");
_Static_assert(sizeof(struct winsize) == sizeof(struct micros_winsize_wire), "winsize wire size");

static int terminal_operation(
    int fd, uint32_t command, uint64_t argument, const void *input, void *output, size_t size,
    uint64_t *position
)
{
    struct micros_application_vfs_result result;
    struct micros_application_client *client = NULL;
    int slot;
    sig_atomic_t signal_epoch = micros_posix_signal_epoch;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (size != 0) {
        client = micros_posix_acquire_client(&slot);
        if (client == NULL) {
            return -1;
        }
        if (input != NULL) {
            memcpy(client->page, input, size);
        }
    }
    enum micros_application_client_error error;
    bool retrying = false;

    for (;;) {
        if (retrying && signal_epoch != micros_posix_signal_epoch) {
            if (client != NULL) {
                micros_posix_release_client(slot);
            }
            return micros_posix_set_errno(EINTR);
        }
        error = micros_application_tty_ioctl(
            client, (uint32_t)fd, command, argument, size,
            input != NULL ? MICROS_GRANT_PERMISSION_READ : MICROS_GRANT_PERMISSION_WRITE, &result
        );
        if (error != MICROS_APPLICATION_CLIENT_OK || result.result != MICROS_VFS_RESULT_TRY_DRAIN) {
            break;
        }
        const struct timespec pause = {.tv_nsec = 5000000L};

        if (signal_epoch != micros_posix_signal_epoch || nanosleep(&pause, NULL) != 0) {
            if (client != NULL) {
                micros_posix_release_client(slot);
            }
            return signal_epoch != micros_posix_signal_epoch ? micros_posix_set_errno(EINTR) : -1;
        }
        retrying = true;
    }
    if (error == MICROS_APPLICATION_CLIENT_OK && result.result == MICROS_VFS_RESULT_OK) {
        if (output != NULL) {
            bool string = command == MICROS_VFS_TTY_IOCTL_TTYNAME || command == MICROS_VFS_TTY_IOCTL_PTSNAME;

            if (result.count == 0 || result.count > size || result.position != 0
                || (string ? client->page[result.count - 1] != 0 : result.count != size)) {
                error = MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            } else {
                memcpy(output, client->page, result.count);
            }
        } else if (position != NULL) {
            *position = result.position;
        }
    }
    if (client != NULL) {
        micros_posix_release_client(slot);
    }
    return error == MICROS_APPLICATION_CLIENT_OK && result.result == MICROS_VFS_RESULT_OK
        ? 0 : micros_posix_fail_vfs(error, error == MICROS_APPLICATION_CLIENT_OK ? result.result : MICROS_VFS_RESULT_IO);
}

int tcgetattr(int fd, struct termios *attributes)
{
    if (attributes == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TCGETS, 0, NULL, attributes, sizeof(*attributes), NULL);
}

int tcsetattr(int fd, int action, const struct termios *attributes)
{
    if (action < TCSANOW || action > TCSAFLUSH) {
        return micros_posix_set_errno(EINVAL);
    }
    if (attributes == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TCSETS + (uint32_t)action, 0,
                              attributes, NULL, sizeof(*attributes), NULL);
}

int tcdrain(int fd)
{
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TCDRAIN, 0, NULL, NULL, 0, NULL);
}

int tcflush(int fd, int queue)
{
    if (queue < TCIFLUSH || queue > TCIOFLUSH) {
        return micros_posix_set_errno(EINVAL);
    }
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TCFLSH, (uint32_t)queue, NULL, NULL, 0, NULL);
}

int tcflow(int fd, int action)
{
    if (action < TCOOFF || action > TCION) {
        return micros_posix_set_errno(EINVAL);
    }
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TCFLOW, (uint32_t)action, NULL, NULL, 0, NULL);
}

int tcsendbreak(int fd, int duration)
{
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TCSBRK, duration != 0 ? 1U : 0U, NULL, NULL, 0, NULL);
}

int tcgetwinsize(int fd, struct winsize *winsize)
{
    if (winsize == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TIOCGWINSZ, 0, NULL, winsize, sizeof(*winsize), NULL);
}

int tcsetwinsize(int fd, const struct winsize *winsize)
{
    if (winsize == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TIOCSWINSZ, 0, winsize, NULL, sizeof(*winsize), NULL);
}

pid_t tcgetsid(int fd)
{
    uint64_t sid;

    if (terminal_operation(fd, MICROS_VFS_TTY_IOCTL_TCGETSID, 0, NULL, NULL, 0, &sid) != 0) {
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
        return micros_posix_set_errno(EINVAL);
    }
    attributes->c_ispeed = speed == B0 ? attributes->c_ospeed : speed;
    return 0;
}

int cfsetospeed(struct termios *attributes, speed_t speed)
{
    if (speed > B115200) {
        return micros_posix_set_errno(EINVAL);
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
    if (size > MICROS_VFS_TRANSFER_MAX) {
        size = MICROS_VFS_TRANSFER_MAX;
    }
    rc = terminal_operation(fd, command, 0, NULL, name, size, NULL);
    int error = rc == 0 ? 0 : errno;

    errno = saved_errno;
    return error;
}

int ttyname_r(int fd, char *name, size_t size)
{
    return terminal_name(fd, MICROS_VFS_TTY_IOCTL_TTYNAME, name, size);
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
        return micros_posix_set_errno(EINVAL);
    }
    return open("/dev/ptmx", flags);
}

int grantpt(int fd)
{
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_GRANTPT, 0, NULL, NULL, 0, NULL);
}

int unlockpt(int fd)
{
    return terminal_operation(fd, MICROS_VFS_TTY_IOCTL_UNLOCKPT, 0, NULL, NULL, 0, NULL);
}

int ptsname_r(int fd, char *name, size_t size)
{
    return terminal_name(fd, MICROS_VFS_TTY_IOCTL_PTSNAME, name, size);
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

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }

    switch (request) {
    case TIOCSCTTY: {
        va_start(arguments, request);
        int flag = va_arg(arguments, int);
        va_end(arguments);
        if (flag != 0) {
            return micros_posix_set_errno(EINVAL);
        }
        struct micros_application_pm_result result = {0};

        enum micros_application_client_error error = micros_application_tiocsctty((uint32_t)fd, &result);
        return error == MICROS_APPLICATION_CLIENT_OK && result.result == MICROS_PM_RESULT_OK
            ? 0 : micros_posix_fail_pm(error, result.result);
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
            return micros_posix_set_errno(EFAULT);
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
    default:
        return micros_posix_set_errno(ENOTTY);
    }
}
