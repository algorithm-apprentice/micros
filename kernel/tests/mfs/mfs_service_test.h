#ifndef KERNEL_TESTS_MFS_MFS_SERVICE_TEST_H
#define KERNEL_TESTS_MFS_MFS_SERVICE_TEST_H

struct hart;
struct trap_frame;

_Noreturn void mfs_service_test_launch(void);
void mfs_service_test_handle_trap(struct hart *hart, struct trap_frame *frame);

#endif
