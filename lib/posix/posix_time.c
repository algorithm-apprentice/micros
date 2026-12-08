#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <signal.h>
#include <sys/time.h>
#include <time.h>

static bool tim_ts_to_ns(const struct timespec *ts, uint64_t *ns_out)
{
    if (ts == NULL || ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000L) {
        return false;
    }
    if ((uint64_t)ts->tv_sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC) {
        return false;
    }
    {
        uint64_t s_ns = (uint64_t)ts->tv_sec * MICROS_CLOCK_NS_PER_SEC;

        if (s_ns > (uint64_t)INT64_MAX - (uint64_t)ts->tv_nsec) {
            return false;
        }
        *ns_out = s_ns + (uint64_t)ts->tv_nsec;
        return true;
    }
}

static bool tim_tv_to_ns(const struct timeval *tv, uint64_t *ns_out)
{
    if (tv == NULL || tv->tv_sec < 0 || tv->tv_usec < 0 || tv->tv_usec >= 1000000L) {
        return false;
    }
    if ((uint64_t)tv->tv_sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC) {
        return false;
    }
    {
        uint64_t s_ns = (uint64_t)tv->tv_sec * MICROS_CLOCK_NS_PER_SEC;
        uint64_t u_ns = (uint64_t)tv->tv_usec * UINT64_C(1000);

        if (s_ns > (uint64_t)INT64_MAX - u_ns) {
            return false;
        }
        *ns_out = s_ns + u_ns;
        return true;
    }
}

static void tim_ns_to_ts(uint64_t ns, struct timespec *ts)
{
    ts->tv_sec = (time_t)(ns / MICROS_CLOCK_NS_PER_SEC);
    ts->tv_nsec = (long)(ns % MICROS_CLOCK_NS_PER_SEC);
}

static void tim_ns_to_tv(uint64_t ns, struct timeval *tv)
{
    tv->tv_sec = (time_t)(ns / MICROS_CLOCK_NS_PER_SEC);
    tv->tv_usec = (suseconds_t)((ns % MICROS_CLOCK_NS_PER_SEC) / UINT64_C(1000));
}

int clock_gettime(clockid_t clockid, struct timespec *tp)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (tp == NULL || clockid < 0 || clockid > CLOCK_THREAD_CPUTIME_ID) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_clock_gettime((uint32_t)clockid, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK || tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    tp->tv_sec = (time_t)tr.sec;
    tp->tv_nsec = (long)tr.nsec;
    return 0;
}

int clock_settime(clockid_t clockid, const struct timespec *tp)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;
    uint64_t ignored;

    if (clockid != CLOCK_REALTIME || !tim_ts_to_ns(tp, &ignored)) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_clock_settime(
        (uint32_t)clockid, (uint64_t)tp->tv_sec, (uint64_t)tp->tv_nsec, &tr
    );
    if (err != MICROS_APPLICATION_CLIENT_OK || tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    return 0;
}

int clock_getres(clockid_t clockid, struct timespec *res)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (clockid < 0 || clockid > CLOCK_THREAD_CPUTIME_ID) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_clock_getres((uint32_t)clockid, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK || tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    if (res != NULL) {
        res->tv_sec = (time_t)tr.sec;
        res->tv_nsec = (long)tr.nsec;
    }
    return 0;
}

int micros_posix_raw_clock_nanosleep(
    clockid_t clockid,
    int flags,
    const struct timespec *rqtp,
    struct timespec *rmtp
)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err = micros_application_clock_nanosleep(
        (uint32_t)clockid, (uint32_t)flags, (uint64_t)rqtp->tv_sec, (uint64_t)rqtp->tv_nsec, &tr
    );

    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_errno_from_client(err);
    }
    if (tr.result == MICROS_PM_RESULT_INTERRUPTED) {
        if (rmtp != NULL && (flags & TIMER_ABSTIME) == 0) {
            rmtp->tv_sec = (time_t)tr.sec;
            rmtp->tv_nsec = (long)tr.nsec;
        }
        return EINTR;
    }
    if (tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_errno_from_pm(tr.result);
    }
    return 0;
}

int clock_nanosleep(
    clockid_t clockid,
    int flags,
    const struct timespec *rqtp,
    struct timespec *rmtp
)
{
    uint64_t ignored;

    if (
        (clockid != CLOCK_REALTIME && clockid != CLOCK_MONOTONIC)
        || (flags & ~TIMER_ABSTIME) != 0
        || !tim_ts_to_ns(rqtp, &ignored)
    ) {
        return EINVAL;
    }
    if (micros_posix_pthread_hooks != NULL) {
        return micros_posix_pthread_hooks->sleep_hook(clockid, flags, rqtp, rmtp);
    }
    return micros_posix_raw_clock_nanosleep(clockid, flags, rqtp, rmtp);
}

int nanosleep(const struct timespec *rqtp, struct timespec *rmtp)
{
    int ret = clock_nanosleep(CLOCK_REALTIME, 0, rqtp, rmtp);

    if (ret != 0) {
        return micros_posix_set_errno(ret);
    }
    return 0;
}

int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
    struct timespec ts;

    (void)tz;
    if (tv == NULL) {
        return 0;
    }
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return -1;
    }
    tv->tv_sec = ts.tv_sec;
    tv->tv_usec = ts.tv_nsec / 1000L;
    return 0;
}

time_t time(time_t *tloc)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return (time_t)-1;
    }
    if (tloc != NULL) {
        *tloc = ts.tv_sec;
    }
    return ts.tv_sec;
}

int setitimer(
    int which,
    const struct itimerval *restrict new_value,
    struct itimerval *restrict old_value
)
{
    uint64_t val_ns = 0;
    uint64_t int_ns = 0;
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (
        (which != ITIMER_REAL && which != ITIMER_VIRTUAL && which != ITIMER_PROF)
        || new_value == NULL
        || !tim_tv_to_ns(&new_value->it_value, &val_ns)
        || !tim_tv_to_ns(&new_value->it_interval, &int_ns)
    ) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_setitimer((uint32_t)which, val_ns, int_ns, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK || tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    if (old_value != NULL) {
        tim_ns_to_tv(tr.sec, &old_value->it_value);
        tim_ns_to_tv(tr.nsec, &old_value->it_interval);
    }
    return 0;
}

int getitimer(int which, struct itimerval *curr_value)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (
        (which != ITIMER_REAL && which != ITIMER_VIRTUAL && which != ITIMER_PROF)
        || curr_value == NULL
    ) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_getitimer((uint32_t)which, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK || tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    tim_ns_to_tv(tr.sec, &curr_value->it_value);
    tim_ns_to_tv(tr.nsec, &curr_value->it_interval);
    return 0;
}

int timer_create(
    clockid_t clockid,
    struct sigevent *restrict sevp,
    timer_t *restrict timerid
)
{
    uint32_t signo = 0;
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (timerid == NULL || (clockid != CLOCK_REALTIME && clockid != CLOCK_MONOTONIC)) {
        return micros_posix_set_errno(EINVAL);
    }
    if (sevp != NULL) {
        if (sevp->sigev_notify == SIGEV_NONE) {
            signo = MICROS_TIMER_SIGEV_NONE;
        } else if (sevp->sigev_notify == SIGEV_SIGNAL) {
            if (sevp->sigev_signo < 1 || sevp->sigev_signo >= NSIG) {
                return micros_posix_set_errno(EINVAL);
            }
            signo = (uint32_t)sevp->sigev_signo;
        } else {
            return micros_posix_set_errno(EINVAL);
        }
    }
    err = micros_application_timer_create((uint32_t)clockid, signo, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK || tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    *timerid = (timer_t)tr.value_u32;
    return 0;
}

int timer_settime(
    timer_t timerid,
    int flags,
    const struct itimerspec *restrict new_value,
    struct itimerspec *restrict old_value
)
{
    uint64_t val_ns = 0;
    uint64_t int_ns = 0;
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (
        timerid <= 0
        || (flags & ~TIMER_ABSTIME) != 0
        || new_value == NULL
        || !tim_ts_to_ns(&new_value->it_value, &val_ns)
        || !tim_ts_to_ns(&new_value->it_interval, &int_ns)
    ) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_timer_settime((uint32_t)timerid, (uint32_t)flags, val_ns, int_ns, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    if (tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(
            err, tr.result == MICROS_PM_RESULT_NOT_FOUND ? MICROS_PM_RESULT_MALFORMED : tr.result
        );
    }
    if (old_value != NULL) {
        tim_ns_to_ts(tr.sec, &old_value->it_value);
        tim_ns_to_ts(tr.nsec, &old_value->it_interval);
    }
    return 0;
}

int timer_gettime(timer_t timerid, struct itimerspec *curr_value)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (timerid <= 0 || curr_value == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_timer_gettime((uint32_t)timerid, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    if (tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(
            err, tr.result == MICROS_PM_RESULT_NOT_FOUND ? MICROS_PM_RESULT_MALFORMED : tr.result
        );
    }
    tim_ns_to_ts(tr.sec, &curr_value->it_value);
    tim_ns_to_ts(tr.nsec, &curr_value->it_interval);
    return 0;
}

int timer_getoverrun(timer_t timerid)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (timerid <= 0) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_timer_getoverrun((uint32_t)timerid, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    if (tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(
            err, tr.result == MICROS_PM_RESULT_NOT_FOUND ? MICROS_PM_RESULT_MALFORMED : tr.result
        );
    }
    return (int)tr.value_u32;
}

int timer_delete(timer_t timerid)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (timerid <= 0) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_timer_delete((uint32_t)timerid, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    if (tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(
            err, tr.result == MICROS_PM_RESULT_NOT_FOUND ? MICROS_PM_RESULT_MALFORMED : tr.result
        );
    }
    return 0;
}

int micros_posix_timed_wait_step(
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime,
    sig_atomic_t signal_epoch
)
{
    if (micros_posix_pthread_hooks != NULL) {
        if (micros_posix_pthread_hooks->cancel_pending()) {
            return -1;
        }
        if (micros_posix_signal_epoch != signal_epoch) {
            return EINTR;
        }
        int wrc = micros_posix_pthread_hooks->wait_step_hook(clock_id, has_timeout, abstime);

        if (wrc != 0) {
            return wrc;
        }
        if (micros_posix_pthread_hooks->cancel_pending()) {
            return -1;
        }
        return micros_posix_signal_epoch != signal_epoch ? EINTR : 0;
    }
    struct timespec slice = {.tv_sec = 0, .tv_nsec = 2000000L};

    if (micros_posix_signal_epoch != signal_epoch) {
        return EINTR;
    }
    if (has_timeout) {
        struct timespec now;

        if (clock_gettime(clock_id, &now) != 0) {
            return errno;
        }
        if (now.tv_sec > abstime->tv_sec
            || (now.tv_sec == abstime->tv_sec && now.tv_nsec >= abstime->tv_nsec)) {
            return ETIMEDOUT;
        }
        uint64_t dsec = (uint64_t)abstime->tv_sec - (uint64_t)now.tv_sec;
        int64_t dnsec = abstime->tv_nsec - now.tv_nsec;

        if (dnsec < 0) {
            if (dsec == 0) {
                return ETIMEDOUT;
            }
            --dsec;
            dnsec += 1000000000L;
        }
        if (dsec == 0 && dnsec <= 0) {
            return ETIMEDOUT;
        }
        if (dsec == 0 && dnsec < slice.tv_nsec) {
            slice.tv_nsec = dnsec;
        }
    }
    int sres = micros_posix_raw_clock_nanosleep(CLOCK_MONOTONIC, 0, &slice, NULL);
    if (sres != 0) {
        return sres;
    }
    return micros_posix_signal_epoch != signal_epoch ? EINTR : 0;
}

int micros_posix_fail_wait(int werr)
{
    if (werr < 0) {
        micros_posix_testcancel_if_active();
        return micros_posix_set_errno(EINTR);
    }
    return micros_posix_set_errno(werr);
}

void micros_posix_sleep_1ms(void)
{
    struct timespec ts = {.tv_sec = 0, .tv_nsec = 1000000L};

    (void)clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, NULL);
}
