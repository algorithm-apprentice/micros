#ifndef MICROS_TESTS_QEMU_TTY_OUTPUT_DRAIN_H
#define MICROS_TESTS_QEMU_TTY_OUTPUT_DRAIN_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/ipc.h"

#define TTY_TEST_MESSAGE_DRAIN UINT32_C(0x0002ff01)

struct tty_service_state;
struct tty_uart_state;
struct micros_tty_diagnostic;

struct tty_test_drain_state {
    bool armed;
};

enum tty_test_drain_result {
    TTY_TEST_DRAIN_UNHANDLED = 0,
    TTY_TEST_DRAIN_HANDLED,
    TTY_TEST_DRAIN_ERROR,
};

enum tty_test_drain_result tty_test_drain_handle(
    struct tty_test_drain_state *drain,
    const struct micros_ipc_message *message,
    const struct tty_service_state *service,
    const struct tty_uart_state *uart,
    const struct micros_tty_diagnostic *diagnostic
);

bool tty_test_drain_progress(
    struct tty_test_drain_state *drain,
    const struct tty_service_state *service,
    const struct tty_uart_state *uart,
    const struct micros_tty_diagnostic *diagnostic
);

#endif
