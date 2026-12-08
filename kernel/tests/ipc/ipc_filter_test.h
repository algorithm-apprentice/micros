#ifndef MICROS_KERNEL_TESTS_IPC_IPC_FILTER_TEST_H
#define MICROS_KERNEL_TESTS_IPC_IPC_FILTER_TEST_H

#include <stdbool.h>
#include <stdint.h>

struct micros_hart;
struct micros_trap_frame;

_Noreturn void micros_ipc_filter_test_run(uint64_t hart_id);

bool micros_ipc_filter_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
