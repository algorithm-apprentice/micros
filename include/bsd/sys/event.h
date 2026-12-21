#ifndef _MICROS_BSD_SYS_EVENT_H
#define _MICROS_BSD_SYS_EVENT_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define EVFILT_READ   0
#define EVFILT_WRITE  1
#define EVFILT_VNODE  4
#define EVFILT_TIMER  7

#define EV_ADD        0x0001U
#define EV_DELETE     0x0002U
#define EV_ENABLE     0x0004U
#define EV_DISABLE    0x0008U
#define EV_ONESHOT    0x0010U
#define EV_CLEAR      0x0020U
#define EV_EOF        0x8000U
#define EV_ERROR      0x4000U

#define NOTE_DELETE   0x0001U
#define NOTE_WRITE    0x0002U
#define NOTE_EXTEND   0x0004U
#define NOTE_ATTRIB   0x0008U
#define NOTE_LINK     0x0010U
#define NOTE_RENAME   0x0020U
#define NOTE_REVOKE   0x0040U

struct kevent {
    uintptr_t ident;
    uint32_t filter;
    uint32_t flags;
    uint32_t fflags;
    int64_t data;
    void *udata;
};

#define EV_SET(kevp, a, b, c, d, e, f) \
    do { \
        struct kevent *__kevp = (kevp); \
        __kevp->ident = (uintptr_t)(a); \
        __kevp->filter = (uint32_t)(b); \
        __kevp->flags = (uint32_t)(c); \
        __kevp->fflags = (uint32_t)(d); \
        __kevp->data = (int64_t)(e); \
        __kevp->udata = (void *)(f); \
    } while (0)

int kqueue(void);
int kevent(
    int kq,
    const struct kevent *changelist,
    size_t nchanges,
    struct kevent *eventlist,
    size_t nevents,
    const struct timespec *timeout
);

#endif
