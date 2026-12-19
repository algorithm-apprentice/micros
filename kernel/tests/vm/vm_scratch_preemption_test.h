#ifndef KERNEL_VM_SCRATCH_PREEMPTION_TEST_H
#define KERNEL_VM_SCRATCH_PREEMPTION_TEST_H

#include <stdbool.h>

#include "kernel/trap/syscall.h"

struct hart;
struct trap_frame;

enum vm_scratch_preemption_test_trap_result {
    VM_SCRATCH_PREEMPTION_TEST_TRAP_USER_RETURN = 0,
    VM_SCRATCH_PREEMPTION_TEST_TRAP_MISMATCH,
};

_Noreturn void vm_scratch_preemption_test_launch(void);

enum vm_scratch_preemption_test_trap_result
vm_scratch_preemption_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

bool vm_scratch_preemption_test_before_user_timer(
    const struct hart *hart,
    struct trap_frame *frame
);

bool vm_scratch_preemption_test_after_user_timer(
    const struct hart *hart,
    const struct trap_frame *frame
);

bool vm_scratch_preemption_test_after_syscall_return(
    const struct hart *hart,
    const struct trap_frame *frame,
    enum syscall_return syscall_return
);

#endif
