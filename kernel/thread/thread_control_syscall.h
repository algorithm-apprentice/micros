#ifndef MICROS_KERNEL_THREAD_CONTROL_SYSCALL_H
#define MICROS_KERNEL_THREAD_CONTROL_SYSCALL_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/trap/syscall_internal.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"

void micros_thread_control_runtime_reset(void);

void micros_thread_control_check_futex_timeouts(
    struct micros_kernel_objects *objects,
    const struct micros_hart *current_hart,
    uint64_t now_ticks
);

bool micros_thread_control_cancel_futex_for_signal(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct micros_hart *current_hart
);

bool micros_thread_control_terminate_other_threads(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_vm_handoff_state *vm,
    struct micros_process_handle process,
    struct micros_thread_handle survivor,
    const struct micros_hart *current_hart
);

bool micros_thread_control_futex_has_active_waiters(void);

bool micros_thread_control_try_bkl_free_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

enum micros_syscall_return micros_thread_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
);

#endif
