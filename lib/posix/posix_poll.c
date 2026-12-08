#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

static bool timespec_is_valid(const struct timespec *ts)
{
    return ts->tv_sec >= 0 && ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000L;
}

static void timespec_add_sat(
    const struct timespec *a, const struct timespec *b, struct timespec *out
)
{
    int64_t sec = a->tv_sec;
    int64_t nsec = a->tv_nsec + b->tv_nsec;

    if (nsec >= 1000000000L) {
        nsec -= 1000000000L;
        if (sec == INT64_MAX) {
            out->tv_sec = INT64_MAX;
            out->tv_nsec = 999999999L;
            return;
        }
        ++sec;
    }
    if (b->tv_sec > INT64_MAX - sec) {
        out->tv_sec = INT64_MAX;
        out->tv_nsec = 999999999L;
        return;
    }
    out->tv_sec = sec + b->tv_sec;
    out->tv_nsec = nsec;
}

static bool timespec_reached(const struct timespec *now, const struct timespec *deadline)
{
    return now->tv_sec > deadline->tv_sec
        || (now->tv_sec == deadline->tv_sec && now->tv_nsec >= deadline->tv_nsec);
}

static struct timespec timespec_remaining_capped(
    const struct timespec *now, const struct timespec *deadline, int64_t max_nsec
)
{
    int64_t dsec = deadline->tv_sec - now->tv_sec;
    int64_t dnsec = deadline->tv_nsec - now->tv_nsec;

    if (dnsec < 0) {
        --dsec;
        dnsec += 1000000000L;
    }
    if (dsec < 0 || (dsec == 0 && dnsec <= 0)) {
        return (struct timespec){.tv_sec = 0, .tv_nsec = 0};
    }
    if (dsec > 0 || dnsec > max_nsec) {
        return (struct timespec){.tv_sec = 0, .tv_nsec = max_nsec};
    }
    return (struct timespec){.tv_sec = 0, .tv_nsec = dnsec};
}

static int poll_sleep_monotonic(const struct timespec *slice, sig_atomic_t signal_epoch)
{
    int rc;

    if (micros_posix_signal_epoch != signal_epoch) {
        return micros_posix_set_errno(EINTR);
    }
    rc = clock_nanosleep(CLOCK_MONOTONIC, 0, slice, NULL);
    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    if (micros_posix_signal_epoch != signal_epoch) {
        return micros_posix_set_errno(EINTR);
    }
    return 0;
}

static int poll_validate_args(
    struct pollfd fds[], nfds_t nfds, const struct timespec *timeout
)
{
    if (nfds > 1024UL) {
        return micros_posix_set_errno(EINVAL);
    }
    if (nfds != 0 && fds == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (timeout != NULL && !timespec_is_valid(timeout)) {
        return micros_posix_set_errno(EINVAL);
    }
    return 0;
}

static int poll_core(
    struct pollfd fds[], nfds_t nfds, const struct timespec *timeout, sig_atomic_t signal_epoch
)
{
    uint16_t want_in = 0;
    uint16_t want_out = 0;
    uint16_t check_valid = 0;
    bool has_oor_nval = false;
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    uint16_t got_in = 0;
    uint16_t got_out = 0;
    uint16_t got_hup = 0;
    uint16_t got_err = 0;
    uint16_t got_nval = 0;
    int ready_count = 0;

    for (nfds_t i = 0; i < nfds; ++i) {
        fds[i].revents = 0;
        if (fds[i].fd < 0) {
            continue;
        }
        if (fds[i].fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
            has_oor_nval = true;
            continue;
        }
        uint16_t bit = (uint16_t)(1U << (unsigned int)fds[i].fd);

        check_valid |= bit;
        if ((fds[i].events & (POLLIN | POLLRDNORM)) != 0) {
            want_in |= bit;
        }
        if ((fds[i].events & (POLLOUT | POLLWRNORM)) != 0) {
            want_out |= bit;
        }
    }
    if (check_valid == 0 && !has_oor_nval) {
        if (micros_posix_signal_epoch != signal_epoch) {
            return micros_posix_set_errno(EINTR);
        }
        if (timeout == NULL) {
            return pause();
        }
        if (timeout->tv_sec == 0 && timeout->tv_nsec == 0) {
            return 0;
        }
        struct timespec now;
        struct timespec deadline;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            return -1;
        }
        timespec_add_sat(&now, timeout, &deadline);
        for (;;) {
            if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
                return -1;
            }
            if (timespec_reached(&now, &deadline)) {
                return 0;
            }
            struct timespec slice = timespec_remaining_capped(&now, &deadline, 500000000L);

            if (slice.tv_sec == 0 && slice.tv_nsec == 0) {
                return 0;
            }
            if (poll_sleep_monotonic(&slice, signal_epoch) != 0) {
                return -1;
            }
        }
    }
    if (has_oor_nval || (timeout != NULL && timeout->tv_sec == 0 && timeout->tv_nsec == 0)) {
        if (check_valid != 0) {
            err = micros_application_poll(want_in, want_out, check_valid, 0, &res);
            if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
                return micros_posix_fail_vfs(err, res.result);
            }
        }
    } else if (timeout == NULL) {
        uint32_t poll_flags = micros_posix_pthread_hooks != NULL ? 0U : MICROS_VFS_POLL_BLOCK;

        for (;;) {
            micros_posix_testcancel_if_active();
            if (micros_posix_signal_epoch != signal_epoch) {
                return micros_posix_set_errno(EINTR);
            }
            err = micros_application_poll(
                want_in, want_out, check_valid, poll_flags, &res
            );
            if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_OK
                && poll_flags == 0U && (res.position | res.count) == 0) {
                struct timespec slice = {.tv_sec = 0, .tv_nsec = 2000000L};

                if (poll_sleep_monotonic(&slice, signal_epoch) != 0) {
                    return -1;
                }
                continue;
            }
            if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_AGAIN) {
                struct timespec slice = {.tv_sec = 0, .tv_nsec = 5000000L};

                if (poll_sleep_monotonic(&slice, signal_epoch) != 0) {
                    return -1;
                }
                continue;
            }
            if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
                return micros_posix_fail_vfs(err, res.result);
            }
            break;
        }
    } else {
        struct timespec now;
        struct timespec deadline;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            return -1;
        }
        timespec_add_sat(&now, timeout, &deadline);
        for (;;) {
            err = micros_application_poll(want_in, want_out, check_valid, 0, &res);
            if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
                return micros_posix_fail_vfs(err, res.result);
            }
            if ((res.position | res.count) != 0) {
                break;
            }
            if (micros_posix_signal_epoch != signal_epoch) {
                return micros_posix_set_errno(EINTR);
            }
            if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
                return -1;
            }
            if (timespec_reached(&now, &deadline)) {
                return 0;
            }
            struct timespec slice = timespec_remaining_capped(&now, &deadline, 5000000L);

            if (slice.tv_sec == 0 && slice.tv_nsec == 0) {
                return 0;
            }
            if (poll_sleep_monotonic(&slice, signal_epoch) != 0) {
                return -1;
            }
        }
    }
    got_in = (uint16_t)(res.position & UINT64_C(0xffff));
    got_out = (uint16_t)((res.position >> 16) & UINT64_C(0xffff));
    got_hup = (uint16_t)((res.position >> 32) & UINT64_C(0xffff));
    got_err = (uint16_t)((res.position >> 48) & UINT64_C(0xffff));
    got_nval = (uint16_t)(res.count & UINT64_C(0xffff));
    for (nfds_t i = 0; i < nfds; ++i) {
        if (fds[i].fd < 0) {
            continue;
        }
        if (fds[i].fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
            fds[i].revents = POLLNVAL;
            ++ready_count;
            continue;
        }
        uint16_t bit = (uint16_t)(1U << (unsigned int)fds[i].fd);
        unsigned int rev = 0;

        if ((got_nval & bit) != 0) {
            rev = POLLNVAL;
        } else {
            if ((got_in & bit) != 0) {
                rev |= (unsigned int)fds[i].events & (POLLIN | POLLRDNORM);
            }
            if ((got_out & bit) != 0) {
                rev |= (unsigned int)fds[i].events & (POLLOUT | POLLWRNORM);
            }
            if ((got_hup & bit) != 0) {
                rev |= POLLHUP;
            }
            if ((got_err & bit) != 0) {
                rev |= POLLERR;
            }
        }
        fds[i].revents = (short)rev;
        if (rev != 0) {
            ++ready_count;
        }
    }
    return ready_count;
}

int poll(struct pollfd fds[], nfds_t nfds, int timeout)
{
    sig_atomic_t epoch = micros_posix_signal_epoch;
    struct timespec ts;

    if (timeout < 0) {
        if (poll_validate_args(fds, nfds, NULL) != 0) {
            return -1;
        }
        return poll_core(fds, nfds, NULL, epoch);
    }
    ts.tv_sec = timeout / 1000;
    ts.tv_nsec = (long)(timeout % 1000) * 1000000L;
    if (poll_validate_args(fds, nfds, &ts) != 0) {
        return -1;
    }
    return poll_core(fds, nfds, &ts, epoch);
}

int ppoll(
    struct pollfd fds[],
    nfds_t nfds,
    const struct timespec *restrict timeout,
    const sigset_t *restrict sigmask
)
{
    sig_atomic_t epoch;
    sigset_t saved;
    int rc;

    if (poll_validate_args(fds, nfds, timeout) != 0) {
        return -1;
    }
    if (sigmask != NULL && timeout == NULL) {
        bool any_nonneg = false;

        for (nfds_t i = 0; i < nfds; ++i) {
            if (fds[i].fd >= 0) {
                any_nonneg = true;
                break;
            }
        }
        if (!any_nonneg) {
            for (nfds_t i = 0; i < nfds; ++i) {
                fds[i].revents = 0;
            }
            return sigsuspend(sigmask);
        }
    }
    epoch = micros_posix_signal_epoch;
    if (sigmask != NULL && sigprocmask(SIG_SETMASK, sigmask, &saved) != 0) {
        return -1;
    }
    rc = poll_core(fds, nfds, timeout, epoch);
    if (sigmask != NULL) {
        int saved_errno = errno;

        (void)sigprocmask(SIG_SETMASK, &saved, NULL);
        errno = saved_errno;
    }
    return rc;
}

int pselect(
    int nfds,
    fd_set *restrict readfds,
    fd_set *restrict writefds,
    fd_set *restrict exceptfds,
    const struct timespec *restrict timeout,
    const sigset_t *restrict sigmask
)
{
    struct pollfd pfds[MICROS_SPAWN_DESCRIPTOR_CAPACITY];
    nfds_t count = 0;
    uint16_t except_only_mask = 0;
    fd_set orig_r = {{0}};
    fd_set orig_w = {{0}};
    fd_set orig_e = {{0}};
    int rc;
    int ready_bits = 0;

    if (nfds < 0 || nfds > FD_SETSIZE) {
        return micros_posix_set_errno(EINVAL);
    }
    if (timeout != NULL && !timespec_is_valid(timeout)) {
        return micros_posix_set_errno(EINVAL);
    }
    if (readfds != NULL) {
        orig_r = *readfds;
    }
    if (writefds != NULL) {
        orig_w = *writefds;
    }
    if (exceptfds != NULL) {
        orig_e = *exceptfds;
    }
    for (int fd = 0; fd < nfds; ++fd) {
        short ev = 0;
        bool in_e = FD_ISSET(fd, &orig_e) != 0;

        if (FD_ISSET(fd, &orig_r)) {
            ev |= POLLIN;
        }
        if (FD_ISSET(fd, &orig_w)) {
            ev |= POLLOUT;
        }
        if (ev == 0 && !in_e) {
            continue;
        }
        if (fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
            return micros_posix_set_errno(EBADF);
        }
        if (ev == 0) {
            except_only_mask |= (uint16_t)(1U << (unsigned int)fd);
            continue;
        }
        pfds[count].fd = fd;
        pfds[count].events = ev;
        pfds[count].revents = 0;
        ++count;
    }
    if (except_only_mask != 0) {
        struct micros_application_vfs_result probe = {0};
        enum micros_application_client_error err = micros_application_poll(
            0, 0, except_only_mask, 0, &probe
        );

        if (err != MICROS_APPLICATION_CLIENT_OK || probe.result != MICROS_VFS_RESULT_OK) {
            return micros_posix_fail_vfs(err, probe.result);
        }
        if (probe.count != 0) {
            return micros_posix_set_errno(EBADF);
        }
    }
    rc = ppoll(pfds, count, timeout, sigmask);
    if (rc < 0) {
        return -1;
    }
    for (nfds_t i = 0; i < count; ++i) {
        if ((pfds[i].revents & POLLNVAL) != 0) {
            return micros_posix_set_errno(EBADF);
        }
    }
    if (readfds != NULL) {
        FD_ZERO(readfds);
    }
    if (writefds != NULL) {
        FD_ZERO(writefds);
    }
    if (exceptfds != NULL) {
        FD_ZERO(exceptfds);
    }
    for (nfds_t i = 0; i < count; ++i) {
        int fd = pfds[i].fd;
        short rev = pfds[i].revents;

        if (readfds != NULL && FD_ISSET(fd, &orig_r) && (rev & (POLLIN | POLLHUP | POLLERR)) != 0) {
            FD_SET(fd, readfds);
            ++ready_bits;
        }
        if (writefds != NULL && FD_ISSET(fd, &orig_w) && (rev & (POLLOUT | POLLHUP | POLLERR)) != 0) {
            FD_SET(fd, writefds);
            ++ready_bits;
        }
    }
    return ready_bits;
}

int select(
    int nfds,
    fd_set *restrict readfds,
    fd_set *restrict writefds,
    fd_set *restrict exceptfds,
    struct timeval *restrict timeout
)
{
    struct timespec ts;

    if (timeout != NULL) {
        if (timeout->tv_sec < 0 || timeout->tv_usec < 0 || timeout->tv_usec >= 1000000L) {
            return micros_posix_set_errno(EINVAL);
        }
        ts.tv_sec = timeout->tv_sec;
        ts.tv_nsec = (long)timeout->tv_usec * 1000L;
        return pselect(nfds, readfds, writefds, exceptfds, &ts, NULL);
    }
    return pselect(nfds, readfds, writefds, exceptfds, NULL, NULL);
}
