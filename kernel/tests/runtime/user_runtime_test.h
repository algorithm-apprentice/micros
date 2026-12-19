#ifndef KERNEL_USER_RUNTIME_TEST_H
#define KERNEL_USER_RUNTIME_TEST_H

#include <stdbool.h>

#include "kernel/trap/syscall.h"

struct hart;
struct trap_frame;

enum user_runtime_test_trap_result {
    USER_RUNTIME_TEST_TRAP_MISMATCH = 0,
    USER_RUNTIME_TEST_TRAP_USER_RETURN,
    USER_RUNTIME_TEST_TRAP_SUPERVISOR_RETURN,
};

enum user_runtime_test_trap_result
user_runtime_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

bool user_runtime_test_before_ecall(
    struct hart *hart,
    struct trap_frame *frame
);

bool user_runtime_test_after_dispatch(
    struct hart *hart,
    struct trap_frame *frame,
    enum syscall_return syscall_return
);

_Noreturn void user_runtime_test_finish(void);
_Noreturn void user_runtime_runtime_run_self_test(void);

#endif
