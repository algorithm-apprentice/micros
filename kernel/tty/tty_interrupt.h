#ifndef MICROS_KERNEL_TTY_INTERRUPT_H
#define MICROS_KERNEL_TTY_INTERRUPT_H

#include <stdint.h>

struct micros_hart;
struct micros_trap_frame;

enum tty_interrupt_result {
    TTY_INTERRUPT_SPURIOUS = 0,
    TTY_INTERRUPT_HANDLED,
};

enum tty_interrupt_result tty_interrupt_dispatch_claimed(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    uint32_t source
);

enum tty_interrupt_result tty_interrupt_dispatch(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
