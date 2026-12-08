#ifndef MICROS_SERVERS_TTY_UART_H
#define MICROS_SERVERS_TTY_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "servers/tty/tty_core.h"

enum {
    MICROS_TTY_UART_REGISTER_RBR_THR_DLL = 0,
    MICROS_TTY_UART_REGISTER_IER_DLM = 1,
    MICROS_TTY_UART_REGISTER_IIR_FCR = 2,
    MICROS_TTY_UART_REGISTER_LCR = 3,
    MICROS_TTY_UART_REGISTER_MCR = 4,
    MICROS_TTY_UART_REGISTER_LSR = 5,
    MICROS_TTY_UART_REGISTER_MSR = 6,
    MICROS_TTY_UART_FIFO_CAPACITY = 16,
    MICROS_TTY_UART_RAW_INPUT_CAPACITY = 40960,
    MICROS_TTY_UART_INPUT_HIGH_WATER = 30720,
    MICROS_TTY_UART_INPUT_LOW_WATER = 10240,
    MICROS_TTY_UART_OUTPUT_CAPACITY = 40960,
    MICROS_TTY_UART_OUTPUT_LOW_WATER = 10240,
};

enum micros_tty_uart_error {
    MICROS_TTY_UART_OK = 0,
    MICROS_TTY_UART_ERROR_ARGUMENT,
    MICROS_TTY_UART_ERROR_STATE,
    MICROS_TTY_UART_ERROR_INVARIANT,
};

struct micros_tty_uart_bus {
    uint8_t (*read)(void *context, uint8_t offset);
    void (*write)(void *context, uint8_t offset, uint8_t value);
    uint64_t (*clock_read)(void *context);
    void *context;
};

struct micros_tty_uart_state {
    uint64_t initialization_magic;
    uint8_t interrupt_enable;
    uint8_t modem_control;
    bool output_stopped;
    uint8_t reserved;
    uint16_t raw_head;
    uint16_t raw_tail;
    uint16_t raw_count;
    uint16_t output_head;
    uint16_t output_tail;
    uint16_t output_count;
    uint8_t raw_input[MICROS_TTY_UART_RAW_INPUT_CAPACITY];
    uint8_t output[MICROS_TTY_UART_OUTPUT_CAPACITY];
};

struct micros_tty_uart_drain_effects {
    bool output_event;
    uint64_t receive_errors;
    uint64_t raw_drops;
    uint64_t input_arrival;
};

struct micros_tty_uart_output_effects {
    size_t consumed_source;
    size_t produced_bytes;
    uint64_t receive_errors;
};

_Static_assert(sizeof(struct micros_tty_uart_state) <= 81952, "two fixed UART rings and bounded metadata");
_Static_assert(sizeof(struct micros_tty_uart_drain_effects) <= 32, "bounded IRQ effects");
_Static_assert(sizeof(struct micros_tty_uart_output_effects) <= 32, "bounded output effects");

enum micros_tty_uart_error micros_tty_uart_initialize(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    const struct micros_tty_state *terminal
);

enum micros_tty_uart_error micros_tty_uart_validate(
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_state *terminal
);

enum micros_tty_uart_error micros_tty_uart_validate_metadata(
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_state *terminal
);

enum micros_tty_uart_error micros_tty_uart_input_span(
    const struct micros_tty_uart_state *uart,
    const uint8_t **bytes,
    size_t *count
);

enum micros_tty_uart_error micros_tty_uart_consume_input(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    size_t count
);

enum micros_tty_uart_error micros_tty_uart_output_span(
    struct micros_tty_uart_state *uart,
    uint8_t **bytes,
    size_t *count
);

enum micros_tty_uart_error micros_tty_uart_commit_output(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    uint32_t output_flags,
    size_t copied_count,
    struct micros_tty_uart_output_effects *effects
);

enum micros_tty_uart_error micros_tty_uart_echo(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    uint32_t output_flags,
    uint8_t byte,
    struct micros_tty_uart_output_effects *effects
);

bool micros_tty_uart_output_pending(const struct micros_tty_uart_state *uart);

enum micros_tty_uart_error micros_tty_uart_output_drained(
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    struct micros_tty_state *terminal,
    bool *drained
);

enum micros_tty_uart_error micros_tty_uart_flush(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    uint32_t queue
);

enum micros_tty_uart_error micros_tty_uart_set_output_stopped(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    struct micros_tty_state *terminal,
    bool stopped
);

enum micros_tty_uart_error micros_tty_uart_drain(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    const struct micros_tty_state *terminal,
    struct micros_tty_uart_drain_effects *effects
);

#endif
