#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef MICROS_BSD_HOST_TEST
#include "include/bsd/sys/event.h"
#else
#include <sys/event.h>
#endif

enum {
    BSD_KQ_CAPACITY = 8,
    BSD_KQ_EVENTS_PER_QUEUE = 16,
};

struct bsd_kq_item {
    bool in_use;
    bool enabled;
    struct kevent kev;
    off_t last_size;
    time_t last_mtime_sec;
    long last_mtime_nsec;
    nlink_t last_nlink;
};

struct bsd_kq_table {
    bool in_use;
    int fd;
    dev_t fd_dev;
    ino_t fd_ino;
    struct bsd_kq_item items[BSD_KQ_EVENTS_PER_QUEUE];
};

static struct bsd_kq_table bsd_kqueues[BSD_KQ_CAPACITY];

static bool bsd_kq_slot_live(const struct bsd_kq_table *tbl)
{
    struct stat st;

    if (!tbl->in_use) {
        return false;
    }
    if (fcntl(tbl->fd, F_GETFD) < 0 || fstat(tbl->fd, &st) != 0) {
        return false;
    }
    return st.st_dev == tbl->fd_dev && st.st_ino == tbl->fd_ino;
}

static struct bsd_kq_table *bsd_kq_find(int kq)
{
    if (kq < 0) {
        return NULL;
    }
    for (size_t i = 0U; i < BSD_KQ_CAPACITY; ++i) {
        if (bsd_kqueues[i].in_use && bsd_kqueues[i].fd == kq) {
            if (!bsd_kq_slot_live(&bsd_kqueues[i])) {
                memset(&bsd_kqueues[i], 0, sizeof(bsd_kqueues[i]));
                return NULL;
            }
            return &bsd_kqueues[i];
        }
    }
    return NULL;
}

int kqueue(void)
{
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    struct stat st;

    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &st) != 0) {
        (void)close(fd);
        return -1;
    }
    for (size_t i = 0U; i < BSD_KQ_CAPACITY; ++i) {
        if (!bsd_kqueues[i].in_use || bsd_kqueues[i].fd == fd || !bsd_kq_slot_live(&bsd_kqueues[i])) {
            memset(&bsd_kqueues[i], 0, sizeof(bsd_kqueues[i]));
            bsd_kqueues[i].in_use = true;
            bsd_kqueues[i].fd = fd;
            bsd_kqueues[i].fd_dev = st.st_dev;
            bsd_kqueues[i].fd_ino = st.st_ino;
            return fd;
        }
    }
    (void)close(fd);
    errno = EMFILE;
    return -1;
}

static void bsd_kq_snapshot_stat(struct bsd_kq_item *it)
{
    struct stat st;

    if (fstat((int)it->kev.ident, &st) == 0) {
        it->last_size = st.st_size;
        it->last_mtime_sec = st.st_mtim.tv_sec;
        it->last_mtime_nsec = st.st_mtim.tv_nsec;
        it->last_nlink = st.st_nlink;
    }
}

static int bsd_kq_apply_change(struct bsd_kq_table *tbl, const struct kevent *ch)
{
    struct bsd_kq_item *slot = NULL;
    struct bsd_kq_item *free_slot = NULL;

    if (
        ch->filter != EVFILT_READ
        && ch->filter != EVFILT_WRITE
        && ch->filter != EVFILT_VNODE
    ) {
        errno = EINVAL;
        return -1;
    }
    for (size_t i = 0U; i < BSD_KQ_EVENTS_PER_QUEUE; ++i) {
        if (
            tbl->items[i].in_use
            && tbl->items[i].kev.ident == ch->ident
            && tbl->items[i].kev.filter == ch->filter
        ) {
            slot = &tbl->items[i];
            break;
        }
        if (!tbl->items[i].in_use && free_slot == NULL) {
            free_slot = &tbl->items[i];
        }
    }
    if ((ch->flags & EV_DELETE) != 0U) {
        if (slot == NULL) {
            errno = ENOENT;
            return -1;
        }
        memset(slot, 0, sizeof(*slot));
        return 0;
    }
    if ((ch->flags & EV_ADD) != 0U) {
        if (slot == NULL) {
            if (free_slot == NULL) {
                errno = ENOMEM;
                return -1;
            }
            slot = free_slot;
            memset(slot, 0, sizeof(*slot));
            slot->in_use = true;
            slot->enabled = true;
        }
        slot->kev = *ch;
        if ((ch->flags & EV_DISABLE) != 0U) {
            slot->enabled = false;
        } else if ((ch->flags & EV_ENABLE) != 0U) {
            slot->enabled = true;
        }
        if (ch->filter == EVFILT_VNODE) {
            bsd_kq_snapshot_stat(slot);
        }
        return 0;
    }
    if (slot == NULL) {
        errno = ENOENT;
        return -1;
    }
    if ((ch->flags & EV_ENABLE) != 0U) {
        slot->enabled = true;
    }
    if ((ch->flags & EV_DISABLE) != 0U) {
        slot->enabled = false;
    }
    return 0;
}

static ssize_t bsd_kq_collect(
    struct bsd_kq_table *tbl,
    struct kevent *eventlist,
    size_t nevents,
    int poll_ms,
    bool *polled
)
{
    struct pollfd pfds[BSD_KQ_EVENTS_PER_QUEUE];
    size_t pmap[BSD_KQ_EVENTS_PER_QUEUE];
    nfds_t nfds = 0U;
    size_t out = 0U;

    *polled = false;
    for (size_t i = 0U; i < BSD_KQ_EVENTS_PER_QUEUE && out < nevents; ++i) {
        struct bsd_kq_item *it = &tbl->items[i];
        struct stat st;

        if (!it->in_use || !it->enabled) {
            continue;
        }
        if (it->kev.filter == EVFILT_VNODE) {
            if (fstat((int)it->kev.ident, &st) == 0) {
                uint32_t fired = 0U;

                if (st.st_size > it->last_size) {
                    fired |= NOTE_EXTEND | NOTE_WRITE;
                } else if (
                    st.st_size < it->last_size
                    || st.st_mtim.tv_sec != it->last_mtime_sec
                    || st.st_mtim.tv_nsec != it->last_mtime_nsec
                ) {
                    fired |= NOTE_WRITE;
                }
                if (st.st_nlink == 0U && it->last_nlink != 0U) {
                    fired |= NOTE_DELETE;
                }
                fired &= it->kev.fflags;
                if (fired != 0U) {
                    struct kevent ev = it->kev;

                    ev.fflags = fired;
                    ev.data = 0;
                    eventlist[out++] = ev;
                    it->last_size = st.st_size;
                    it->last_mtime_sec = st.st_mtim.tv_sec;
                    it->last_mtime_nsec = st.st_mtim.tv_nsec;
                    it->last_nlink = st.st_nlink;
                    if ((it->kev.flags & EV_ONESHOT) != 0U) {
                        memset(it, 0, sizeof(*it));
                    }
                }
            }
        } else if (it->kev.filter == EVFILT_READ || it->kev.filter == EVFILT_WRITE) {
            if (it->kev.filter == EVFILT_READ && fstat((int)it->kev.ident, &st) == 0 && S_ISREG(st.st_mode)) {
                off_t cur = lseek((int)it->kev.ident, 0, SEEK_CUR);

                if (cur >= 0 && st.st_size > cur) {
                    struct kevent ev = it->kev;

                    ev.data = (int64_t)(st.st_size - cur);
                    eventlist[out++] = ev;
                    if ((it->kev.flags & EV_ONESHOT) != 0U) {
                        memset(it, 0, sizeof(*it));
                    }
                }
                continue;
            }
            pfds[nfds].fd = (int)it->kev.ident;
            pfds[nfds].events = (it->kev.filter == EVFILT_READ) ? POLLIN : POLLOUT;
            pfds[nfds].revents = 0;
            pmap[nfds] = i;
            ++nfds;
        }
    }
    if (out > 0U || nfds == 0U) {
        return (ssize_t)out;
    }
    *polled = true;
    {
        int prc = poll(pfds, nfds, poll_ms);

        if (prc < 0) {
            return -1;
        }
        if (prc == 0) {
            return 0;
        }
    }
    for (nfds_t j = 0U; j < nfds && out < nevents; ++j) {
        if (pfds[j].revents == 0) {
            continue;
        }
        struct bsd_kq_item *it = &tbl->items[pmap[j]];
        struct kevent ev = it->kev;

        if ((pfds[j].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
            ev.flags |= EV_EOF;
        }
        if ((pfds[j].revents & POLLNVAL) != 0) {
            ev.flags |= EV_ERROR;
            ev.data = EBADF;
            eventlist[out++] = ev;
            memset(it, 0, sizeof(*it));
            continue;
        }
        ev.data = ((pfds[j].revents & (POLLIN | POLLOUT)) != 0) ? 1 : 0;
        eventlist[out++] = ev;
        if ((it->kev.flags & EV_ONESHOT) != 0U) {
            memset(it, 0, sizeof(*it));
        }
    }
    return (ssize_t)out;
}

int kevent(
    int kq,
    const struct kevent *changelist,
    size_t nchanges,
    struct kevent *eventlist,
    size_t nevents,
    const struct timespec *timeout
)
{
    struct bsd_kq_table *tbl = bsd_kq_find(kq);
    int64_t rem_ms = -1;

    if (tbl == NULL) {
        errno = EBADF;
        return -1;
    }
    if (changelist != NULL) {
        for (size_t i = 0U; i < nchanges; ++i) {
            if (bsd_kq_apply_change(tbl, &changelist[i]) != 0) {
                return -1;
            }
        }
    }
    if (eventlist == NULL || nevents == 0U) {
        return 0;
    }
    if (timeout != NULL) {
        if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 || timeout->tv_nsec >= 1000000000L) {
            errno = EINVAL;
            return -1;
        }
        if (timeout->tv_sec > (INT64_MAX / 1000) - 2) {
            rem_ms = INT64_MAX;
        } else {
            rem_ms = (int64_t)timeout->tv_sec * 1000 + (int64_t)(timeout->tv_nsec / 1000000L);
        }
    }
    for (;;) {
        int slice = (rem_ms < 0 || rem_ms > 50) ? 50 : (int)rem_ms;
        bool polled = false;
        ssize_t got = bsd_kq_collect(tbl, eventlist, nevents, slice, &polled);

        if (got < 0) {
            return -1;
        }
        if (got > 0 || rem_ms == 0) {
            return (int)got;
        }
        if (!polled) {
            struct timespec ts = { 0, (long)slice * 1000000L };

            if (nanosleep(&ts, NULL) != 0) {
                return -1;
            }
        }
        if (rem_ms > 0) {
            rem_ms = (rem_ms > slice) ? (rem_ms - slice) : 0;
        }
    }
}
