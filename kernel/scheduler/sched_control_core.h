#ifndef MICROS_KERNEL_SCHED_CONTROL_CORE_H
#define MICROS_KERNEL_SCHED_CONTROL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/sched.h"
#include "micros/syscall_abi.h"

struct micros_sched_control_request {
    enum micros_sched_control_command command;
    uint32_t flags;
    micros_endpoint_t target_endpoint;
    uint8_t priority;
    uint8_t reserved0[3];
    uint64_t quantum_counter_ticks;
    uint64_t balance_interval_ticks;
    uint64_t user_buffer;
    uint64_t user_buffer_size;
    uint32_t perf_op;
    uint32_t perf_period;
    uint32_t perf_max_samples;
    uint32_t reserved1;
};

struct micros_sched_control_state {
    bool attached;
    uint8_t reserved0[3];
    micros_endpoint_t sched_endpoint;
    struct micros_process_handle sched_process;
    uint64_t balance_interval_ticks;
    uint64_t balance_tick_counter;
    uint16_t event_head;
    uint16_t event_count;
    uint32_t reserved1;
    struct micros_sched_quantum_event events[MICROS_PROCESS_CAPACITY];
};

enum micros_syscall_abi_result micros_sched_control_decode(
    const struct micros_syscall_arguments *arguments,
    struct micros_sched_control_request *request
);

void micros_sched_control_reset(struct micros_sched_control_state *state);

enum micros_syscall_abi_result micros_sched_control_attach(
    struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint64_t balance_interval_ticks
);

enum micros_syscall_abi_result micros_sched_control_detach(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    bool force_fallback
);

enum micros_syscall_abi_result micros_sched_control_set_policy(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    micros_endpoint_t target_endpoint,
    uint8_t priority,
    uint64_t quantum_counter_ticks,
    uint32_t flags
);

bool micros_sched_control_thread_needs_quantum(
    const struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
);

bool micros_sched_control_prepare_thread_quantum(
    struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
);

enum micros_syscall_abi_result micros_sched_control_on_thread_quantum(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    bool *should_notify
);

void micros_sched_control_on_timer_tick(
    struct micros_sched_control_state *state,
    bool *should_balance
);

enum micros_syscall_abi_result micros_sched_control_peek_event(
    const struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    struct micros_sched_quantum_event *event_out
);

enum micros_syscall_abi_result micros_sched_control_pop_event(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process
);

void micros_sched_control_cancel_thread_event(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    micros_endpoint_t target_endpoint
);

enum micros_syscall_abi_result micros_sched_control_authorize_load_query(
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process
);

bool micros_sched_control_can_quiesce_target(
    const struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    micros_endpoint_t target_endpoint
);

#endif
