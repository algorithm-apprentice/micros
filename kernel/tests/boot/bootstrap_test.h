#ifndef KERNEL_BOOTSTRAP_TEST_H
#define KERNEL_BOOTSTRAP_TEST_H

struct hart;
struct trap_frame;

_Noreturn void bootstrap_test_launch(void);

_Noreturn void bootstrap_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
