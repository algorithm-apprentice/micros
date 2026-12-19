#ifndef KERNEL_TTY_INTERRUPT_H
#define KERNEL_TTY_INTERRUPT_H

#include <stdint.h>

struct hart;
struct trap_frame;

enum tty_interrupt_result {
    TTY_INTERRUPT_SPURIOUS = 0,
    TTY_INTERRUPT_HANDLED,
};

enum tty_interrupt_result tty_interrupt_dispatch_claimed(
    struct hart *hart,
    struct trap_frame *frame,
    uint32_t source
);

enum tty_interrupt_result tty_interrupt_dispatch(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
