#ifndef MICROS_KERNEL_IPC_SYSCALL_H
#define MICROS_KERNEL_IPC_SYSCALL_H

#include <stdbool.h>

#include "kernel/trap/syscall.h"

enum micros_syscall_return micros_ipc_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
);

bool micros_ipc_try_bkl_free_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
