#ifndef KERNEL_SCHED_SERVICE_TEST_H
#define KERNEL_SCHED_SERVICE_TEST_H

#include "micros/kernel_objects.h"
#include "micros/trap.h"

_Noreturn void sched_service_test_launch(void);
void sched_service_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
