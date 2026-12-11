#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_time_core.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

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

static bool tim_clock_is_thread_tag(clockid_t clockid)
{
    uint32_t raw = (uint32_t)clockid;

    return (raw & MICROS_CLOCK_TAG_MASK) == MICROS_CLOCK_THREAD_TAG;
}

static bool tim_clock_is_pid_tag(clockid_t clockid)
{
    uint32_t raw = (uint32_t)clockid;

    return (raw & MICROS_CLOCK_TAG_MASK) == MICROS_CLOCK_PID_TAG
        && (raw & MICROS_CLOCK_ID_MASK) != 0U;
}

static bool tim_clock_is_cpu_clock(clockid_t clockid)
{
    return clockid == CLOCK_PROCESS_CPUTIME_ID
        || clockid == CLOCK_THREAD_CPUTIME_ID
        || tim_clock_is_pid_tag(clockid)
        || tim_clock_is_thread_tag(clockid);
}

int clock_gettime(clockid_t clockid, struct timespec *tp)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;
    uint32_t raw = (uint32_t)clockid;

    if (tp == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    if (clockid == CLOCK_THREAD_CPUTIME_ID) {
        uint64_t cpu_ns = 0U;

        if (micros_runtime_thread_cputime(0U, &cpu_ns) != MICROS_SYSCALL_ABI_OK) {
            return micros_posix_set_errno(EINVAL);
        }
        tim_ns_to_ts(cpu_ns, tp);
        return 0;
    }
    if (tim_clock_is_thread_tag(clockid)) {
        uint64_t cpu_ns = 0U;
        int rc;

        if (
            micros_posix_pthread_hooks == NULL
            || micros_posix_pthread_hooks->thread_cputime_hook == NULL
        ) {
            return micros_posix_set_errno(EINVAL);
        }
        rc = micros_posix_pthread_hooks->thread_cputime_hook(clockid, true, &cpu_ns);
        if (rc != 0) {
            return micros_posix_set_errno(rc);
        }
        tim_ns_to_ts(cpu_ns, tp);
        return 0;
    }
    if ((clockid < 0 || clockid > CLOCK_PROCESS_CPUTIME_ID) && !tim_clock_is_pid_tag(clockid)) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_clock_gettime(raw, &tr);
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
    uint32_t raw = (uint32_t)clockid;

    if (clockid == CLOCK_THREAD_CPUTIME_ID) {
        if (res != NULL) {
            res->tv_sec = 0;
            res->tv_nsec = (long)MICROS_CLOCK_RESOLUTION_NS;
        }
        return 0;
    }
    if (tim_clock_is_thread_tag(clockid)) {
        int rc;

        if (
            micros_posix_pthread_hooks == NULL
            || micros_posix_pthread_hooks->thread_cputime_hook == NULL
        ) {
            return micros_posix_set_errno(EINVAL);
        }
        rc = micros_posix_pthread_hooks->thread_cputime_hook(clockid, false, NULL);
        if (rc != 0) {
            return micros_posix_set_errno(rc);
        }
        if (res != NULL) {
            res->tv_sec = 0;
            res->tv_nsec = (long)MICROS_CLOCK_RESOLUTION_NS;
        }
        return 0;
    }
    if ((clockid < 0 || clockid > CLOCK_PROCESS_CPUTIME_ID) && !tim_clock_is_pid_tag(clockid)) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_clock_getres(raw, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK || tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, tr.result);
    }
    if (res != NULL) {
        res->tv_sec = (time_t)tr.sec;
        res->tv_nsec = (long)tr.nsec;
    }
    return 0;
}

int clock_getcpuclockid(pid_t pid, clockid_t *clock_id)
{
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (clock_id == NULL) {
        return EINVAL;
    }
    if (pid < 0 || (uint64_t)pid > (uint64_t)MICROS_CLOCK_ID_MASK) {
        return ESRCH;
    }
    err = micros_application_clock_getcpuclockid((uint32_t)pid, &tr);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_errno_from_client(err);
    }
    if (tr.result != MICROS_PM_RESULT_OK) {
        return micros_posix_errno_from_pm(tr.result);
    }
    *clock_id = (clockid_t)tr.value_u32;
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

enum {
    TIM_THREAD_ID_BASE = 0x10000,
    TIM_THREAD_MAX = 8,
};

struct tim_thread_slot {
    bool in_use;
    bool armed;
    bool abstime;
    bool has_attr;
    bool watcher_running;
    clockid_t clockid;
    uint32_t slot_gen;
    uint32_t watcher_gen;
    uint32_t generation;
    uint64_t deadline_ns;
    uint64_t interval_ns;
    int overruns;
    int notify_kind;
    int notify_signo;
    void (*notify_fn)(union sigval);
    union sigval notify_val;
    pthread_attr_t notify_attr;
    pthread_t watcher_tid;
};

struct tim_cb_args {
    void (*fn)(union sigval);
    union sigval val;
};

struct tim_watcher_args {
    struct tim_thread_slot *slot;
    uint32_t slot_gen;
    uint32_t watcher_gen;
};

static struct tim_thread_slot *tim_thread_slots;
static uint32_t tim_slots_lock;
static uint64_t tim_tz_lock_owner;

static void tim_slots_acquire(void)
{
    for (uint32_t spins = 0;;) {
        uint32_t expected = 0U;

        if (__atomic_compare_exchange_n(
                &tim_slots_lock, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            return;
        }
        if (++spins >= 64U) {
            spins = 0U;
            (void)micros_runtime_thread_yield();
        }
    }
}

static void tim_slots_release(void)
{
    __atomic_store_n(&tim_slots_lock, 0U, __ATOMIC_RELEASE);
}

static void tim_atfork_child(void)
{
    __atomic_store_n(&tim_tz_lock_owner, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&tim_slots_lock, 0U, __ATOMIC_RELAXED);
    if (tim_thread_slots == NULL) {
        return;
    }
    for (int i = 0; i < TIM_THREAD_MAX; ++i) {
        tim_thread_slots[i].in_use = false;
        tim_thread_slots[i].armed = false;
        tim_thread_slots[i].watcher_running = false;
        tim_thread_slots[i].deadline_ns = 0;
        tim_thread_slots[i].interval_ns = 0;
        tim_thread_slots[i].overruns = 0;
        ++tim_thread_slots[i].slot_gen;
        ++tim_thread_slots[i].watcher_gen;
    }
}

static struct tim_thread_slot *tim_thread_lookup(timer_t timerid)
{
    if (
        tim_thread_slots == NULL
        || timerid < TIM_THREAD_ID_BASE
        || timerid >= TIM_THREAD_ID_BASE + TIM_THREAD_MAX
    ) {
        return NULL;
    }
    struct tim_thread_slot *s = &tim_thread_slots[timerid - TIM_THREAD_ID_BASE];

    return s->in_use ? s : NULL;
}

static clockid_t tim_effective_clock_for(clockid_t clockid, bool abstime)
{
    if (tim_clock_is_cpu_clock(clockid)) {
        return clockid;
    }
    return (clockid == CLOCK_REALTIME && abstime)
        ? CLOCK_REALTIME : CLOCK_MONOTONIC;
}

static clockid_t tim_slot_effective_clock(const struct tim_thread_slot *s)
{
    return tim_effective_clock_for(s->clockid, s->abstime);
}

static bool tim_now_ns_checked(clockid_t clk, uint64_t *ns_out)
{
    struct timespec ts = {0, 0};

    if (clock_gettime(clk, &ts) != 0) {
        return false;
    }
    *ns_out = (uint64_t)ts.tv_sec * MICROS_CLOCK_NS_PER_SEC + (uint64_t)ts.tv_nsec;
    return true;
}

static void *tim_notify_trampoline(void *arg)
{
    struct tim_cb_args *cb = (struct tim_cb_args *)arg;
    void (*fn)(union sigval) = cb->fn;
    union sigval val = cb->val;

    free(cb);
    fn(val);
    return NULL;
}

static void tim_dispatch_callback(
    void (*fn)(union sigval),
    union sigval val,
    bool has_attr,
    const pthread_attr_t *notify_attr
)
{
    struct tim_cb_args *cb = (struct tim_cb_args *)malloc(sizeof(*cb));
    pthread_attr_t attr;
    pthread_t tid;

    if (cb == NULL) {
        fn(val);
        return;
    }
    cb->fn = fn;
    cb->val = val;
    if (has_attr && notify_attr != NULL) {
        attr = *notify_attr;
    } else {
        (void)pthread_attr_init(&attr);
    }
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&tid, &attr, tim_notify_trampoline, cb) != 0) {
        free(cb);
        fn(val);
    }
}

static void tim_watcher_cleanup(void *arg)
{
    struct tim_watcher_args *wa = (struct tim_watcher_args *)arg;

    tim_slots_acquire();
    wa->slot->watcher_running = false;
    tim_slots_release();
    free(wa);
}

static void *tim_thread_watcher(void *arg)
{
    struct tim_watcher_args *wa = (struct tim_watcher_args *)arg;
    struct tim_thread_slot *s = wa->slot;
    uint32_t my_slot_gen = wa->slot_gen;
    uint32_t my_watcher_gen = wa->watcher_gen;

    pthread_cleanup_push(tim_watcher_cleanup, wa);
    for (;;) {
        uint64_t step_ns = 0;
        int cb_kind = SIGEV_NONE;
        int cb_signo = 0;
        void (*cb_fn)(union sigval) = NULL;
        union sigval cb_val = {0};
        bool cb_has_attr = false;
        pthread_attr_t cb_attr;
        uint32_t gen;
        bool stop = false;
        bool expired_now = false;

        pthread_testcancel();
        tim_slots_acquire();
        if (
            !s->in_use
            || s->slot_gen != my_slot_gen
            || s->watcher_gen != my_watcher_gen
            || !s->armed
        ) {
            tim_slots_release();
            break;
        }
        gen = s->generation;
        clockid_t eff_clk = tim_slot_effective_clock(s);
        tim_slots_release();

        uint64_t now = 0U;
        bool now_ok = tim_now_ns_checked(eff_clk, &now);

        tim_slots_acquire();
        if (
            !s->in_use
            || s->slot_gen != my_slot_gen
            || s->watcher_gen != my_watcher_gen
            || !s->armed
        ) {
            tim_slots_release();
            break;
        }
        if (s->generation != gen) {
            tim_slots_release();
            continue;
        }
        if (!now_ok) {
            s->armed = false;
            s->deadline_ns = 0;
            tim_slots_release();
            break;
        }

        if (now >= s->deadline_ns) {
            uint64_t overdue = now - s->deadline_ns;

            expired_now = true;
            cb_kind = s->notify_kind;
            cb_signo = s->notify_signo;
            cb_fn = s->notify_fn;
            cb_val = s->notify_val;
            cb_has_attr = s->has_attr;
            cb_attr = s->notify_attr;
            if (s->interval_ns == 0) {
                s->armed = false;
                s->deadline_ns = 0;
                __atomic_store_n(&s->overruns, 0, __ATOMIC_RELAXED);
            } else {
                uint64_t missed = overdue / s->interval_ns;
                uint64_t periods = missed + 1U;
                int ov = missed > (uint64_t)INT32_MAX ? (int)INT32_MAX : (int)missed;

                __atomic_store_n(&s->overruns, ov, __ATOMIC_RELAXED);
                if (
                    periods == 0
                    || periods > UINT64_MAX / s->interval_ns
                    || UINT64_MAX - s->deadline_ns < periods * s->interval_ns
                ) {
                    s->armed = false;
                    s->deadline_ns = 0;
                    s->interval_ns = 0;
                } else {
                    s->deadline_ns += periods * s->interval_ns;
                }
            }
            stop = !s->in_use || s->slot_gen != my_slot_gen
                || s->watcher_gen != my_watcher_gen || !s->armed;
        } else {
            uint64_t rem = s->deadline_ns - now;

            step_ns = rem < UINT64_C(2000000) ? rem : UINT64_C(2000000);
        }
        tim_slots_release();
        if (expired_now) {
            if (cb_kind == SIGEV_THREAD && cb_fn != NULL) {
                tim_dispatch_callback(cb_fn, cb_val, cb_has_attr, &cb_attr);
            } else if (cb_kind == SIGEV_SIGNAL && cb_signo > 0) {
                (void)sigqueue(getpid(), cb_signo, cb_val);
            }
            if (stop) {
                break;
            }
            continue;
        }
        {
            struct timespec req;

            tim_ns_to_ts(step_ns, &req);
            (void)clock_nanosleep(CLOCK_MONOTONIC, 0, &req, NULL);
        }
        tim_slots_acquire();
        stop = !s->in_use || s->slot_gen != my_slot_gen
            || s->watcher_gen != my_watcher_gen
            || (s->generation != gen && !s->armed);
        tim_slots_release();
        if (stop) {
            break;
        }
    }
    pthread_cleanup_pop(1);
    return NULL;
}

int timer_create(
    clockid_t clockid,
    struct sigevent *restrict sevp,
    timer_t *restrict timerid
)
{
    uint32_t signo = 0;
    uint64_t sival = 0;
    bool is_cpu_clk = tim_clock_is_cpu_clock(clockid);
    bool use_watcher = is_cpu_clk;
    clockid_t bound_clk = clockid;
    int notify_kind = SIGEV_SIGNAL;
    int notify_signo = SIGALRM;
    union sigval notify_val = {0};
    struct micros_application_time_result tr = {0};
    enum micros_application_client_error err;

    if (timerid == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    if (!is_cpu_clk && clockid != CLOCK_REALTIME && clockid != CLOCK_MONOTONIC) {
        return micros_posix_set_errno(EINVAL);
    }
    if (is_cpu_clk) {
        struct timespec probe = {0, 0};

        if (clockid == CLOCK_THREAD_CPUTIME_ID) {
            int rc = pthread_getcpuclockid(pthread_self(), &bound_clk);

            if (rc != 0) {
                return micros_posix_set_errno(EINVAL);
            }
        }
        if (clock_gettime(bound_clk, &probe) != 0) {
            return micros_posix_set_errno(EINVAL);
        }
    }
    if (sevp != NULL) {
        if (sevp->sigev_notify == SIGEV_NONE) {
            signo = MICROS_TIMER_SIGEV_NONE;
            notify_kind = SIGEV_NONE;
            notify_signo = 0;
        } else if (sevp->sigev_notify == SIGEV_SIGNAL) {
            if (sevp->sigev_signo < 1 || sevp->sigev_signo >= NSIG) {
                return micros_posix_set_errno(EINVAL);
            }
            signo = (uint32_t)sevp->sigev_signo;
            sival = (uint64_t)(uintptr_t)sevp->sigev_value.sival_ptr;
            notify_kind = SIGEV_SIGNAL;
            notify_signo = sevp->sigev_signo;
            notify_val = sevp->sigev_value;
        } else if (sevp->sigev_notify == SIGEV_THREAD) {
            if (sevp->sigev_notify_function == NULL) {
                return micros_posix_set_errno(EINVAL);
            }
            notify_kind = SIGEV_THREAD;
            notify_signo = 0;
            notify_val = sevp->sigev_value;
            use_watcher = true;
        } else {
            return micros_posix_set_errno(EINVAL);
        }
    }
    if (use_watcher) {
        int slot_idx = -1;

        tim_slots_acquire();
        if (tim_thread_slots == NULL) {
            tim_slots_release();
            struct tim_thread_slot *fresh = (struct tim_thread_slot *)calloc(
                TIM_THREAD_MAX, sizeof(*fresh)
            );
            if (fresh == NULL) {
                return micros_posix_set_errno(ENOMEM);
            }
            tim_slots_acquire();
            if (tim_thread_slots == NULL) {
                __atomic_store_n(&tim_thread_slots, fresh, __ATOMIC_RELEASE);
                micros_posix_time_atfork_child_hook = tim_atfork_child;
            } else {
                free(fresh);
            }
        }
        for (int tries = 0; tries < 64 && slot_idx < 0; ++tries) {
            for (int i = 0; i < TIM_THREAD_MAX; ++i) {
                if (!tim_thread_slots[i].in_use && !tim_thread_slots[i].watcher_running) {
                    slot_idx = i;
                    break;
                }
            }
            if (slot_idx < 0) {
                tim_slots_release();
                (void)sched_yield();
                tim_slots_acquire();
            }
        }
        if (slot_idx < 0) {
            tim_slots_release();
            return micros_posix_set_errno(EAGAIN);
        }
        struct tim_thread_slot *s = &tim_thread_slots[slot_idx];
        uint32_t next_slot_gen = s->slot_gen + 1U;
        uint32_t next_watcher_gen = s->watcher_gen + 1U;

        memset(s, 0, sizeof(*s));
        s->slot_gen = next_slot_gen;
        s->watcher_gen = next_watcher_gen;
        s->clockid = bound_clk;
        s->notify_kind = notify_kind;
        s->notify_signo = notify_signo;
        s->notify_val = notify_val;
        if (sevp == NULL) {
            s->notify_val.sival_int = (int)(TIM_THREAD_ID_BASE + slot_idx);
        }
        if (notify_kind == SIGEV_THREAD && sevp != NULL) {
            s->notify_fn = sevp->sigev_notify_function;
            if (sevp->sigev_notify_attributes != NULL) {
                s->has_attr = true;
                s->notify_attr = *sevp->sigev_notify_attributes;
            }
        }
        __atomic_store_n(&s->in_use, true, __ATOMIC_RELEASE);
        tim_slots_release();
        *timerid = (timer_t)(TIM_THREAD_ID_BASE + slot_idx);
        return 0;
    }
    err = micros_application_timer_create_sival((uint32_t)clockid, signo, sival, &tr);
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
    if (timerid >= TIM_THREAD_ID_BASE) {
        bool new_abstime = (flags & TIMER_ABSTIME) != 0;
        uint32_t saved_slot_gen = 0U;
        clockid_t base_clk = CLOCK_MONOTONIC;
        bool was_armed = false;
        bool old_abstime = false;
        uint64_t old_deadline = 0U;
        uint64_t old_interval = 0U;
        uint64_t new_now = 0U;
        uint64_t old_now = 0U;
        bool old_now_ok = false;

        tim_slots_acquire();
        struct tim_thread_slot *s = tim_thread_lookup(timerid);

        if (s == NULL) {
            tim_slots_release();
            return micros_posix_set_errno(EINVAL);
        }
        saved_slot_gen = s->slot_gen;
        base_clk = s->clockid;
        was_armed = s->armed;
        old_abstime = s->abstime;
        old_deadline = s->deadline_ns;
        old_interval = s->interval_ns;
        tim_slots_release();

        clockid_t new_eff = tim_effective_clock_for(base_clk, new_abstime);
        clockid_t old_eff = tim_effective_clock_for(base_clk, old_abstime);

        if (val_ns != 0 && !tim_now_ns_checked(new_eff, &new_now)) {
            return micros_posix_set_errno(EINVAL);
        }
        if (old_value != NULL && was_armed) {
            if (val_ns != 0 && old_eff == new_eff) {
                old_now = new_now;
                old_now_ok = true;
            } else {
                old_now_ok = tim_now_ns_checked(old_eff, &old_now);
            }
        }

        tim_slots_acquire();
        s = tim_thread_lookup(timerid);
        if (s == NULL || s->slot_gen != saved_slot_gen) {
            tim_slots_release();
            return micros_posix_set_errno(EINVAL);
        }
        if (old_value != NULL) {
            if (was_armed && old_now_ok) {
                uint64_t rem = old_deadline > old_now ? old_deadline - old_now : 0U;

                tim_ns_to_ts(rem, &old_value->it_value);
                tim_ns_to_ts(old_interval, &old_value->it_interval);
            } else {
                old_value->it_value = (struct timespec){0, 0};
                old_value->it_interval = (struct timespec){0, 0};
            }
        }
        ++s->generation;
        __atomic_store_n(&s->overruns, 0, __ATOMIC_RELAXED);
        if (val_ns == 0) {
            s->armed = false;
            s->deadline_ns = 0;
            s->interval_ns = 0;
            tim_slots_release();
            return 0;
        }
        s->abstime = new_abstime;
        s->interval_ns = int_ns;
        s->deadline_ns = new_abstime
            ? val_ns
            : (UINT64_MAX - new_now < val_ns ? UINT64_MAX : new_now + val_ns);
        s->armed = true;
        if (!s->watcher_running) {
            struct tim_watcher_args *wa = (struct tim_watcher_args *)malloc(sizeof(*wa));
            pthread_attr_t wattr;

            if (wa == NULL) {
                s->armed = false;
                tim_slots_release();
                return micros_posix_set_errno(ENOMEM);
            }
            ++s->watcher_gen;
            wa->slot = s;
            wa->slot_gen = s->slot_gen;
            wa->watcher_gen = s->watcher_gen;
            (void)pthread_attr_init(&wattr);
            (void)pthread_attr_setdetachstate(&wattr, PTHREAD_CREATE_DETACHED);
            s->watcher_running = true;
            pthread_t wtid = 0;
            tim_slots_release();
            if (pthread_create(&wtid, &wattr, tim_thread_watcher, wa) != 0) {
                free(wa);
                tim_slots_acquire();
                s->watcher_running = false;
                s->armed = false;
                tim_slots_release();
                return micros_posix_set_errno(EAGAIN);
            }
            tim_slots_acquire();
            s->watcher_tid = wtid;
            tim_slots_release();
            return 0;
        }
        tim_slots_release();
        return 0;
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
    if (timerid >= TIM_THREAD_ID_BASE) {
        bool armed = false;
        clockid_t eff = CLOCK_MONOTONIC;
        uint64_t deadline = 0U;
        uint64_t interval = 0U;

        tim_slots_acquire();
        struct tim_thread_slot *s = tim_thread_lookup(timerid);

        if (s == NULL) {
            tim_slots_release();
            return micros_posix_set_errno(EINVAL);
        }
        armed = s->armed;
        eff = tim_slot_effective_clock(s);
        deadline = s->deadline_ns;
        interval = s->interval_ns;
        tim_slots_release();
        if (armed) {
            uint64_t now = 0U;

            if (!tim_now_ns_checked(eff, &now)) {
                return micros_posix_set_errno(EINVAL);
            }
            uint64_t rem = deadline > now ? deadline - now : 0U;

            tim_ns_to_ts(rem, &curr_value->it_value);
            tim_ns_to_ts(interval, &curr_value->it_interval);
        } else {
            curr_value->it_value = (struct timespec){0, 0};
            curr_value->it_interval = (struct timespec){0, 0};
        }
        return 0;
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
    if (timerid >= TIM_THREAD_ID_BASE) {
        struct tim_thread_slot *slots = __atomic_load_n(&tim_thread_slots, __ATOMIC_ACQUIRE);

        if (slots == NULL || timerid >= TIM_THREAD_ID_BASE + TIM_THREAD_MAX) {
            return micros_posix_set_errno(EINVAL);
        }
        struct tim_thread_slot *s = &slots[timerid - TIM_THREAD_ID_BASE];

        if (!__atomic_load_n(&s->in_use, __ATOMIC_ACQUIRE)) {
            return micros_posix_set_errno(EINVAL);
        }
        return __atomic_load_n(&s->overruns, __ATOMIC_RELAXED);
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
    if (timerid >= TIM_THREAD_ID_BASE) {
        pthread_t cancel_tid = 0;
        bool had_watcher = false;

        tim_slots_acquire();
        struct tim_thread_slot *s = tim_thread_lookup(timerid);

        if (s == NULL) {
            tim_slots_release();
            return micros_posix_set_errno(EINVAL);
        }
        __atomic_store_n(&s->in_use, false, __ATOMIC_RELEASE);
        s->armed = false;
        ++s->slot_gen;
        ++s->watcher_gen;
        ++s->generation;
        if (s->watcher_running && s->watcher_tid != 0) {
            cancel_tid = s->watcher_tid;
            had_watcher = true;
        }
        tim_slots_release();
        if (had_watcher) {
            (void)pthread_cancel(cancel_tid);
            (void)sched_yield();
        }
        return 0;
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

/* ---- Calendar broken-down time & POSIX TZ (ADR-0194) ---- */

static char tim_tz_std_buf[MICROS_TZ_NAME_CAPACITY] = "UTC";
static char tim_tz_dst_buf[MICROS_TZ_NAME_CAPACITY] = "";
char *tzname[2] = {tim_tz_std_buf, tim_tz_dst_buf};
long timezone = 0;
int daylight = 0;

static struct micros_tz_state tim_tz_state;
static char tim_tz_env_cache[128];
static bool tim_tz_env_cached;
static bool tim_tz_env_was_set;
static bool tim_tz_initialized;
static struct tm tim_static_tm;
static char tim_static_asctime_buf[32];

static uint64_t tim_self_owner(void)
{
    if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->thread_key_hook != NULL) {
        return micros_posix_pthread_hooks->thread_key_hook() + UINT64_C(1);
    }
    return UINT64_C(1);
}

static void tim_tz_lock(void)
{
    uint64_t self = tim_self_owner();

    micros_posix_time_atfork_child_hook = tim_atfork_child;
    if (__atomic_load_n(&tim_tz_lock_owner, __ATOMIC_RELAXED) == self) {
        return;
    }
    for (uint32_t spins = 0;;) {
        uint64_t expected = 0U;

        if (__atomic_compare_exchange_n(
                &tim_tz_lock_owner, &expected, self, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            return;
        }
        if (++spins >= 64U) {
            spins = 0U;
            (void)micros_runtime_thread_yield();
        }
    }
}

static void tim_tz_unlock(void)
{
    __atomic_store_n(&tim_tz_lock_owner, 0U, __ATOMIC_RELEASE);
}

static void tim_refresh_tz_locked(bool force)
{
    const char *env = getenv("TZ");

    if (!force && tim_tz_initialized && tim_tz_env_cached) {
        if (env == NULL && !tim_tz_env_was_set) {
            return;
        }
        if (env != NULL && tim_tz_env_was_set && strcmp(env, tim_tz_env_cache) == 0) {
            return;
        }
    }
    micros_tz_parse(env, &tim_tz_state);
    memcpy(tim_tz_std_buf, tim_tz_state.std_name, sizeof(tim_tz_std_buf));
    memcpy(tim_tz_dst_buf, tim_tz_state.dst_name, sizeof(tim_tz_dst_buf));
    tzname[0] = tim_tz_std_buf;
    tzname[1] = tim_tz_dst_buf;
    timezone = (long)tim_tz_state.std_offset;
    daylight = tim_tz_state.has_dst ? 1 : 0;
    if (env == NULL) {
        tim_tz_env_was_set = false;
        tim_tz_env_cache[0] = '\0';
        tim_tz_env_cached = true;
    } else {
        size_t len = strlen(env);

        if (len < sizeof(tim_tz_env_cache)) {
            memcpy(tim_tz_env_cache, env, len + 1U);
            tim_tz_env_was_set = true;
            tim_tz_env_cached = true;
        } else {
            tim_tz_env_cached = false;
        }
    }
    tim_tz_initialized = true;
}

static void tim_snapshot_tz(struct micros_tz_state *out)
{
    tim_tz_lock();
    tim_refresh_tz_locked(false);
    *out = tim_tz_state;
    tim_tz_unlock();
}

static void tim_from_core(const struct micros_tm *src, struct tm *dst, const char *zone_override)
{
    dst->tm_sec = src->tm_sec;
    dst->tm_min = src->tm_min;
    dst->tm_hour = src->tm_hour;
    dst->tm_mday = src->tm_mday;
    dst->tm_mon = src->tm_mon;
    dst->tm_year = src->tm_year;
    dst->tm_wday = src->tm_wday;
    dst->tm_yday = src->tm_yday;
    dst->tm_isdst = src->tm_isdst;
    dst->tm_gmtoff = src->tm_gmtoff;
    dst->tm_zone = zone_override != NULL ? zone_override : src->tm_zone;
}

static void tim_to_core(const struct tm *src, struct micros_tm *dst)
{
    dst->tm_sec = src->tm_sec;
    dst->tm_min = src->tm_min;
    dst->tm_hour = src->tm_hour;
    dst->tm_mday = src->tm_mday;
    dst->tm_mon = src->tm_mon;
    dst->tm_year = src->tm_year;
    dst->tm_wday = src->tm_wday;
    dst->tm_yday = src->tm_yday;
    dst->tm_isdst = src->tm_isdst;
    dst->tm_gmtoff = src->tm_gmtoff;
    dst->tm_zone = src->tm_zone;
}

void tzset(void)
{
    tim_tz_lock();
    tim_refresh_tz_locked(true);
    tim_tz_unlock();
}

clock_t clock(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0) {
        return (clock_t)-1;
    }
    if (ts.tv_sec < 0 || ts.tv_sec > (time_t)(INT64_MAX / 1000000LL - 1)) {
        return (clock_t)-1;
    }
    return (clock_t)((int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000L));
}

double difftime(time_t time1, time_t time0)
{
    if (time1 >= time0) {
        return (double)((uint64_t)time1 - (uint64_t)time0);
    }
    return -(double)((uint64_t)time0 - (uint64_t)time1);
}

int timespec_get(struct timespec *ts, int base)
{
    if (base != TIME_UTC || ts == NULL) {
        return 0;
    }
    return clock_gettime(CLOCK_REALTIME, ts) == 0 ? base : 0;
}

struct tm *gmtime_r(const time_t *restrict timer, struct tm *restrict result)
{
    struct micros_tm core;
    int rc;

    if (timer == NULL || result == NULL) {
        errno = EINVAL;
        return NULL;
    }
    rc = micros_time_gmtime((int64_t)*timer, &core);
    if (rc != 0) {
        errno = rc;
        return NULL;
    }
    tim_from_core(&core, result, "UTC");
    return result;
}

struct tm *gmtime(const time_t *timer)
{
    return gmtime_r(timer, &tim_static_tm);
}

struct tm *localtime_r(const time_t *restrict timer, struct tm *restrict result)
{
    struct micros_tz_state tz;
    struct micros_tm core;
    int rc;

    if (timer == NULL || result == NULL) {
        errno = EINVAL;
        return NULL;
    }
    tim_snapshot_tz(&tz);
    rc = micros_time_localtime((int64_t)*timer, &tz, &core);
    if (rc != 0) {
        errno = rc;
        return NULL;
    }
    tim_from_core(&core, result, core.tm_isdst > 0 ? tim_tz_dst_buf : tim_tz_std_buf);
    return result;
}

struct tm *localtime(const time_t *timer)
{
    return localtime_r(timer, &tim_static_tm);
}

time_t mktime(struct tm *timeptr)
{
    struct micros_tz_state tz;
    struct micros_tm core;
    int64_t utc = 0;
    int rc;

    if (timeptr == NULL) {
        errno = EINVAL;
        return (time_t)-1;
    }
    tim_snapshot_tz(&tz);
    tim_to_core(timeptr, &core);
    rc = micros_time_mktime(&core, &tz, &utc);
    if (rc != 0) {
        errno = rc;
        return (time_t)-1;
    }
    tim_from_core(&core, timeptr, core.tm_isdst > 0 ? tim_tz_dst_buf : tim_tz_std_buf);
    return (time_t)utc;
}

time_t timegm(struct tm *timeptr)
{
    struct micros_tm core;
    int64_t utc = 0;
    int rc;

    if (timeptr == NULL) {
        errno = EINVAL;
        return (time_t)-1;
    }
    tim_to_core(timeptr, &core);
    rc = micros_time_timegm(&core, &utc);
    if (rc != 0) {
        errno = rc;
        return (time_t)-1;
    }
    tim_from_core(&core, timeptr, "UTC");
    return (time_t)utc;
}

char *asctime_r(const struct tm *restrict tm, char *restrict buf)
{
    struct micros_tm core;
    int rc;

    if (tm == NULL || buf == NULL) {
        errno = EINVAL;
        return NULL;
    }
    tim_to_core(tm, &core);
    rc = micros_time_asctime(&core, buf, 26U);
    if (rc != 0) {
        errno = rc;
        return NULL;
    }
    return buf;
}

char *asctime(const struct tm *timeptr)
{
    return asctime_r(timeptr, tim_static_asctime_buf);
}

char *ctime_r(const time_t *clock_val, char *buf)
{
    struct tm local;

    if (clock_val == NULL || buf == NULL) {
        errno = EINVAL;
        return NULL;
    }
    if (localtime_r(clock_val, &local) == NULL) {
        return NULL;
    }
    return asctime_r(&local, buf);
}

char *ctime(const time_t *clock_val)
{
    return ctime_r(clock_val, tim_static_asctime_buf);
}

size_t strftime(
    char *restrict s,
    size_t maxsize,
    const char *restrict format,
    const struct tm *restrict timeptr
)
{
    struct micros_tz_state tz;
    struct micros_tm core;

    if (s == NULL || maxsize == 0 || format == NULL || timeptr == NULL) {
        return 0;
    }
    tim_snapshot_tz(&tz);
    tim_to_core(timeptr, &core);
    return micros_time_strftime(s, maxsize, format, &core, &tz);
}

size_t strftime_l(
    char *restrict s,
    size_t maxsize,
    const char *restrict format,
    const struct tm *restrict timeptr,
    locale_t locale
)
{
    (void)locale;
    return strftime(s, maxsize, format, timeptr);
}

void micros_posix_sleep_1ms(void)
{
    struct timespec ts = {.tv_sec = 0, .tv_nsec = 1000000L};

    (void)clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, NULL);
}
