#ifndef MICROS_KERNEL_BLK_BLK_CONTROL_SYSCALL_H
#define MICROS_KERNEL_BLK_BLK_CONTROL_SYSCALL_H

#include <stdint.h>

#include "kernel/trap/syscall_internal.h"

void micros_blk_control_runtime_reset(void);

uintptr_t micros_blk_control_claimed_mmio_base(void);

enum micros_syscall_return micros_blk_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
);

#endif
