#include "lib/posix/posix_pthread_core.h"
#include "lib/posix/posix_pthread_internal.h"

#include <errno.h>
#include <pthread.h>
#include <time.h>

_Static_assert(sizeof(pthread_mutex_t) == sizeof(struct micros_pthread_mutex_state), "mutex ABI");
_Static_assert(sizeof(pthread_cond_t) == sizeof(struct micros_pthread_cond_state), "cond ABI");
_Static_assert(sizeof(pthread_rwlock_t) == sizeof(struct micros_pthread_rwlock_state), "rwlock ABI");
_Static_assert(sizeof(pthread_barrier_t) == sizeof(struct micros_pthread_barrier_state), "barrier ABI");
_Static_assert(sizeof(pthread_spinlock_t) == sizeof(struct micros_pthread_spin_state), "spin ABI");

static struct micros_pthread_mutex_state *m_ptr(pthread_mutex_t *m)
{
    return (struct micros_pthread_mutex_state *)(void *)m;
}

static struct micros_pthread_cond_state *c_ptr(pthread_cond_t *c)
{
    return (struct micros_pthread_cond_state *)(void *)c;
}

static struct micros_pthread_rwlock_state *rw_ptr(pthread_rwlock_t *rw)
{
    return (struct micros_pthread_rwlock_state *)(void *)rw;
}

static struct micros_pthread_barrier_state *b_ptr(pthread_barrier_t *b)
{
    return (struct micros_pthread_barrier_state *)(void *)b;
}

static struct micros_pthread_spin_state *sp_ptr(pthread_spinlock_t *s)
{
    return (struct micros_pthread_spin_state *)(void *)s;
}

static bool abstime_valid(const struct timespec *ts)
{
    return ts != NULL && ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000L;
}

/* ---- Mutex attributes & mutexes ---- */

int pthread_mutexattr_init(pthread_mutexattr_t *attr)
{
    if (attr == NULL) {
        return EINVAL;
    }
    attr->__type = PTHREAD_MUTEX_DEFAULT;
    attr->__pshared = PTHREAD_PROCESS_PRIVATE;
    attr->__robust = PTHREAD_MUTEX_STALLED;
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t *attr)
{
    return attr == NULL ? EINVAL : 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t *restrict attr, int *restrict type)
{
    if (attr == NULL || type == NULL) {
        return EINVAL;
    }
    *type = attr->__type;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t *attr, int type)
{
    if (attr == NULL
        || (type != PTHREAD_MUTEX_NORMAL && type != PTHREAD_MUTEX_ERRORCHECK
            && type != PTHREAD_MUTEX_RECURSIVE)) {
        return EINVAL;
    }
    attr->__type = type;
    return 0;
}

int pthread_mutexattr_getpshared(const pthread_mutexattr_t *restrict attr, int *restrict pshared)
{
    if (attr == NULL || pshared == NULL) {
        return EINVAL;
    }
    *pshared = attr->__pshared;
    return 0;
}

int pthread_mutexattr_setpshared(pthread_mutexattr_t *attr, int pshared)
{
    if (attr == NULL
        || (pshared != PTHREAD_PROCESS_PRIVATE && pshared != PTHREAD_PROCESS_SHARED)) {
        return EINVAL;
    }
    attr->__pshared = pshared;
    return 0;
}

int pthread_mutexattr_getrobust(const pthread_mutexattr_t *restrict attr, int *restrict robust)
{
    if (attr == NULL || robust == NULL) {
        return EINVAL;
    }
    *robust = attr->__robust;
    return 0;
}

int pthread_mutexattr_setrobust(pthread_mutexattr_t *attr, int robust)
{
    if (attr == NULL
        || (robust != PTHREAD_MUTEX_STALLED && robust != PTHREAD_MUTEX_ROBUST)) {
        return EINVAL;
    }
    attr->__robust = robust;
    return 0;
}

int pthread_mutex_init(
    pthread_mutex_t *restrict mutex,
    const pthread_mutexattr_t *restrict attr
)
{
    uint32_t type = PTHREAD_MUTEX_DEFAULT;
    uint32_t pshared = PTHREAD_PROCESS_PRIVATE;
    uint32_t robust = PTHREAD_MUTEX_STALLED;

    if (attr != NULL) {
        type = (uint32_t)attr->__type;
        pshared = (uint32_t)attr->__pshared;
        robust = (uint32_t)attr->__robust;
    }
    return micros_pthread_mutex_init_state_ex(m_ptr(mutex), type, pshared, robust);
}

int pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    return micros_pthread_mutex_destroy_state(m_ptr(mutex));
}

static uint64_t mutex_owner(const struct micros_pthread_mutex_state *m)
{
    return micros_pthread_owner_id(m != NULL && m->pshared == MICROS_PTHREAD_PROCESS_SHARED);
}

int pthread_mutex_consistent(pthread_mutex_t *mutex)
{
    struct micros_pthread_mutex_state *m = m_ptr(mutex);

    return micros_pthread_mutex_consistent_state(m, mutex_owner(m));
}

static uint64_t rwlock_owner(const struct micros_pthread_rwlock_state *rw)
{
    return micros_pthread_owner_id(rw != NULL && rw->pshared == MICROS_PTHREAD_PROCESS_SHARED);
}

int pthread_mutex_trylock(pthread_mutex_t *mutex)
{
    struct micros_pthread_mutex_state *m = m_ptr(mutex);
    int rc = micros_pthread_mutex_try_lock_robust(
        m, mutex_owner(m), false, micros_pthread_owner_is_dead, NULL
    );

    if (rc == 0 || rc == EOWNERDEAD) {
        micros_pthread_mark_progress();
    }
    return rc;
}

static int mutex_lock_core(
    pthread_mutex_t *mutex, clockid_t clock_id, bool has_timeout, const struct timespec *abstime
)
{
    struct micros_pthread_mutex_state *m = m_ptr(mutex);
    uint64_t owner = mutex_owner(m);
    int rc = micros_pthread_mutex_try_lock_robust(
        m, owner, true, micros_pthread_owner_is_dead, NULL
    );

    if (rc == 0 || rc == EOWNERDEAD) {
        micros_pthread_mark_progress();
        return rc;
    }
    if (rc != EBUSY) {
        return rc;
    }
    if (has_timeout) {
        if ((clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC)
            || !abstime_valid(abstime)) {
            return EINVAL;
        }
    }
    micros_pthread_mutex_waiter_adjust(m, 1);
    for (;;) {
        uint32_t obs_owner = __atomic_load_n((const uint32_t *)&m->owner_id, __ATOMIC_ACQUIRE);

        rc = micros_pthread_mutex_try_lock_robust(
            m, owner, true, micros_pthread_owner_is_dead, NULL
        );
        if (rc == 0 || rc == EOWNERDEAD) {
            micros_pthread_mutex_waiter_adjust(m, -1);
            micros_pthread_mark_progress();
            return rc;
        }
        if (rc != EBUSY) {
            micros_pthread_mutex_waiter_adjust(m, -1);
            return rc;
        }
        if (obs_owner == 0U) {
            micros_pthread_yield_now();
            continue;
        }
        int wrc = micros_pthread_futex_wait_abs(
            (const uint32_t *)&m->owner_id,
            obs_owner,
            m->pshared == MICROS_PTHREAD_PROCESS_SHARED,
            clock_id,
            has_timeout,
            abstime,
            m->robust == MICROS_PTHREAD_MUTEX_ROBUST
        );

        if (wrc != 0) {
            micros_pthread_mutex_waiter_adjust(m, -1);
            return wrc;
        }
    }
}

int pthread_mutex_lock(pthread_mutex_t *mutex)
{
    return mutex_lock_core(mutex, CLOCK_MONOTONIC, false, NULL);
}

int pthread_mutex_timedlock(
    pthread_mutex_t *restrict mutex,
    const struct timespec *restrict abstime
)
{
    return mutex_lock_core(mutex, CLOCK_REALTIME, true, abstime);
}

int pthread_mutex_clocklock(
    pthread_mutex_t *restrict mutex,
    clockid_t clock_id,
    const struct timespec *restrict abstime
)
{
    return mutex_lock_core(mutex, clock_id, true, abstime);
}

int pthread_mutex_unlock(pthread_mutex_t *mutex)
{
    struct micros_pthread_mutex_state *m = m_ptr(mutex);
    bool pshared = m != NULL && m->pshared == MICROS_PTHREAD_PROCESS_SHARED;
    int rc = micros_pthread_mutex_unlock_state(m, mutex_owner(m));

    if (rc == 0) {
        if (
            __atomic_load_n(&m->owner_id, __ATOMIC_SEQ_CST) == 0U
            && __atomic_load_n(&m->waiters, __ATOMIC_SEQ_CST) > 0U
        ) {
            micros_pthread_futex_wake((const uint32_t *)&m->owner_id, 1U, pshared);
        }
        micros_pthread_mark_progress();
    }
    return rc;
}

/* ---- Condvar attributes & condvars ---- */

int pthread_condattr_init(pthread_condattr_t *attr)
{
    if (attr == NULL) {
        return EINVAL;
    }
    attr->__clock_id = CLOCK_REALTIME;
    attr->__pshared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t *attr)
{
    return attr == NULL ? EINVAL : 0;
}

int pthread_condattr_getclock(
    const pthread_condattr_t *restrict attr, clockid_t *restrict clock_id
)
{
    if (attr == NULL || clock_id == NULL) {
        return EINVAL;
    }
    *clock_id = attr->__clock_id;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *attr, clockid_t clock_id)
{
    if (attr == NULL || (clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC)) {
        return EINVAL;
    }
    attr->__clock_id = clock_id;
    return 0;
}

int pthread_condattr_getpshared(const pthread_condattr_t *restrict attr, int *restrict pshared)
{
    if (attr == NULL || pshared == NULL) {
        return EINVAL;
    }
    *pshared = attr->__pshared;
    return 0;
}

int pthread_condattr_setpshared(pthread_condattr_t *attr, int pshared)
{
    if (attr == NULL
        || (pshared != PTHREAD_PROCESS_PRIVATE && pshared != PTHREAD_PROCESS_SHARED)) {
        return EINVAL;
    }
    attr->__pshared = pshared;
    return 0;
}

int pthread_cond_init(
    pthread_cond_t *restrict cond,
    const pthread_condattr_t *restrict attr
)
{
    uint32_t clk = CLOCK_REALTIME;
    uint32_t pshared = PTHREAD_PROCESS_PRIVATE;

    if (attr != NULL) {
        clk = (uint32_t)attr->__clock_id;
        pshared = (uint32_t)attr->__pshared;
    }
    return micros_pthread_cond_init_state(c_ptr(cond), clk, pshared);
}

int pthread_cond_destroy(pthread_cond_t *cond)
{
    return micros_pthread_cond_destroy_state(c_ptr(cond));
}

static int cond_wait_core(
    pthread_cond_t *cond,
    pthread_mutex_t *mutex,
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime
)
{
    struct micros_pthread_cond_state *c = c_ptr(cond);
    uint32_t seq = 0;
    uint32_t bcast = 0;
    int rc;

    pthread_testcancel();
    if (cond == NULL || mutex == NULL) {
        return EINVAL;
    }
    if (has_timeout) {
        if ((clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC)
            || !abstime_valid(abstime)) {
            return EINVAL;
        }
    }
    rc = micros_pthread_cond_enter_wait(c, &seq, &bcast);
    if (rc != 0) {
        return rc;
    }
    rc = pthread_mutex_unlock(mutex);
    if (rc != 0) {
        micros_pthread_cond_abort_wait(c);
        return rc;
    }
    for (;;) {
        bool woke = false;
        bool pshared = c->pshared == MICROS_PTHREAD_PROCESS_SHARED;
        uint32_t cur_seq;

        if (micros_pthread_cancel_is_pending()) {
            micros_pthread_cond_abort_wait(c);
            if (
                __atomic_load_n(&c->waiters, __ATOMIC_SEQ_CST) > 0U
                && __atomic_load_n(&c->signal_credit, __ATOMIC_SEQ_CST) > 0U
            ) {
                micros_pthread_futex_wake(&c->seq, 1U, pshared);
            }
            (void)pthread_mutex_lock(mutex);
            pthread_testcancel();
        }
        cur_seq = __atomic_load_n(&c->seq, __ATOMIC_ACQUIRE);
        rc = micros_pthread_cond_try_consume_wake(c, seq, bcast, &woke);
        if (rc != 0) {
            micros_pthread_cond_abort_wait(c);
            (void)pthread_mutex_lock(mutex);
            return rc;
        }
        if (woke) {
            micros_pthread_mark_progress();
            return pthread_mutex_lock(mutex);
        }
        int wrc = micros_pthread_futex_wait_abs(
            &c->seq, cur_seq, pshared, clock_id, has_timeout, abstime, false
        );

        if (wrc != 0) {
            /* Re-check wake once in case signal raced with timeout. */
            if (micros_pthread_cond_try_consume_wake(c, seq, bcast, &woke) == 0 && woke) {
                micros_pthread_mark_progress();
                return pthread_mutex_lock(mutex);
            }
            micros_pthread_cond_abort_wait(c);
            {
                int lrc = pthread_mutex_lock(mutex);

                if (lrc == EOWNERDEAD || lrc == ENOTRECOVERABLE) {
                    return lrc;
                }
            }
            return wrc;
        }
    }
}

int pthread_cond_wait(pthread_cond_t *restrict cond, pthread_mutex_t *restrict mutex)
{
    clockid_t clk = cond != NULL ? (clockid_t)c_ptr(cond)->clock_id : CLOCK_REALTIME;

    return cond_wait_core(cond, mutex, clk, false, NULL);
}

int pthread_cond_timedwait(
    pthread_cond_t *restrict cond,
    pthread_mutex_t *restrict mutex,
    const struct timespec *restrict abstime
)
{
    clockid_t clk = cond != NULL ? (clockid_t)c_ptr(cond)->clock_id : CLOCK_REALTIME;

    return cond_wait_core(cond, mutex, clk, true, abstime);
}

int pthread_cond_clockwait(
    pthread_cond_t *restrict cond,
    pthread_mutex_t *restrict mutex,
    clockid_t clock_id,
    const struct timespec *restrict abstime
)
{
    return cond_wait_core(cond, mutex, clock_id, true, abstime);
}

int pthread_cond_signal(pthread_cond_t *cond)
{
    struct micros_pthread_cond_state *c = c_ptr(cond);
    bool pshared = c != NULL && c->pshared == MICROS_PTHREAD_PROCESS_SHARED;
    int rc = micros_pthread_cond_signal_state(c);

    if (rc == 0) {
        if (__atomic_load_n(&c->waiters, __ATOMIC_SEQ_CST) > 0U) {
            micros_pthread_futex_wake(&c->seq, 1U, pshared);
        }
        micros_pthread_mark_progress();
    }
    return rc;
}

int pthread_cond_broadcast(pthread_cond_t *cond)
{
    struct micros_pthread_cond_state *c = c_ptr(cond);
    bool pshared = c != NULL && c->pshared == MICROS_PTHREAD_PROCESS_SHARED;
    int rc = micros_pthread_cond_broadcast_state(c);

    if (rc == 0) {
        if (__atomic_load_n(&c->waiters, __ATOMIC_SEQ_CST) > 0U) {
            micros_pthread_futex_wake(&c->seq, UINT32_MAX, pshared);
        }
        micros_pthread_mark_progress();
    }
    return rc;
}

/* ---- RWLock attributes & rwlocks ---- */

int pthread_rwlockattr_init(pthread_rwlockattr_t *attr)
{
    if (attr == NULL) {
        return EINVAL;
    }
    attr->__pshared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_rwlockattr_destroy(pthread_rwlockattr_t *attr)
{
    return attr == NULL ? EINVAL : 0;
}

int pthread_rwlockattr_getpshared(
    const pthread_rwlockattr_t *restrict attr, int *restrict pshared
)
{
    if (attr == NULL || pshared == NULL) {
        return EINVAL;
    }
    *pshared = attr->__pshared;
    return 0;
}

int pthread_rwlockattr_setpshared(pthread_rwlockattr_t *attr, int pshared)
{
    if (attr == NULL
        || (pshared != PTHREAD_PROCESS_PRIVATE && pshared != PTHREAD_PROCESS_SHARED)) {
        return EINVAL;
    }
    attr->__pshared = pshared;
    return 0;
}

int pthread_rwlock_init(
    pthread_rwlock_t *restrict rwlock, const pthread_rwlockattr_t *restrict attr
)
{
    uint32_t pshared = attr != NULL ? (uint32_t)attr->__pshared : PTHREAD_PROCESS_PRIVATE;

    return micros_pthread_rwlock_init_state(rw_ptr(rwlock), pshared);
}

int pthread_rwlock_destroy(pthread_rwlock_t *rwlock)
{
    return micros_pthread_rwlock_destroy_state(rw_ptr(rwlock));
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t *rwlock)
{
    struct micros_pthread_rwlock_state *rw = rw_ptr(rwlock);
    int rc = micros_pthread_rwlock_try_rdlock_state(rw, rwlock_owner(rw), false);

    if (rc == 0) {
        micros_pthread_mark_progress();
    }
    return rc;
}

int pthread_rwlock_trywrlock(pthread_rwlock_t *rwlock)
{
    struct micros_pthread_rwlock_state *rw = rw_ptr(rwlock);
    int rc = micros_pthread_rwlock_try_wrlock_state(rw, rwlock_owner(rw), false);

    if (rc == 0) {
        micros_pthread_mark_progress();
    }
    return rc;
}

static int rwlock_lock_core(
    pthread_rwlock_t *rwlock,
    bool is_writer,
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime
)
{
    struct micros_pthread_rwlock_state *rw = rw_ptr(rwlock);
    uint64_t owner = rwlock_owner(rw);
    int rc = is_writer
        ? micros_pthread_rwlock_try_wrlock_state(rw, owner, true)
        : micros_pthread_rwlock_try_rdlock_state(rw, owner, true);

    if (rc == 0) {
        micros_pthread_mark_progress();
        return 0;
    }
    if (rc != EBUSY) {
        return rc;
    }
    if (has_timeout) {
        if ((clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC)
            || !abstime_valid(abstime)) {
            return EINVAL;
        }
    }
    micros_pthread_rwlock_waiter_adjust(rw, is_writer, 1);
    for (;;) {
        bool pshared = rw->pshared == MICROS_PTHREAD_PROCESS_SHARED;
        int32_t obs_state = __atomic_load_n(&rw->state, __ATOMIC_ACQUIRE);
        uint32_t obs_ww = __atomic_load_n(&rw->waiting_writers, __ATOMIC_ACQUIRE);

        rc = is_writer
            ? micros_pthread_rwlock_try_wrlock_state(rw, owner, true)
            : micros_pthread_rwlock_try_rdlock_state(rw, owner, true);
        if (rc == 0) {
            micros_pthread_rwlock_waiter_adjust(rw, is_writer, -1);
            micros_pthread_mark_progress();
            return 0;
        }
        if (rc != EBUSY) {
            micros_pthread_rwlock_waiter_adjust(rw, is_writer, -1);
            return rc;
        }
        int wrc = 0;

        if (obs_state != 0) {
            wrc = micros_pthread_futex_wait_abs(
                (const uint32_t *)&rw->state, (uint32_t)obs_state, pshared,
                clock_id, has_timeout, abstime, false
            );
        } else if (!is_writer && obs_ww > 0U) {
            wrc = micros_pthread_futex_wait_abs(
                &rw->waiting_writers, obs_ww, pshared,
                clock_id, has_timeout, abstime, false
            );
        } else {
            micros_pthread_yield_now();
        }
        if (wrc != 0) {
            micros_pthread_rwlock_waiter_adjust(rw, is_writer, -1);
            if (is_writer) {
                micros_pthread_futex_wake((const uint32_t *)&rw->state, UINT32_MAX, pshared);
                micros_pthread_futex_wake(&rw->waiting_writers, UINT32_MAX, pshared);
            }
            return wrc;
        }
    }
}

int pthread_rwlock_rdlock(pthread_rwlock_t *rwlock)
{
    return rwlock_lock_core(rwlock, false, CLOCK_MONOTONIC, false, NULL);
}

int pthread_rwlock_timedrdlock(
    pthread_rwlock_t *restrict rwlock, const struct timespec *restrict abstime
)
{
    return rwlock_lock_core(rwlock, false, CLOCK_REALTIME, true, abstime);
}

int pthread_rwlock_clockrdlock(
    pthread_rwlock_t *restrict rwlock,
    clockid_t clock_id,
    const struct timespec *restrict abstime
)
{
    return rwlock_lock_core(rwlock, false, clock_id, true, abstime);
}

int pthread_rwlock_wrlock(pthread_rwlock_t *rwlock)
{
    return rwlock_lock_core(rwlock, true, CLOCK_MONOTONIC, false, NULL);
}

int pthread_rwlock_timedwrlock(
    pthread_rwlock_t *restrict rwlock, const struct timespec *restrict abstime
)
{
    return rwlock_lock_core(rwlock, true, CLOCK_REALTIME, true, abstime);
}

int pthread_rwlock_clockwrlock(
    pthread_rwlock_t *restrict rwlock,
    clockid_t clock_id,
    const struct timespec *restrict abstime
)
{
    return rwlock_lock_core(rwlock, true, clock_id, true, abstime);
}

int pthread_rwlock_unlock(pthread_rwlock_t *rwlock)
{
    struct micros_pthread_rwlock_state *rw = rw_ptr(rwlock);
    bool pshared = rw != NULL && rw->pshared == MICROS_PTHREAD_PROCESS_SHARED;
    int rc = micros_pthread_rwlock_unlock_state(rw, rwlock_owner(rw));

    if (rc == 0) {
        if (__atomic_load_n(&rw->state, __ATOMIC_SEQ_CST) == 0) {
            if (
                __atomic_load_n(&rw->waiting_writers, __ATOMIC_SEQ_CST) > 0U
                || __atomic_load_n(&rw->waiting_readers, __ATOMIC_SEQ_CST) > 0U
            ) {
                micros_pthread_futex_wake((const uint32_t *)&rw->state, UINT32_MAX, pshared);
                micros_pthread_futex_wake(&rw->waiting_writers, UINT32_MAX, pshared);
            }
        }
        micros_pthread_mark_progress();
    }
    return rc;
}

/* ---- Barrier attributes & barriers ---- */

int pthread_barrierattr_init(pthread_barrierattr_t *attr)
{
    if (attr == NULL) {
        return EINVAL;
    }
    attr->__pshared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_barrierattr_destroy(pthread_barrierattr_t *attr)
{
    return attr == NULL ? EINVAL : 0;
}

int pthread_barrierattr_getpshared(
    const pthread_barrierattr_t *restrict attr, int *restrict pshared
)
{
    if (attr == NULL || pshared == NULL) {
        return EINVAL;
    }
    *pshared = attr->__pshared;
    return 0;
}

int pthread_barrierattr_setpshared(pthread_barrierattr_t *attr, int pshared)
{
    if (attr == NULL
        || (pshared != PTHREAD_PROCESS_PRIVATE && pshared != PTHREAD_PROCESS_SHARED)) {
        return EINVAL;
    }
    attr->__pshared = pshared;
    return 0;
}

int pthread_barrier_init(
    pthread_barrier_t *restrict barrier,
    const pthread_barrierattr_t *restrict attr,
    unsigned int count
)
{
    uint32_t pshared = attr != NULL ? (uint32_t)attr->__pshared : PTHREAD_PROCESS_PRIVATE;

    return micros_pthread_barrier_init_state(b_ptr(barrier), count, pshared);
}

int pthread_barrier_destroy(pthread_barrier_t *barrier)
{
    return micros_pthread_barrier_destroy_state(b_ptr(barrier));
}

int pthread_barrier_wait(pthread_barrier_t *barrier)
{
    struct micros_pthread_barrier_state *b = b_ptr(barrier);
    bool pshared = b != NULL && b->pshared == MICROS_PTHREAD_PROCESS_SHARED;
    bool serial = false;
    uint32_t my_gen = 0;
    int rc = micros_pthread_barrier_arrive_state(b, &serial, &my_gen);

    if (rc != 0) {
        return rc;
    }
    if (serial) {
        micros_pthread_futex_wake(&b->generation, UINT32_MAX, pshared);
        micros_pthread_mark_progress();
        return PTHREAD_BARRIER_SERIAL_THREAD;
    }
    while (!micros_pthread_barrier_poll_release_state(b, my_gen)) {
        (void)micros_pthread_futex_wait_abs(
            &b->generation, my_gen, pshared, CLOCK_MONOTONIC, false, NULL, false
        );
    }
    micros_pthread_mark_progress();
    return 0;
}

/* ---- Spinlocks ---- */

int pthread_spin_init(pthread_spinlock_t *lock, int pshared)
{
    if (pshared != PTHREAD_PROCESS_PRIVATE && pshared != PTHREAD_PROCESS_SHARED) {
        return EINVAL;
    }
    return micros_pthread_spin_init_state(sp_ptr(lock));
}

int pthread_spin_destroy(pthread_spinlock_t *lock)
{
    return micros_pthread_spin_destroy_state(sp_ptr(lock));
}

int pthread_spin_trylock(pthread_spinlock_t *lock)
{
    int rc = micros_pthread_spin_trylock_state(sp_ptr(lock));

    if (rc == 0) {
        micros_pthread_mark_progress();
    }
    return rc;
}

int pthread_spin_lock(pthread_spinlock_t *lock)
{
    for (uint32_t spins = 0;;) {
        int rc = micros_pthread_spin_trylock_state(sp_ptr(lock));

        if (rc == 0) {
            micros_pthread_mark_progress();
            return 0;
        }
        if (rc != EBUSY) {
            return rc;
        }
        if (++spins >= 64U) {
            spins = 0U;
            micros_pthread_yield_now();
        }
    }
}

int pthread_spin_unlock(pthread_spinlock_t *lock)
{
    int rc = micros_pthread_spin_unlock_state(sp_ptr(lock));

    if (rc == 0) {
        micros_pthread_mark_progress();
    }
    return rc;
}
