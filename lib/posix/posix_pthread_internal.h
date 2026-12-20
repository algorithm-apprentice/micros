#ifndef PLIBC_LIB_POSIX_PTHREAD_INTERNAL_H
#define PLIBC_LIB_POSIX_PTHREAD_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

uint64_t plibc_pthread_owner_id(bool pshared);
bool plibc_pthread_owner_is_dead(uint64_t owner_id, bool pshared, void *ctx);
bool plibc_pthread_cancel_is_pending(void);
void plibc_pthread_mark_progress(void);
int plibc_pthread_wait_step(
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime
);
int plibc_pthread_futex_wait_abs(
    const uint32_t *uaddr,
    uint32_t expected,
    bool pshared,
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime,
    bool cap_robust_poll
);
void plibc_pthread_futex_wake(
    const uint32_t *uaddr,
    uint32_t max_wake,
    bool pshared
);
void plibc_pthread_yield_now(void);

#endif
