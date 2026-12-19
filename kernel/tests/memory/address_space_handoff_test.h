#ifndef KERNEL_ADDRESS_SPACE_HANDOFF_TEST_H
#define KERNEL_ADDRESS_SPACE_HANDOFF_TEST_H

#include <stdbool.h>

#include "kernel/trap/syscall.h"

struct micros_hart;
struct micros_trap_frame;

enum address_space_handoff_test_trap_result {
    ADDRESS_SPACE_HANDOFF_TEST_TRAP_INACTIVE = 0,
    ADDRESS_SPACE_HANDOFF_TEST_TRAP_USER_RETURN,
    ADDRESS_SPACE_HANDOFF_TEST_TRAP_SUPERVISOR_RETURN,
    ADDRESS_SPACE_HANDOFF_TEST_TRAP_MISMATCH,
};

bool address_space_handoff_runtime_run_self_test(void);

enum address_space_handoff_test_trap_result
address_space_handoff_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

bool address_space_handoff_test_before_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

bool address_space_handoff_test_after_dispatch(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum syscall_return syscall_return
);

bool address_space_handoff_test_after_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
