#ifndef KERNEL_PANIC_CONTROL_CORE_H
#define KERNEL_PANIC_CONTROL_CORE_H

#include <stdint.h>

enum panic_phase {
    PANIC_IDLE = 0,
    PANIC_REPORTING = 1,
    PANIC_RESET_REQUESTED = 2,
};

enum panic_enter_result {
    PANIC_FIRST = 0,
    PANIC_REENTERED = 1,
    PANIC_ENTRY_INVARIANT = 2,
};

enum panic_reset_result {
    PANIC_ISSUE = 0,
    PANIC_ALREADY_ISSUED = 1,
    PANIC_RESET_INVARIANT = 2,
};

struct micros_panic_control {
    uint32_t phase;
};

enum panic_enter_result panic_control_enter(struct micros_panic_control *control);
enum panic_reset_result panic_control_request_reset(struct micros_panic_control *control);

#endif
