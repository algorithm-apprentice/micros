#ifndef MICROS_KERNEL_VM_DYNAMIC_SYSCALL_H
#define MICROS_KERNEL_VM_DYNAMIC_SYSCALL_H

#include <stdbool.h>
#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "kernel/trap/syscall_internal.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/pm.h"

bool micros_vm_dynamic_handle_user_page_fault(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    uint64_t cause_code
);

bool micros_vm_dynamic_handle_user_exception(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    uint64_t cause_code
);

bool micros_vm_dynamic_enqueue_vm_fault(
    struct micros_process_handle owner,
    struct micros_thread_handle thread_handle,
    uint64_t fault_address,
    uint64_t fault_pc,
    uint32_t cause_code
);

bool micros_vm_dynamic_enqueue_pm_fault(
    struct micros_process_handle owner,
    struct micros_thread_handle thread_handle,
    uint32_t cause_code
);

enum micros_syscall_return micros_vm_dynamic_syscall_handle(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_arguments *args,
    const struct micros_syscall_context *context
);

#endif
