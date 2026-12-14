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
    PT_CLIENT_PAGE_SIZE = 4096,
    PT_ATFORK_MAX = 16,
};

enum pthread_slot_state {
    PT_FREE = 0,
    PT_RUNNABLE = 1,
    PT_EXITED = 2,
    PT_ZOMBIE_DETACHED = 3,
};

_Static_assert(sizeof(pthread_once_t) == 8, "pthread_once_t must be 8 bytes per ADR-0177");

enum {
    PT_FWD_SIGINFO_SLOTS = 4,
    PT_FWD_SIGINFO_WRITING = 0x40000000,
};

struct pt_fwd_siginfo {
    uint32_t state;
    int32_t si_code;
    int32_t si_pid;
    uint32_t si_uid;
    uint64_t si_value;
};

struct micros_pthread_tcb {
    enum pthread_slot_state state;
    uint32_t generation;
    pthread_t id;
    uint64_t kernel_token;
    uint32_t kernel_alive;
    uint32_t wake_seq;
    int thread_errno;
    volatile sig_atomic_t sig_epoch;
    sigset_t sig_mask;
    sigset_t sig_pending;
    struct pt_fwd_siginfo fwd_info[PT_FWD_SIGINFO_SLOTS];
    bool detached;
    bool joiner_active;
    bool stack_owned;
    void *map_base;
    size_t map_len;
    struct micros_application_client *client_page;
    uint32_t client_busy;
    void *(*start_routine)(void *);
    void *start_arg;
    void *retval;
    int cancel_state;
    int cancel_type;
    bool cancel_pending;
    struct __micros_pthread_cleanup_node *cleanup_top;
    struct micros_pthread_tls_values *tls;
};

struct pthread_atfork_entry {
    void (*prepare)(void);
    void (*parent)(void);
    void (*child)(void);
};

static struct micros_pthread_tcb *pthread_slots;
static uint32_t pthread_table_lock;
static uint32_t pthread_pm_mask_lock;
static uint32_t pthread_init_state; /* 0 = uninit, 1 = initializing, 2 = ready */
static uint32_t pthread_live_count;
static uint32_t pthread_io_wake_seq;
static struct micros_pthread_tls_table *pthread_tls_table;
static struct pthread_atfork_entry pthread_atfork_entries[PT_ATFORK_MAX];
static size_t pthread_atfork_count;

static void pt_spin_lock(uint32_t *lk)
{
    for (uint32_t spins = 0;;) {
        uint32_t expected = 0U;

        if (__atomic_compare_exchange_n(
                lk, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            return;
        }
        if (++spins >= 64U) {
            spins = 0U;
            (void)micros_runtime_thread_yield();
        }
    }
}

static void pt_spin_unlock(uint32_t *lk)
{
    __atomic_store_n(lk, 0U, __ATOMIC_RELEASE);
}

static inline struct micros_pthread_tcb *pt_self(void)
{
#if defined(__riscv)
    uintptr_t tp_val = 0;

    __asm__ volatile("mv %0, tp" : "=r"(tp_val));
    if (tp_val != 0U) {
        return (struct micros_pthread_tcb *)tp_val;
    }
#endif
    return pthread_slots != NULL ? &pthread_slots[0] : NULL;
}

static size_t pt_align_page(size_t n)
{
    if (n == 0U) {
        return 4096U;
    }
    if (n > SIZE_MAX - 4095U) {
        return SIZE_MAX;
    }
    return (n + 4095U) & ~(size_t)4095U;
}

static struct micros_pthread_tcb *pt_lookup_locked(pthread_t id)
{
    uint32_t slot = (uint32_t)(id & 0xffUL);
    uint32_t gen = (uint32_t)(id >> 8);

    if (pthread_slots == NULL || slot >= PTHREAD_THREADS_MAX || gen == 0U) {
        return NULL;
    }
    struct micros_pthread_tcb *t = &pthread_slots[slot];

    if (t->state == PT_FREE || t->generation != gen || t->id != id) {
        return NULL;
    }
    return t;
}

static void pt_release_resources(
    struct micros_pthread_tls_values *tls,
    bool stack_owned,
    void *map_base,
    size_t map_len
)
{
    if (tls != NULL) {
        free(tls);
    }
    if (stack_owned && map_base != NULL && map_len > 0U) {
        (void)munmap(map_base, map_len);
    }
}

static void pt_reap_zombies(void)
{
    struct micros_pthread_tcb *self = pt_self();

    if (pthread_slots == NULL) {
        return;
    }
    for (;;) {
        struct micros_pthread_tls_values *tls = NULL;
        bool stack_owned = false;
        void *map_base = NULL;
        size_t map_len = 0U;
        bool found = false;

        pt_spin_lock(&pthread_table_lock);
        for (uint32_t i = 0; i < PTHREAD_THREADS_MAX; ++i) {
            struct micros_pthread_tcb *t = &pthread_slots[i];

            if (
                t->state == PT_ZOMBIE_DETACHED
                && t != self
                && __atomic_load_n(&t->kernel_alive, __ATOMIC_ACQUIRE) == 0U
            ) {
                uint32_t gen = t->generation;

                tls = t->tls;
                stack_owned = t->stack_owned;
                map_base = t->map_base;
                map_len = t->map_len;
                memset(t, 0, sizeof(*t));
                t->generation = gen;
                t->state = PT_FREE;
                found = true;
                break;
            }
        }
        pt_spin_unlock(&pthread_table_lock);
        if (!found) {
            break;
        }
        pt_release_resources(tls, stack_owned, map_base, map_len);
    }
}

static void pt_sync_pm_mask(void)
{
    sigset_t effective = MICROS_SIGNAL_ALL_MASK;
    bool any = false;
    struct micros_application_sigprocmask_result res = {0};

    if (__atomic_load_n(&pthread_slots, __ATOMIC_ACQUIRE) == NULL) {
        return;
    }
    pt_spin_lock(&pthread_pm_mask_lock);
    pt_spin_lock(&pthread_table_lock);
    for (uint32_t i = 0; i < PTHREAD_THREADS_MAX; ++i) {
        if (pthread_slots[i].state == PT_RUNNABLE) {
            effective &= __atomic_load_n(&pthread_slots[i].sig_mask, __ATOMIC_ACQUIRE);
            any = true;
        }
    }
    if (!any) {
        effective = 0U;
    }
    effective &= MICROS_SIGNAL_ALL_MASK;
    pt_spin_unlock(&pthread_table_lock);
    /* Always push to PM: kernel signal delivery alters PM's mask without updating user space
     * (e.g. siglongjmp() out of a signal handler relies on sigprocmask(SIG_SETMASK) restoring it). */
    (void)micros_application_sigprocmask(MICROS_SIG_SETMASK, effective, &res);
    pt_spin_unlock(&pthread_pm_mask_lock);
}

static void pt_wake_thread_event(struct micros_pthread_tcb *t)
{
    uint64_t ktok = __atomic_load_n(&t->kernel_token, __ATOMIC_ACQUIRE);

    __atomic_fetch_add(&t->wake_seq, 1U, __ATOMIC_ACQ_REL);
    (void)micros_posix_futex_wake_retry(&t->wake_seq, UINT32_MAX, MICROS_FUTEX_PRIVATE, NULL);
    if (ktok != 0U) {
        (void)micros_runtime_thread_interrupt(ktok);
    }
}

static void pt_stash_fwd_siginfo(
    struct micros_pthread_tcb *target,
    int signo,
    const struct micros_signal_frame *frame
)
{
    if (target == NULL || frame == NULL || signo < 1 || signo >= NSIG) {
        return;
    }
    for (uint32_t i = 0; i < PT_FWD_SIGINFO_SLOTS; ++i) {
        uint32_t expected = 0U;

        if (__atomic_compare_exchange_n(
                &target->fwd_info[i].state,
                &expected,
                PT_FWD_SIGINFO_WRITING,
                false,
                __ATOMIC_ACQUIRE,
                __ATOMIC_RELAXED
            )) {
            target->fwd_info[i].si_code = frame->si_code;
            target->fwd_info[i].si_pid = (int32_t)frame->si_pid;
            target->fwd_info[i].si_uid = frame->si_uid;
            target->fwd_info[i].si_value = frame->si_value;
            __atomic_store_n(&target->fwd_info[i].state, (uint32_t)signo, __ATOMIC_RELEASE);
            return;
        }
    }
}

static bool pt_take_fwd_siginfo(struct micros_pthread_tcb *self, int signo, siginfo_t *out)
{
    if (self == NULL || out == NULL || signo < 1 || signo >= NSIG) {
        return false;
    }
    for (uint32_t i = 0; i < PT_FWD_SIGINFO_SLOTS; ++i) {
        if (__atomic_load_n(&self->fwd_info[i].state, __ATOMIC_ACQUIRE) == (uint32_t)signo) {
            memset(out, 0, sizeof(*out));
            out->si_signo = signo;
            out->si_code = self->fwd_info[i].si_code;
            out->si_pid = (pid_t)self->fwd_info[i].si_pid;
            out->si_uid = (uid_t)self->fwd_info[i].si_uid;
            out->si_value.sival_ptr = (void *)(uintptr_t)self->fwd_info[i].si_value;
            __atomic_store_n(&self->fwd_info[i].state, 0U, __ATOMIC_RELEASE);
            return true;
        }
    }
    return false;
}

static void pt_deliver_pending_signals(void)
{
    struct micros_pthread_tcb *self = pt_self();

    if (self == NULL) {
        return;
    }
    for (;;) {
        sigset_t mask = __atomic_load_n(&self->sig_mask, __ATOMIC_ACQUIRE);
        sigset_t pending = __atomic_load_n(&self->sig_pending, __ATOMIC_ACQUIRE);
        sigset_t ready = pending & ~mask & MICROS_SIGNAL_ALL_MASK;

        if (ready == 0U) {
            break;
        }
        int sig = 0;

        for (int s = 1; s < NSIG; ++s) {
            if ((ready & MICROS_SIGNAL_BIT((uint32_t)s)) != 0U) {
                sig = s;
                break;
            }
        }
        if (sig == 0) {
            break;
        }
        sigset_t bit = MICROS_SIGNAL_BIT((uint32_t)sig);
        sigset_t old = __atomic_fetch_and(&self->sig_pending, ~bit, __ATOMIC_ACQ_REL);

        if ((old & bit) == 0U) {
            continue;
        }
        siginfo_t fwd_info;
        const siginfo_t *fwd_ptr = pt_take_fwd_siginfo(self, sig, &fwd_info) ? &fwd_info : NULL;

        if (!micros_posix_signal_dispatch_user(sig, fwd_ptr)) {
            struct micros_application_pm_result pm_res = {0};

            (void)micros_application_kill((uint64_t)getpid(), (uint32_t)sig, &pm_res);
        }
    }
}

static int *pt_errno_hook(void)
{
    struct micros_pthread_tcb *self = pt_self();

    return self != NULL ? &self->thread_errno : NULL;
}

static volatile sig_atomic_t *pt_signal_epoch_hook(void)
{
    struct micros_pthread_tcb *self = pt_self();

    return self != NULL ? &self->sig_epoch : NULL;
}

static struct micros_application_client *pt_acquire_thread_client_hook(void)
{
    struct micros_pthread_tcb *self = pt_self();
    uint32_t expected = 0U;

    if (self == NULL || self->client_page == NULL) {
        return NULL;
    }
    if (__atomic_compare_exchange_n(
            &self->client_busy, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
        )) {
        return self->client_page;
    }
    return NULL;
}

static void pt_release_thread_client_hook(void)
{
    struct micros_pthread_tcb *self = pt_self();

    if (self != NULL && self->client_page != NULL) {
        __atomic_store_n(&self->client_busy, 0U, __ATOMIC_RELEASE);
    }
}

static uint64_t pt_thread_key_hook(void)
{
    struct micros_pthread_tcb *self = pt_self();

    if (self == NULL || pthread_slots == NULL || self == &pthread_slots[0]) {
        return 0ULL;
    }
    return (uint64_t)self->id;
}

static bool pt_sig_accept_or_forward_hook(int signo, const struct micros_signal_frame *frame)
{
    struct micros_pthread_tcb *self = pt_self();
    struct micros_pthread_tcb *slots = __atomic_load_n(&pthread_slots, __ATOMIC_ACQUIRE);
    sigset_t bit;

    if (self == NULL || signo < 1 || signo >= NSIG) {
        return true;
    }
    bit = MICROS_SIGNAL_BIT((uint32_t)signo);
    if ((__atomic_load_n(&self->sig_mask, __ATOMIC_ACQUIRE) & bit) == 0U) {
        return true;
    }
    /* Async-signal-safe lock-free scan: NEVER acquire pthread_table_lock in signal context! */
    if (slots != NULL) {
        for (uint32_t i = 0; i < PTHREAD_THREADS_MAX; ++i) {
            struct micros_pthread_tcb *cand = &slots[i];

            if (
                cand != self
                && __atomic_load_n(&cand->state, __ATOMIC_ACQUIRE) == PT_RUNNABLE
                && __atomic_load_n(&cand->kernel_token, __ATOMIC_ACQUIRE) != 0U
                && (__atomic_load_n(&cand->sig_mask, __ATOMIC_ACQUIRE) & bit) == 0U
            ) {
                pt_stash_fwd_siginfo(cand, signo, frame);
                __atomic_fetch_or(&cand->sig_pending, bit, __ATOMIC_ACQ_REL);
                pt_wake_thread_event(cand);
                return false;
            }
        }
    }
    pt_stash_fwd_siginfo(self, signo, frame);
    __atomic_fetch_or(&self->sig_pending, bit, __ATOMIC_ACQ_REL);
    return false;
}

static uint64_t pt_remaining_ns(clockid_t clock_id, const struct timespec *abstime, int *err_out)
{
    struct timespec now;

    if (clock_gettime(clock_id, &now) != 0) {
        *err_out = errno;
        return 0U;
    }
    if (now.tv_sec > abstime->tv_sec
        || (now.tv_sec == abstime->tv_sec && now.tv_nsec >= abstime->tv_nsec)) {
        *err_out = ETIMEDOUT;
        return 0U;
    }
    uint64_t dsec = (uint64_t)abstime->tv_sec - (uint64_t)now.tv_sec;
    int64_t dnsec = abstime->tv_nsec - now.tv_nsec;

    if (dnsec < 0) {
        --dsec;
        dnsec += 1000000000L;
    }
    if (dsec == 0U && dnsec <= 0) {
        *err_out = ETIMEDOUT;
        return 0U;
    }
    *err_out = 0;
    if (dsec > (UINT64_MAX / UINT64_C(1000000000)) - 1U) {
        return UINT64_MAX;
    }
    uint64_t ns = dsec * UINT64_C(1000000000) + (uint64_t)dnsec;

    return ns == 0U ? 1U : ns;
}

int micros_pthread_futex_wait_abs(
    const uint32_t *uaddr,
    uint32_t expected,
    bool pshared,
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime,
    bool cap_robust_poll
)
{
    uint64_t timeout_ns = 0U;
    uint32_t flags = pshared ? MICROS_FUTEX_SHARED : MICROS_FUTEX_PRIVATE;
    micros_runtime_result_t fres;

    if (has_timeout) {
        int rerr = 0;

        timeout_ns = pt_remaining_ns(clock_id, abstime, &rerr);
        if (rerr != 0) {
            return rerr;
        }
    }
    if (cap_robust_poll) {
        const uint64_t robust_cap_ns = UINT64_C(10000000);

        if (timeout_ns == 0U || timeout_ns > robust_cap_ns) {
            timeout_ns = robust_cap_ns;
        }
    }
    fres = micros_runtime_futex_wait(uaddr, expected, timeout_ns, flags);
    if (fres == MICROS_SYSCALL_ABI_TIMED_OUT && has_timeout) {
        int rerr = 0;

        (void)pt_remaining_ns(clock_id, abstime, &rerr);
        if (rerr == ETIMEDOUT) {
            return ETIMEDOUT;
        }
    }
    return 0;
}

void micros_pthread_futex_wake(
    const uint32_t *uaddr,
    uint32_t max_wake,
    bool pshared
)
{
    uint32_t flags = pshared ? MICROS_FUTEX_SHARED : MICROS_FUTEX_PRIVATE;

    (void)micros_posix_futex_wake_retry(uaddr, max_wake, flags, NULL);
}

static int pt_sleep_hook(
    clockid_t clockid,
    int flags,
    const struct timespec *rqtp,
    struct timespec *rmtp
)
{
    struct micros_pthread_tcb *self = pt_self();
    struct timespec deadline;
    sig_atomic_t epoch;

    pthread_testcancel();
    if (clockid != CLOCK_REALTIME && clockid != CLOCK_MONOTONIC) {
        return EINVAL;
    }
    if (rqtp == NULL || rqtp->tv_sec < 0 || rqtp->tv_nsec < 0 || rqtp->tv_nsec >= 1000000000L) {
        return EINVAL;
    }
    if (flags != 0 && flags != TIMER_ABSTIME) {
        return EINVAL;
    }
    if (self == NULL) {
        return micros_posix_raw_clock_nanosleep(clockid, flags, rqtp, rmtp);
    }
    epoch = micros_posix_signal_epoch;
    if (flags == TIMER_ABSTIME) {
        deadline = *rqtp;
    } else {
        struct timespec now;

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
        uint32_t seq = __atomic_load_n(&self->wake_seq, __ATOMIC_ACQUIRE);
        int rerr = 0;
        uint64_t rem_ns;

        pthread_testcancel();
        pt_deliver_pending_signals();
        if (micros_posix_signal_epoch != epoch) {
            if (flags == 0 && rmtp != NULL) {
                struct timespec now;

                if (clock_gettime(clockid, &now) == 0) {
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
            }
            return EINTR;
        }
        rem_ns = pt_remaining_ns(clockid, &deadline, &rerr);
        if (rerr == ETIMEDOUT) {
            return 0;
        }
        if (rerr != 0) {
            return rerr;
        }
        (void)micros_runtime_futex_wait(
            &self->wake_seq, seq, rem_ns, MICROS_FUTEX_PRIVATE
        );
    }
}

static int pt_io_wait_hook(int fd, bool for_write)
{
    int fl;
    int acc;
    uint32_t bit;
    uint32_t want_in;
    uint32_t want_out;
    sig_atomic_t epoch;

    pthread_testcancel();
    if (__atomic_load_n(&pthread_live_count, __ATOMIC_ACQUIRE) <= 1U
        || fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return 0;
    }
    if (for_write) {
        __atomic_fetch_add(&pthread_io_wake_seq, 1U, __ATOMIC_ACQ_REL);
        (void)micros_posix_futex_wake_retry(
            &pthread_io_wake_seq, UINT32_MAX, MICROS_FUTEX_PRIVATE, NULL
        );
    }
    fl = fcntl(fd, F_GETFL);
    if (fl < 0 || (fl & O_NONBLOCK) != 0) {
        return 0;
    }
    acc = fl & O_ACCMODE;
    if ((!for_write && acc == O_WRONLY) || (for_write && acc == O_RDONLY)) {
        return 0;
    }
    bit = UINT32_C(1) << (unsigned int)fd;
    want_in = for_write ? 0U : bit;
    want_out = for_write ? bit : 0U;
    epoch = micros_posix_signal_epoch;
    for (;;) {
        struct micros_application_vfs_result pres = {0};
        enum micros_application_client_error err;
        uint32_t io_seq;

        pthread_testcancel();
        pt_deliver_pending_signals();
        if (micros_posix_signal_epoch != epoch) {
            errno = EINTR;
            return -1;
        }
        io_seq = __atomic_load_n(&pthread_io_wake_seq, __ATOMIC_ACQUIRE);
        err = micros_application_poll(want_in, want_out, bit, 0, &pres);
        if (err != MICROS_APPLICATION_CLIENT_OK || pres.result != MICROS_VFS_RESULT_OK) {
            return 0;
        }
        if ((pres.position | pres.count | (uint64_t)pres.mode) != 0U) {
            return 0;
        }
        (void)micros_runtime_futex_wait(
            &pthread_io_wake_seq, io_seq, UINT64_C(2000000), MICROS_FUTEX_PRIVATE
        );
    }
}

static void pt_atfork_prepare_hook(void)
{
    struct pthread_atfork_entry copy[PT_ATFORK_MAX];
    size_t count;

    pt_spin_lock(&pthread_table_lock);
    count = pthread_atfork_count;
    if (count > PT_ATFORK_MAX) {
        count = PT_ATFORK_MAX;
    }
    memcpy(copy, pthread_atfork_entries, count * sizeof(copy[0]));
    pt_spin_unlock(&pthread_table_lock);
    for (size_t i = count; i > 0; --i) {
        if (copy[i - 1U].prepare != NULL) {
            copy[i - 1U].prepare();
        }
    }
}

static void pt_atfork_parent_hook(void)
{
    struct pthread_atfork_entry copy[PT_ATFORK_MAX];
    size_t count;

    pt_spin_lock(&pthread_table_lock);
    count = pthread_atfork_count;
    if (count > PT_ATFORK_MAX) {
        count = PT_ATFORK_MAX;
    }
    memcpy(copy, pthread_atfork_entries, count * sizeof(copy[0]));
    pt_spin_unlock(&pthread_table_lock);
    for (size_t i = 0; i < count; ++i) {
        if (copy[i].parent != NULL) {
            copy[i].parent();
        }
    }
}

static void pt_atfork_lock_internal_hook(void)
{
    pt_spin_lock(&pthread_pm_mask_lock);
    pt_spin_lock(&pthread_table_lock);
}

static void pt_atfork_unlock_internal_hook(void)
{
    pt_spin_unlock(&pthread_table_lock);
    pt_spin_unlock(&pthread_pm_mask_lock);
}

static void pt_atfork_child_hook(bool run_handlers)
{
    struct micros_pthread_tcb *self = pt_self();
    struct micros_thread_self_info sinfo = {0};

    __atomic_store_n(&pthread_table_lock, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&pthread_pm_mask_lock, 0U, __ATOMIC_RELAXED);
    if (pthread_slots != NULL && self != NULL) {
        for (uint32_t i = 0; i < PTHREAD_THREADS_MAX; ++i) {
            struct micros_pthread_tcb *t = &pthread_slots[i];

            if (t == self || t->state == PT_FREE) {
                continue;
            }
            if (run_handlers && t->tls != NULL) {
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
        self->joiner_active = false;
        self->sig_pending = 0U;
        memset(self->fwd_info, 0, sizeof(self->fwd_info));
        self->client_busy = 0U;
        self->kernel_alive = 1U;
        if (micros_runtime_thread_self(&sinfo) == MICROS_SYSCALL_ABI_OK) {
            self->kernel_token = sinfo.token;
        } else {
            self->kernel_token = 0U;
        }
        __atomic_store_n(&pthread_live_count, 1U, __ATOMIC_RELEASE);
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
    struct micros_pthread_tcb *self = pt_self();

    if (self != NULL) {
        return __atomic_load_n(&self->sig_pending, __ATOMIC_ACQUIRE) & MICROS_SIGNAL_ALL_MASK;
    }
    return 0U;
}

static int pt_consume_local_pending(sigset_t wait_set, siginfo_t *info_out)
{
    struct micros_pthread_tcb *self = pt_self();

    if (self == NULL) {
        return 0;
    }
    for (;;) {
        sigset_t pending = __atomic_load_n(&self->sig_pending, __ATOMIC_ACQUIRE);
        sigset_t ready = pending & wait_set & MICROS_SIGNAL_ALL_MASK;

        if (ready == 0U) {
            return 0;
        }
        for (int s = 1; s < NSIG; ++s) {
            sigset_t bit = MICROS_SIGNAL_BIT((uint32_t)s);

            if ((ready & bit) != 0U) {
                sigset_t old = __atomic_fetch_and(&self->sig_pending, ~bit, __ATOMIC_ACQ_REL);

                if ((old & bit) == 0U) {
                    break;
                }
                if (info_out != NULL) {
                    if (!pt_take_fwd_siginfo(self, s, info_out)) {
                        memset(info_out, 0, sizeof(*info_out));
                        info_out->si_signo = s;
                        info_out->si_code = SI_USER;
                        info_out->si_pid = getpid();
                        info_out->si_uid = getuid();
                    }
                } else {
                    siginfo_t discard;

                    (void)pt_take_fwd_siginfo(self, s, &discard);
                }
                return s;
            }
        }
    }
}

static int pt_sigwait_hook(
    sigset_t wait_set,
    bool has_timeout,
    const struct timespec *timeout,
    siginfo_t *info_out
)
{
    struct micros_pthread_tcb *self = pt_self();
    struct micros_application_sigwait_result res = {0};
    enum micros_application_client_error err;
    uint64_t tsec = has_timeout ? (uint64_t)timeout->tv_sec : 0U;
    uint32_t tnsec = has_timeout ? (uint32_t)timeout->tv_nsec : 0U;

    pthread_testcancel();
    if (pt_consume_local_pending(wait_set, info_out) != 0) {
        return 0;
    }
    if (__atomic_load_n(&pthread_live_count, __ATOMIC_ACQUIRE) <= 1U || self == NULL) {
        err = micros_application_sigtimedwait(wait_set, has_timeout, tsec, tnsec, &res);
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
        uint32_t seq;
        uint64_t wait_ns = UINT64_C(5000000);

        pthread_testcancel();
        seq = __atomic_load_n(&self->wake_seq, __ATOMIC_ACQUIRE);
        if (pt_consume_local_pending(wait_set, info_out) != 0) {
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
            return 0;
        }
        if (res.result != MICROS_PM_RESULT_AGAIN) {
            return micros_posix_errno_from_pm(res.result);
        }
        if (micros_posix_signal_epoch != epoch) {
            return EINTR;
        }
        if (has_timeout) {
            int rerr = 0;
            uint64_t rem = pt_remaining_ns(CLOCK_MONOTONIC, &deadline, &rerr);

            if (rerr == ETIMEDOUT) {
                return EAGAIN;
            }
            if (rerr != 0) {
                return rerr;
            }
            if (rem < wait_ns) {
                wait_ns = rem;
            }
        }
        (void)micros_runtime_futex_wait(&self->wake_seq, seq, wait_ns, MICROS_FUTEX_PRIVATE);
    }
}

static int pt_thread_cputime_hook(clockid_t clockid, bool query_time, uint64_t *ns_out)
{
    uint32_t raw = (uint32_t)clockid;
    uint32_t slot = raw & 0xffU;
    uint32_t gen = (raw >> 8) & 0x3fffffU;
    uint64_t ktok = 0U;
    uint64_t cpu_ns = 0U;

    if ((raw & MICROS_CLOCK_TAG_MASK) != MICROS_CLOCK_THREAD_TAG || gen == 0U) {
        return EINVAL;
    }
    if (pthread_slots == NULL || slot >= PTHREAD_THREADS_MAX) {
        return EINVAL;
    }
    pt_spin_lock(&pthread_table_lock);
    {
        struct micros_pthread_tcb *t = &pthread_slots[slot];

        if (t->state == PT_RUNNABLE && (t->generation & 0x3fffffU) == gen) {
            ktok = __atomic_load_n(&t->kernel_token, __ATOMIC_ACQUIRE);
        }
    }
    pt_spin_unlock(&pthread_table_lock);
    if (ktok == 0U) {
        return EINVAL;
    }
    if (micros_runtime_thread_cputime(ktok, &cpu_ns) != MICROS_SYSCALL_ABI_OK) {
        return EINVAL;
    }
    if (query_time && ns_out != NULL) {
        *ns_out = cpu_ns;
    }
    return 0;
}

static const struct micros_posix_pthread_hooks pt_hooks_table = {
    .errno_location = pt_errno_hook,
    .signal_epoch_location = pt_signal_epoch_hook,
    .acquire_thread_client = pt_acquire_thread_client_hook,
    .release_thread_client = pt_release_thread_client_hook,
    .testcancel = pthread_testcancel,
    .wait_step_hook = micros_pthread_wait_step,
    .sleep_hook = pt_sleep_hook,
    .io_wait_hook = pt_io_wait_hook,
    .atfork_prepare = pt_atfork_prepare_hook,
    .atfork_lock_internal = pt_atfork_lock_internal_hook,
    .atfork_unlock_internal = pt_atfork_unlock_internal_hook,
    .atfork_parent = pt_atfork_parent_hook,
    .atfork_child = pt_atfork_child_hook,
    .sigmask_hook = pt_sigmask_hook,
    .sig_accept_or_forward = pt_sig_accept_or_forward_hook,
    .deliver_pending_signals = pt_deliver_pending_signals,
    .sigpending_hook = pt_sigpending_hook,
    .sigwait_hook = pt_sigwait_hook,
    .cancel_pending = micros_pthread_cancel_is_pending,
    .thread_key_hook = pt_thread_key_hook,
    .cleanup_push = __micros_pthread_cleanup_push,
    .cleanup_pop = __micros_pthread_cleanup_pop,
    .thread_cputime_hook = pt_thread_cputime_hook,
};

static bool pt_ensure_init(void)
{
    uint32_t st = __atomic_load_n(&pthread_init_state, __ATOMIC_ACQUIRE);

    if (st == 2U) {
        return true;
    }
    for (;;) {
        uint32_t expected = 0U;

        if (__atomic_compare_exchange_n(
                &pthread_init_state, &expected, 1U, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE
            )) {
            struct micros_pthread_tcb *slots = (struct micros_pthread_tcb *)calloc(
                PTHREAD_THREADS_MAX, sizeof(*slots)
            );

            if (slots == NULL) {
                __atomic_store_n(&pthread_init_state, 0U, __ATOMIC_RELEASE);
                return false;
            }
            struct micros_pthread_tcb *main_tcb = &slots[0];
            struct micros_application_sigprocmask_result mres = {0};
            struct micros_thread_self_info sinfo = {0};

            main_tcb->state = PT_RUNNABLE;
            main_tcb->generation = 1U;
            main_tcb->id = (pthread_t)(1UL << 8);
            main_tcb->kernel_alive = 1U;
            main_tcb->thread_errno = errno;
            main_tcb->sig_epoch = micros_posix_signal_epoch;
            main_tcb->cancel_state = PTHREAD_CANCEL_ENABLE;
            main_tcb->cancel_type = PTHREAD_CANCEL_DEFERRED;
            if (micros_runtime_thread_self(&sinfo) == MICROS_SYSCALL_ABI_OK) {
                main_tcb->kernel_token = sinfo.token;
            }
            if (micros_application_sigprocmask(MICROS_SIG_QUERY, 0, &mres)
                    == MICROS_APPLICATION_CLIENT_OK
                && mres.result == MICROS_PM_RESULT_OK) {
                main_tcb->sig_mask = mres.old_mask & MICROS_SIGNAL_ALL_MASK;
            }
            __atomic_store_n(&pthread_slots, slots, __ATOMIC_RELEASE);
            __atomic_store_n(&pthread_live_count, 1U, __ATOMIC_RELEASE);
            micros_posix_pthread_hooks = &pt_hooks_table;
            __atomic_store_n(&pthread_init_state, 2U, __ATOMIC_RELEASE);
            return true;
        }
        if (expected == 2U) {
            return true;
        }
        (void)micros_runtime_thread_yield();
    }
}

uint64_t micros_pthread_owner_id(bool pshared)
{
    uint32_t tid_low = 0x100U;

    if (__atomic_load_n(&pthread_init_state, __ATOMIC_ACQUIRE) == 2U) {
        struct micros_pthread_tcb *self = pt_self();

        if (self != NULL) {
            tid_low = (uint32_t)self->id;
        }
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
    if (__atomic_load_n(&pthread_init_state, __ATOMIC_ACQUIRE) != 2U || pthread_slots == NULL) {
        return owner_tid != 0x100U;
    }
    pt_spin_lock(&pthread_table_lock);
    struct micros_pthread_tcb *t = pt_lookup_locked((pthread_t)owner_tid);
    bool dead = (t == NULL || t->state != PT_RUNNABLE);
    pt_spin_unlock(&pthread_table_lock);
    return dead;
}

bool micros_pthread_cancel_is_pending(void)
{
    if (__atomic_load_n(&pthread_init_state, __ATOMIC_ACQUIRE) != 2U) {
        return false;
    }
    struct micros_pthread_tcb *self = pt_self();

    return self != NULL
        && __atomic_load_n(&self->cancel_pending, __ATOMIC_ACQUIRE)
        && self->cancel_state == PTHREAD_CANCEL_ENABLE;
}

void micros_pthread_mark_progress(void)
{
}

void micros_pthread_yield_now(void)
{
    (void)micros_runtime_thread_yield();
}

int micros_pthread_wait_step(
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime
)
{
    struct timespec slice = {.tv_sec = 0, .tv_nsec = 1000000L};

    if (has_timeout) {
        int rerr = 0;
        uint64_t rem = pt_remaining_ns(clock_id, abstime, &rerr);

        if (rerr != 0) {
            return rerr;
        }
        if (rem < (uint64_t)slice.tv_nsec) {
            slice.tv_nsec = (long)rem;
        }
    }
    (void)micros_runtime_thread_yield();
    if (has_timeout) {
        int rerr = 0;

        (void)pt_remaining_ns(clock_id, abstime, &rerr);
        if (rerr != 0) {
            return rerr;
        }
    }
    (void)micros_posix_raw_clock_nanosleep(CLOCK_MONOTONIC, 0, &slice, NULL);
    return 0;
}

static void pt_trampoline(void *arg)
{
    struct micros_pthread_tcb *self = (struct micros_pthread_tcb *)arg;
    void *ret;

    pt_reap_zombies();
    pt_deliver_pending_signals();
    ret = self->start_routine(self->start_arg);
    pthread_exit(ret);
}

int sched_yield(void)
{
    (void)micros_runtime_thread_yield();
    return 0;
}

pthread_t pthread_self(void)
{
    if (!pt_ensure_init()) {
        return (pthread_t)(1UL << 8);
    }
    struct micros_pthread_tcb *self = pt_self();

    return self != NULL ? self->id : (pthread_t)(1UL << 8);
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
    return attr == NULL ? EINVAL : 0;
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
    struct micros_application_client *client_page = NULL;
    bool stack_owned = false;
    struct micros_pthread_tcb *self;
    struct micros_pthread_tcb *t;
    pthread_t new_id;
    micros_runtime_result_t kres;

    if (thread == NULL || start_routine == NULL) {
        return EINVAL;
    }
    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    self = pt_self();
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
        map_len = g_aligned + s_aligned + PT_CLIENT_PAGE_SIZE;
        map_base = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (map_base == MAP_FAILED) {
            return EAGAIN;
        }
        if (g_aligned > 0 && mprotect(map_base, g_aligned, PROT_NONE) != 0) {
            (void)munmap(map_base, map_len);
            return EAGAIN;
        }
        stack_top = ((uintptr_t)map_base + g_aligned + s_aligned) & ~(uintptr_t)15U;
        client_page = (struct micros_application_client *)((uintptr_t)map_base + g_aligned + s_aligned);
        stack_owned = true;
    }

    pt_spin_lock(&pthread_table_lock);
    for (int i = 1; i < PTHREAD_THREADS_MAX; ++i) {
        if (pthread_slots[i].state == PT_FREE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        pt_spin_unlock(&pthread_table_lock);
        pt_release_resources(NULL, stack_owned, map_base, map_len);
        return EAGAIN;
    }
    t = &pthread_slots[slot];
    uint32_t gen = t->generation + 1U;

    if (gen == 0U || gen > 0x00ffffffU) {
        gen = 1U;
    }
    memset(t, 0, sizeof(*t));
    t->generation = gen;
    new_id = ((pthread_t)gen << 8) | (pthread_t)(uint32_t)slot;
    t->id = new_id;
    t->kernel_alive = 1U;
    t->detached = (detachstate == PTHREAD_CREATE_DETACHED);
    t->stack_owned = stack_owned;
    t->map_base = map_base;
    t->map_len = map_len;
    t->client_page = client_page;
    t->start_routine = start_routine;
    t->start_arg = arg;
    t->cancel_state = PTHREAD_CANCEL_ENABLE;
    t->cancel_type = PTHREAD_CANCEL_DEFERRED;
    t->sig_mask = self != NULL ? __atomic_load_n(&self->sig_mask, __ATOMIC_ACQUIRE) : 0U;
    __atomic_store_n(&t->state, PT_RUNNABLE, __ATOMIC_RELEASE);
    __atomic_fetch_add(&pthread_live_count, 1U, __ATOMIC_ACQ_REL);
    for (;;) {
        kres = micros_runtime_thread_create(
            (uintptr_t)pt_trampoline,
            stack_top,
            (uintptr_t)t,
            (uintptr_t)t,
            &t->kernel_token
        );
        if (kres != MICROS_SYSCALL_ABI_WOULD_BLOCK) {
            break;
        }
        pt_spin_unlock(&pthread_table_lock);
        (void)micros_runtime_thread_yield();
        pt_spin_lock(&pthread_table_lock);
    }
    if (kres != MICROS_SYSCALL_ABI_OK) {
        __atomic_fetch_sub(&pthread_live_count, 1U, __ATOMIC_ACQ_REL);
        uint32_t keep_gen = t->generation;

        memset(t, 0, sizeof(*t));
        t->generation = keep_gen;
        __atomic_store_n(&t->state, PT_FREE, __ATOMIC_RELEASE);
        pt_spin_unlock(&pthread_table_lock);
        pt_release_resources(NULL, stack_owned, map_base, map_len);
        return EAGAIN;
    }
    *thread = new_id;
    pt_spin_unlock(&pthread_table_lock);
    return 0;
}

static void pt_run_tls_destructors_locked_safe(struct micros_pthread_tls_values *vals)
{
    if (vals == NULL) {
        return;
    }
    for (uint32_t iter = 0; iter < MICROS_PTHREAD_DESTRUCTOR_ITERATIONS; ++iter) {
        bool any = false;

        for (uint32_t k = 0; k < MICROS_PTHREAD_KEYS_MAX; ++k) {
            void *v = NULL;
            void (*dtor)(void *) = NULL;

            pt_spin_lock(&pthread_table_lock);
            if (
                pthread_tls_table != NULL
                && pthread_tls_table->keys[k].in_use
                && pthread_tls_table->keys[k].destructor != NULL
                && vals->slots[k].generation == pthread_tls_table->keys[k].generation
                && vals->slots[k].value != NULL
            ) {
                v = vals->slots[k].value;
                dtor = pthread_tls_table->keys[k].destructor;
                vals->slots[k].value = NULL;
            }
            pt_spin_unlock(&pthread_table_lock);
            if (dtor != NULL) {
                any = true;
                dtor(v);
            }
        }
        if (!any) {
            break;
        }
    }
}

void pthread_exit(void *value_ptr)
{
    if (!pt_ensure_init()) {
        exit(0);
    }
    struct micros_pthread_tcb *self = pt_self();

    if (self == NULL) {
        exit(0);
    }
    self->cancel_state = PTHREAD_CANCEL_DISABLE;
    while (self->cleanup_top != NULL) {
        struct __micros_pthread_cleanup_node *node = self->cleanup_top;

        self->cleanup_top = node->__prev;
        if (node->__routine != NULL) {
            node->__routine(node->__arg);
        }
    }
    if (self->tls != NULL) {
        pt_run_tls_destructors_locked_safe(self->tls);
        free(self->tls);
        self->tls = NULL;
    }
    self->retval = value_ptr;
    uint32_t remaining = __atomic_sub_fetch(&pthread_live_count, 1U, __ATOMIC_ACQ_REL);

    if (remaining == 0U) {
        pt_reap_zombies();
        exit(0);
    }
    pt_spin_lock(&pthread_table_lock);
    self->state = self->detached ? PT_ZOMBIE_DETACHED : PT_EXITED;
    pt_spin_unlock(&pthread_table_lock);
    pt_sync_pm_mask();
    (void)micros_runtime_thread_exit(&self->kernel_alive);
    /* Fallback only if kernel reports sole thread raced with last sibling exit. */
    exit(0);
}

int pthread_join(pthread_t thread, void **value_ptr)
{
    struct micros_pthread_tcb *self;
    struct micros_pthread_tcb *t;
    struct micros_pthread_tls_values *tls = NULL;
    bool stack_owned = false;
    void *map_base = NULL;
    size_t map_len = 0U;
    void *retval = NULL;

    if (!pt_ensure_init()) {
        return ESRCH;
    }
    pthread_testcancel();
    self = pt_self();
    if (self != NULL && thread == self->id) {
        return EDEADLK;
    }
    pt_spin_lock(&pthread_table_lock);
    t = pt_lookup_locked(thread);
    if (t == NULL) {
        pt_spin_unlock(&pthread_table_lock);
        return ESRCH;
    }
    if (t->detached || t->joiner_active || t->state == PT_ZOMBIE_DETACHED) {
        pt_spin_unlock(&pthread_table_lock);
        return EINVAL;
    }
    t->joiner_active = true;
    pt_spin_unlock(&pthread_table_lock);

    while (__atomic_load_n(&t->kernel_alive, __ATOMIC_ACQUIRE) != 0U) {
        if (micros_pthread_cancel_is_pending()) {
            pt_spin_lock(&pthread_table_lock);
            if (t->id == thread) {
                t->joiner_active = false;
            }
            pt_spin_unlock(&pthread_table_lock);
            pthread_testcancel();
        }
        (void)micros_runtime_futex_wait(&t->kernel_alive, 1U, 0U, MICROS_FUTEX_PRIVATE);
        pt_spin_lock(&pthread_table_lock);
        if (t->id != thread) {
            pt_spin_unlock(&pthread_table_lock);
            return ESRCH;
        }
        if (t->detached) {
            t->joiner_active = false;
            pt_spin_unlock(&pthread_table_lock);
            return EINVAL;
        }
        pt_spin_unlock(&pthread_table_lock);
    }

    pt_spin_lock(&pthread_table_lock);
    if (t->id != thread) {
        pt_spin_unlock(&pthread_table_lock);
        return ESRCH;
    }
    retval = t->retval;
    tls = t->tls;
    stack_owned = t->stack_owned;
    map_base = t->map_base;
    map_len = t->map_len;
    uint32_t gen = t->generation;

    memset(t, 0, sizeof(*t));
    t->generation = gen;
    t->state = PT_FREE;
    pt_spin_unlock(&pthread_table_lock);

    if (value_ptr != NULL) {
        *value_ptr = retval;
    }
    pt_release_resources(tls, stack_owned, map_base, map_len);
    return 0;
}

int pthread_detach(pthread_t thread)
{
    struct micros_pthread_tcb *t;
    struct micros_pthread_tls_values *tls = NULL;
    bool stack_owned = false;
    void *map_base = NULL;
    size_t map_len = 0U;

    if (!pt_ensure_init()) {
        return ESRCH;
    }
    pt_spin_lock(&pthread_table_lock);
    t = pt_lookup_locked(thread);
    if (t == NULL || t->state == PT_ZOMBIE_DETACHED) {
        pt_spin_unlock(&pthread_table_lock);
        return ESRCH;
    }
    if (t->detached || t->joiner_active) {
        pt_spin_unlock(&pthread_table_lock);
        return EINVAL;
    }
    if (t->state == PT_EXITED) {
        /* Keep state == PT_EXITED (not PT_ZOMBIE_DETACHED) so pt_reap_zombies cannot reuse
         * this slot while we wait for kernel_alive == 0 (prevents ABA). */
        t->detached = true;
        pt_spin_unlock(&pthread_table_lock);
        while (__atomic_load_n(&t->kernel_alive, __ATOMIC_ACQUIRE) != 0U) {
            (void)micros_runtime_futex_wait(&t->kernel_alive, 1U, 0U, MICROS_FUTEX_PRIVATE);
        }
        pt_spin_lock(&pthread_table_lock);
        if (t->id == thread && t->state == PT_EXITED) {
            uint32_t gen = t->generation;

            tls = t->tls;
            stack_owned = t->stack_owned;
            map_base = t->map_base;
            map_len = t->map_len;
            memset(t, 0, sizeof(*t));
            t->generation = gen;
            __atomic_store_n(&t->state, PT_FREE, __ATOMIC_RELEASE);
        }
        pt_spin_unlock(&pthread_table_lock);
        pt_release_resources(tls, stack_owned, map_base, map_len);
        return 0;
    }
    t->detached = true;
    pt_spin_unlock(&pthread_table_lock);
    return 0;
}

static void pt_once_cancel_cleanup(void *arg)
{
    pthread_once_t *once_control = (pthread_once_t *)arg;

    __atomic_store_n(&once_control->__state, 0U, __ATOMIC_RELEASE);
    micros_pthread_futex_wake(&once_control->__state, UINT32_MAX, false);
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
                micros_pthread_futex_wake(&once_control->__state, UINT32_MAX, false);
                return 0;
            }
        } else {
            (void)micros_runtime_futex_wait(
                &once_control->__state, 1U, 0U, MICROS_FUTEX_PRIVATE
            );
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
    if (__atomic_load_n(&pthread_tls_table, __ATOMIC_ACQUIRE) == NULL) {
        struct micros_pthread_tls_table *fresh = (struct micros_pthread_tls_table *)calloc(
            1, sizeof(*fresh)
        );

        if (fresh == NULL) {
            return ENOMEM;
        }
        struct micros_pthread_tls_table *expected = NULL;

        if (!__atomic_compare_exchange_n(
                &pthread_tls_table, &expected, fresh, false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            free(fresh);
        }
    }
    pt_spin_lock(&pthread_table_lock);
    rc = micros_pthread_tls_key_create_state(pthread_tls_table, &k, destructor);
    pt_spin_unlock(&pthread_table_lock);
    if (rc == 0) {
        *key = k;
    }
    return rc;
}

int pthread_key_delete(pthread_key_t key)
{
    int rc;

    if (!pt_ensure_init()) {
        return EINVAL;
    }
    pt_spin_lock(&pthread_table_lock);
    rc = pthread_tls_table != NULL
        ? micros_pthread_tls_key_delete_state(pthread_tls_table, key)
        : EINVAL;
    pt_spin_unlock(&pthread_table_lock);
    return rc;
}

void *pthread_getspecific(pthread_key_t key)
{
    void *val;

    if (__atomic_load_n(&pthread_init_state, __ATOMIC_ACQUIRE) != 2U) {
        return NULL;
    }
    struct micros_pthread_tcb *self = pt_self();

    if (self == NULL || self->tls == NULL) {
        return NULL;
    }
    pt_spin_lock(&pthread_table_lock);
    val = pthread_tls_table != NULL
        ? micros_pthread_tls_get_state(pthread_tls_table, self->tls, key)
        : NULL;
    pt_spin_unlock(&pthread_table_lock);
    return val;
}

int pthread_setspecific(pthread_key_t key, const void *value)
{
    struct micros_pthread_tcb *self;
    int rc;

    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    self = pt_self();
    if (self == NULL || key >= MICROS_PTHREAD_KEYS_MAX) {
        return EINVAL;
    }
    pt_spin_lock(&pthread_table_lock);
    if (pthread_tls_table == NULL || !pthread_tls_table->keys[key].in_use) {
        pt_spin_unlock(&pthread_table_lock);
        return EINVAL;
    }
    if (self->tls == NULL) {
        if (value == NULL) {
            pt_spin_unlock(&pthread_table_lock);
            return 0;
        }
        pt_spin_unlock(&pthread_table_lock);
        struct micros_pthread_tls_values *fresh = (struct micros_pthread_tls_values *)calloc(
            1, sizeof(*fresh)
        );
        if (fresh == NULL) {
            return ENOMEM;
        }
        self->tls = fresh;
        pt_spin_lock(&pthread_table_lock);
    }
    rc = micros_pthread_tls_set_state(pthread_tls_table, self->tls, key, value);
    pt_spin_unlock(&pthread_table_lock);
    return rc;
}

void __micros_pthread_cleanup_push(
    struct __micros_pthread_cleanup_node *node,
    void (*routine)(void *),
    void *arg
)
{
    struct micros_pthread_tcb *self;

    if (!pt_ensure_init() || node == NULL) {
        return;
    }
    self = pt_self();
    if (self == NULL) {
        return;
    }
    node->__routine = routine;
    node->__arg = arg;
    node->__prev = self->cleanup_top;
    self->cleanup_top = node;
}

void __micros_pthread_cleanup_pop(
    struct __micros_pthread_cleanup_node *node,
    int execute
)
{
    struct micros_pthread_tcb *self;

    if (__atomic_load_n(&pthread_init_state, __ATOMIC_ACQUIRE) != 2U || node == NULL) {
        return;
    }
    self = pt_self();
    if (self == NULL) {
        return;
    }
    if (self->cleanup_top == node) {
        self->cleanup_top = node->__prev;
    }
    if (execute != 0 && node->__routine != NULL) {
        node->__routine(node->__arg);
    }
}

int pthread_cancel(pthread_t thread)
{
    struct micros_pthread_tcb *self;
    struct micros_pthread_tcb *t;
    bool is_self;
    bool fire_async;

    if (!pt_ensure_init()) {
        return ESRCH;
    }
    self = pt_self();
    pt_spin_lock(&pthread_table_lock);
    t = pt_lookup_locked(thread);
    if (t == NULL || t->state != PT_RUNNABLE) {
        pt_spin_unlock(&pthread_table_lock);
        return ESRCH;
    }
    __atomic_store_n(&t->cancel_pending, true, __ATOMIC_RELEASE);
    is_self = (t == self);
    fire_async = is_self
        && t->cancel_state == PTHREAD_CANCEL_ENABLE
        && t->cancel_type == PTHREAD_CANCEL_ASYNCHRONOUS;
    pt_spin_unlock(&pthread_table_lock);

    if (!is_self) {
        pt_wake_thread_event(t);
    } else if (fire_async) {
        pthread_exit(PTHREAD_CANCELED);
    }
    return 0;
}

int pthread_setcancelstate(int state, int *oldstate)
{
    struct micros_pthread_tcb *self;

    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE) {
        return EINVAL;
    }
    self = pt_self();
    if (oldstate != NULL) {
        *oldstate = self->cancel_state;
    }
    self->cancel_state = state;
    if (state == PTHREAD_CANCEL_ENABLE
        && self->cancel_type == PTHREAD_CANCEL_ASYNCHRONOUS
        && __atomic_load_n(&self->cancel_pending, __ATOMIC_ACQUIRE)) {
        pthread_exit(PTHREAD_CANCELED);
    }
    return 0;
}

int pthread_setcanceltype(int type, int *oldtype)
{
    struct micros_pthread_tcb *self;

    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    if (type != PTHREAD_CANCEL_DEFERRED && type != PTHREAD_CANCEL_ASYNCHRONOUS) {
        return EINVAL;
    }
    self = pt_self();
    if (oldtype != NULL) {
        *oldtype = self->cancel_type;
    }
    self->cancel_type = type;
    if (type == PTHREAD_CANCEL_ASYNCHRONOUS
        && self->cancel_state == PTHREAD_CANCEL_ENABLE
        && __atomic_load_n(&self->cancel_pending, __ATOMIC_ACQUIRE)) {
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
    struct micros_pthread_tcb *self;
    sigset_t prev;
    sigset_t next;
    sigset_t unblockable = MICROS_SIGNAL_BIT(SIGKILL) | MICROS_SIGNAL_BIT(SIGSTOP);

    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    self = pt_self();
    prev = __atomic_load_n(&self->sig_mask, __ATOMIC_ACQUIRE);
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
    __atomic_store_n(&self->sig_mask, next, __ATOMIC_RELEASE);
    pt_sync_pm_mask();
    if (deliver && (prev & ~next) != 0U) {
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
    struct micros_pthread_tcb *self;
    struct micros_pthread_tcb *t;
    bool is_self;

    if (!pt_ensure_init()) {
        return ESRCH;
    }
    if (sig < 0 || sig >= NSIG) {
        return EINVAL;
    }
    self = pt_self();
    pt_spin_lock(&pthread_table_lock);
    t = pt_lookup_locked(thread);
    if (t == NULL || t->state != PT_RUNNABLE) {
        pt_spin_unlock(&pthread_table_lock);
        return ESRCH;
    }
    if (sig == 0) {
        pt_spin_unlock(&pthread_table_lock);
        return 0;
    }
    __atomic_fetch_or(&t->sig_pending, MICROS_SIGNAL_BIT((uint32_t)sig), __ATOMIC_ACQ_REL);
    is_self = (t == self);
    pt_spin_unlock(&pthread_table_lock);

    if (is_self) {
        pt_deliver_pending_signals();
    } else {
        pt_wake_thread_event(t);
    }
    return 0;
}

int pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void))
{
    if (!pt_ensure_init()) {
        return ENOMEM;
    }
    pt_spin_lock(&pthread_table_lock);
    if (pthread_atfork_count >= PT_ATFORK_MAX) {
        pt_spin_unlock(&pthread_table_lock);
        return ENOMEM;
    }
    pthread_atfork_entries[pthread_atfork_count++] = (struct pthread_atfork_entry){
        .prepare = prepare,
        .parent = parent,
        .child = child,
    };
    pt_spin_unlock(&pthread_table_lock);
    return 0;
}

int pthread_getcpuclockid(pthread_t thread_id, clockid_t *clock_id)
{
    uint32_t slot;
    uint32_t gen = 0U;
    uint64_t ktok = 0U;

    if (clock_id == NULL) {
        return EINVAL;
    }
    if (!pt_ensure_init()) {
        return ESRCH;
    }
    pt_spin_lock(&pthread_table_lock);
    {
        struct micros_pthread_tcb *t = pt_lookup_locked(thread_id);

        if (t != NULL && t->state == PT_RUNNABLE) {
            slot = (uint32_t)(thread_id & 0xffUL);
            gen = t->generation & 0x3fffffU;
            ktok = __atomic_load_n(&t->kernel_token, __ATOMIC_ACQUIRE);
        }
    }
    pt_spin_unlock(&pthread_table_lock);
    if (gen == 0U || ktok == 0U) {
        return ESRCH;
    }
    *clock_id = (clockid_t)(MICROS_CLOCK_THREAD_TAG | (gen << 8) | (slot & 0xffU));
    return 0;
}
