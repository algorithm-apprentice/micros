#ifndef THREAD_CONTROL_H
#define THREAD_CONTROL_H

#include <stddef.h>
#include <stdint.h>

enum thread_control_command {
    THREAD_CONTROL_CREATE = 1,
    THREAD_CONTROL_EXIT = 2,
    THREAD_CONTROL_YIELD = 3,
    THREAD_CONTROL_FUTEX_WAIT = 4,
    THREAD_CONTROL_FUTEX_WAKE = 5,
    THREAD_CONTROL_SELF = 6,
    THREAD_CONTROL_TERMINATE_SIBLINGS = 7,
    THREAD_CONTROL_INTERRUPT = 8,
    THREAD_CONTROL_CPUTIME = 9,
    THREAD_CONTROL_GETCPU = 10,
    THREAD_CONTROL_SET_AFFINITY = 11,
    THREAD_CONTROL_GET_AFFINITY = 12,
};

enum micros_futex_flags {
    FUTEX_PRIVATE = 0,
    FUTEX_SHARED = 1,
    FUTEX_FLAG_MASK = FUTEX_SHARED,
};

struct thread_self_info {
    uint64_t token;
    uint32_t live_thread_count;
    uint32_t reserved;
};

_Static_assert(
    sizeof(struct thread_self_info) == 16,
    "thread self info ABI must remain 16 bytes"
);

static inline uint64_t thread_token_encode(uint16_t slot, uint32_t generation)
{
    return ((uint64_t)generation << 16) | (uint64_t)slot;
}

static inline uint16_t thread_token_slot(uint64_t token)
{
    return (uint16_t)(token & UINT64_C(0xffff));
}

static inline uint32_t thread_token_generation(uint64_t token)
{
    return (uint32_t)(token >> 16);
}

#endif
