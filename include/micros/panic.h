#ifndef PANIC_H
#define PANIC_H

#include <stdint.h>

#include "arch/riscv64/panic_context.h"

struct trap_frame;

void panic_seize(void);

_Noreturn void panic_entry(
    uintptr_t hart_id,
    const char *reason,
    const char *file,
    uint32_t line
);

_Noreturn void trap_panic_entry(
    uintptr_t hart_id,
    const char *reason,
    const char *file,
    uint32_t line,
    const struct trap_frame *trap_frame
);

_Noreturn void panic_report(
    uintptr_t hart_id,
    const char *reason,
    const char *file,
    uint32_t line,
    const struct trap_frame *trap_frame,
    const struct panic_machine_context *context
);

#define KERNEL_PANIC(hart_id, reason) \
    panic_entry((hart_id), (reason), __FILE__, (uint32_t)__LINE__)

#define TRAP_PANIC(hart_id, reason, trap_frame) \
    trap_panic_entry( \
        (hart_id), \
        (reason), \
        __FILE__, \
        (uint32_t)__LINE__, \
        (trap_frame) \
    )

#endif
