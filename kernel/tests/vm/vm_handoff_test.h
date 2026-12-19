#ifndef KERNEL_VM_HANDOFF_TEST_H
#define KERNEL_VM_HANDOFF_TEST_H

struct hart;
struct trap_frame;

_Noreturn void vm_handoff_test_launch(void);

_Noreturn void vm_handoff_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
