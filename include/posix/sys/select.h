#ifndef _MICROS_POSIX_SYS_SELECT_H
#define _MICROS_POSIX_SYS_SELECT_H

#include <signal.h>
#include <stdint.h>
#include <sys/time.h>
#include <time.h>

#define FD_SETSIZE 64

typedef struct {
    uint64_t fds_bits[1];
} fd_set;

#define FD_ZERO(set) do { (set)->fds_bits[0] = 0; } while (0)
#define FD_SET(fd, set) \
    do { \
        if ((fd) >= 0 && (fd) < FD_SETSIZE) { \
            (set)->fds_bits[0] |= (UINT64_C(1) << (unsigned int)(fd)); \
        } \
    } while (0)
#define FD_CLR(fd, set) \
    do { \
        if ((fd) >= 0 && (fd) < FD_SETSIZE) { \
            (set)->fds_bits[0] &= ~(UINT64_C(1) << (unsigned int)(fd)); \
        } \
    } while (0)
#define FD_ISSET(fd, set) \
    (((fd) >= 0 && (fd) < FD_SETSIZE) \
        ? ((((set)->fds_bits[0] & (UINT64_C(1) << (unsigned int)(fd))) != 0) ? 1 : 0) \
        : 0)

int select(
    int nfds,
    fd_set *restrict readfds,
    fd_set *restrict writefds,
    fd_set *restrict exceptfds,
    struct timeval *restrict timeout
);
int pselect(
    int nfds,
    fd_set *restrict readfds,
    fd_set *restrict writefds,
    fd_set *restrict exceptfds,
    const struct timespec *restrict timeout,
    const sigset_t *restrict sigmask
);

#endif
