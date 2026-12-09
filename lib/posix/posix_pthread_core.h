#ifndef MICROS_LIB_POSIX_PTHREAD_CORE_H
#define MICROS_LIB_POSIX_PTHREAD_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_PTHREAD_MUTEX_NORMAL = 0,
    MICROS_PTHREAD_MUTEX_ERRORCHECK = 1,
    MICROS_PTHREAD_MUTEX_RECURSIVE = 2,
    MICROS_PTHREAD_MUTEX_DEFAULT = MICROS_PTHREAD_MUTEX_NORMAL,

    MICROS_PTHREAD_MUTEX_STALLED = 0,
    MICROS_PTHREAD_MUTEX_ROBUST = 1,

    MICROS_PTHREAD_MUTEX_CONSISTENT = 0,
    MICROS_PTHREAD_MUTEX_OWNERDEAD = 1,
    MICROS_PTHREAD_MUTEX_NOTRECOVERABLE = 2,

    MICROS_PTHREAD_PROCESS_PRIVATE = 0,
    MICROS_PTHREAD_PROCESS_SHARED = 1,

    MICROS_PTHREAD_KEYS_MAX = 128,
    MICROS_PTHREAD_DESTRUCTOR_ITERATIONS = 4,

    MICROS_PTHREAD_BARRIER_SERIAL_THREAD = -1,
};

struct micros_pthread_mutex_state {
    uint32_t spin;
    uint32_t type;
    uint32_t pshared;
    uint32_t recursion;
    uint64_t owner_id;
    uint32_t waiters;
    uint16_t destroyed;
    uint8_t robust;
    uint8_t robust_state;
};

struct micros_pthread_cond_state {
    uint32_t spin;
    uint32_t seq;
    uint32_t bcast_seq;
    uint32_t signal_credit;
    uint32_t waiters;
    uint32_t clock_id;
    uint32_t pshared;
    uint32_t destroyed;
};

struct micros_pthread_rwlock_state {
    uint32_t spin;
    int32_t state;
    uint32_t waiting_writers;
    uint32_t waiting_readers;
    uint64_t writer_owner;
    uint32_t pshared;
    uint32_t destroyed;
};

struct micros_pthread_barrier_state {
    uint32_t spin;
    uint32_t count;
    uint32_t arrived;
    uint32_t generation;
    uint32_t pshared;
    uint32_t destroyed;
    uint32_t active_waiters;
    uint32_t reserved;
};

struct micros_pthread_spin_state {
    uint32_t locked;
    uint32_t destroyed;
};

struct micros_pthread_tls_key_entry {
    bool in_use;
    uint32_t generation;
    void (*destructor)(void *);
};

struct micros_pthread_tls_table {
    struct micros_pthread_tls_key_entry keys[MICROS_PTHREAD_KEYS_MAX];
};

struct micros_pthread_tls_slot {
    uint32_t generation;
    void *value;
};

struct micros_pthread_tls_values {
    struct micros_pthread_tls_slot slots[MICROS_PTHREAD_KEYS_MAX];
};

_Static_assert(sizeof(struct micros_pthread_mutex_state) == 32, "mutex state must be 32 bytes");
_Static_assert(sizeof(struct micros_pthread_cond_state) == 32, "cond state must be 32 bytes");
_Static_assert(sizeof(struct micros_pthread_rwlock_state) == 32, "rwlock state must be 32 bytes");
_Static_assert(sizeof(struct micros_pthread_barrier_state) == 32, "barrier state must be 32 bytes");
_Static_assert(sizeof(struct micros_pthread_spin_state) == 8, "spin state must be 8 bytes");

typedef bool (*micros_pthread_owner_dead_fn)(uint64_t owner_id, bool pshared, void *ctx);

int micros_pthread_mutex_init_state(
    struct micros_pthread_mutex_state *m, uint32_t type, uint32_t pshared
);
int micros_pthread_mutex_init_state_ex(
    struct micros_pthread_mutex_state *m, uint32_t type, uint32_t pshared, uint32_t robust
);
int micros_pthread_mutex_destroy_state(struct micros_pthread_mutex_state *m);
int micros_pthread_mutex_try_lock_state(
    struct micros_pthread_mutex_state *m, uint64_t caller_owner, bool is_blocking
);
int micros_pthread_mutex_try_lock_robust(
    struct micros_pthread_mutex_state *m,
    uint64_t caller_owner,
    bool is_blocking,
    micros_pthread_owner_dead_fn owner_dead_fn,
    void *owner_dead_ctx
);
int micros_pthread_mutex_consistent_state(
    struct micros_pthread_mutex_state *m, uint64_t caller_owner
);
void micros_pthread_mutex_waiter_adjust(struct micros_pthread_mutex_state *m, int delta);
int micros_pthread_mutex_unlock_state(struct micros_pthread_mutex_state *m, uint64_t caller_owner);

int micros_pthread_cond_init_state(
    struct micros_pthread_cond_state *c, uint32_t clock_id, uint32_t pshared
);
int micros_pthread_cond_destroy_state(struct micros_pthread_cond_state *c);
int micros_pthread_cond_enter_wait(
    struct micros_pthread_cond_state *c, uint32_t *seq_out, uint32_t *bcast_out
);
int micros_pthread_cond_try_consume_wake(
    struct micros_pthread_cond_state *c, uint32_t ticket_seq, uint32_t ticket_bcast, bool *woke_out
);
void micros_pthread_cond_abort_wait(struct micros_pthread_cond_state *c);
int micros_pthread_cond_signal_state(struct micros_pthread_cond_state *c);
int micros_pthread_cond_broadcast_state(struct micros_pthread_cond_state *c);

int micros_pthread_rwlock_init_state(struct micros_pthread_rwlock_state *rw, uint32_t pshared);
int micros_pthread_rwlock_destroy_state(struct micros_pthread_rwlock_state *rw);
int micros_pthread_rwlock_try_rdlock_state(
    struct micros_pthread_rwlock_state *rw, uint64_t caller_owner, bool is_blocking
);
int micros_pthread_rwlock_try_wrlock_state(
    struct micros_pthread_rwlock_state *rw, uint64_t caller_owner, bool is_blocking
);
void micros_pthread_rwlock_waiter_adjust(
    struct micros_pthread_rwlock_state *rw, bool is_writer, int delta
);
int micros_pthread_rwlock_unlock_state(
    struct micros_pthread_rwlock_state *rw, uint64_t caller_owner
);

int micros_pthread_barrier_init_state(
    struct micros_pthread_barrier_state *b, uint32_t count, uint32_t pshared
);
int micros_pthread_barrier_destroy_state(struct micros_pthread_barrier_state *b);
int micros_pthread_barrier_arrive_state(
    struct micros_pthread_barrier_state *b, bool *serial_out, uint32_t *gen_out
);
bool micros_pthread_barrier_poll_release_state(
    struct micros_pthread_barrier_state *b, uint32_t my_gen
);

int micros_pthread_spin_init_state(struct micros_pthread_spin_state *s);
int micros_pthread_spin_destroy_state(struct micros_pthread_spin_state *s);
int micros_pthread_spin_trylock_state(struct micros_pthread_spin_state *s);
int micros_pthread_spin_unlock_state(struct micros_pthread_spin_state *s);

int micros_pthread_tls_key_create_state(
    struct micros_pthread_tls_table *table, uint32_t *key_out, void (*destructor)(void *)
);
int micros_pthread_tls_key_delete_state(struct micros_pthread_tls_table *table, uint32_t key);
void *micros_pthread_tls_get_state(
    const struct micros_pthread_tls_table *table,
    const struct micros_pthread_tls_values *vals,
    uint32_t key
);
int micros_pthread_tls_set_state(
    const struct micros_pthread_tls_table *table,
    struct micros_pthread_tls_values *vals,
    uint32_t key,
    const void *value
);
void micros_pthread_tls_run_destructors(
    const struct micros_pthread_tls_table *table,
    struct micros_pthread_tls_values *vals
);

#endif
