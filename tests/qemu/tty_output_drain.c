#include "tests/qemu/tty_output_drain.h"

#include "micros/runtime.h"
#include "servers/tty/tty_diagnostic.h"

#if !defined(MICROS_TEST_TTY_OUTPUT_DRAIN) || MICROS_TEST_TTY_OUTPUT_DRAIN != 1
#error "TTY drain rendezvous is restricted to its declared test images"
#endif

static uint32_t drain_read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static uint64_t drain_read_u64(const uint8_t *bytes)
{
    return (uint64_t)drain_read_u32(bytes) | (uint64_t)drain_read_u32(bytes + 4) << 32;
}

static void drain_write_u32(uint8_t *bytes, uint32_t value)
{
    for (size_t index = 0; index < 4; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static void drain_write_u64(uint8_t *bytes, uint64_t value)
{
    for (size_t index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static bool drain_request_shape_is_valid(const struct micros_ipc_message *message, uint64_t id)
{
    if (id == 0 || drain_read_u32(message->payload + 4) != 0) {
        return false;
    }
    for (size_t index = 16; index < sizeof(message->payload); ++index) {
        if (message->payload[index] != 0) {
            return false;
        }
    }
    return true;
}

static bool drain_state_is_valid(
    const struct micros_tty_service_state *service,
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_diagnostic *diagnostic
)
{
    return service != NULL && uart != NULL && diagnostic != NULL && service->owned
        && service->vfs_endpoint != MICROS_ENDPOINT_NONE && service->vfs_endpoint != MICROS_ENDPOINT_ANY
        && micros_tty_service_validate_metadata(service) == MICROS_TTY_SERVICE_OK
        && micros_tty_uart_validate_metadata(uart, &service->terminal) == MICROS_TTY_UART_OK
        && (uintptr_t)diagnostic % _Alignof(struct micros_tty_diagnostic) == 0
        && diagnostic->initialized && diagnostic->previous < MICROS_DIAGNOSTIC_RING_CAPACITY
        && diagnostic->length < MICROS_DIAGNOSTIC_RING_CAPACITY && diagnostic->offset <= diagnostic->length;
}

static bool drain_requests_are_resolved(const struct micros_tty_service_state *service)
{
    return !service->pending_read.active && !service->pending_write.active
        && !service->read_completion.active && !service->write_completion.active;
}

static bool drain_output_is_empty(
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_diagnostic *diagnostic
)
{
    return !micros_tty_uart_output_pending(uart) && !diagnostic->pending
        && diagnostic->offset == diagnostic->length;
}

enum micros_tty_test_drain_result micros_tty_test_drain_handle(
    struct micros_tty_test_drain_state *drain,
    const struct micros_ipc_message *message,
    const struct micros_tty_service_state *service,
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_diagnostic *diagnostic
)
{
    struct micros_ipc_message reply = {.type = MICROS_TTY_MESSAGE_RESULT};
    enum micros_tty_result result;
    uint64_t id;

    if (message == NULL) {
        return MICROS_TTY_TEST_DRAIN_ERROR;
    }
    if (message->type != MICROS_TTY_TEST_MESSAGE_DRAIN) {
        return MICROS_TTY_TEST_DRAIN_UNHANDLED;
    }
    if (drain == NULL || service == NULL || uart == NULL || diagnostic == NULL || message->reply_token == 0) {
        return MICROS_TTY_TEST_DRAIN_ERROR;
    }
    id = drain_read_u64(message->payload + 8);
    if (drain_read_u32(message->payload) != MICROS_TTY_PROTOCOL_VERSION) {
        result = MICROS_TTY_RESULT_BAD_VERSION;
    } else if (!drain_request_shape_is_valid(message, id)) {
        result = MICROS_TTY_RESULT_MALFORMED;
    } else if (message->source != service->vfs_endpoint
               || service->vfs_endpoint == MICROS_ENDPOINT_NONE || service->vfs_endpoint == MICROS_ENDPOINT_ANY) {
        result = MICROS_TTY_RESULT_CALLER;
    } else if (!service->owned) {
        result = MICROS_TTY_RESULT_STATE;
    } else if (!drain_state_is_valid(service, uart, diagnostic)) {
        return MICROS_TTY_TEST_DRAIN_ERROR;
    } else if (!drain_requests_are_resolved(service)) {
        result = MICROS_TTY_RESULT_STATE;
    } else {
        result = drain->armed || !drain_output_is_empty(uart, diagnostic) ? MICROS_TTY_RESULT_BUSY : MICROS_TTY_RESULT_OK;
    }
    drain_write_u32(reply.payload, MICROS_TTY_PROTOCOL_VERSION);
    drain_write_u32(reply.payload + 4, MICROS_TTY_TEST_MESSAGE_DRAIN);
    drain_write_u32(reply.payload + 8, (uint32_t)(int32_t)result);
    drain_write_u64(reply.payload + 16, id);
    if (micros_runtime_reply(message->reply_token, &reply) != MICROS_SYSCALL_ABI_OK) {
        return MICROS_TTY_TEST_DRAIN_ERROR;
    }
    if (result == MICROS_TTY_RESULT_BUSY) {
        drain->armed = true;
    }
    return MICROS_TTY_TEST_DRAIN_HANDLED;
}

bool micros_tty_test_drain_progress(
    struct micros_tty_test_drain_state *drain,
    const struct micros_tty_service_state *service,
    const struct micros_tty_uart_state *uart,
    const struct micros_tty_diagnostic *diagnostic
)
{
    if (drain == NULL) {
        return false;
    }
    if (!drain->armed) {
        return true;
    }
    if (!drain_state_is_valid(service, uart, diagnostic)) {
        return false;
    }
    if (!drain_requests_are_resolved(service) || !drain_output_is_empty(uart, diagnostic)) {
        return true;
    }
    drain->armed = false;
    return micros_runtime_notify(service->vfs_endpoint, MICROS_TTY_EVENT_WRITABLE) == MICROS_SYSCALL_ABI_OK;
}
