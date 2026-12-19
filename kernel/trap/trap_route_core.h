#ifndef KERNEL_TRAP_ROUTE_CORE_H
#define KERNEL_TRAP_ROUTE_CORE_H

#include <stdbool.h>
#include <stdint.h>

enum trap_interrupt_route {
    TRAP_INTERRUPT_NONE = 0,
    TRAP_INTERRUPT_USER_SOFTWARE,
    TRAP_INTERRUPT_USER_TIMER,
    TRAP_INTERRUPT_USER_EXTERNAL,
    TRAP_INTERRUPT_USER_OTHER,
    TRAP_INTERRUPT_SUPERVISOR_SOFTWARE,
    TRAP_INTERRUPT_SUPERVISOR_TIMER,
    TRAP_INTERRUPT_SUPERVISOR_EXTERNAL,
    TRAP_INTERRUPT_SUPERVISOR_OTHER,
};

enum trap_interrupt_route trap_interrupt_route_classify(
    bool supervisor_origin,
    uint64_t scause
);

#endif
