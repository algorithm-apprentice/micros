#ifndef KERNEL_TESTS_IPC_IPC_ASYNC_TEST_H
#define KERNEL_TESTS_IPC_IPC_ASYNC_TEST_H

#include <stdbool.h>
#include <stdint.h>

struct micros_hart;
struct micros_trap_frame;

_Noreturn void ipc_async_test_run(uint64_t hart_id);

bool ipc_async_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
