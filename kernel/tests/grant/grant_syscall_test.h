#ifndef KERNEL_GRANT_SYSCALL_TEST_H
#define KERNEL_GRANT_SYSCALL_TEST_H

#include <stdbool.h>

#include "kernel/trap/syscall.h"

struct micros_hart;
struct micros_trap_frame;

enum grant_syscall_test_control_result {
    GRANT_SYSCALL_TEST_CONTROL_INACTIVE = 0,
    GRANT_SYSCALL_TEST_CONTROL_USER_RETURN,
    GRANT_SYSCALL_TEST_CONTROL_SUPERVISOR_RETURN,
    GRANT_SYSCALL_TEST_CONTROL_MISMATCH,
};

bool grant_syscall_test_before_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

bool grant_syscall_test_after_dispatch(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum micros_syscall_return syscall_return
);

bool grant_syscall_test_after_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

enum grant_syscall_test_control_result
grant_syscall_test_handle_control_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

_Noreturn void micros_grant_syscall_test_finish(void);
_Noreturn void grant_syscall_runtime_run_self_test(void);

#endif
