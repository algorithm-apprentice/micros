#ifndef KERNEL_IPC_SYSCALL_H
#define KERNEL_IPC_SYSCALL_H

#include <stdbool.h>

#include "kernel/trap/syscall.h"

enum micros_syscall_return ipc_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
);

bool ipc_try_bkl_free_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
