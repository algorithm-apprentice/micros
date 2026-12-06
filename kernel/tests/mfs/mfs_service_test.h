#ifndef MICROS_KERNEL_TESTS_MFS_MFS_SERVICE_TEST_H
#define MICROS_KERNEL_TESTS_MFS_MFS_SERVICE_TEST_H

struct micros_hart;
struct micros_trap_frame;

_Noreturn void micros_mfs_service_test_launch(void);
void micros_mfs_service_test_handle_trap(struct micros_hart *hart, struct micros_trap_frame *frame);

#endif
