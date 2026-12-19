#ifndef KERNEL_UART_CONSOLE_TEST_H
#define KERNEL_UART_CONSOLE_TEST_H

#include <stdint.h>

_Noreturn void uart_console_runtime_run_self_test(
    uintptr_t hart_id
);

#endif
