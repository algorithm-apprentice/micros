#ifndef KERNEL_IPC_FILTER_SYSCALL_H
#define KERNEL_IPC_FILTER_SYSCALL_H

#include "kernel/trap/syscall.h"

enum syscall_return ipc_filter_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct syscall_context *context,
    const struct syscall_arguments *arguments
);

#endif
