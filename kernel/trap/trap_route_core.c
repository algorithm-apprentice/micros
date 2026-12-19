#include "kernel/trap/trap_route_core.h"

#include <stdint.h>

#define SCAUSE_INTERRUPT (UINT64_C(1) << 63)
#define SCAUSE_CODE_MASK (SCAUSE_INTERRUPT - 1)

enum {
    INTERRUPT_SUPERVISOR_SOFTWARE = 1,
    INTERRUPT_SUPERVISOR_TIMER = 5,
    INTERRUPT_SUPERVISOR_EXTERNAL = 9,
};

enum trap_interrupt_route trap_interrupt_route_classify(
    bool supervisor_origin,
    uint64_t scause
)
{
    uint64_t cause_code;

    if ((scause & SCAUSE_INTERRUPT) == 0) {
        return TRAP_INTERRUPT_NONE;
    }
    cause_code = scause & SCAUSE_CODE_MASK;
    if (cause_code == INTERRUPT_SUPERVISOR_SOFTWARE) {
        return supervisor_origin
            ? TRAP_INTERRUPT_SUPERVISOR_SOFTWARE
            : TRAP_INTERRUPT_USER_SOFTWARE;
    }
    if (cause_code == INTERRUPT_SUPERVISOR_TIMER) {
        return supervisor_origin
            ? TRAP_INTERRUPT_SUPERVISOR_TIMER
            : TRAP_INTERRUPT_USER_TIMER;
    }
    if (cause_code == INTERRUPT_SUPERVISOR_EXTERNAL) {
        return supervisor_origin
            ? TRAP_INTERRUPT_SUPERVISOR_EXTERNAL
            : TRAP_INTERRUPT_USER_EXTERNAL;
    }
    return supervisor_origin
        ? TRAP_INTERRUPT_SUPERVISOR_OTHER
        : TRAP_INTERRUPT_USER_OTHER;
}
