#include "servers/tty/tty_uart.h"

#include <stddef.h>
#include <stdint.h>

#define MICROS_TTY_UART_INITIALIZATION_MAGIC \
    UINT64_C(0x4d49435541525431)

enum {
    UART_IER_RECEIVED_DATA = 0x01,
    UART_IER_TRANSMIT_EMPTY = 0x02,
    UART_IER_LINE_STATUS = 0x04,
    UART_IIR_NO_PENDING = 0x01,
    UART_IIR_CAUSE_MASK = 0x0e,
    UART_IIR_MODEM_STATUS = 0x00,
    UART_IIR_TRANSMIT_EMPTY = 0x02,
    UART_IIR_RECEIVED_DATA = 0x04,
    UART_IIR_LINE_STATUS = 0x06,
    UART_IIR_RECEIVE_TIMEOUT = 0x0c,
    UART_FCR_ENABLE_CLEAR = 0x07,
    UART_LCR_8N1 = 0x03,
    UART_LCR_DLAB = 0x80,
    UART_MCR_DTR = 0x01,
    UART_MCR_DTR_RTS = 0x03,
    UART_LSR_DATA_READY = 0x01,
    UART_LSR_ERROR_MASK = 0x1e,
    UART_LSR_TRANSMIT_EMPTY = 0x20,
    UART_LSR_TRANSMITTER_IDLE = 0x40,
    UART_DRAIN_LIMIT = 256,
};

static bool bus_is_valid(const struct micros_tty_uart_bus *bus)
{
    return bus != NULL && bus->read != NULL && bus->write != NULL;
}

static uint8_t bus_read(
    const struct micros_tty_uart_bus *bus,
    uint8_t offset
)
{
    return bus->read(bus->context, offset);
}

static void bus_write(
    const struct micros_tty_uart_bus *bus,
    uint8_t offset,
    uint8_t value
)
{
    bus->write(bus->context, offset, value);
}

static enum micros_tty_uart_error discard_stale_receive(
    const struct micros_tty_uart_bus *bus
)
{
    size_t count;

    for (
        count = 0;
        count < MICROS_TTY_UART_FIFO_CAPACITY;
        ++count
    ) {
        uint8_t line_status = bus_read(
            bus,
            MICROS_TTY_UART_REGISTER_LSR
        );

        if ((line_status & UART_LSR_DATA_READY) == 0) {
            return MICROS_TTY_UART_OK;
        }
        (void)bus_read(
            bus,
            MICROS_TTY_UART_REGISTER_RBR_THR_DLL
        );
    }
    return MICROS_TTY_UART_OK;
}

static enum micros_tty_uart_error discard_stale_interrupts(
    const struct micros_tty_uart_bus *bus
)
{
    size_t iteration;

    for (iteration = 0; iteration < UART_DRAIN_LIMIT; ++iteration) {
        uint8_t interrupt = bus_read(
            bus,
            MICROS_TTY_UART_REGISTER_IIR_FCR
        );

        if ((interrupt & UART_IIR_NO_PENDING) != 0) {
            return MICROS_TTY_UART_OK;
        }
        switch (interrupt & UART_IIR_CAUSE_MASK) {
        case UART_IIR_LINE_STATUS: {
            uint8_t line_status = bus_read(
                bus,
                MICROS_TTY_UART_REGISTER_LSR
            );

            if ((line_status & UART_LSR_DATA_READY) != 0) {
                (void)bus_read(
                    bus,
                    MICROS_TTY_UART_REGISTER_RBR_THR_DLL
                );
            }
            break;
        }
        case UART_IIR_RECEIVED_DATA:
        case UART_IIR_RECEIVE_TIMEOUT:
            if (
                discard_stale_receive(bus)
                    != MICROS_TTY_UART_OK
            ) {
                return MICROS_TTY_UART_ERROR_INVARIANT;
            }
            break;
        case UART_IIR_MODEM_STATUS:
            (void)bus_read(
                bus,
                MICROS_TTY_UART_REGISTER_MSR
            );
            break;
        case UART_IIR_TRANSMIT_EMPTY:
        default:
            return MICROS_TTY_UART_ERROR_INVARIANT;
        }
    }
    return MICROS_TTY_UART_ERROR_INVARIANT;
}

static bool uart_metadata_is_valid(const struct micros_tty_uart_state *uart)
{
    return (
        uart->initialization_magic == MICROS_TTY_UART_INITIALIZATION_MAGIC
        && (uart->interrupt_enable & (UART_IER_RECEIVED_DATA | UART_IER_LINE_STATUS))
            == (UART_IER_RECEIVED_DATA | UART_IER_LINE_STATUS)
        && (uart->interrupt_enable
            & ~(UART_IER_RECEIVED_DATA | UART_IER_LINE_STATUS | UART_IER_TRANSMIT_EMPTY)) == 0
        && (uart->modem_control == UART_MCR_DTR_RTS || uart->modem_control == UART_MCR_DTR)
        && uart->raw_head < MICROS_TTY_UART_RAW_INPUT_CAPACITY
        && uart->raw_tail < MICROS_TTY_UART_RAW_INPUT_CAPACITY
        && uart->raw_count <= MICROS_TTY_UART_RAW_INPUT_CAPACITY
        && uart->raw_head
            == (uart->raw_tail + uart->raw_count) % MICROS_TTY_UART_RAW_INPUT_CAPACITY
        && (uart->raw_count < MICROS_TTY_UART_INPUT_HIGH_WATER || uart->modem_control == UART_MCR_DTR)
        && (uart->raw_count >= MICROS_TTY_UART_INPUT_LOW_WATER || uart->modem_control == UART_MCR_DTR_RTS)
        && uart->output_head < MICROS_TTY_UART_OUTPUT_CAPACITY
        && uart->output_tail < MICROS_TTY_UART_OUTPUT_CAPACITY
        && uart->output_count <= MICROS_TTY_UART_OUTPUT_CAPACITY
        && uart->reserved == 0
        && uart->output_head
            == (uart->output_tail + uart->output_count) % MICROS_TTY_UART_OUTPUT_CAPACITY
        && ((uart->interrupt_enable & UART_IER_TRANSMIT_EMPTY) != 0)
            == (uart->output_count != 0 && !uart->output_stopped)
    );
}

enum micros_tty_uart_error micros_tty_uart_validate_metadata(
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_state *terminal
)
{
    if (uart == NULL || terminal == NULL) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (
        !uart_metadata_is_valid(uart)
        || micros_tty_state_validate_metadata(terminal)
            != MICROS_TTY_CORE_OK
    ) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    return MICROS_TTY_UART_OK;
}

enum micros_tty_uart_error micros_tty_uart_validate(
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_state *terminal
)
{
    enum micros_tty_uart_error error = micros_tty_uart_validate_metadata(uart, terminal);

    if (error != MICROS_TTY_UART_OK) {
        return error;
    }
    return micros_tty_state_validate(terminal) == MICROS_TTY_CORE_OK
        ? MICROS_TTY_UART_OK : MICROS_TTY_UART_ERROR_INVARIANT;
}

enum micros_tty_uart_error micros_tty_uart_input_span(
    const struct micros_tty_uart_state *uart,
    const uint8_t **bytes,
    size_t *count
)
{
    size_t selected;

    if (uart == NULL || bytes == NULL || count == NULL) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (!uart_metadata_is_valid(uart)) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    selected = MICROS_TTY_UART_RAW_INPUT_CAPACITY - uart->raw_tail;
    if (selected > uart->raw_count) {
        selected = uart->raw_count;
    }
    *bytes = selected == 0 ? NULL : &uart->raw_input[uart->raw_tail];
    *count = selected;
    return MICROS_TTY_UART_OK;
}

enum micros_tty_uart_error micros_tty_uart_consume_input(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    size_t count
)
{
    if (uart == NULL || !bus_is_valid(bus)) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (!uart_metadata_is_valid(uart)) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    if (count > uart->raw_count || count > MICROS_TTY_UART_RAW_INPUT_CAPACITY - uart->raw_tail) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (count == 0) {
        return MICROS_TTY_UART_OK;
    }
    uart->raw_tail = (uint16_t)((uart->raw_tail + count) % MICROS_TTY_UART_RAW_INPUT_CAPACITY);
    uart->raw_count = (uint16_t)(uart->raw_count - count);
    if (uart->modem_control == UART_MCR_DTR && uart->raw_count < MICROS_TTY_UART_INPUT_LOW_WATER) {
        uart->modem_control = UART_MCR_DTR_RTS;
        bus_write(bus, MICROS_TTY_UART_REGISTER_MCR, uart->modem_control);
    }
    return MICROS_TTY_UART_OK;
}

enum micros_tty_uart_error micros_tty_uart_initialize(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    const struct micros_tty_state *terminal
)
{
    if (
        uart == NULL
        || !bus_is_valid(bus)
        || terminal == NULL
        || micros_tty_state_validate(terminal)
            != MICROS_TTY_CORE_OK
    ) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    uart->initialization_magic = 0;
    uart->interrupt_enable = 0;
    uart->modem_control = UART_MCR_DTR_RTS;
    uart->output_stopped = false;
    uart->reserved = 0;
    uart->raw_head = 0;
    uart->raw_tail = 0;
    uart->raw_count = 0;
    uart->output_head = 0;
    uart->output_tail = 0;
    uart->output_count = 0;
    bus_write(bus, MICROS_TTY_UART_REGISTER_IER_DLM, 0);
    bus_write(
        bus,
        MICROS_TTY_UART_REGISTER_LCR,
        UART_LCR_DLAB
    );
    bus_write(bus, MICROS_TTY_UART_REGISTER_RBR_THR_DLL, 2);
    bus_write(bus, MICROS_TTY_UART_REGISTER_IER_DLM, 0);
    bus_write(
        bus,
        MICROS_TTY_UART_REGISTER_LCR,
        UART_LCR_8N1
    );
    bus_write(
        bus,
        MICROS_TTY_UART_REGISTER_IIR_FCR,
        UART_FCR_ENABLE_CLEAR
    );
    bus_write(
        bus,
        MICROS_TTY_UART_REGISTER_MCR,
        UART_MCR_DTR_RTS
    );
    uart->interrupt_enable =
        UART_IER_RECEIVED_DATA | UART_IER_LINE_STATUS;
    bus_write(
        bus,
        MICROS_TTY_UART_REGISTER_IER_DLM,
        uart->interrupt_enable
    );
    if (
        discard_stale_interrupts(bus)
            != MICROS_TTY_UART_OK
    ) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    uart->initialization_magic =
        MICROS_TTY_UART_INITIALIZATION_MAGIC;
    return MICROS_TTY_UART_OK;
}

static void record_line_status(
    struct micros_tty_uart_drain_effects *effects,
    uint8_t line_status
)
{
    if ((line_status & UART_LSR_ERROR_MASK) != 0 && effects->receive_errors != UINT64_MAX) {
        ++effects->receive_errors;
    }
}

static void receive_available(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    uint8_t line_status,
    struct micros_tty_uart_drain_effects *effects
)
{
    while ((line_status & UART_LSR_DATA_READY) != 0) {
        uint8_t byte = bus_read(bus, MICROS_TTY_UART_REGISTER_RBR_THR_DLL);

        if (uart->raw_count == MICROS_TTY_UART_RAW_INPUT_CAPACITY) {
            if (effects->raw_drops != UINT64_MAX) {
                ++effects->raw_drops;
            }
        } else {
            uart->raw_input[uart->raw_head] = byte;
            uart->raw_head = (uint16_t)((uart->raw_head + 1) % MICROS_TTY_UART_RAW_INPUT_CAPACITY);
            ++uart->raw_count;
            if (uart->raw_count == MICROS_TTY_UART_INPUT_HIGH_WATER) {
                uart->modem_control = UART_MCR_DTR;
                bus_write(bus, MICROS_TTY_UART_REGISTER_MCR, uart->modem_control);
            }
        }
        line_status = bus_read(bus, MICROS_TTY_UART_REGISTER_LSR);
        record_line_status(effects, line_status);
    }
}

static void update_transmit_interrupt(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus
)
{
    uint8_t expected = UART_IER_RECEIVED_DATA | UART_IER_LINE_STATUS;

    if (uart->output_count != 0 && !uart->output_stopped) {
        expected |= UART_IER_TRANSMIT_EMPTY;
    }
    if (uart->interrupt_enable != expected) {
        uart->interrupt_enable = expected;
        bus_write(bus, MICROS_TTY_UART_REGISTER_IER_DLM, expected);
    }
}

static bool transmit_available(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus
)
{
    uint8_t byte = uart->output[uart->output_tail];

    bus_write(bus, MICROS_TTY_UART_REGISTER_RBR_THR_DLL, byte);
    uart->output_tail = (uint16_t)((uart->output_tail + 1) % MICROS_TTY_UART_OUTPUT_CAPACITY);
    --uart->output_count;
    update_transmit_interrupt(uart, bus);
    /* The pinned driver's nominal output watermark tests its input count. */
    return uart->output_count == 0 || uart->raw_count == MICROS_TTY_UART_OUTPUT_LOW_WATER;
}

enum micros_tty_uart_error micros_tty_uart_flush(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    uint32_t queue
)
{
    if (uart == NULL || !bus_is_valid(bus) || queue > MICROS_TERMIOS_TCIOFLUSH) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (!uart_metadata_is_valid(uart)) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    uint8_t fifo_control = 1; /* Keep FIFOs enabled. */

    if (queue != MICROS_TERMIOS_TCOFLUSH) {
        uart->raw_tail = uart->raw_head;
        uart->raw_count = 0;
        if (uart->modem_control == UART_MCR_DTR) {
            uart->modem_control = UART_MCR_DTR_RTS;
            bus_write(bus, MICROS_TTY_UART_REGISTER_MCR, uart->modem_control);
        }
        fifo_control |= 2;
    }
    if (queue != MICROS_TERMIOS_TCIFLUSH) {
        uart->output_tail = uart->output_head;
        uart->output_count = 0;
        update_transmit_interrupt(uart, bus);
        fifo_control |= 4;
    }
    bus_write(bus, MICROS_TTY_UART_REGISTER_IIR_FCR, fifo_control);
    return MICROS_TTY_UART_OK;
}

enum micros_tty_uart_error micros_tty_uart_set_output_stopped(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    struct micros_tty_state *terminal,
    bool stopped
)
{
    if (uart == NULL || !bus_is_valid(bus) || terminal == NULL) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (micros_tty_uart_validate_metadata(uart, terminal) != MICROS_TTY_UART_OK) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    uart->output_stopped = stopped;
    update_transmit_interrupt(uart, bus);
    if (!stopped && uart->output_count != 0) {
        uint8_t line_status = bus_read(bus, MICROS_TTY_UART_REGISTER_LSR);

        if (micros_tty_record_receive_status(terminal, (line_status & UART_LSR_ERROR_MASK) != 0, 0)
            != MICROS_TTY_CORE_OK) {
            return MICROS_TTY_UART_ERROR_INVARIANT;
        }
        if ((line_status & UART_LSR_TRANSMIT_EMPTY) != 0) {
            (void)transmit_available(uart, bus);
        }
    }
    return MICROS_TTY_UART_OK;
}

bool micros_tty_uart_output_pending(const struct micros_tty_uart_state *uart)
{
    return uart != NULL && uart->output_count != 0;
}

enum micros_tty_uart_error micros_tty_uart_output_drained(
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    struct micros_tty_state *terminal,
    bool *drained
)
{
    if (drained == NULL || !bus_is_valid(bus)) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (micros_tty_uart_validate_metadata(uart, terminal) != MICROS_TTY_UART_OK) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    *drained = false;
    if (uart->output_count == 0) {
        uint8_t status = bus_read(bus, MICROS_TTY_UART_REGISTER_LSR);

        if (micros_tty_record_receive_status(terminal, (status & UART_LSR_ERROR_MASK) != 0, 0)
            != MICROS_TTY_CORE_OK) {
            return MICROS_TTY_UART_ERROR_INVARIANT;
        }
        *drained = (status & UART_LSR_TRANSMITTER_IDLE) != 0;
    }
    return MICROS_TTY_UART_OK;
}

enum micros_tty_uart_error micros_tty_uart_output_span(
    struct micros_tty_uart_state *uart,
    uint8_t **bytes,
    size_t *count
)
{
    size_t selected;
    size_t free_count;

    if (uart == NULL || bytes == NULL || count == NULL) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (!uart_metadata_is_valid(uart)) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    free_count = MICROS_TTY_UART_OUTPUT_CAPACITY - uart->output_count;
    selected = MICROS_TTY_UART_OUTPUT_CAPACITY - uart->output_head;
    if (selected > free_count) {
        selected = free_count;
    }
    *bytes = selected == 0 ? NULL : &uart->output[uart->output_head];
    *count = selected;
    return MICROS_TTY_UART_OK;
}

static enum micros_tty_uart_error uart_commit_output_prevalidated(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    uint32_t output_flags,
    size_t copied_count,
    struct micros_tty_uart_output_effects *effects
)
{
    struct micros_tty_uart_output_effects committed = {0};
    size_t free_count;
    size_t cursor;
    uint8_t line_status;

    free_count = MICROS_TTY_UART_OUTPUT_CAPACITY - uart->output_count;
    if (copied_count == 0 || copied_count > free_count
        || copied_count > (size_t)MICROS_TTY_UART_OUTPUT_CAPACITY - uart->output_head) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    cursor = uart->output_head;
    while (committed.consumed_source < copied_count) {
        if (uart->output[cursor] == '\n'
            && (output_flags & MICROS_TERMIOS_DEFAULT_OFLAG) == MICROS_TERMIOS_DEFAULT_OFLAG) {
            if (free_count - committed.produced_bytes >= 2) {
                uart->output[cursor] = '\r';
                cursor = (cursor + 1) % MICROS_TTY_UART_OUTPUT_CAPACITY;
                uart->output[cursor] = '\n';
                cursor = (cursor + 1) % MICROS_TTY_UART_OUTPUT_CAPACITY;
                ++committed.consumed_source;
                committed.produced_bytes += 2;
            }
            break;
        }
        if (uart->output[cursor] == '\r'
            && (output_flags & (MICROS_TERMIOS_OPOST | MICROS_TERMIOS_OCRNL))
                == (MICROS_TERMIOS_OPOST | MICROS_TERMIOS_OCRNL)) {
            uart->output[cursor] = '\n';
        }
        cursor = (cursor + 1) % MICROS_TTY_UART_OUTPUT_CAPACITY;
        ++committed.consumed_source;
        ++committed.produced_bytes;
    }
    if (committed.consumed_source == 0) {
        *effects = committed;
        return MICROS_TTY_UART_OK;
    }
    uart->output_head = (uint16_t)cursor;
    uart->output_count = (uint16_t)(uart->output_count + committed.produced_bytes);
    update_transmit_interrupt(uart, bus);
    if (!uart->output_stopped) {
        line_status = bus_read(bus, MICROS_TTY_UART_REGISTER_LSR);
        committed.receive_errors = (line_status & UART_LSR_ERROR_MASK) != 0 ? 1 : 0;
        if ((line_status & UART_LSR_TRANSMIT_EMPTY) != 0) {
            (void)transmit_available(uart, bus);
        }
    }
    *effects = committed;
    return MICROS_TTY_UART_OK;
}

enum micros_tty_uart_error micros_tty_uart_commit_output(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    uint32_t output_flags,
    size_t copied_count,
    struct micros_tty_uart_output_effects *effects
)
{
    if (uart == NULL || !bus_is_valid(bus) || effects == NULL) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (!uart_metadata_is_valid(uart)) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    return uart_commit_output_prevalidated(uart, bus, output_flags, copied_count, effects);
}

enum micros_tty_uart_error micros_tty_uart_echo(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    uint32_t output_flags,
    uint8_t byte,
    struct micros_tty_uart_output_effects *effects
)
{
    uint8_t *span;
    size_t count;
    enum micros_tty_uart_error error;

    if (uart == NULL || !bus_is_valid(bus) || effects == NULL) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    error = micros_tty_uart_output_span(uart, &span, &count);
    if (error != MICROS_TTY_UART_OK) {
        return error;
    }
    if (count == 0) {
        *effects = (struct micros_tty_uart_output_effects){0};
        return MICROS_TTY_UART_OK;
    }
    span[0] = byte;
    return uart_commit_output_prevalidated(uart, bus, output_flags, 1, effects);
}

enum micros_tty_uart_error micros_tty_uart_drain(
    struct micros_tty_uart_state *uart,
    const struct micros_tty_uart_bus *bus,
    const struct micros_tty_state *terminal,
    struct micros_tty_uart_drain_effects *effects
)
{
    struct micros_tty_uart_drain_effects committed = {0};
    uint8_t interrupt;
    uint8_t cause;
    uint8_t line_status;

    if (
        uart == NULL
        || !bus_is_valid(bus)
        || terminal == NULL
        || effects == NULL
    ) {
        return MICROS_TTY_UART_ERROR_ARGUMENT;
    }
    if (
        micros_tty_uart_validate_metadata(uart, terminal)
            != MICROS_TTY_UART_OK
    ) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    interrupt = bus_read(bus, MICROS_TTY_UART_REGISTER_IIR_FCR);
    if ((interrupt & UART_IIR_NO_PENDING) != 0) {
        *effects = committed;
        return MICROS_TTY_UART_OK;
    }
    cause = interrupt & UART_IIR_CAUSE_MASK;
    if (
        cause != UART_IIR_MODEM_STATUS && cause != UART_IIR_TRANSMIT_EMPTY
        && cause != UART_IIR_RECEIVED_DATA && cause != UART_IIR_LINE_STATUS
        && cause != UART_IIR_RECEIVE_TIMEOUT
    ) {
        return MICROS_TTY_UART_ERROR_INVARIANT;
    }
    line_status = bus_read(bus, MICROS_TTY_UART_REGISTER_LSR);
    record_line_status(&committed, line_status);
    if ((cause & UART_IIR_RECEIVED_DATA) != 0) {
        if ((line_status & UART_LSR_DATA_READY) != 0 && bus->clock_read != NULL
            && (terminal->ldisc.termios.c_lflag & MICROS_TERMIOS_ICANON) == 0) {
            committed.input_arrival = bus->clock_read(bus->context);
        }
        receive_available(uart, bus, line_status, &committed);
    }
    (void)bus_read(bus, MICROS_TTY_UART_REGISTER_MSR);
    if (
        (cause & UART_IIR_TRANSMIT_EMPTY) != 0
        && (line_status & UART_LSR_TRANSMIT_EMPTY) != 0
        && !uart->output_stopped
        && micros_tty_uart_output_pending(uart)
    ) {
        committed.output_event = transmit_available(uart, bus);
    }
    *effects = committed;
    return MICROS_TTY_UART_OK;
}
