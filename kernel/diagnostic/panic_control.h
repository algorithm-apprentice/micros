#ifndef KERNEL_PANIC_CONTROL_H
#define KERNEL_PANIC_CONTROL_H

#include <stdbool.h>

bool panic_claim_first(void);
bool panic_claim_reset(void);
_Noreturn void panic_terminate_no_console(void);
_Noreturn void panic_halt(void);

#endif
