#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_pthread_core.h"
#include "lib/posix/posix_pthread_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum {
    PT_DEFAULT_STACK_SIZE = 16384,
    PT_DEFAULT_GUARD_SIZE = 4096,
    PT_ATFORK_MAX = 16,
};

enum pthread_slot_state {
    PT_FREE = 0,
    PT_RUNNABLE = 1,
    PT_EXITED = 2,
    PT_ZOMBIE_DETACHED = 3,
};

struct micros_pthread_ctx {
    uint64_t ra;
    uint64_t sp;
    uint64_t s[12];
};

_Static_assert(sizeof(struct micros_pthread_ctx) == 112, "ctx size must match assembly offsets");
_Static_assert(sizeof(pthread_once_t) == 8, "pthread_once_t must be 8 bytes per ADR-0177");

struct micros_pthread_tcb {
    struct micros_pthread_ctx ctx;
    enum pthread_slot_state state;
    uint32_t generation;
    pthread_t id;
    int thread_errno;
    volatile sig_atomic_t sig_epoch;
    bool detached;
    bool joiner_active;
    bool stack_owned;
    bool waiting;
    bool cancel_pending;
    int cancel_state;
    int cancel_type;
    void *map_base;
    size_t map_len;
    void *(*start_routine)(void *);
    void *start_arg;
    void *retval;
    sigset_t sig_mask;
    sigset_t sig_pending;
    struct __micros_pthread_cleanup_node *cleanup_top;
    struct micros_pthread_tls_values *tls;
};

struct pthread_atfork_entry {
    void (*prepare)(void);
    void (*parent)(void);
    void (*child)(void);
};

extern void micros_pthread_ctx_switch(
    struct micros_pthread_ctx *from,
    const struct micros_pthread_ctx *to
);

static struct micros_pthread_tcb *pthread_slots;
static struct micros_pthread_tcb *pthread_current;
static struct micros_pthread_tls_table pthread_tls_table;
static struct pthread_atfork_entry pthread_atfork_entries[PT_ATFORK_MAX];
static size_t pthread_atfork_count;
static uint32_t pthread_live_count;
static uint32_t pthread_idle_poll_streak;
static sigset_t pthread_pm_mask;
static bool pthread_initialized;

static size_t pt_align_page(size_t n)
{
    return (n + 4095U) & ~(size_t)4095U;
}

static uint32_t pt_slot_of(const struct micros_pthread_tcb *t)
{
    return (uint32_t)(t - pthread_slots);
}

static struct micros_pthread_tcb *pt_lookup(pthread_t tid)
{
    uint32_t slot;
    uint32_t gen;
    struct micros_pthread_tcb *t;

    if (!pthread_initialized || pthread_slots == NULL || tid == 0) {
        return NULL;
    }
    slot = (uint32_t)(tid & 0xffU);
    gen = (uint32_t)(tid >> 8);
    if (slot >= PTHREAD_THREADS_MAX || gen == 0) {
        return NULL;
    }
    t = &pthread_slots[slot];
    if (t->state == PT_FREE || t->generation != gen || t->id != tid) {
        return NULL;
    }
    return t;
}

static void pt_reap_zombies(void)
{
    if (pthread_slots == NULL) {
        return;
    }
    for (uint32_t i = 0; i < PTHREAD_THREADS_MAX; ++i) {
        struct micros_pthread_tcb *t = &pthread_slots[i];

        if (t->state == PT_ZOMBIE_DETACHED && t != pthread_current) {
            if (t->tls != NULL) {
                free(t->tls);
            }
            if (t->stack_owned && t->map_base != NULL) {
                (void)munmap(t->map_base, t->map_len);
            }
            uint32_t gen = t->generation;

            memset(t, 0, sizeof(*t));
            t->generation = gen;
            t->state = PT_FREE;
        }
    }
}

static void pt_sync_pm_mask(sigset_t mask)
{
    struct micros_application_sigprocmask_result res = {0};
    sigset_t clean = mask & MICROS_SIGNAL_ALL_MASK;

    (void)micros_application_sigprocmask(MICROS_SIG_SETMASK, clean, &res);
    pthread_pm_mask = clean;
}

static void pt_deliver_pending_signals(void)
{
    struct micros_pthread_tcb *self = pthread_current;

    if (self == NULL) {
        return;
    }
    for (;;) {
        sigset_t ready = self->sig_pending & ~self->sig_mask & MICROS_SIGNAL_ALL_MASK;

        if (ready == 0) {
            return;
        }
        int signo = 0;

        for (int s = 1; s < NSIG; ++s) {
            if ((ready & MICROS_SIGNAL_BIT((uint32_t)s)) != 0) {
                signo = s;
                break;
            }
        }
        if (signo == 0) {
            return;
        }
        self->sig_pending &= ~MICROS_SIGNAL_BIT((uint32_t)signo);
        if (!micros_posix_signal_dispatch_user(signo)) {
            (void)kill(getpid(), signo);
        }
    }
}

static struct micros_pthread_tcb *pt_pick_next(bool only_non_waiting)
{
    uint32_t cur = pt_slot_of(pthread_current);

    if (only_non_waiting) {
        for (uint32_t step = 1; step <= PTHREAD_THREADS_MAX; ++step) {
            uint32_t idx = (cur + step) % PTHREAD_THREADS_MAX;
            struct micros_pthread_tcb *cand = &pthread_slots[idx];

            if (cand != pthread_current && cand->state == PT_RUNNABLE && !cand->waiting) {
                return cand;
            }
        }
        return NULL;
    }
    for (uint32_t step = 1; step <= PTHREAD_THREADS_MAX; ++step) {
        uint32_t idx = (cur + step) % PTHREAD_THREADS_MAX;
        struct micros_pthread_tcb *cand = &pthread_slots[idx];

        if (cand != pthread_current && cand->state == PT_RUNNABLE) {
            return cand;
        }
    }
    return NULL;
}

static void pt_switch_to(struct micros_pthread_tcb *next)
{
    struct micros_pthread_tcb *prev = pthread_current;

    if (next == NULL || next == prev) {
        return;
    }
    /* Only tighten the PM mask before switching off prev's stack (never unmask on prev). */
    if ((next->sig_mask & ~pthread_pm_mask) != 0) {
        pt_sync_pm_mask(pthread_pm_mask | next->sig_mask);
    }
    pthread_current = next;
    micros_posix_signal_epoch_slot = &next->sig_epoch;
    micros_pthread_ctx_switch(&prev->ctx, &next->ctx);
    pt_reap_zombies();
    if (pthread_pm_mask != pthread_current->sig_mask) {
        pt_sync_pm_mask(pthread_current->sig_mask);
    }
    pt_deliver_pending_signals();
}

static int *pt_errno_hook(void)
{
    if (pthread_current != NULL) {
        return &pthread_current->thread_errno;
    }
    return NULL;
}

static uint64_t pt_thread_key_hook(void)
{
    if (pthread_current == NULL || pthread_slots == NULL || pthread_current == &pthread_slots[0]) {
        return 0;
    }
    return (uint64_t)pthread_current->id;
}

static int pt_sleep_hook(
    clockid_t clockid,
    int flags,
    const struct timespec *rqtp,
    struct timespec *rmtp
)
{
    pthread_testcancel();
    if (pthread_live_count <= 1) {
        int rc = micros_posix_raw_clock_nanosleep(clockid, flags, rqtp, rmtp);

        pthread_testcancel();
        return rc;
    }
    struct timespec now;
    struct timespec deadline;
    sig_atomic_t epoch = micros_posix_signal_epoch;

    if ((flags & TIMER_ABSTIME) != 0) {
        deadline = *rqtp;
    } else {
        if (clock_gettime(clockid, &now) != 0) {
            return errno;
        }
        int64_t sec = now.tv_sec;
        int64_t nsec = now.tv_nsec + rqtp->tv_nsec;

        if (nsec >= 1000000000L) {
            nsec -= 1000000000L;
            if (sec < INT64_MAX) {
                ++sec;
            }
        }
        if (rqtp->tv_sec > INT64_MAX - sec) {
            deadline.tv_sec = INT64_MAX;
            deadline.tv_nsec = 999999999L;
        } else {
            deadline.tv_sec = sec + rqtp->tv_sec;
            deadline.tv_nsec = nsec;
        }
    }
    for (;;) {
        pthread_testcancel();
        if (clock_gettime(clockid, &now) != 0) {
            return errno;
        }
        if (now.tv_sec > deadline.tv_sec
            || (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec)) {
            return 0;
        }
        if (micros_posix_signal_epoch != epoch) {
            if (rmtp != NULL && (flags & TIMER_ABSTIME) == 0) {
                uint64_t dsec = (uint64_t)deadline.tv_sec - (uint64_t)now.tv_sec;
                int64_t dnsec = deadline.tv_nsec - now.tv_nsec;

                if (dnsec < 0) {
                    if (dsec > 0) {
                        --dsec;
                        dnsec += 1000000000L;
                    } else {
                        dnsec = 0;
                    }
                }
                rmtp->tv_sec = (time_t)dsec;
                rmtp->tv_nsec = (long)dnsec;
            }
            return EINTR;
        }
        int wrc = micros_pthread_wait_step(clockid, true, &deadline);

        if (wrc == ETIMEDOUT) {
            return 0;
        }
        if (wrc != 0) {
            return wrc;
        }
        if (micros_posix_signal_epoch != epoch) {
            if (rmtp != NULL && (flags & TIMER_ABSTIME) == 0 && clock_gettime(clockid, &now) == 0) {
                if (now.tv_sec > deadline.tv_sec
                    || (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec)) {
                    rmtp->tv_sec = 0;
                    rmtp->tv_nsec = 0;
                } else {
                    uint64_t dsec = (uint64_t)deadline.tv_sec - (uint64_t)now.tv_sec;
                    int64_t dnsec = deadline.tv_nsec - now.tv_nsec;

                    if (dnsec < 0) {
                        --dsec;
                        dnsec += 1000000000L;
                    }
                    rmtp->tv_sec = (time_t)dsec;
                    rmtp->tv_nsec = (long)dnsec;
                }
            }
            return EINTR;
        }
    }
}

static int pt_io_wait_hook(int fd, bool for_write)
{
    int fl;
    uint32_t bit;
    uint32_t want_in;
    uint32_t want_out;
    sig_atomic_t epoch;

    pthread_testcancel();
    if (pthread_live_count <= 1 || fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return 0;
    }
    fl = fcntl(fd, F_GETFL);
    if (fl < 0 || (fl & O_NONBLOCK) != 0) {
        return 0;
    }
    {
        int acc = fl & O_ACCMODE;

        if ((!for_write && acc == O_WRONLY) || (for_write && acc == O_RDONLY)) {
            return 0;
        }
    }
    bit = UINT32_C(1) << (unsigned int)fd;
    want_in = for_write ? 0U : bit;
    want_out = for_write ? bit : 0U;
    epoch = micros_posix_signal_epoch;
    for (;;) {
        struct micros_application_vfs_result res = {0};
        enum micros_application_client_error err;

        pthread_testcancel();
        err = micros_application_poll(want_in, want_out, bit, 0, &res);
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK
            || (res.position | res.count | (uint64_t)res.mode) != 0) {
            return 0;
        }
        if (micros_posix_signal_epoch != epoch) {
            return micros_posix_set_errno(EINTR);
        }
        (void)micros_pthread_wait_step(CLOCK_MONOTONIC, false, NULL);
        if (micros_posix_signal_epoch != epoch) {
            return micros_posix_set_errno(EINTR);
        }
    }
}

static void pt_atfork_prepare_hook(void)
{
    for (size_t i = pthread_atfork_count; i > 0; --i) {
        if (pthread_atfork_entries[i - 1].prepare != NULL) {
            pthread_atfork_entries[i - 1].prepare();
        }
    }
}

static void pt_atfork_parent_hook(void)
{
    for (size_t i = 0; i < pthread_atfork_count; ++i) {
        if (pthread_atfork_entries[i].parent != NULL) {
            pthread_atfork_entries[i].parent();
        }
    }
}

static void pt_atfork_child_hook(bool run_handlers)
{
    /* POSIX fork()/_Fork() in a multithreaded process leaves only the calling thread alive. */
    if (pthread_slots != NULL && pthread_current != NULL) {
        for (uint32_t i = 0; i < PTHREAD_THREADS_MAX; ++i) {
            struct micros_pthread_tcb *t = &pthread_slots[i];

            if (t == pthread_current || t->state == PT_FREE) {
                continue;
            }
            if (run_handlers && t->tls != NULL) {
                free(t->tls);
            }
            if (run_handlers && t->stack_owned && t->map_base != NULL) {
                (void)munmap(t->map_base, t->map_len);
            }
            uint32_t gen = t->generation;

            memset(t, 0, sizeof(*t));
            t->generation = gen;
            t->state = PT_FREE;
        }
        pthread_current->waiting = false;
        pthread_current->joiner_active = false;
        pthread_current->sig_pending = 0;
        pthread_live_count = 1;
        pthread_idle_poll_streak = 0;
    }
    if (!run_handlers) {
        return;
    }
    for (size_t i = 0; i < pthread_atfork_count; ++i) {
        if (pthread_atfork_entries[i].child != NULL) {
            pthread_atfork_entries[i].child();
        }
    }
}

static int pt_sigmask_update(int how, const sigset_t *set, sigset_t *oldset, bool deliver);

static int pt_sigmask_hook(int how, const sigset_t *set, sigset_t *oldset, bool deliver)
{
    return pt_sigmask_update(how, set, oldset, deliver);
}

static sigset_t pt_sigpending_hook(void)
{
    if (pthread_current != NULL) {
        return pthread_current->sig_pending & MICROS_SIGNAL_ALL_MASK;
    }
    return 0;
}

static int pt_consume_local_pending(sigset_t wait_set, siginfo_t *info_out)
{
    if (pthread_current == NULL) {
        return 0;
    }
    sigset_t ready = pthread_current->sig_pending
        & wait_set
        & MICROS_SIGNAL_ALL_MASK
        & ~MICROS_SIGNAL_UNCATCHABLE_MASK;

    if (ready == 0) {
        return 0;
    }
    for (int s = 1; s < NSIG; ++s) {
        if ((ready & MICROS_SIGNAL_BIT((uint32_t)s)) != 0) {
            pthread_current->sig_pending &= ~MICROS_SIGNAL_BIT((uint32_t)s);
            if (info_out != NULL) {
                memset(info_out, 0, sizeof(*info_out));
                info_out->si_signo = s;
                info_out->si_code = SI_USER;
                info_out->si_pid = getpid();
                info_out->si_uid = getuid();
            }
            return s;
        }
    }
    return 0;
}

static int pt_sigwait_hook(
    sigset_t wait_set,
    bool has_timeout,
    const struct timespec *timeout,
    siginfo_t *info_out
)
{
    struct micros_application_sigwait_result res = {0};
    enum micros_application_client_error err;
    uint64_t tsec = has_timeout ? (uint64_t)timeout->tv_sec : 0;
    uint64_t tnsec = has_timeout ? (uint64_t)timeout->tv_nsec : 0;

    pthread_testcancel();
    if (pt_consume_local_pending(wait_set, info_out) != 0) {
        micros_pthread_mark_progress();
        return 0;
    }
    if (pthread_live_count <= 1) {
        err = micros_application_sigtimedwait(wait_set, has_timeout, tsec, tnsec, &res);
        pthread_testcancel();
        if (err != MICROS_APPLICATION_CLIENT_OK) {
            return micros_posix_errno_from_client(err);
        }
        if (res.result != MICROS_PM_RESULT_OK) {
            return micros_posix_errno_from_pm(res.result);
        }
        if (info_out != NULL) {
            memset(info_out, 0, sizeof(*info_out));
            info_out->si_signo = (int)res.signo;
            info_out->si_code = res.si_code;
            info_out->si_pid = (pid_t)res.si_pid;
            info_out->si_uid = (uid_t)res.si_uid;
            info_out->si_value.sival_ptr = (void *)(uintptr_t)res.si_value;
        }
        return 0;
    }

    struct timespec deadline = {0, 0};
    sig_atomic_t epoch = micros_posix_signal_epoch;

    if (has_timeout) {
        struct timespec now = {0, 0};

        (void)clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t sec = now.tv_sec;
        int64_t nsec = now.tv_nsec + timeout->tv_nsec;

        if (nsec >= 1000000000L) {
            nsec -= 1000000000L;
            if (sec < INT64_MAX) {
                ++sec;
            }
        }
        if (timeout->tv_sec > INT64_MAX - sec) {
            deadline.tv_sec = INT64_MAX;
            deadline.tv_nsec = 999999999L;
        } else {
            deadline.tv_sec = sec + timeout->tv_sec;
            deadline.tv_nsec = nsec;
        }
    }
    for (;;) {
        pthread_testcancel();
        if (pt_consume_local_pending(wait_set, info_out) != 0) {
            micros_pthread_mark_progress();
            return 0;
        }
        err = micros_application_sigtimedwait(wait_set, true, 0, 0, &res);
        if (err != MICROS_APPLICATION_CLIENT_OK) {
            return micros_posix_errno_from_client(err);
        }
        if (res.result == MICROS_PM_RESULT_OK) {
            if (info_out != NULL) {
                memset(info_out, 0, sizeof(*info_out));
                info_out->si_signo = (int)res.signo;
                info_out->si_code = res.si_code;
                info_out->si_pid = (pid_t)res.si_pid;
                info_out->si_uid = (uid_t)res.si_uid;
                info_out->si_value.sival_ptr = (void *)(uintptr_t)res.si_value;
            }
            micros_pthread_mark_progress();
            return 0;
        }
        if (res.result != MICROS_PM_RESULT_AGAIN) {
            return micros_posix_errno_from_pm(res.result);
        }
        if (micros_posix_signal_epoch != epoch) {
            return EINTR;
        }
        if (has_timeout && tsec == 0 && tnsec == 0) {
            return EAGAIN;
        }
        int wrc = micros_pthread_wait_step(CLOCK_MONOTONIC, has_timeout, &deadline);

        if (wrc == ETIMEDOUT) {
            return EAGAIN;
        }
        if (wrc != 0) {
            return wrc;
        }
    }
}

static const struct micros_posix_pthread_hooks pt_hooks_table = {
    .errno_location = pt_errno_hook,
    .testcancel = pthread_testcancel,
    .wait_step_hook = micros_pthread_wait_step,
    .sleep_hook = pt_sleep_hook,
    .io_wait_hook = pt_io_wait_hook,
    .atfork_prepare = pt_atfork_prepare_hook,
    .atfork_parent = pt_atfork_parent_hook,
    .atfork_child = pt_atfork_child_hook,
    .sigmask_hook = pt_sigmask_hook,
    .sigpending_hook = pt_sigpending_hook,
    .sigwait_hook = pt_sigwait_hook,
    .cancel_pending = micros_pthread_cancel_is_pending,
    .thread_key_hook = pt_thread_key_hook,
    .cleanup_push = __micros_pthread_cleanup_push,
    .cleanup_pop = __micros_pthread_cleanup_pop,
};

static bool pt_ensure_init(void)
{
    if (pthread_initialized) {
        return true;
    }
    pthread_slots = (struct micros_pthread_tcb *)calloc(
        PTHREAD_THREADS_MAX, sizeof(*pthread_slots)
    );
    if (pthread_slots == NULL) {
        return false;
    }
    struct micros_pthread_tcb *main_tcb = &pthread_slots[0];
    struct micros_application_sigprocmask_result mres = {0};

    main_tcb->state = PT_RUNNABLE;
    main_tcb->generation = 1U;
    main_tcb->id = (pthread_t)(1UL << 8);
    main_tcb->thread_errno = errno;
    main_tcb->sig_epoch = micros_posix_signal_epoch;
    main_tcb->cancel_state = PTHREAD_CANCEL_ENABLE;
    main_tcb->cancel_type = PTHREAD_CANCEL_DEFERRED;
    if (micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &mres)
            == MICROS_APPLICATION_CLIENT_OK
        && mres.result == MICROS_PM_RESULT_OK) {
        main_tcb->sig_mask = mres.old_mask;
        pthread_pm_mask = mres.old_mask & MICROS_SIGNAL_ALL_MASK;
    }
    pthread_current = main_tcb;
    micros_posix_signal_epoch_slot = &main_tcb->sig_epoch;
    pthread_live_count = 1U;
    pthread_idle_poll_streak = 0U;
    pthread_initialized = true;
    micros_posix_pthread_hooks = &pt_hooks_table;
    return true;
}

uint64_t micros_pthread_owner_id(bool pshared)
{
    uint32_t tid_low = 0x100U;

    if (pthread_initialized && pthread_current != NULL) {
        tid_low = (uint32_t)pthread_current->id;
    }
    if (!pshared) {
        return (uint64_t)tid_low;
    }
    return ((uint64_t)(uint32_t)getpid() << 32) | (uint64_t)tid_low;
}

bool micros_pthread_owner_is_dead(uint64_t owner_id, bool pshared, void *ctx)
{
    uint32_t owner_pid = pshared ? (uint32_t)(owner_id >> 32) : 0U;
    uint32_t owner_tid = (uint32_t)(owner_id & UINT64_C(0xffffffff));
    uint32_t my_pid = pshared ? (uint32_t)getpid() : 0U;

    (void)ctx;
    if (pshared && owner_pid != 0 && owner_pid != my_pid) {
        int saved_errno = errno;
        int krc = kill((pid_t)owner_pid, 0);
        int kerr = errno;
        bool dead = false;

        if (krc == -1 && kerr == ESRCH) {
            dead = true;
        } else {
            /* kill(pid, 0) succeeds (or returns EPERM) for unreaped zombies as well;
             * query PM's process snapshot to detect ZOMBIE or absent owners. */
            int client_slot = -1;
            struct micros_application_client *client = micros_posix_acquire_client(&client_slot);
            struct micros_application_process_snapshot *snap =
                client != NULL
                    ? (struct micros_application_process_snapshot *)malloc(sizeof(*snap))
                    : NULL;

            if (client != NULL && snap != NULL) {
                enum micros_pm_result pm_res = MICROS_PM_RESULT_MALFORMED;
                enum micros_application_client_error err = micros_application_process_list(
                    client, snap, &pm_res
                );

                if (err == MICROS_APPLICATION_CLIENT_OK && pm_res == MICROS_PM_RESULT_OK) {
                    bool found_live = false;

                    for (uint32_t i = 0; i < snap->record_count; ++i) {
                        if (snap->records[i].pid == (uint64_t)owner_pid) {
                            found_live =
                                snap->records[i].state != MICROS_PM_PROCESS_PUBLIC_ZOMBIE;
                            break;
                        }
                    }
                    dead = !found_live;
                }
            }
            free(snap);
            if (client != NULL) {
                micros_posix_release_client(client_slot);
            }
        }
        errno = saved_errno;
        return dead;
    }
    if (!pthread_initialized || pthread_slots == NULL) {
        return owner_tid != 0x100U;
    }
    struct micros_pthread_tcb *t = pt_lookup((pthread_t)owner_tid);

    if (t == NULL) {
        return true;
    }
    return t->state != PT_RUNNABLE;
}

bool micros_pthread_cancel_is_pending(void)
{
    return pthread_initialized && pthread_current != NULL
        && pthread_current->cancel_pending
        && pthread_current->cancel_state == PTHREAD_CANCEL_ENABLE;
}

void micros_pthread_mark_progress(void)
{
    pthread_idle_poll_streak = 0;
}

void micros_pthread_yield_now(void)
{
    if (!pthread_initialized || pthread_live_count <= 1) {
        return;
    }
    struct micros_pthread_tcb *next = pt_pick_next(true);

    if (next == NULL) {
        next = pt_pick_next(false);
    }
    if (next != NULL) {
        pt_switch_to(next);
    }
}

int micros_pthread_wait_step(
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime
)
{
    struct timespec slice = {.tv_sec = 0, .tv_nsec = 1000000L};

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
    if (pthread_initialized && pthread_live_count > 1 && pthread_current != NULL) {
        pthread_current->waiting = true;
        struct micros_pthread_tcb *ready = pt_pick_next(true);

        if (ready != NULL) {
            pthread_idle_poll_streak = 0;
            pt_switch_to(ready);
            pthread_current->waiting = false;
            return 0;
        }
        if (pthread_idle_poll_streak < pthread_live_count) {
            ++pthread_idle_poll_streak;
            struct micros_pthread_tcb *next = pt_pick_next(false);

            if (next != NULL) {
                pt_switch_to(next);
            }
            pthread_current->waiting = false;
            return 0;
        }
        pthread_idle_poll_streak = 0;
        (void)micros_posix_raw_clock_nanosleep(CLOCK_MONOTONIC, 0, &slice, NULL);
        struct micros_pthread_tcb *next = pt_pick_next(false);

        if (next != NULL) {
            pt_switch_to(next);
        }
        pthread_current->waiting = false;
        return 0;
    }
    (void)micros_posix_raw_clock_nanosleep(CLOCK_MONOTONIC, 0, &slice, NULL);
    return 0;
}

static void pt_trampoline(void)
{
    struct micros_pthread_tcb *self = pthread_current;
    void *ret;

    pt_reap_zombies();
    if (pthread_pm_mask != self->sig_mask) {
        pt_sync_pm_mask(self->sig_mask);
    }
    pt_deliver_pending_signals();
    ret = self->start_routine(self->start_arg);
    pthread_exit(ret);
}

int sched_yield(void)
{
    if (!pthread_initialized || pthread_live_count <= 1) {
        return 0;
    }
    micros_pthread_mark_progress();
    micros_pthread_yield_now();
    return 0;
}

pthread_t pthread_self(void)
{
    if (!pt_ensure_init()) {
        return (pthread_t)(1UL << 8);
    }
    return pthread_current->id;
}

int pthread_equal(pthread_t t1, pthread_t t2)
{
    return t1 == t2 ? 1 : 0;
}

int pthread_attr_init(pthread_attr_t *attr)
{
    if (attr == NULL) {
        return EINVAL;
    }
    attr->__detachstate = PTHREAD_CREATE_JOINABLE;
    attr->__stacksize = PT_DEFAULT_STACK_SIZE;
    attr->__guardsize = PT_DEFAULT_GUARD_SIZE;
    attr->__stackaddr = NULL;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *attr)
{
    if (attr == NULL) {
        return EINVAL;
    }
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *attr, int *detachstate)
{
    if (attr == NULL || detachstate == NULL) {
        return EINVAL;
    }
    *detachstate = attr->__detachstate;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *attr, int detachstate)
{
    if (attr == NULL
        || (detachstate != PTHREAD_CREATE_JOINABLE && detachstate != PTHREAD_CREATE_DETACHED)) {
        return EINVAL;
    }
    attr->__detachstate = detachstate;
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t *restrict attr, size_t *restrict stacksize)
{
    if (attr == NULL || stacksize == NULL) {
        return EINVAL;
    }
    *stacksize = attr->__stacksize;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t *attr, size_t stacksize)
{
    if (attr == NULL || stacksize < PTHREAD_STACK_MIN || stacksize > 262144U) {
        return EINVAL;
    }
    attr->__stacksize = stacksize;
    return 0;
}

int pthread_attr_getstack(
    const pthread_attr_t *restrict attr,
    void **restrict stackaddr,
    size_t *restrict stacksize
)
{
    if (attr == NULL || stackaddr == NULL || stacksize == NULL) {
        return EINVAL;
    }
    *stackaddr = attr->__stackaddr;
    *stacksize = attr->__stacksize;
    return 0;
}

int pthread_attr_setstack(pthread_attr_t *attr, void *stackaddr, size_t stacksize)
{
    if (attr == NULL || stackaddr == NULL || stacksize < PTHREAD_STACK_MIN) {
        return EINVAL;
    }
    attr->__stackaddr = stackaddr;
    attr->__stacksize = stacksize;
    return 0;
}

int pthread_attr_getguardsize(const pthread_attr_t *restrict attr, size_t *restrict guardsize)
{
    if (attr == NULL || guardsize == NULL) {
        return EINVAL;
    }
    *guardsize = attr->__guardsize;
    return 0;
}

int pthread_attr_setguardsize(pthread_attr_t *attr, size_t guardsize)
{
    if (attr == NULL || guardsize > 65536U) {
        return EINVAL;
    }
    attr->__guardsize = guardsize;
    return 0;
}

int pthread_create(
    pthread_t *restrict thread,
    const pthread_attr_t *restrict attr,
    void *(*start_routine)(void *),
    void *restrict arg
)
{
    int detachstate = PTHREAD_CREATE_JOINABLE;
    size_t stacksize = PT_DEFAULT_STACK_SIZE;
    size_t guardsize = PT_DEFAULT_GUARD_SIZE;
    void *user_stack = NULL;
    int slot = -1;
    void *map_base = NULL;
    size_t map_len = 0;
    uintptr_t stack_top = 0;
    bool stack_owned = false;

    if (thread == NULL || start_routine == NULL) {
        return EINVAL;
    }
    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    pt_reap_zombies();
    if (attr != NULL) {
        if (attr->__detachstate != PTHREAD_CREATE_JOINABLE
            && attr->__detachstate != PTHREAD_CREATE_DETACHED) {
            return EINVAL;
        }
        detachstate = attr->__detachstate;
        stacksize = attr->__stacksize;
        guardsize = attr->__guardsize;
        user_stack = attr->__stackaddr;
        if (stacksize < PTHREAD_STACK_MIN) {
            return EINVAL;
        }
    }
    for (int i = 1; i < PTHREAD_THREADS_MAX; ++i) {
        if (pthread_slots[i].state == PT_FREE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return EAGAIN;
    }
    if (user_stack != NULL) {
        stack_top = ((uintptr_t)user_stack + stacksize) & ~(uintptr_t)15U;
        if (stack_top <= (uintptr_t)user_stack) {
            return EINVAL;
        }
        stack_owned = false;
    } else {
        size_t s_aligned = pt_align_page(stacksize);
        size_t g_aligned = guardsize == 0 ? 0U : pt_align_page(guardsize);

        if (s_aligned > 262144U || g_aligned > 65536U) {
            return EINVAL;
        }
        map_len = s_aligned + g_aligned;
        map_base = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (map_base == MAP_FAILED) {
            return EAGAIN;
        }
        if (g_aligned > 0 && mprotect(map_base, g_aligned, PROT_NONE) != 0) {
            (void)munmap(map_base, map_len);
            return EAGAIN;
        }
        stack_top = ((uintptr_t)map_base + map_len) & ~(uintptr_t)15U;
        stack_owned = true;
    }

    struct micros_pthread_tcb *t = &pthread_slots[slot];
    uint32_t gen = t->generation + 1U;

    if (gen == 0 || gen > 0x00ffffffU) {
        gen = 1U;
    }
    memset(t, 0, sizeof(*t));
    t->state = PT_RUNNABLE;
    t->generation = gen;
    t->id = ((pthread_t)gen << 8) | (pthread_t)(uint32_t)slot;
    t->detached = (detachstate == PTHREAD_CREATE_DETACHED);
    t->stack_owned = stack_owned;
    t->map_base = map_base;
    t->map_len = map_len;
    t->start_routine = start_routine;
    t->start_arg = arg;
    t->cancel_state = PTHREAD_CANCEL_ENABLE;
    t->cancel_type = PTHREAD_CANCEL_DEFERRED;
    t->sig_mask = pthread_current->sig_mask;
    t->ctx.ra = (uint64_t)(uintptr_t)pt_trampoline;
    t->ctx.sp = (uint64_t)stack_top;

    ++pthread_live_count;
    micros_pthread_mark_progress();
    *thread = t->id;
    return 0;
}

void pthread_exit(void *value_ptr)
{
    if (!pt_ensure_init()) {
        exit(0);
    }
    struct micros_pthread_tcb *self = pthread_current;

    self->cancel_state = PTHREAD_CANCEL_DISABLE;
    while (self->cleanup_top != NULL) {
        struct __micros_pthread_cleanup_node *node = self->cleanup_top;

        self->cleanup_top = node->__prev;
        if (node->__routine != NULL) {
            node->__routine(node->__arg);
        }
    }
    if (self->tls != NULL) {
        micros_pthread_tls_run_destructors(&pthread_tls_table, self->tls);
        free(self->tls);
        self->tls = NULL;
    }
    self->retval = value_ptr;
    if (pthread_live_count > 0) {
        --pthread_live_count;
    }
    if (pthread_live_count == 0) {
        pt_reap_zombies();
        exit(0);
    }
    self->state = self->detached ? PT_ZOMBIE_DETACHED : PT_EXITED;
    struct micros_pthread_tcb *next = pt_pick_next(true);

    if (next == NULL) {
        next = pt_pick_next(false);
    }
    if (next == NULL) {
        exit(0);
    }
    micros_pthread_mark_progress();
    if ((next->sig_mask & ~pthread_pm_mask) != 0) {
        pt_sync_pm_mask(pthread_pm_mask | next->sig_mask);
    }
    pthread_current = next;
    micros_posix_signal_epoch_slot = &next->sig_epoch;
    micros_pthread_ctx_switch(&self->ctx, &next->ctx);
    /* Unreachable. */
    _exit(0);
}

int pthread_join(pthread_t thread, void **value_ptr)
{
    struct micros_pthread_tcb *t;

    if (!pt_ensure_init()) {
        return ESRCH;
    }
    pthread_testcancel();
    if (thread == pthread_current->id) {
        return EDEADLK;
    }
    t = pt_lookup(thread);
    if (t == NULL || t->state == PT_ZOMBIE_DETACHED) {
        return ESRCH;
    }
    if (t->detached || t->joiner_active) {
        return EINVAL;
    }
    t->joiner_active = true;
    while (t->state == PT_RUNNABLE) {
        if (micros_pthread_cancel_is_pending()) {
            t->joiner_active = false;
            pthread_testcancel();
        }
        (void)micros_pthread_wait_step(CLOCK_MONOTONIC, false, NULL);
        if (t->id != thread) {
            return ESRCH;
        }
        if (t->detached) {
            t->joiner_active = false;
            return EINVAL;
        }
    }
    if (value_ptr != NULL) {
        *value_ptr = t->retval;
    }
    if (t->tls != NULL) {
        free(t->tls);
    }
    if (t->stack_owned && t->map_base != NULL) {
        (void)munmap(t->map_base, t->map_len);
    }
    uint32_t gen = t->generation;

    memset(t, 0, sizeof(*t));
    t->generation = gen;
    t->state = PT_FREE;
    micros_pthread_mark_progress();
    return 0;
}

int pthread_detach(pthread_t thread)
{
    struct micros_pthread_tcb *t;

    if (!pt_ensure_init()) {
        return ESRCH;
    }
    t = pt_lookup(thread);
    if (t == NULL || t->state == PT_ZOMBIE_DETACHED) {
        return ESRCH;
    }
    if (t->detached || t->joiner_active) {
        return EINVAL;
    }
    if (t->state == PT_EXITED) {
        if (t->tls != NULL) {
            free(t->tls);
        }
        if (t->stack_owned && t->map_base != NULL) {
            (void)munmap(t->map_base, t->map_len);
        }
        uint32_t gen = t->generation;

        memset(t, 0, sizeof(*t));
        t->generation = gen;
        t->state = PT_FREE;
        return 0;
    }
    t->detached = true;
    return 0;
}

static void pt_once_cancel_cleanup(void *arg)
{
    pthread_once_t *once_control = (pthread_once_t *)arg;

    __atomic_store_n(&once_control->__state, 0U, __ATOMIC_RELEASE);
}

int pthread_once(pthread_once_t *once_control, void (*init_routine)(void))
{
    if (once_control == NULL || init_routine == NULL) {
        return EINVAL;
    }
    for (;;) {
        uint32_t st = __atomic_load_n(&once_control->__state, __ATOMIC_ACQUIRE);

        if (st == 2U) {
            return 0;
        }
        if (st == 0U) {
            uint32_t expected = 0U;

            if (__atomic_compare_exchange_n(
                    &once_control->__state, &expected, 1U, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED
                )) {
                pthread_cleanup_push(pt_once_cancel_cleanup, once_control);
                init_routine();
                pthread_cleanup_pop(0);
                __atomic_store_n(&once_control->__state, 2U, __ATOMIC_RELEASE);
                micros_pthread_mark_progress();
                return 0;
            }
        } else {
            (void)micros_pthread_wait_step(CLOCK_MONOTONIC, false, NULL);
        }
    }
}

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
    uint32_t k = 0;
    int rc;

    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    if (key == NULL) {
        return EINVAL;
    }
    rc = micros_pthread_tls_key_create_state(&pthread_tls_table, &k, destructor);
    if (rc == 0) {
        *key = k;
    }
    return rc;
}

int pthread_key_delete(pthread_key_t key)
{
    if (!pt_ensure_init()) {
        return EINVAL;
    }
    return micros_pthread_tls_key_delete_state(&pthread_tls_table, key);
}

void *pthread_getspecific(pthread_key_t key)
{
    if (!pthread_initialized || pthread_current == NULL || pthread_current->tls == NULL) {
        return NULL;
    }
    return micros_pthread_tls_get_state(&pthread_tls_table, pthread_current->tls, key);
}

int pthread_setspecific(pthread_key_t key, const void *value)
{
    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    if (key >= MICROS_PTHREAD_KEYS_MAX || !pthread_tls_table.keys[key].in_use) {
        return EINVAL;
    }
    if (pthread_current->tls == NULL) {
        if (value == NULL) {
            return 0;
        }
        pthread_current->tls = (struct micros_pthread_tls_values *)calloc(
            1, sizeof(*pthread_current->tls)
        );
        if (pthread_current->tls == NULL) {
            return ENOMEM;
        }
    }
    return micros_pthread_tls_set_state(&pthread_tls_table, pthread_current->tls, key, value);
}

void __micros_pthread_cleanup_push(
    struct __micros_pthread_cleanup_node *node,
    void (*routine)(void *),
    void *arg
)
{
    if (!pt_ensure_init() || node == NULL) {
        return;
    }
    node->__routine = routine;
    node->__arg = arg;
    node->__prev = pthread_current->cleanup_top;
    pthread_current->cleanup_top = node;
}

void __micros_pthread_cleanup_pop(
    struct __micros_pthread_cleanup_node *node,
    int execute
)
{
    if (!pthread_initialized || pthread_current == NULL || node == NULL) {
        return;
    }
    if (pthread_current->cleanup_top == node) {
        pthread_current->cleanup_top = node->__prev;
    }
    if (execute != 0 && node->__routine != NULL) {
        node->__routine(node->__arg);
    }
}

int pthread_cancel(pthread_t thread)
{
    struct micros_pthread_tcb *t;

    if (!pt_ensure_init()) {
        return ESRCH;
    }
    t = pt_lookup(thread);
    if (t == NULL || t->state != PT_RUNNABLE) {
        return ESRCH;
    }
    t->cancel_pending = true;
    micros_pthread_mark_progress();
    if (t == pthread_current
        && t->cancel_state == PTHREAD_CANCEL_ENABLE
        && t->cancel_type == PTHREAD_CANCEL_ASYNCHRONOUS) {
        pthread_exit(PTHREAD_CANCELED);
    }
    return 0;
}

int pthread_setcancelstate(int state, int *oldstate)
{
    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE) {
        return EINVAL;
    }
    if (oldstate != NULL) {
        *oldstate = pthread_current->cancel_state;
    }
    pthread_current->cancel_state = state;
    if (state == PTHREAD_CANCEL_ENABLE
        && pthread_current->cancel_type == PTHREAD_CANCEL_ASYNCHRONOUS
        && pthread_current->cancel_pending) {
        pthread_exit(PTHREAD_CANCELED);
    }
    return 0;
}

int pthread_setcanceltype(int type, int *oldtype)
{
    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    if (type != PTHREAD_CANCEL_DEFERRED && type != PTHREAD_CANCEL_ASYNCHRONOUS) {
        return EINVAL;
    }
    if (oldtype != NULL) {
        *oldtype = pthread_current->cancel_type;
    }
    pthread_current->cancel_type = type;
    if (type == PTHREAD_CANCEL_ASYNCHRONOUS
        && pthread_current->cancel_state == PTHREAD_CANCEL_ENABLE
        && pthread_current->cancel_pending) {
        pthread_exit(PTHREAD_CANCELED);
    }
    return 0;
}

void pthread_testcancel(void)
{
    if (micros_pthread_cancel_is_pending()) {
        pthread_exit(PTHREAD_CANCELED);
    }
}

static int pt_sigmask_update(int how, const sigset_t *set, sigset_t *oldset, bool deliver)
{
    sigset_t prev;
    sigset_t next;
    sigset_t unblockable = MICROS_SIGNAL_BIT(SIGKILL) | MICROS_SIGNAL_BIT(SIGSTOP);

    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    prev = pthread_current->sig_mask;
    if (oldset != NULL) {
        *oldset = prev;
    }
    if (set == NULL) {
        return 0;
    }
    if (how == SIG_BLOCK) {
        next = prev | (*set & MICROS_SIGNAL_ALL_MASK);
    } else if (how == SIG_UNBLOCK) {
        next = prev & ~(*set & MICROS_SIGNAL_ALL_MASK);
    } else if (how == SIG_SETMASK) {
        next = *set & MICROS_SIGNAL_ALL_MASK;
    } else {
        return EINVAL;
    }
    next &= ~unblockable;
    pthread_current->sig_mask = next;
    pt_sync_pm_mask(next);
    if (deliver && (prev & ~next) != 0) {
        pt_deliver_pending_signals();
    }
    return 0;
}

int pthread_sigmask(int how, const sigset_t *restrict set, sigset_t *restrict oldset)
{
    return pt_sigmask_update(how, set, oldset, true);
}

int pthread_kill(pthread_t thread, int sig)
{
    struct micros_pthread_tcb *t;

    if (!pt_ensure_init()) {
        return ESRCH;
    }
    if (sig < 0 || sig >= NSIG) {
        return EINVAL;
    }
    t = pt_lookup(thread);
    if (t == NULL || t->state != PT_RUNNABLE) {
        return ESRCH;
    }
    if (sig == 0) {
        return 0;
    }
    t->sig_pending |= MICROS_SIGNAL_BIT((uint32_t)sig);
    micros_pthread_mark_progress();
    if (t == pthread_current) {
        pt_deliver_pending_signals();
    }
    return 0;
}

int pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void))
{
    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    if (pthread_atfork_count >= PT_ATFORK_MAX) {
        return ENOMEM;
    }
    pthread_atfork_entries[pthread_atfork_count++] = (struct pthread_atfork_entry){
        .prepare = prepare,
        .parent = parent,
        .child = child,
    };
    return 0;
}
