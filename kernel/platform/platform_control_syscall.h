#ifndef KERNEL_PLATFORM_PLATFORM_CONTROL_SYSCALL_H
#define KERNEL_PLATFORM_PLATFORM_CONTROL_SYSCALL_H

#include "kernel/trap/syscall_internal.h"

enum micros_syscall_return platform_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
);

#endif
