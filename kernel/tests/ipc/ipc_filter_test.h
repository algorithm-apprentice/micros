#ifndef KERNEL_TESTS_IPC_IPC_FILTER_TEST_H
#define KERNEL_TESTS_IPC_IPC_FILTER_TEST_H

#include <stdbool.h>
#include <stdint.h>

struct micros_hart;
struct micros_trap_frame;

_Noreturn void ipc_filter_test_run(uint64_t hart_id);

bool ipc_filter_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
