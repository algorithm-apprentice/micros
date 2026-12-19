#ifndef KERNEL_IPC_ECALL_TEST_H
#define KERNEL_IPC_ECALL_TEST_H

#include <stdbool.h>

struct hart;
struct trap_frame;

bool ipc_ecall_core_test_finish_trap(
    struct hart *hart,
    struct trap_frame *frame
);

_Noreturn void ipc_ecall_core_runtime_run_self_test(void);
_Noreturn void ipc_ecall_core_test_finish(void);

#endif
