#include "kernel/tty/uart_console_core.h"

#include <stddef.h>

#include "lib/runtime/memory.h"

enum uart_console_error uart_console_validate(
    const struct micros_uart_console_state *state
)
{
    if (state == NULL) {
        return UART_CONSOLE_ERROR_ARGUMENT;
    }
    if (state->initialization_magic != UART_CONSOLE_INITIALIZATION_MAGIC) {
        return UART_CONSOLE_ERROR_INVARIANT;
    }
    switch (state->owner) {
    case UART_CONSOLE_OWNER_EARLY:
        return UART_CONSOLE_OK;
    case UART_CONSOLE_OWNER_TTY:
    case UART_CONSOLE_OWNER_PANIC:
        return state->quiesced
            ? UART_CONSOLE_OK
            : UART_CONSOLE_ERROR_INVARIANT;
    }
    return UART_CONSOLE_ERROR_INVARIANT;
}

enum uart_console_error uart_console_initialize(
    struct micros_uart_console_state *state
)
{
    if (state == NULL) {
        return UART_CONSOLE_ERROR_ARGUMENT;
    }
    (void)micros_runtime_memset(state, 0, sizeof(*state));
    state->initialization_magic = UART_CONSOLE_INITIALIZATION_MAGIC;
    state->owner = UART_CONSOLE_OWNER_EARLY;
    return UART_CONSOLE_OK;
}

enum uart_console_error uart_console_preflight_begin(
    const struct micros_uart_console_state *state
)
{
    enum uart_console_error error = uart_console_validate(state);

    if (error != UART_CONSOLE_OK) {
        return error;
    }
    return (state->owner == UART_CONSOLE_OWNER_EARLY && !state->quiesced)
        ? UART_CONSOLE_OK
        : UART_CONSOLE_ERROR_STATE;
}

enum uart_console_error uart_console_quiesce(
    struct micros_uart_console_state *state
)
{
    enum uart_console_error error = uart_console_preflight_begin(state);

    if (error != UART_CONSOLE_OK) {
        return error;
    }
    state->quiesced = true;
    return UART_CONSOLE_OK;
}

enum uart_console_error uart_console_commit_handoff(
    struct micros_uart_console_state *state
)
{
    enum uart_console_error error = uart_console_validate(state);

    if (error != UART_CONSOLE_OK) {
        return error;
    }
    if (state->owner != UART_CONSOLE_OWNER_EARLY || !state->quiesced) {
        return UART_CONSOLE_ERROR_STATE;
    }
    state->owner = UART_CONSOLE_OWNER_TTY;
    return UART_CONSOLE_OK;
}

enum uart_console_error uart_console_panic(
    struct micros_uart_console_state *state
)
{
    if (state == NULL) {
        return UART_CONSOLE_ERROR_ARGUMENT;
    }
    if (state->initialization_magic != UART_CONSOLE_INITIALIZATION_MAGIC) {
        return UART_CONSOLE_ERROR_INVARIANT;
    }
    state->owner = UART_CONSOLE_OWNER_PANIC;
    state->quiesced = true;
    return UART_CONSOLE_OK;
}

bool uart_console_output_allowed(
    const struct micros_uart_console_state *state
)
{
    return state != NULL && state->owner != UART_CONSOLE_OWNER_TTY;
}
