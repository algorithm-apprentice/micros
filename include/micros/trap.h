#ifndef TRAP_H
#define TRAP_H

#include <stdbool.h>
#include <stdint.h>

#include "arch/riscv64/trap_context.h"

struct hart;

bool trap_install(void);
void trap_dispatch(struct trap_frame *frame);
_Noreturn void trap_nested_panic(
    struct hart *hart,
    const struct trap_frame *outer_frame
);

#ifdef MICROS_BUILD_TRAP_TEST
bool trap_run_self_test(void);
#endif

#ifdef MICROS_BUILD_TRAP_PANIC_TEST
_Noreturn void trap_run_panic_test(void);
#endif

#endif
