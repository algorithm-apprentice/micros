#ifndef KERNEL_SHELL_TEST_H
#define KERNEL_SHELL_TEST_H

#include <stdbool.h>

#include "micros/kernel_objects.h"
#include "micros/trap.h"

bool init_shell_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
