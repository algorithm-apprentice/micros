#ifndef MICROS_KERNEL_SCHED_CONTROL_SYSCALL_H
#define MICROS_KERNEL_SCHED_CONTROL_SYSCALL_H

#include <stdbool.h>

#include "kernel/trap/syscall_internal.h"
#include "micros/kernel_objects.h"

void micros_sched_control_runtime_reset(void);

enum micros_syscall_return micros_sched_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
);

void micros_sched_control_check_thread_quantum(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
);

void micros_sched_control_note_user_timer_tick(void);

bool micros_sched_control_consume_user_timer_tick(void);

void micros_sched_control_runtime_timer_tick(void);

void micros_sched_control_runtime_cancel_thread_event(
    struct micros_kernel_objects *objects,
    micros_endpoint_t target_endpoint
);

void micros_sched_control_runtime_force_detach_endpoint(
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    micros_endpoint_t endpoint
);

#endif
