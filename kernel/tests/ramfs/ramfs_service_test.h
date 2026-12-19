#ifndef MICROS_KERNEL_RAMFS_SERVICE_TEST_H
#define MICROS_KERNEL_RAMFS_SERVICE_TEST_H

#include "micros/kernel_objects.h"
#include "micros/trap.h"

enum ramfs_service_test_trap_result {
    RAMFS_SERVICE_TEST_TRAP_MISMATCH = 0,
    RAMFS_SERVICE_TEST_TRAP_USER_RETURN,
};

_Noreturn void ramfs_service_test_launch(void);

enum ramfs_service_test_trap_result
ramfs_service_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
