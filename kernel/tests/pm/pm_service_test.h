#ifndef KERNEL_PM_SERVICE_TEST_H
#define KERNEL_PM_SERVICE_TEST_H

#include "arch/riscv64/trap_context.h"
#include "micros/kernel_objects.h"

_Noreturn void pm_service_test_launch(void);

_Noreturn void pm_service_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
