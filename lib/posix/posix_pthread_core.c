#include "lib/posix/posix_pthread_core.h"

#include "lib/posix/posix_core.h"

static void spin_lock(uint32_t *flag)
{
    for (;;) {
        uint32_t expected = 0;

        if (__atomic_compare_exchange_n(
                flag, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            return;
        }
        while (__atomic_load_n(flag, __ATOMIC_RELAXED) != 0) {
        }
    }
}

static void spin_unlock(uint32_t *flag)
{
    __atomic_store_n(flag, 0U, __ATOMIC_RELEASE);
}

int micros_pthread_mutex_init_state_ex(
    struct micros_pthread_mutex_state *m, uint32_t type, uint32_t pshared, uint32_t robust
)
{
    if (m == NULL
        || (type != MICROS_PTHREAD_MUTEX_NORMAL && type != MICROS_PTHREAD_MUTEX_ERRORCHECK
            && type != MICROS_PTHREAD_MUTEX_RECURSIVE)
        || (pshared != MICROS_PTHREAD_PROCESS_PRIVATE
            && pshared != MICROS_PTHREAD_PROCESS_SHARED)
        || (robust != MICROS_PTHREAD_MUTEX_STALLED && robust != MICROS_PTHREAD_MUTEX_ROBUST)) {
        return MICROS_POSIX_EINVAL;
    }
    *m = (struct micros_pthread_mutex_state){
        .spin = 0,
        .type = type,
        .pshared = pshared,
        .recursion = 0,
        .owner_id = 0,
        .waiters = 0,
        .destroyed = 0,
        .robust = (uint8_t)robust,
        .robust_state = MICROS_PTHREAD_MUTEX_CONSISTENT,
    };
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return 0;
}

int micros_pthread_mutex_init_state(
    struct micros_pthread_mutex_state *m, uint32_t type, uint32_t pshared
)
{
    return micros_pthread_mutex_init_state_ex(m, type, pshared, MICROS_PTHREAD_MUTEX_STALLED);
}

int micros_pthread_mutex_destroy_state(struct micros_pthread_mutex_state *m)
{
    int rc = 0;

    if (m == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&m->spin);
    if (m->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (m->recursion != 0 || m->waiters != 0) {
        rc = MICROS_POSIX_EBUSY;
    } else {
        m->destroyed = 1U;
    }
    spin_unlock(&m->spin);
    return rc;
}

int micros_pthread_mutex_try_lock_robust(
    struct micros_pthread_mutex_state *m,
    uint64_t caller_owner,
    bool is_blocking,
    micros_pthread_owner_dead_fn owner_dead_fn,
    void *owner_dead_ctx
)
{
    if (m == NULL || caller_owner == 0) {
        return MICROS_POSIX_EINVAL;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        uint64_t check_owner = 0;
        bool check_pshared = false;
        int rc = 0;

        spin_lock(&m->spin);
        if (m->destroyed != 0) {
            rc = MICROS_POSIX_EINVAL;
        } else if (
            m->robust == MICROS_PTHREAD_MUTEX_ROBUST
            && m->robust_state == MICROS_PTHREAD_MUTEX_NOTRECOVERABLE
        ) {
            rc = MICROS_POSIX_ENOTRECOVERABLE;
        } else if (m->recursion == 0) {
            m->recursion = 1U;
            m->owner_id = caller_owner;
        } else if (m->owner_id == caller_owner) {
            if (m->type == MICROS_PTHREAD_MUTEX_RECURSIVE) {
                if (m->recursion == UINT32_MAX) {
                    rc = MICROS_POSIX_EAGAIN;
                } else {
                    ++m->recursion;
                }
            } else if (
                is_blocking
                && (m->type == MICROS_PTHREAD_MUTEX_ERRORCHECK
                    || m->robust == MICROS_PTHREAD_MUTEX_ROBUST)
            ) {
                rc = MICROS_POSIX_EDEADLK;
            } else {
                rc = MICROS_POSIX_EBUSY;
            }
        } else {
            if (attempt == 0 && m->robust == MICROS_PTHREAD_MUTEX_ROBUST && owner_dead_fn != NULL) {
                check_owner = m->owner_id;
                check_pshared = (m->pshared == MICROS_PTHREAD_PROCESS_SHARED);
            }
            rc = MICROS_POSIX_EBUSY;
        }
        spin_unlock(&m->spin);

        if (check_owner == 0) {
            return rc;
        }
        if (!owner_dead_fn(check_owner, check_pshared, owner_dead_ctx)) {
            return MICROS_POSIX_EBUSY;
        }
        /* Re-verify under spinlock that the dead owner still holds the mutex. */
        spin_lock(&m->spin);
        if (m->destroyed != 0) {
            rc = MICROS_POSIX_EINVAL;
        } else if (m->robust_state == MICROS_PTHREAD_MUTEX_NOTRECOVERABLE) {
            rc = MICROS_POSIX_ENOTRECOVERABLE;
        } else if (m->recursion != 0 && m->owner_id == check_owner) {
            m->owner_id = caller_owner;
            m->recursion = 1U;
            m->robust_state = MICROS_PTHREAD_MUTEX_OWNERDEAD;
            rc = MICROS_POSIX_EOWNERDEAD;
        } else {
            /* Ownership changed concurrently; retry once on the next iteration. */
            spin_unlock(&m->spin);
            continue;
        }
        spin_unlock(&m->spin);
        return rc;
    }
    return MICROS_POSIX_EBUSY;
}

int micros_pthread_mutex_try_lock_state(
    struct micros_pthread_mutex_state *m, uint64_t caller_owner, bool is_blocking
)
{
    return micros_pthread_mutex_try_lock_robust(m, caller_owner, is_blocking, NULL, NULL);
}

int micros_pthread_mutex_consistent_state(
    struct micros_pthread_mutex_state *m, uint64_t caller_owner
)
{
    int rc = 0;

    if (m == NULL || caller_owner == 0) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&m->spin);
    if (
        m->destroyed != 0
        || m->robust != MICROS_PTHREAD_MUTEX_ROBUST
        || m->robust_state != MICROS_PTHREAD_MUTEX_OWNERDEAD
        || m->recursion == 0
        || m->owner_id != caller_owner
    ) {
        rc = MICROS_POSIX_EINVAL;
    } else {
        m->robust_state = MICROS_PTHREAD_MUTEX_CONSISTENT;
    }
    spin_unlock(&m->spin);
    return rc;
}

void micros_pthread_mutex_waiter_adjust(struct micros_pthread_mutex_state *m, int delta)
{
    if (m == NULL) {
        return;
    }
    spin_lock(&m->spin);
    if (delta > 0) {
        m->waiters += (uint32_t)delta;
    } else if (delta < 0 && m->waiters >= (uint32_t)(-delta)) {
        m->waiters -= (uint32_t)(-delta);
    }
    spin_unlock(&m->spin);
}

int micros_pthread_mutex_unlock_state(struct micros_pthread_mutex_state *m, uint64_t caller_owner)
{
    int rc = 0;

    if (m == NULL || caller_owner == 0) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&m->spin);
    if (m->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (m->recursion == 0 || m->owner_id != caller_owner) {
        rc = MICROS_POSIX_EPERM;
    } else {
        --m->recursion;
        if (m->recursion == 0) {
            if (
                m->robust == MICROS_PTHREAD_MUTEX_ROBUST
                && m->robust_state == MICROS_PTHREAD_MUTEX_OWNERDEAD
            ) {
                m->robust_state = MICROS_PTHREAD_MUTEX_NOTRECOVERABLE;
            }
            m->owner_id = 0;
        }
    }
    spin_unlock(&m->spin);
    return rc;
}

int micros_pthread_cond_init_state(
    struct micros_pthread_cond_state *c, uint32_t clock_id, uint32_t pshared
)
{
    if (c == NULL
        || (clock_id != 0 && clock_id != 1)
        || (pshared != MICROS_PTHREAD_PROCESS_PRIVATE
            && pshared != MICROS_PTHREAD_PROCESS_SHARED)) {
        return MICROS_POSIX_EINVAL;
    }
    *c = (struct micros_pthread_cond_state){
        .spin = 0,
        .seq = 0,
        .bcast_seq = 0,
        .signal_credit = 0,
        .waiters = 0,
        .clock_id = clock_id,
        .pshared = pshared,
        .destroyed = 0,
    };
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return 0;
}

int micros_pthread_cond_destroy_state(struct micros_pthread_cond_state *c)
{
    int rc = 0;

    if (c == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&c->spin);
    if (c->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (c->waiters != 0) {
        rc = MICROS_POSIX_EBUSY;
    } else {
        c->destroyed = 1U;
    }
    spin_unlock(&c->spin);
    return rc;
}

int micros_pthread_cond_enter_wait(
    struct micros_pthread_cond_state *c, uint32_t *seq_out, uint32_t *bcast_out
)
{
    int rc = 0;

    if (c == NULL || seq_out == NULL || bcast_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&c->spin);
    if (c->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else {
        *seq_out = c->seq;
        *bcast_out = c->bcast_seq;
        ++c->waiters;
    }
    spin_unlock(&c->spin);
    return rc;
}

int micros_pthread_cond_try_consume_wake(
    struct micros_pthread_cond_state *c, uint32_t ticket_seq, uint32_t ticket_bcast, bool *woke_out
)
{
    int rc = 0;
    bool woke = false;

    if (c == NULL || woke_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&c->spin);
    if (c->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (c->bcast_seq != ticket_bcast) {
        if (c->waiters > 0) {
            --c->waiters;
        }
        if (c->signal_credit > c->waiters) {
            c->signal_credit = c->waiters;
        }
        woke = true;
    } else if (c->seq != ticket_seq && c->signal_credit > 0) {
        --c->signal_credit;
        if (c->waiters > 0) {
            --c->waiters;
        }
        if (c->signal_credit > c->waiters) {
            c->signal_credit = c->waiters;
        }
        woke = true;
    }
    spin_unlock(&c->spin);
    *woke_out = woke;
    return rc;
}

void micros_pthread_cond_abort_wait(struct micros_pthread_cond_state *c)
{
    if (c == NULL) {
        return;
    }
    spin_lock(&c->spin);
    if (c->waiters > 0) {
        --c->waiters;
    }
    if (c->signal_credit > c->waiters) {
        c->signal_credit = c->waiters;
    }
    spin_unlock(&c->spin);
}

int micros_pthread_cond_signal_state(struct micros_pthread_cond_state *c)
{
    int rc = 0;

    if (c == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&c->spin);
    if (c->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (c->waiters > 0) {
        ++c->seq;
        if (c->signal_credit < c->waiters) {
            ++c->signal_credit;
        }
    }
    spin_unlock(&c->spin);
    return rc;
}

int micros_pthread_cond_broadcast_state(struct micros_pthread_cond_state *c)
{
    int rc = 0;

    if (c == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&c->spin);
    if (c->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (c->waiters > 0) {
        ++c->bcast_seq;
        ++c->seq;
        c->signal_credit = 0;
    }
    spin_unlock(&c->spin);
    return rc;
}

int micros_pthread_rwlock_init_state(struct micros_pthread_rwlock_state *rw, uint32_t pshared)
{
    if (rw == NULL
        || (pshared != MICROS_PTHREAD_PROCESS_PRIVATE
            && pshared != MICROS_PTHREAD_PROCESS_SHARED)) {
        return MICROS_POSIX_EINVAL;
    }
    *rw = (struct micros_pthread_rwlock_state){
        .spin = 0,
        .state = 0,
        .waiting_writers = 0,
        .waiting_readers = 0,
        .writer_owner = 0,
        .pshared = pshared,
        .destroyed = 0,
    };
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return 0;
}

int micros_pthread_rwlock_destroy_state(struct micros_pthread_rwlock_state *rw)
{
    int rc = 0;

    if (rw == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&rw->spin);
    if (rw->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (rw->state != 0 || rw->waiting_writers != 0 || rw->waiting_readers != 0) {
        rc = MICROS_POSIX_EBUSY;
    } else {
        rw->destroyed = 1U;
    }
    spin_unlock(&rw->spin);
    return rc;
}

int micros_pthread_rwlock_try_rdlock_state(
    struct micros_pthread_rwlock_state *rw, uint64_t caller_owner, bool is_blocking
)
{
    int rc = 0;

    if (rw == NULL || caller_owner == 0) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&rw->spin);
    if (rw->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (rw->state == -1 && rw->writer_owner == caller_owner) {
        rc = is_blocking ? MICROS_POSIX_EDEADLK : MICROS_POSIX_EBUSY;
    } else if (rw->state >= 0 && rw->waiting_writers == 0) {
        if (rw->state == INT32_MAX) {
            rc = MICROS_POSIX_EAGAIN;
        } else {
            ++rw->state;
        }
    } else {
        rc = MICROS_POSIX_EBUSY;
    }
    spin_unlock(&rw->spin);
    return rc;
}

int micros_pthread_rwlock_try_wrlock_state(
    struct micros_pthread_rwlock_state *rw, uint64_t caller_owner, bool is_blocking
)
{
    int rc = 0;

    if (rw == NULL || caller_owner == 0) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&rw->spin);
    if (rw->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (rw->state == -1 && rw->writer_owner == caller_owner) {
        rc = is_blocking ? MICROS_POSIX_EDEADLK : MICROS_POSIX_EBUSY;
    } else if (rw->state == 0) {
        rw->state = -1;
        rw->writer_owner = caller_owner;
    } else {
        rc = MICROS_POSIX_EBUSY;
    }
    spin_unlock(&rw->spin);
    return rc;
}

void micros_pthread_rwlock_waiter_adjust(
    struct micros_pthread_rwlock_state *rw, bool is_writer, int delta
)
{
    uint32_t *counter;

    if (rw == NULL) {
        return;
    }
    spin_lock(&rw->spin);
    counter = is_writer ? &rw->waiting_writers : &rw->waiting_readers;
    if (delta > 0) {
        *counter += (uint32_t)delta;
    } else if (delta < 0 && *counter >= (uint32_t)(-delta)) {
        *counter -= (uint32_t)(-delta);
    }
    spin_unlock(&rw->spin);
}

int micros_pthread_rwlock_unlock_state(
    struct micros_pthread_rwlock_state *rw, uint64_t caller_owner
)
{
    int rc = 0;

    if (rw == NULL || caller_owner == 0) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&rw->spin);
    if (rw->destroyed != 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (rw->state == -1) {
        if (rw->writer_owner != caller_owner) {
            rc = MICROS_POSIX_EPERM;
        } else {
            rw->state = 0;
            rw->writer_owner = 0;
        }
    } else if (rw->state > 0) {
        --rw->state;
    } else {
        rc = MICROS_POSIX_EPERM;
    }
    spin_unlock(&rw->spin);
    return rc;
}

int micros_pthread_barrier_init_state(
    struct micros_pthread_barrier_state *b, uint32_t count, uint32_t pshared
)
{
    if (b == NULL || count == 0
        || (pshared != MICROS_PTHREAD_PROCESS_PRIVATE
            && pshared != MICROS_PTHREAD_PROCESS_SHARED)) {
        return MICROS_POSIX_EINVAL;
    }
    *b = (struct micros_pthread_barrier_state){
        .spin = 0,
        .count = count,
        .arrived = 0,
        .generation = 0,
        .pshared = pshared,
        .destroyed = 0,
        .active_waiters = 0,
        .reserved = 0,
    };
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return 0;
}

int micros_pthread_barrier_destroy_state(struct micros_pthread_barrier_state *b)
{
    int rc = 0;

    if (b == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&b->spin);
    if (b->destroyed != 0 || b->count == 0) {
        rc = MICROS_POSIX_EINVAL;
    } else if (b->arrived != 0 || b->active_waiters != 0) {
        rc = MICROS_POSIX_EBUSY;
    } else {
        b->destroyed = 1U;
    }
    spin_unlock(&b->spin);
    return rc;
}

int micros_pthread_barrier_arrive_state(
    struct micros_pthread_barrier_state *b, bool *serial_out, uint32_t *gen_out
)
{
    int rc = 0;

    if (b == NULL || serial_out == NULL || gen_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    spin_lock(&b->spin);
    if (b->destroyed != 0 || b->count == 0) {
        rc = MICROS_POSIX_EINVAL;
    } else {
        uint32_t gen = b->generation;

        ++b->arrived;
        if (b->arrived >= b->count) {
            b->arrived = 0;
            ++b->generation;
            *serial_out = true;
            *gen_out = gen;
        } else {
            ++b->active_waiters;
            *serial_out = false;
            *gen_out = gen;
        }
    }
    spin_unlock(&b->spin);
    return rc;
}

bool micros_pthread_barrier_poll_release_state(
    struct micros_pthread_barrier_state *b, uint32_t my_gen
)
{
    bool released = false;

    if (b == NULL) {
        return true;
    }
    spin_lock(&b->spin);
    if (b->generation != my_gen) {
        if (b->active_waiters > 0) {
            --b->active_waiters;
        }
        released = true;
    }
    spin_unlock(&b->spin);
    return released;
}

int micros_pthread_spin_init_state(struct micros_pthread_spin_state *s)
{
    if (s == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    __atomic_store_n(&s->locked, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&s->destroyed, 0U, __ATOMIC_RELEASE);
    return 0;
}

int micros_pthread_spin_destroy_state(struct micros_pthread_spin_state *s)
{
    if (s == NULL || __atomic_load_n(&s->destroyed, __ATOMIC_ACQUIRE) != 0) {
        return MICROS_POSIX_EINVAL;
    }
    if (__atomic_load_n(&s->locked, __ATOMIC_ACQUIRE) != 0) {
        return MICROS_POSIX_EBUSY;
    }
    __atomic_store_n(&s->destroyed, 1U, __ATOMIC_RELEASE);
    return 0;
}

int micros_pthread_spin_trylock_state(struct micros_pthread_spin_state *s)
{
    uint32_t expected = 0;

    if (s == NULL || __atomic_load_n(&s->destroyed, __ATOMIC_ACQUIRE) != 0) {
        return MICROS_POSIX_EINVAL;
    }
    if (__atomic_compare_exchange_n(
            &s->locked, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
        )) {
        return 0;
    }
    return MICROS_POSIX_EBUSY;
}

int micros_pthread_spin_unlock_state(struct micros_pthread_spin_state *s)
{
    if (s == NULL || __atomic_load_n(&s->destroyed, __ATOMIC_ACQUIRE) != 0) {
        return MICROS_POSIX_EINVAL;
    }
    if (__atomic_load_n(&s->locked, __ATOMIC_ACQUIRE) == 0) {
        return MICROS_POSIX_EPERM;
    }
    __atomic_store_n(&s->locked, 0U, __ATOMIC_RELEASE);
    return 0;
}

int micros_pthread_tls_key_create_state(
    struct micros_pthread_tls_table *table, uint32_t *key_out, void (*destructor)(void *)
)
{
    if (table == NULL || key_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    for (uint32_t i = 0; i < MICROS_PTHREAD_KEYS_MAX; ++i) {
        if (!table->keys[i].in_use) {
            uint32_t gen = table->keys[i].generation + 1U;

            if (gen == 0) {
                gen = 1U;
            }
            table->keys[i].in_use = true;
            table->keys[i].generation = gen;
            table->keys[i].destructor = destructor;
            *key_out = i;
            return 0;
        }
    }
    return MICROS_POSIX_EAGAIN;
}

int micros_pthread_tls_key_delete_state(struct micros_pthread_tls_table *table, uint32_t key)
{
    if (table == NULL || key >= MICROS_PTHREAD_KEYS_MAX || !table->keys[key].in_use) {
        return MICROS_POSIX_EINVAL;
    }
    table->keys[key].in_use = false;
    table->keys[key].destructor = NULL;
    ++table->keys[key].generation;
    if (table->keys[key].generation == 0) {
        table->keys[key].generation = 1U;
    }
    return 0;
}

void *micros_pthread_tls_get_state(
    const struct micros_pthread_tls_table *table,
    const struct micros_pthread_tls_values *vals,
    uint32_t key
)
{
    if (table == NULL || vals == NULL || key >= MICROS_PTHREAD_KEYS_MAX
        || !table->keys[key].in_use
        || vals->slots[key].generation != table->keys[key].generation) {
        return NULL;
    }
    return vals->slots[key].value;
}

int micros_pthread_tls_set_state(
    const struct micros_pthread_tls_table *table,
    struct micros_pthread_tls_values *vals,
    uint32_t key,
    const void *value
)
{
    if (table == NULL || vals == NULL || key >= MICROS_PTHREAD_KEYS_MAX
        || !table->keys[key].in_use) {
        return MICROS_POSIX_EINVAL;
    }
    vals->slots[key].generation = table->keys[key].generation;
    vals->slots[key].value = (void *)(uintptr_t)value;
    return 0;
}

void micros_pthread_tls_run_destructors(
    const struct micros_pthread_tls_table *table,
    struct micros_pthread_tls_values *vals
)
{
    if (table == NULL || vals == NULL) {
        return;
    }
    for (int iter = 0; iter < MICROS_PTHREAD_DESTRUCTOR_ITERATIONS; ++iter) {
        bool any = false;

        for (uint32_t k = 0; k < MICROS_PTHREAD_KEYS_MAX; ++k) {
            if (!table->keys[k].in_use || table->keys[k].destructor == NULL
                || vals->slots[k].generation != table->keys[k].generation
                || vals->slots[k].value == NULL) {
                continue;
            }
            void *val = vals->slots[k].value;

            vals->slots[k].value = NULL;
            table->keys[k].destructor(val);
            any = true;
        }
        if (!any) {
            break;
        }
    }
}
