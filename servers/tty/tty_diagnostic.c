#include "servers/tty/tty_diagnostic.h"

#include "lib/runtime/memory.h"

#include "servers/tty/tty_control.h"
#include "micros/bootstrap.h"

_Static_assert(sizeof(struct micros_tty_diagnostic) == 12288, "one static three-page snapshot owner");

static uint32_t tty_diagnostic_read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

bool micros_tty_diagnostic_initialize(
    struct micros_tty_diagnostic *diagnostic,
    micros_endpoint_t self_endpoint
)
{
    micros_runtime_result_t result;

    if (
        diagnostic == NULL || (uintptr_t)diagnostic % _Alignof(struct micros_tty_diagnostic) != 0
        || diagnostic->initialized || diagnostic->pending
        || diagnostic->previous != 0 || diagnostic->length != 0 || diagnostic->offset != 0
    ) {
        return false;
    }
    result = micros_tty_control_diagnostic_register(self_endpoint, diagnostic->snapshot);
    if (result < 0 || (uint64_t)result >= MICROS_DIAGNOSTIC_RING_CAPACITY) {
        return false;
    }
    diagnostic->previous = (uint32_t)result;
    diagnostic->initialized = true;
    return true;
}

static bool accept_snapshot(struct micros_tty_diagnostic *diagnostic)
{
    uint32_t next;
    uint32_t length;

    if (micros_tty_control_diagnostic_read(diagnostic->previous) != 0) {
        return false;
    }
    next = tty_diagnostic_read_u32(diagnostic->snapshot + 4);
    length = tty_diagnostic_read_u32(diagnostic->snapshot + 8);
    if (
        tty_diagnostic_read_u32(diagnostic->snapshot) != MICROS_DIAGNOSTIC_VERSION
        || tty_diagnostic_read_u32(diagnostic->snapshot + 12) != 0
        || next >= MICROS_DIAGNOSTIC_RING_CAPACITY
        || length >= MICROS_DIAGNOSTIC_RING_CAPACITY
        || (diagnostic->previous + length) % MICROS_DIAGNOSTIC_RING_CAPACITY != next
    ) {
        return false;
    }
    diagnostic->previous = next;
    diagnostic->length = length;
    diagnostic->offset = 0;
    diagnostic->pending = false;
    return true;
}

bool micros_tty_diagnostic_progress(
    struct micros_tty_diagnostic *diagnostic,
    struct micros_tty_service_state *service,
    const struct micros_tty_service_io *io,
    bool notified
)
{
    if (
        diagnostic == NULL || service == NULL || io == NULL || io->uart == NULL || io->bus == NULL
        || io->bus->read == NULL || io->bus->write == NULL || !service->owned
        || (uintptr_t)diagnostic % _Alignof(struct micros_tty_diagnostic) != 0
        || !diagnostic->initialized || diagnostic->previous >= MICROS_DIAGNOSTIC_RING_CAPACITY
        || diagnostic->length >= MICROS_DIAGNOSTIC_RING_CAPACITY
        || diagnostic->offset > diagnostic->length
        || micros_tty_service_validate_metadata(service) != MICROS_TTY_SERVICE_OK
        || micros_tty_uart_validate_metadata(io->uart, &service->terminal) != MICROS_TTY_UART_OK
    ) {
        return false;
    }
    diagnostic->pending = diagnostic->pending || notified;
    if (
        diagnostic->pending && diagnostic->offset == diagnostic->length
        && !accept_snapshot(diagnostic)
    ) {
        return false;
    }
    if (diagnostic->offset == diagnostic->length || service->pending_write.active) {
        return true;
    }
    while (diagnostic->offset < diagnostic->length) {
        struct micros_tty_uart_output_effects effects;
        uint8_t *span;
        size_t count;

        if (micros_tty_uart_output_span(io->uart, &span, &count) != MICROS_TTY_UART_OK) {
            return false;
        }
        if (count == 0) {
            break;
        }
        if (count > diagnostic->length - diagnostic->offset) {
            count = diagnostic->length - diagnostic->offset;
        }
        micros_runtime_memcpy(
            span,
            &diagnostic->snapshot[MICROS_DIAGNOSTIC_HEADER_SIZE + diagnostic->offset],
            count
        );
        if (micros_tty_uart_commit_output(io->uart, io->bus, MICROS_TERMIOS_DEFAULT_OFLAG,
                                          count, &effects) != MICROS_TTY_UART_OK
            || effects.consumed_source > count
            || micros_tty_record_receive_status(&service->terminal, effects.receive_errors, 0) != MICROS_TTY_CORE_OK) {
            return false;
        }
        if (effects.consumed_source == 0) {
            break;
        }
        diagnostic->offset += (uint32_t)effects.consumed_source;
    }
    return true;
}

bool micros_tty_diagnostic_notification(
    const struct micros_ipc_message *message,
    uint64_t *events
)
{
    uint64_t mask = 0;
    size_t index;

    if (
        message == NULL || events == NULL
        || message->source != MICROS_ENDPOINT_NONE
        || message->type != MICROS_IPC_TYPE_KERNEL_NOTIFICATION || message->reply_token != 0
    ) {
        return false;
    }
    for (index = 0; index < 8; ++index) {
        mask |= (uint64_t)message->payload[index] << (index * 8);
    }
    if (mask == 0 || (mask & ~(MICROS_KERNEL_EVENT_TTY_IRQ | MICROS_KERNEL_EVENT_DIAGNOSTIC)) != 0) {
        return false;
    }
    for (index = 8; index < sizeof(message->payload); ++index) {
        if (message->payload[index] != 0) {
            return false;
        }
    }
    *events = mask;
    return true;
}
