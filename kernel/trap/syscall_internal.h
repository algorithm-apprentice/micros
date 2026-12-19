#ifndef KERNEL_SYSCALL_INTERNAL_H
#define KERNEL_SYSCALL_INTERNAL_H

#include "kernel/trap/syscall.h"

_Noreturn void syscall_panic_syscall(
    struct hart *hart,
    struct trap_frame *frame,
    const char *reason
);
bool syscall_decode_controls(
    struct trap_frame *frame,
    const struct syscall_arguments *arguments
);
void syscall_resolve_context(
    struct hart *hart,
    struct trap_frame *frame,
    const struct syscall_arguments *arguments,
    struct syscall_context *context
);

#endif
