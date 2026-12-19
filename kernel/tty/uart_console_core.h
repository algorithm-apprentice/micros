#ifndef KERNEL_UART_CONSOLE_CORE_H
#define KERNEL_UART_CONSOLE_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define UART_CONSOLE_INITIALIZATION_MAGIC \
    UINT64_C(0x554152544f574e52)

enum uart_console_owner {
    UART_CONSOLE_OWNER_EARLY = 1,
    UART_CONSOLE_OWNER_TTY,
    UART_CONSOLE_OWNER_PANIC,
};

enum uart_console_error {
    UART_CONSOLE_OK = 0,
    UART_CONSOLE_ERROR_ARGUMENT,
    UART_CONSOLE_ERROR_STATE,
    UART_CONSOLE_ERROR_INVARIANT,
};

struct micros_uart_console_state {
    uint64_t initialization_magic;
    enum uart_console_owner owner;
    bool quiesced;
};

enum uart_console_error uart_console_initialize(
    struct micros_uart_console_state *state
);

enum uart_console_error uart_console_validate(
    const struct micros_uart_console_state *state
);

enum uart_console_error
uart_console_preflight_begin(
    const struct micros_uart_console_state *state
);

enum uart_console_error uart_console_quiesce(
    struct micros_uart_console_state *state
);

enum uart_console_error uart_console_commit_handoff(
    struct micros_uart_console_state *state
);

enum uart_console_error uart_console_panic(
    struct micros_uart_console_state *state
);

bool uart_console_output_allowed(
    const struct micros_uart_console_state *state
);

#endif
