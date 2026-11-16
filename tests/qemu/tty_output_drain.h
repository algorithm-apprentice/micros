#ifndef MICROS_TESTS_QEMU_TTY_OUTPUT_DRAIN_H
#define MICROS_TESTS_QEMU_TTY_OUTPUT_DRAIN_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/ipc.h"

#define MICROS_TTY_TEST_MESSAGE_DRAIN UINT32_C(0x0002ff01)

struct micros_tty_service_state;
struct micros_tty_uart_state;
struct micros_tty_diagnostic;

struct micros_tty_test_drain_state {
    bool armed;
};

enum micros_tty_test_drain_result {
    MICROS_TTY_TEST_DRAIN_UNHANDLED = 0,
    MICROS_TTY_TEST_DRAIN_HANDLED,
    MICROS_TTY_TEST_DRAIN_ERROR,
};

enum micros_tty_test_drain_result micros_tty_test_drain_handle(
    struct micros_tty_test_drain_state *drain,
    const struct micros_ipc_message *message,
    const struct micros_tty_service_state *service,
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_diagnostic *diagnostic
);

bool micros_tty_test_drain_progress(
    struct micros_tty_test_drain_state *drain,
    const struct micros_tty_service_state *service,
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_diagnostic *diagnostic
);

#endif
