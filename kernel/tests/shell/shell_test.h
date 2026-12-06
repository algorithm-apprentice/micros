#ifndef MICROS_KERNEL_SHELL_TEST_H
#define MICROS_KERNEL_SHELL_TEST_H

#include <stdbool.h>

#include "micros/kernel_objects.h"
#include "micros/trap.h"

bool micros_init_shell_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
