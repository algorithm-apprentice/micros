#ifndef KERNEL_BOOTSTRAP_TEST_H
#define KERNEL_BOOTSTRAP_TEST_H

struct micros_hart;
struct micros_trap_frame;

_Noreturn void bootstrap_test_launch(void);

_Noreturn void bootstrap_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
