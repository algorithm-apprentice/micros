#ifndef KERNEL_VM_FILE_SYSCALL_H
#define KERNEL_VM_FILE_SYSCALL_H

#include "kernel/trap/syscall.h"

enum micros_syscall_return vm_file_syscall_handle(
    struct micros_hart *hart, struct micros_trap_frame *frame,
    const struct micros_syscall_arguments *arguments, const struct micros_syscall_context *context
);

#endif
