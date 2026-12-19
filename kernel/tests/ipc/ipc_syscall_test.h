#ifndef KERNEL_IPC_SYSCALL_TEST_H
#define KERNEL_IPC_SYSCALL_TEST_H

#include <stdbool.h>

struct hart;
struct trap_frame;

bool ipc_syscall_test_before_ecall(
    struct hart *hart,
    struct trap_frame *frame
);

bool ipc_syscall_test_after_return(
    struct hart *hart,
    struct trap_frame *frame
);

bool ipc_syscall_test_before_timer_return(
    struct hart *hart
);

bool ipc_syscall_test_after_timer_return(
    struct hart *hart,
    struct trap_frame *frame
);

_Noreturn void ipc_syscall_runtime_run_self_test(void);
_Noreturn void ipc_syscall_test_finish(void);

#endif
