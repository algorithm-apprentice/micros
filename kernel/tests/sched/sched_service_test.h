#ifndef MICROS_KERNEL_SCHED_SERVICE_TEST_H
#define MICROS_KERNEL_SCHED_SERVICE_TEST_H

#include "micros/kernel_objects.h"
#include "micros/trap.h"

_Noreturn void micros_sched_service_test_launch(void);
void micros_sched_service_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
