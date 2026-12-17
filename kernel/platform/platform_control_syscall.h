#ifndef MICROS_KERNEL_PLATFORM_PLATFORM_CONTROL_SYSCALL_H
#define MICROS_KERNEL_PLATFORM_PLATFORM_CONTROL_SYSCALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kernel/trap/syscall.h"

void micros_platform_control_runtime_reset(void);

void micros_platform_control_probe_devices(void);

bool micros_platform_control_read_hw_entropy(uint8_t *out, size_t length);

bool micros_platform_control_slot_is_bound(uintptr_t mmio_base);

enum micros_syscall_return micros_platform_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
);

#endif
