#include "kernel/diagnostic/panic_control_core.h"

#include <stddef.h>

enum panic_enter_result panic_control_enter(struct micros_panic_control *control)
{
    if (control == NULL) {
        return PANIC_ENTRY_INVARIANT;
    }
    if (control->phase == PANIC_IDLE) {
        control->phase = PANIC_REPORTING;
        return PANIC_FIRST;
    }
    if (control->phase == PANIC_REPORTING || control->phase == PANIC_RESET_REQUESTED) {
        return PANIC_REENTERED;
    }
    return PANIC_ENTRY_INVARIANT;
}

enum panic_reset_result panic_control_request_reset(struct micros_panic_control *control)
{
    if (control == NULL) {
        return PANIC_RESET_INVARIANT;
    }
    if (control->phase == PANIC_IDLE || control->phase == PANIC_REPORTING) {
        control->phase = PANIC_RESET_REQUESTED;
        return PANIC_ISSUE;
    }
    if (control->phase == PANIC_RESET_REQUESTED) {
        return PANIC_ALREADY_ISSUED;
    }
    return PANIC_RESET_INVARIANT;
}
