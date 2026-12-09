#ifndef MICROS_LIB_POSIX_PTHREAD_INTERNAL_H
#define MICROS_LIB_POSIX_PTHREAD_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

uint64_t micros_pthread_owner_id(bool pshared);
bool micros_pthread_owner_is_dead(uint64_t owner_id, bool pshared, void *ctx);
bool micros_pthread_cancel_is_pending(void);
void micros_pthread_mark_progress(void);
int micros_pthread_wait_step(
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime
);
void micros_pthread_yield_now(void);

#endif
