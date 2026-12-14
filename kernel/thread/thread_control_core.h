#ifndef MICROS_KERNEL_THREAD_CONTROL_CORE_H
#define MICROS_KERNEL_THREAD_CONTROL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/kernel_objects.h"
#include "micros/syscall_abi.h"
#include "micros/thread_control.h"

struct micros_thread_control_request {
    enum micros_thread_control_command command;
    uint64_t entry_pc;
    uint64_t stack_top;
    uint64_t arg0;
    uint64_t tp_value;
    uint64_t output_address;
    uint64_t clear_tid_address;
    uint64_t futex_uaddr;
    uint32_t futex_expected;
    uint32_t futex_max_wake;
    uint32_t futex_flags;
    uint64_t futex_timeout_ns;
    uint64_t target_thread_token;
    uint64_t affinity_mask;
};

struct micros_futex_key {
    uint64_t address;
    uint32_t process_generation;
    uint16_t process_slot;
    uint8_t shared;
    uint8_t reserved;
};

struct micros_futex_waiter {
    bool active;
    struct micros_thread_handle thread;
    struct micros_futex_key key;
    uint64_t sequence;
    uint64_t deadline_ticks;
};

struct micros_futex_table {
    uint64_t next_sequence;
    size_t active_count;
    struct micros_futex_waiter waiters[MICROS_THREAD_CAPACITY];
};

enum micros_syscall_abi_result micros_thread_control_decode(
    const struct micros_syscall_arguments *arguments,
    struct micros_thread_control_request *request_out
);

void micros_futex_table_init(struct micros_futex_table *table);

struct micros_futex_key micros_futex_key_private(
    struct micros_process_handle process,
    uint64_t user_va
);

struct micros_futex_key micros_futex_key_shared(uint64_t physical_address);

bool micros_futex_keys_equal(
    const struct micros_futex_key *a,
    const struct micros_futex_key *b
);

bool micros_futex_wait_register(
    struct micros_futex_table *table,
    struct micros_thread_handle thread,
    struct micros_futex_key key,
    uint64_t deadline_ticks
);

bool micros_futex_cancel_thread(
    struct micros_futex_table *table,
    struct micros_thread_handle thread
);

bool micros_futex_thread_is_waiting(
    const struct micros_futex_table *table,
    struct micros_thread_handle thread
);

bool micros_futex_has_waiter(
    const struct micros_futex_table *table,
    struct micros_futex_key key
);

size_t micros_futex_wake(
    struct micros_futex_table *table,
    struct micros_futex_key key,
    uint32_t max_wake,
    struct micros_thread_handle *woken_out,
    size_t woken_capacity
);

size_t micros_futex_expire_timeouts(
    struct micros_futex_table *table,
    uint64_t now_ticks,
    struct micros_thread_handle *expired_out,
    size_t expired_capacity
);

bool micros_process_collect_live_threads(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    struct micros_thread_handle *threads_out,
    size_t capacity,
    size_t *count_out
);

bool micros_process_find_first_live_thread(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    struct micros_thread_handle *thread_out
);

bool micros_process_find_ipc_reply_thread(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uint32_t callee_endpoint,
    struct micros_thread_handle *thread_out
);

bool micros_process_find_ipc_reply_thread_by_type(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uint32_t callee_endpoint,
    uint32_t expected_call_type,
    struct micros_thread_handle *thread_out
);

#endif
