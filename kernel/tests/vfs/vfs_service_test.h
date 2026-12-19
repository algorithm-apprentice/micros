#ifndef KERNEL_VFS_SERVICE_TEST_H
#define KERNEL_VFS_SERVICE_TEST_H

#include "micros/kernel_objects.h"
#include "micros/trap.h"

enum vfs_service_test_trap_result {
    VFS_SERVICE_TEST_TRAP_MISMATCH = 0,
};

_Noreturn void vfs_service_test_launch(void);

enum vfs_service_test_trap_result
vfs_service_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
