#include "servers/tty/tty_service_core.h"
#include "servers/tty/tty_uart_bus.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

bool micros_tty_output_drain_test_run(void);

static const micros_endpoint_t tty_endpoint = UINT32_C(0x00007003);
static const micros_endpoint_t vfs_endpoint = UINT32_C(0x00009005);

static struct micros_tty_uart_state uart;
static uint8_t uart_interrupt;
static bool uart_ready;
static bool uart_failed;

struct copy_fixture {
    enum micros_tty_service_copy_result result;
    uint8_t remote[MICROS_TTY_TRANSFER_MAX];
    size_t remote_length;
    uint64_t grant_length;
    size_t validation_count;
    size_t transfer_count;
    size_t transfer_attempts;
    size_t reject_transfer;
    uint64_t ticks;
};

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

static uint8_t uart_read(void *context, uint8_t offset)
{
    (void)context;
    if (offset == MICROS_TTY_UART_REGISTER_IIR_FCR) {
        uint8_t value = uart_interrupt;
        uart_interrupt = 1;
        return value;
    }
    if (offset == MICROS_TTY_UART_REGISTER_LSR) {
        return uart_ready ? 0x20 : 0;
    }
    if (offset == MICROS_TTY_UART_REGISTER_MSR) {
        return 0;
    }
    uart_failed = true;
    return 0xff;
}

static void uart_write(void *context, uint8_t offset, uint8_t value)
{
    (void)context;
    (void)value;
    if (offset > MICROS_TTY_UART_REGISTER_MCR) {
        uart_failed = true;
    }
}

static const struct micros_tty_uart_bus bus = {
    .read = uart_read, .write = uart_write,
};

static uint64_t fixture_clock_read(void *context)
{
    const struct copy_fixture *fixture = context;

    return fixture->ticks;
}

static void write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void write_u64_le(uint8_t *bytes, uint64_t value)
{
    size_t index;

    for (index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static int32_t read_result(const struct micros_ipc_message *message)
{
    uint32_t value =
        (uint32_t)message->payload[8]
        | (uint32_t)message->payload[9] << 8
        | (uint32_t)message->payload[10] << 16
        | (uint32_t)message->payload[11] << 24;

    return (int32_t)value;
}

static uint64_t read_u64_le(const uint8_t *bytes)
{
    uint64_t value = 0;
    size_t index;

    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)bytes[index] << (index * 8);
    }
    return value;
}

static struct micros_ipc_message submit_request(
    uint32_t type,
    uint64_t request_id,
    micros_grant_t grant,
    uint64_t offset,
    uint64_t count
)
{
    struct micros_ipc_message message = {
        .source = vfs_endpoint,
        .type = type,
        .reply_token = UINT64_C(0x55),
    };

    write_u32_le(&message.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    write_u64_le(&message.payload[8], request_id);
    write_u32_le(&message.payload[16], grant);
    write_u64_le(&message.payload[24], offset);
    write_u64_le(&message.payload[32], count);
    return message;
}

static struct micros_ipc_message identity_request(
    uint32_t type,
    uint64_t request_id
)
{
    struct micros_ipc_message message = {
        .source = vfs_endpoint,
        .type = type,
        .reply_token = UINT64_C(0x66),
    };

    write_u32_le(&message.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    write_u64_le(&message.payload[8], request_id);
    return message;
}

static enum micros_tty_service_copy_result copy_operation(
    void *context,
    enum micros_tty_service_copy_direction direction,
    micros_endpoint_t endpoint,
    micros_grant_t grant,
    uint64_t offset,
    uint8_t *local,
    size_t length
)
{
    struct copy_fixture *fixture = context;

    if (
        fixture == NULL
        || endpoint != vfs_endpoint
        || grant != 7
        || length > sizeof(fixture->remote)
        || (length != 0 && local == NULL)
    ) {
        return MICROS_TTY_SERVICE_COPY_INVARIANT;
    }
    if (length == 0) {
        ++fixture->validation_count;
        return offset <= fixture->grant_length
            ? fixture->result
            : MICROS_TTY_SERVICE_COPY_REJECTED;
    }
    if (
        offset < 3
        || fixture->grant_length < offset
        || length > fixture->grant_length - offset
        || offset - 3 > sizeof(fixture->remote)
        || length > sizeof(fixture->remote) - (size_t)(offset - 3)
    ) {
        return MICROS_TTY_SERVICE_COPY_REJECTED;
    }
    if (fixture->result != MICROS_TTY_SERVICE_COPY_OK) {
        return fixture->result;
    }
    ++fixture->transfer_attempts;
    if (fixture->reject_transfer == fixture->transfer_attempts) {
        return MICROS_TTY_SERVICE_COPY_REJECTED;
    }
    if (direction == MICROS_TTY_SERVICE_COPY_FROM_VFS) {
        memcpy(local, fixture->remote + (size_t)(offset - 3), length);
    } else {
        memcpy(fixture->remote + (size_t)(offset - 3), local, length);
        fixture->remote_length = (size_t)(offset - 3) + length;
    }
    ++fixture->transfer_count;
    return MICROS_TTY_SERVICE_COPY_OK;
}

static bool initialize_service(
    struct micros_tty_service_state *state
)
{
    uart_interrupt = 1;
    uart_ready = false;
    uart_failed = false;
    return (
        micros_tty_service_initialize(
            state,
            tty_endpoint,
            vfs_endpoint
        ) == MICROS_TTY_SERVICE_OK
        && micros_tty_uart_initialize(&uart, &bus, &state->terminal) == MICROS_TTY_UART_OK
        && micros_tty_service_validate(state)
            == MICROS_TTY_SERVICE_OK
        && !uart_failed
        && micros_tty_service_commit_ownership(state)
            == MICROS_TTY_SERVICE_OK
        && micros_tty_service_validate(state)
            == MICROS_TTY_SERVICE_OK
    );
}

static bool test_read_completion_and_collection(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK,
        .grant_length = 11,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation,
        .context = &fixture,
        .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message =
        submit_request(
            MICROS_TTY_MESSAGE_SUBMIT_READ,
            1,
            7,
            3,
            8
        );
    struct micros_tty_effects effects;
    uint64_t notification;

    EXPECT_TRUE(
        initialize_service(&state)
        && micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK
        && action.notification_after_reply == 0
        && state.pending_read.active
        && fixture.validation_count == 1
        && micros_tty_service_commit_reply(
            &state,
            &action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && notification == 0
    );
    EXPECT_TRUE(
        micros_tty_receive_byte(&state.terminal, 'o', &effects)
            == MICROS_TTY_CORE_OK
        && micros_tty_receive_byte(&state.terminal, 'k', &effects)
            == MICROS_TTY_CORE_OK
        && micros_tty_receive_byte(&state.terminal, '\r', &effects)
            == MICROS_TTY_CORE_OK
        && micros_tty_service_complete_read(
            &state,
            &io,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && notification == MICROS_TTY_EVENT_COMPLETION
        && !state.pending_read.active
        && state.read_completion.active
        && fixture.remote_length == 3
        && memcmp(fixture.remote, "ok\n", 3) == 0
    );
    message = identity_request(MICROS_TTY_MESSAGE_COLLECT, 1);
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK
        && read_u64_le(&action.message.payload[24]) == 3
        && state.read_completion.active
        && micros_tty_service_commit_reply(
            &state,
            &action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && !state.read_completion.active
        && notification == 0
    );
    return true;
}

static bool test_cancel_and_grant_failure(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK,
        .grant_length = 11,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation,
        .context = &fixture,
        .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message =
        submit_request(
            MICROS_TTY_MESSAGE_SUBMIT_READ,
            1,
            7,
            3,
            8
        );
    uint64_t notification;

    EXPECT_TRUE(
        initialize_service(&state)
        && micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && micros_tty_service_commit_reply(
            &state,
            &action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
    );
    message = identity_request(MICROS_TTY_MESSAGE_CANCEL, 1);
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK
        && !state.pending_read.active
        && micros_tty_service_commit_reply(
            &state,
            &action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
    );
    fixture.result = MICROS_TTY_SERVICE_COPY_REJECTED;
    message = submit_request(
        MICROS_TTY_MESSAGE_SUBMIT_READ,
        2,
        7,
        3,
        8
    );
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_GRANT
        && !state.pending_write.active
        && !state.pending_read.active
    );
    return true;
}

static bool test_write_completion_and_overlap(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK,
        .remote = {'a', '\n'},
        .remote_length = 2,
        .grant_length = 5,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation,
        .context = &fixture,
        .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message =
        submit_request(
            MICROS_TTY_MESSAGE_SUBMIT_WRITE,
            1,
            7,
            3,
            2
        );
    uint64_t notification;

    EXPECT_TRUE(
        initialize_service(&state)
        && micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK
        && action.notification_after_reply
            == MICROS_TTY_EVENT_COMPLETION
        && state.write_completion.active
        && uart.output_count == 3 && uart.interrupt_enable == 7
        && fixture.validation_count == 1
        && fixture.transfer_count == 1
        && micros_tty_service_commit_reply(
            &state,
            &action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && notification == MICROS_TTY_EVENT_COMPLETION
    );
    message = identity_request(MICROS_TTY_MESSAGE_COLLECT, 1);
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_u64_le(&action.message.payload[24]) == 2
        && micros_tty_service_commit_reply(
            &state,
            &action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && !state.write_completion.active
        && uart.output_count == 3
    );
    message = submit_request(
        MICROS_TTY_MESSAGE_SUBMIT_WRITE,
        2,
        7,
        3,
        2
    );
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK
        && state.write_completion.request_id == 2
        && uart.output_count == 6
        && memcmp(uart.output, "a\r\na\r\n", 6) == 0
    );
    return true;
}

static bool test_caller_phase_and_request_order(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK,
        .grant_length = 11,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation,
        .context = &fixture,
        .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message =
        submit_request(
            MICROS_TTY_MESSAGE_SUBMIT_READ,
            1,
            7,
            3,
            8
        );

    EXPECT_TRUE(
        micros_tty_service_initialize(
            &state,
            tty_endpoint,
            vfs_endpoint
        ) == MICROS_TTY_SERVICE_OK
        && micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_STATE
    );
    EXPECT_TRUE(
        micros_tty_service_commit_ownership(&state)
            == MICROS_TTY_SERVICE_OK
    );
    message.source = UINT32_C(0x0000a006);
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_CALLER
    );
    message.source = vfs_endpoint;
    message = submit_request(
        MICROS_TTY_MESSAGE_SUBMIT_READ,
        0,
        7,
        3,
        8
    );
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message)
            == MICROS_TTY_RESULT_MALFORMED
    );
    return true;
}

static bool test_immediate_read_and_reply_owned_collection(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK,
        .grant_length = 11,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation,
        .context = &fixture,
        .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action first_action;
    struct micros_tty_service_reply_action second_action;
    struct micros_ipc_message message;
    struct micros_tty_effects effects;
    uint64_t notification;

    EXPECT_TRUE(
        initialize_service(&state)
        && micros_tty_receive_byte(
            &state.terminal,
            'x',
            &effects
        ) == MICROS_TTY_CORE_OK
        && micros_tty_receive_byte(
            &state.terminal,
            '\r',
            &effects
        ) == MICROS_TTY_CORE_OK
    );
    message = submit_request(
        MICROS_TTY_MESSAGE_SUBMIT_READ,
        1,
        7,
        3,
        8
    );
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &first_action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&first_action.message)
            == MICROS_TTY_RESULT_OK
        && first_action.notification_after_reply
            == MICROS_TTY_EVENT_COMPLETION
        && !state.pending_read.active
        && state.read_completion.active
        && fixture.remote_length == 2
        && memcmp(fixture.remote, "x\n", 2) == 0
        && micros_tty_service_commit_reply(
            &state,
            &first_action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && notification == MICROS_TTY_EVENT_COMPLETION
    );
    message = identity_request(MICROS_TTY_MESSAGE_COLLECT, 1);
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &first_action
        ) == MICROS_TTY_SERVICE_OK
        && micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &second_action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&first_action.message)
            == MICROS_TTY_RESULT_OK
        && read_result(&second_action.message)
            == MICROS_TTY_RESULT_OK
        && read_u64_le(&first_action.message.payload[24]) == 2
        && read_u64_le(&second_action.message.payload[24]) == 2
        && state.read_completion.active
        && micros_tty_service_commit_reply(
            &state,
            &second_action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && !state.read_completion.active
    );
    return true;
}

static bool test_revoked_retained_read_preserves_input(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK,
        .grant_length = 11,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation,
        .context = &fixture,
        .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message =
        submit_request(
            MICROS_TTY_MESSAGE_SUBMIT_READ,
            1,
            7,
            3,
            8
        );
    struct micros_tty_effects effects;
    uint64_t notification;

    EXPECT_TRUE(
        initialize_service(&state)
        && micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && micros_tty_service_commit_reply(
            &state,
            &action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && micros_tty_receive_byte(
            &state.terminal,
            'r',
            &effects
        ) == MICROS_TTY_CORE_OK
        && micros_tty_receive_byte(
            &state.terminal,
            '\r',
            &effects
        ) == MICROS_TTY_CORE_OK
    );
    fixture.result = MICROS_TTY_SERVICE_COPY_REJECTED;
    EXPECT_TRUE(
        micros_tty_service_complete_read(
            &state,
            &io,
            &notification
        ) == MICROS_TTY_SERVICE_OK
        && notification == MICROS_TTY_EVENT_COMPLETION
        && !state.pending_read.active
        && state.read_completion.active
        && state.read_completion.result
            == MICROS_TTY_RESULT_GRANT
        && micros_tty_read_is_ready(&state.terminal, 1, false)
    );
    message = identity_request(MICROS_TTY_MESSAGE_COLLECT, 1);
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message)
            == MICROS_TTY_RESULT_GRANT
        && read_u64_le(&action.message.payload[24]) == 0
        && micros_tty_service_commit_reply(
            &state,
            &action,
            &notification
        ) == MICROS_TTY_SERVICE_OK
    );
    fixture.result = MICROS_TTY_SERVICE_COPY_OK;
    message = submit_request(
        MICROS_TTY_MESSAGE_SUBMIT_READ,
        2,
        7,
        3,
        8
    );
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && action.notification_after_reply
            == MICROS_TTY_EVENT_COMPLETION
        && fixture.remote_length == 2
        && memcmp(fixture.remote, "r\n", 2) == 0
        && !micros_tty_read_is_ready(&state.terminal, 1, false)
    );
    return true;
}

static bool test_rejected_and_reused_submit_ids(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_REJECTED,
        .remote = {'z'},
        .remote_length = 1,
        .grant_length = 4,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation,
        .context = &fixture,
        .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message =
        submit_request(
            MICROS_TTY_MESSAGE_SUBMIT_WRITE,
            4,
            7,
            3,
            1
        );

    EXPECT_TRUE(
        initialize_service(&state)
        && micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message)
            == MICROS_TTY_RESULT_GRANT
        && !state.pending_write.active && !state.write_completion.active
    );
    fixture.result = MICROS_TTY_SERVICE_COPY_OK;
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK
        && state.write_completion.request_id == 4
    );
    message = submit_request(
        MICROS_TTY_MESSAGE_SUBMIT_READ,
        4,
        7,
        3,
        0
    );
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message)
            == MICROS_TTY_RESULT_REQUEST
        && state.write_completion.request_id == 4
    );
    message = submit_request(
        MICROS_TTY_MESSAGE_SUBMIT_WRITE,
        3,
        7,
        3,
        0
    );
    EXPECT_TRUE(
        micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message)
            == MICROS_TTY_RESULT_MALFORMED
        && state.write_completion.request_id == 4
    );
    return true;
}

static bool test_read_submission_validates_full_grant_range(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK,
        .grant_length = 4,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation,
        .context = &fixture,
        .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message =
        submit_request(
            MICROS_TTY_MESSAGE_SUBMIT_READ,
            1,
            7,
            3,
            2
        );
    struct micros_tty_effects effects;

    EXPECT_TRUE(
        initialize_service(&state)
        && micros_tty_receive_byte(
            &state.terminal,
            'g',
            &effects
        ) == MICROS_TTY_CORE_OK
        && micros_tty_receive_byte(
            &state.terminal,
            '\r',
            &effects
        ) == MICROS_TTY_CORE_OK
        && micros_tty_service_handle_call(
            &state,
            &message,
            &io,
            &action
        ) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message)
            == MICROS_TTY_RESULT_GRANT
        && !state.pending_write.active && !state.write_completion.active
        && !state.pending_read.active
        && !state.read_completion.active
        && micros_tty_read_is_ready(&state.terminal, 1, false)
        && fixture.validation_count == 1
        && fixture.transfer_count == 0
    );
    return true;
}

static bool fill_output(size_t count)
{
    struct micros_tty_uart_output_effects effects;
    uint8_t *span;
    size_t available;

    EXPECT_TRUE(
        micros_tty_uart_output_span(&uart, &span, &available) == MICROS_TTY_UART_OK
        && available >= count
    );
    memset(span, 'q', count);
    EXPECT_TRUE(
        micros_tty_uart_commit_output(&uart, &bus, MICROS_TERMIOS_DEFAULT_OFLAG, count, &effects) == MICROS_TTY_UART_OK
        && effects.consumed_source == count && uart.output_count == count
    );
    return true;
}

static bool pop_output(const struct micros_tty_state *terminal, size_t count)
{
    struct micros_tty_uart_drain_effects effects;

    uart_ready = true;
    for (size_t index = 0; index < count; ++index) {
        uart_interrupt = 2;
        EXPECT_TRUE(micros_tty_uart_drain(&uart, &bus, terminal, &effects) == MICROS_TTY_UART_OK);
    }
    uart_ready = false;
    return !uart_failed;
}

static bool test_pending_write_cancel_and_reuse(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK, .remote = {'A', '\n', 'B'},
        .remote_length = 3, .grant_length = 6,
    };
    const struct micros_tty_service_io io = {
        .copy = copy_operation, .context = &fixture, .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message = submit_request(MICROS_TTY_MESSAGE_SUBMIT_WRITE, 17, 7, 3, 3);
    uint64_t notification;

    EXPECT_TRUE(initialize_service(&state) && fill_output(40959));
    EXPECT_TRUE(
        micros_tty_service_handle_call(&state, &message, &io, &action) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK && action.notification_after_reply == 0
        && state.pending_write.active && state.pending_write.grant == 7
        && state.pending_write.consumed == 1 && state.pending_write.count == 3
        && uart.output_count == 40960 && uart.output[40959] == 'A'
        && fixture.transfer_count == 1
        && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
    );
    message = identity_request(MICROS_TTY_MESSAGE_CANCEL, 17);
    EXPECT_TRUE(
        micros_tty_service_handle_call(&state, &message, &io, &action) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK
        && !state.pending_write.active && !state.write_completion.active
        && uart.output_count == 40960 && uart.output[40959] == 'A'
        && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
    );
    message = submit_request(MICROS_TTY_MESSAGE_SUBMIT_WRITE, 1, 7, 3, 3);
    EXPECT_TRUE(
        micros_tty_service_handle_call(&state, &message, &io, &action) == MICROS_TTY_SERVICE_OK
        && read_result(&action.message) == MICROS_TTY_RESULT_OK
        && state.pending_write.active && state.pending_write.request_id == 1
        && state.pending_write.consumed == 0 && fixture.transfer_count == 1
        && micros_tty_service_validate(&state) == MICROS_TTY_SERVICE_OK
    );
    return true;
}

static bool test_pending_write_refill_or_rejection(void)
{
    struct micros_tty_service_state state;
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message = submit_request(MICROS_TTY_MESSAGE_SUBMIT_WRITE, 1, 7, 3, 3);
    uint64_t notification;

    for (size_t reject = 0; reject < 2; ++reject) {
        struct copy_fixture fixture = {
            .result = MICROS_TTY_SERVICE_COPY_OK, .remote = {'A', '\n', 'B'},
            .remote_length = 3, .grant_length = 6,
        };
        const struct micros_tty_service_io io = {
            .copy = copy_operation, .context = &fixture, .uart = &uart, .bus = &bus,
        };
        EXPECT_TRUE(
            initialize_service(&state) && fill_output(40959)
            && micros_tty_service_handle_call(&state, &message, &io, &action) == MICROS_TTY_SERVICE_OK
            && state.pending_write.active && state.pending_write.consumed == 1
            && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
            && pop_output(&state.terminal, 3)
        );
        if (reject) {
            fixture.result = MICROS_TTY_SERVICE_COPY_REJECTED;
        }
        EXPECT_TRUE(
            micros_tty_service_complete_write(&state, &io, &notification) == MICROS_TTY_SERVICE_OK
            && notification == MICROS_TTY_EVENT_COMPLETION
            && !state.pending_write.active && state.write_completion.active
            && state.write_completion.result == (reject ? MICROS_TTY_RESULT_GRANT : MICROS_TTY_RESULT_OK)
            && state.write_completion.transferred_count == (reject ? 0 : 3)
            && uart.output_count == (reject ? 40957 : 40960)
            && uart.output[40959] == 'A'
            && micros_tty_service_validate(&state) == MICROS_TTY_SERVICE_OK
        );
        if (!reject) {
            EXPECT_TRUE(memcmp(uart.output, "\r\nB", 3) == 0 && fixture.transfer_count == 3);
        }
    }
    return true;
}

static bool test_initial_copy_rejection_before_and_after_prefix(void)
{
    struct micros_tty_service_state state;
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message = submit_request(MICROS_TTY_MESSAGE_SUBMIT_WRITE, 1, 7, 3, 3);

    for (size_t prefix = 0; prefix < 2; ++prefix) {
        struct copy_fixture fixture = {
            .result = MICROS_TTY_SERVICE_COPY_OK, .remote = {'A', '\n', 'B'},
            .remote_length = 3, .grant_length = 6, .reject_transfer = prefix ? 2 : 1,
        };
        const struct micros_tty_service_io io = {
            .copy = copy_operation, .context = &fixture, .uart = &uart, .bus = &bus,
        };
        EXPECT_TRUE(initialize_service(&state));
        if (prefix) {
            EXPECT_TRUE(fill_output(40958));
        }
        EXPECT_TRUE(
            micros_tty_service_handle_call(&state, &message, &io, &action) == MICROS_TTY_SERVICE_OK
            && read_result(&action.message) == (prefix ? MICROS_TTY_RESULT_OK : MICROS_TTY_RESULT_GRANT)
            && !state.pending_write.active && state.write_completion.active == (prefix != 0)
            && action.notification_after_reply == (prefix ? MICROS_TTY_EVENT_COMPLETION : 0)
            && uart.output_count == (prefix ? 40959 : 0)
            && micros_tty_service_validate(&state) == MICROS_TTY_SERVICE_OK
        );
        if (prefix) {
            EXPECT_TRUE(state.write_completion.result == MICROS_TTY_RESULT_GRANT
                        && state.write_completion.transferred_count == 0 && uart.output[40958] == 'A');
        }
    }
    return true;
}

static bool test_input_transfers_at_full_boundary(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {.result = MICROS_TTY_SERVICE_COPY_OK, .grant_length = 67};
    const struct micros_tty_service_io io = {
        .copy = copy_operation, .context = &fixture, .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message message = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 1, 7, 3, 64);
    struct micros_tty_effects effects;
    uint64_t notification;

    EXPECT_TRUE(initialize_service(&state));
    for (size_t index = 0; index < 254; ++index) {
        EXPECT_TRUE(micros_tty_receive_byte(&state.terminal, 'a', &effects) == MICROS_TTY_CORE_OK);
    }
    EXPECT_TRUE(
        micros_tty_service_handle_call(&state, &message, &io, &action) == MICROS_TTY_SERVICE_OK
        && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
        && micros_tty_service_receive_byte(&state, &io, '\n', 0, &notification) == MICROS_TTY_SERVICE_OK
        && notification == 0 && state.terminal.ldisc.input_count == 255
        && micros_tty_service_receive_byte(&state, &io, '\n', 0, &notification) == MICROS_TTY_SERVICE_OK
        && notification == MICROS_TTY_EVENT_COMPLETION && state.terminal.ldisc.input_count == 192
        && micros_tty_service_receive_byte(&state, &io, 'X', 0, &notification) == MICROS_TTY_SERVICE_OK
        && notification == 0 && state.terminal.ldisc.input_count == 193 && fixture.remote_length == 64
        && micros_tty_service_receive_byte(&state, &io, 0x03, 0, &notification) == MICROS_TTY_SERVICE_OK
        && notification == MICROS_TTY_EVENT_SIGINT && state.terminal.ldisc.input_count == 192
        && micros_tty_service_receive_byte(&state, &io, 0x1a, 0, &notification) == MICROS_TTY_SERVICE_OK
        && notification == MICROS_TTY_EVENT_SIGTSTP && state.terminal.ldisc.input_count == 192
    );
    return true;
}

static bool test_console_nonblocking_read_and_raw_output(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {.result = MICROS_TTY_SERVICE_COPY_OK, .grant_length = 67};
    const struct micros_tty_service_io io = {
        .copy = copy_operation, .context = &fixture, .uart = &uart, .bus = &bus,
    };
    struct micros_ipc_message request = submit_request(MICROS_TTY_MESSAGE_SET_TERMIOS, 1, 7, 3,
                                                       sizeof(struct micros_termios_wire));
    struct micros_tty_service_reply_action action;
    uint64_t notification;

    EXPECT_TRUE(initialize_service(&state));
    struct micros_termios_wire raw = state.terminal.ldisc.termios;

    raw.c_iflag = 0;
    raw.c_oflag = 0;
    raw.c_lflag = 0;
    raw.c_cc[MICROS_TERMIOS_VMIN] = 3;
    memcpy(fixture.remote, &raw, sizeof(raw));
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);

    request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 2, 7, 3, 8);
    write_u32_le(request.payload + 4, MICROS_TTY_READ_FLAG_NONBLOCK);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_AGAIN
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
                && notification == 0 && !state.pending_read.active);
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, '\r', 0, &notification) == MICROS_TTY_SERVICE_OK);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
                && notification == MICROS_TTY_EVENT_COMPLETION);
    request = identity_request(MICROS_TTY_MESSAGE_COLLECT, 2);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && read_u64_le(action.message.payload + 24) == 1 && fixture.remote[0] == '\r'
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);

    fixture.remote[0] = '\n';
    request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_WRITE, 3, 7, 3, 1);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && uart.output_count == 1 && uart.output[uart.output_tail] == '\n');

    EXPECT_TRUE(micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    request = identity_request(MICROS_TTY_MESSAGE_COLLECT, 3);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 'x', 0, &notification) == MICROS_TTY_SERVICE_OK
                && state.terminal.ldisc.input_count == 1);
    request = identity_request(MICROS_TTY_MESSAGE_FLUSH, 4);
    write_u32_le(request.payload + 4, MICROS_TERMIOS_TCIOFLUSH);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && state.terminal.ldisc.input_count == 0 && uart.output_count == 0);
    return true;
}

static bool test_pending_read_adopts_timed_mode(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {.result = MICROS_TTY_SERVICE_COPY_OK, .grant_length = 67, .ticks = 100};
    const struct micros_tty_service_io io = {
        .copy = copy_operation, .clock_read = fixture_clock_read, .context = &fixture, .uart = &uart, .bus = &bus,
    };
    struct micros_tty_service_reply_action action;
    struct micros_ipc_message request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 1, 7, 3, 8);
    uint64_t notification;

    EXPECT_TRUE(initialize_service(&state));
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
                && notification == 0 && state.pending_read.active);

    struct micros_termios_wire settings = state.terminal.ldisc.termios;

    settings.c_lflag &= ~MICROS_TERMIOS_ICANON;
    settings.c_cc[MICROS_TERMIOS_VMIN] = 0;
    settings.c_cc[MICROS_TERMIOS_VTIME] = 3;
    memcpy(fixture.remote, &settings, sizeof(settings));
    request = submit_request(MICROS_TTY_MESSAGE_SET_TERMIOS, 2, 7, 3, sizeof(settings));
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
                && notification == MICROS_TTY_EVENT_COMPLETION && !state.pending_read.active);
    request = identity_request(MICROS_TTY_MESSAGE_COLLECT, 1);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_TIMED_WAIT
                && read_u64_le(action.message.payload + 24) == 0 && read_u64_le(action.message.payload + 32) == 3
                && read_u64_le(action.message.payload + 40) == 100 + 3 * MICROS_TTY_TICKS_PER_DECISECOND
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK
                && !state.read_completion.active);
    return true;
}

static bool test_timed_poll_deadline(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {.result = MICROS_TTY_SERVICE_COPY_OK, .grant_length = 67};
    const struct micros_tty_service_io io = {
        .copy = copy_operation, .clock_read = fixture_clock_read, .context = &fixture, .uart = &uart, .bus = &bus,
    };
    struct micros_ipc_message request;
    struct micros_tty_service_reply_action action;
    uint64_t notification;

    EXPECT_TRUE(initialize_service(&state));
    state.terminal.ldisc.termios.c_lflag = 0;
    state.terminal.ldisc.termios.c_cc[MICROS_TERMIOS_VMIN] = 3;
    state.terminal.ldisc.termios.c_cc[MICROS_TERMIOS_VTIME] = 1;
    fixture.ticks = 100;
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 'a', fixture.ticks, &notification) == MICROS_TTY_SERVICE_OK);
    request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 1, 7, 3, 8);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    request = identity_request(MICROS_TTY_MESSAGE_COLLECT, 1);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK);
    uint64_t deadline = read_u64_le(action.message.payload + 40);

    EXPECT_TRUE(deadline == 100 + MICROS_TTY_TICKS_PER_DECISECOND
                && read_u64_le(action.message.payload + 24) == 1
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);

    struct micros_termios_wire settings = state.terminal.ldisc.termios;

    settings.c_cc[MICROS_TERMIOS_VMIN] = 0;
    settings.c_cc[MICROS_TERMIOS_VTIME] = 0;
    memcpy(fixture.remote, &settings, sizeof(settings));
    request = submit_request(MICROS_TTY_MESSAGE_SET_TERMIOS, 10, 7, 3, sizeof(settings));
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 2, 7, 3, 7);
    write_u32_le(request.payload + 4, MICROS_TTY_READ_FLAG_NONBLOCK | MICROS_TTY_READ_FLAG_DEADLINE);
    request.payload[20] = 1;
    write_u64_le(request.payload + 40, deadline);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_AGAIN && !state.pending_read.active);

    uint64_t second_arrival = deadline - 1;

    fixture.ticks = second_arrival;
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 'b', fixture.ticks, &notification) == MICROS_TTY_SERVICE_OK);
    fixture.ticks = deadline + 1;
    request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 2, 7, 3, 7);
    write_u32_le(request.payload + 4, MICROS_TTY_READ_FLAG_NONBLOCK | MICROS_TTY_READ_FLAG_DEADLINE);
    request.payload[20] = 1;
    write_u64_le(request.payload + 40, deadline);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    request = identity_request(MICROS_TTY_MESSAGE_COLLECT, 2);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_u64_le(action.message.payload + 24) == 1 && fixture.remote[0] == 'b'
                && read_u64_le(action.message.payload + 40) == second_arrival
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);

    deadline = second_arrival + MICROS_TTY_TICKS_PER_DECISECOND;
    fixture.ticks = deadline + 1;
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 'c', fixture.ticks, &notification) == MICROS_TTY_SERVICE_OK);
    request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 3, 7, 3, 6);
    write_u32_le(request.payload + 4, MICROS_TTY_READ_FLAG_NONBLOCK | MICROS_TTY_READ_FLAG_DEADLINE);
    request.payload[20] = 1;
    write_u64_le(request.payload + 40, deadline);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    request = identity_request(MICROS_TTY_MESSAGE_COLLECT, 3);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK && read_u64_le(action.message.payload + 24) == 0
                && state.terminal.ldisc.input_count == 1
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);

    /* Gaps between already-buffered bytes do not shorten a new read. */
    settings.c_cc[MICROS_TERMIOS_VMIN] = 3;
    settings.c_cc[MICROS_TERMIOS_VTIME] = 1;
    memcpy(fixture.remote, &settings, sizeof(settings));
    request = submit_request(MICROS_TTY_MESSAGE_SET_TERMIOS, 11, 7, 3, sizeof(settings));
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    fixture.ticks += 2 * MICROS_TTY_TICKS_PER_DECISECOND;
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 'd', fixture.ticks, &notification) == MICROS_TTY_SERVICE_OK);
    fixture.ticks += 2 * MICROS_TTY_TICKS_PER_DECISECOND;
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 'e', fixture.ticks, &notification) == MICROS_TTY_SERVICE_OK);
    request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 4, 7, 3, 8);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    request = identity_request(MICROS_TTY_MESSAGE_COLLECT, 4);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK && read_u64_le(action.message.payload + 24) == 3
                && memcmp(fixture.remote, "cde", 3) == 0);
    return true;
}

static bool test_rejected_eof_read_keeps_delimiter(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {.result = MICROS_TTY_SERVICE_COPY_OK, .grant_length = 67};
    const struct micros_tty_service_io io = {
        .copy = copy_operation, .context = &fixture, .uart = &uart, .bus = &bus,
    };
    struct micros_ipc_message request = submit_request(MICROS_TTY_MESSAGE_SUBMIT_READ, 1, 7, 3, 8);
    struct micros_tty_service_reply_action action;
    uint64_t notification;

    EXPECT_TRUE(initialize_service(&state));
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    fixture.result = MICROS_TTY_SERVICE_COPY_REJECTED;
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 4, 0, &notification) == MICROS_TTY_SERVICE_OK);
    EXPECT_TRUE(micros_tty_service_complete_read(&state, &io, &notification) == MICROS_TTY_SERVICE_OK
                && notification == MICROS_TTY_EVENT_COMPLETION && state.terminal.ldisc.completed_line_count == 1);
    request = identity_request(MICROS_TTY_MESSAGE_COLLECT, 1);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_GRANT);
    return true;
}

static bool test_flow_and_winsize_changed(void)
{
    struct micros_tty_service_state state;
    struct copy_fixture fixture = {
        .result = MICROS_TTY_SERVICE_COPY_OK, .grant_length = 64, .ticks = UINT64_C(0x123456789abcdef),
    };
    struct micros_tty_uart_state local_uart;
    struct micros_tty_uart_bus local_bus = bus;
    const struct micros_tty_service_io io = {
        .copy = copy_operation, .clock_read = fixture_clock_read, .context = &fixture,
        .uart = &local_uart, .bus = &local_bus,
    };
    struct micros_ipc_message request;
    struct micros_tty_service_reply_action action;
    uint64_t notification = 0;

    EXPECT_TRUE(initialize_service(&state));
    EXPECT_TRUE(micros_tty_uart_initialize(&local_uart, &local_bus, &state.terminal) == MICROS_TTY_UART_OK);

    /* SET_WINSIZE returns transferred_count = 1 when changed and 0 when unchanged. */
    struct micros_winsize_wire ws = {.ws_row = 40, .ws_col = 120, .ws_xpixel = 640, .ws_ypixel = 480};
    request = identity_request(MICROS_TTY_MESSAGE_SET_WINSIZE, UINT64_MAX);
    write_u64_le(request.payload + 32, micros_winsize_pack(&ws));
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && read_u64_le(action.message.payload + 24) == 1
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && read_u64_le(action.message.payload + 24) == 0
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);

    /* FLOW: invalid action -> MALFORMED; TCOOFF stops UART output; TCOON resumes it. */
    request = identity_request(MICROS_TTY_MESSAGE_FLOW, UINT64_MAX);
    write_u32_le(request.payload + 4, MICROS_TERMIOS_TCION + 1);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_MALFORMED);
    write_u32_le(request.payload + 4, MICROS_TERMIOS_TCOOFF);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && state.terminal.ldisc.output_stopped && local_uart.output_stopped
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    write_u32_le(request.payload + 4, MICROS_TERMIOS_TCOON);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && !state.terminal.ldisc.output_stopped && !local_uart.output_stopped
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);

    /* IXON input bytes pause and resume UART output; TCIOFF/TCION emit VSTOP/VSTART. */
    struct micros_termios_wire t = state.terminal.ldisc.termios;
    t.c_iflag |= MICROS_TERMIOS_IXON | MICROS_TERMIOS_IXANY;
    memcpy(fixture.remote, &t, sizeof(t));
    request = submit_request(MICROS_TTY_MESSAGE_SET_TERMIOS, UINT64_MAX, 7, 3, sizeof(t));
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 0x13, 0, &notification) == MICROS_TTY_SERVICE_OK
                && state.terminal.ldisc.output_stopped && local_uart.output_stopped);
    EXPECT_TRUE(micros_tty_service_receive_byte(&state, &io, 'z', 0, &notification) == MICROS_TTY_SERVICE_OK
                && !state.terminal.ldisc.output_stopped && !local_uart.output_stopped
                && state.terminal.ldisc.input_count == 1);
    request = identity_request(MICROS_TTY_MESSAGE_FLOW, UINT64_MAX);
    write_u32_le(request.payload + 4, MICROS_TERMIOS_TCIOFF);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    write_u32_le(request.payload + 4, MICROS_TERMIOS_TCION);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    request = identity_request(MICROS_TTY_MESSAGE_CLOCK, UINT64_MAX);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && read_u64_le(action.message.payload + 24) == UINT64_C(0x123456789abcdef)
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    request = identity_request(MICROS_TTY_MESSAGE_POLL, UINT64_MAX);
    EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                && read_result(&action.message) == MICROS_TTY_RESULT_OK
                && read_u64_le(action.message.payload + 24) == 0
                && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    {
        struct micros_tty_effects fx = {0};

        EXPECT_TRUE(micros_tty_receive_byte(&state.terminal, '\n', &fx) == MICROS_TTY_CORE_OK);
        EXPECT_TRUE(micros_tty_service_handle_call(&state, &request, &io, &action) == MICROS_TTY_SERVICE_OK
                    && read_result(&action.message) == MICROS_TTY_RESULT_OK
                    && read_u64_le(action.message.payload + 24) == 1
                    && micros_tty_service_commit_reply(&state, &action, &notification) == MICROS_TTY_SERVICE_OK);
    }
    return true;
}

struct mock_sifive_uart {
    uint32_t txctrl;
    uint32_t rxctrl;
    uint32_t ie;
    uint8_t rx_fifo[16];
    size_t rx_head;
    size_t rx_tail;
    uint8_t tx_log[32];
    size_t tx_count;
};

static uint32_t mock_sifive_read32(void *ctx, uintptr_t addr)
{
    struct mock_sifive_uart *u = ctx;

    switch (addr & 0xffU) {
    case 0x00:
        return 0U; /* TXDATA not full */
    case 0x04:
        if (u->rx_tail < u->rx_head) {
            return (uint32_t)u->rx_fifo[u->rx_tail++];
        }
        return UINT32_C(0x80000000); /* EMPTY */
    case 0x08:
        return u->txctrl;
    case 0x0c:
        return u->rxctrl;
    case 0x10:
        return u->ie;
    case 0x14: {
        uint32_t ip = 0U;

        if (((u->txctrl >> 16) & 7U) >= 1U) {
            ip |= 1U; /* TXWM: TX FIFO empty (< txcnt=1) */
        }
        if (u->rx_tail < u->rx_head) {
            ip |= 2U; /* RXWM: RX FIFO non-empty (> rxcnt=0) */
        }
        return ip;
    }
    default:
        return 0U;
    }
}

static void mock_sifive_write32(void *ctx, uintptr_t addr, uint32_t val)
{
    struct mock_sifive_uart *u = ctx;

    switch (addr & 0xffU) {
    case 0x00:
        if (u->tx_count < sizeof(u->tx_log)) {
            u->tx_log[u->tx_count++] = (uint8_t)(val & 0xffU);
        }
        break;
    case 0x08:
        u->txctrl = val;
        break;
    case 0x0c:
        u->rxctrl = val;
        break;
    case 0x10:
        u->ie = val;
        break;
    default:
        break;
    }
}

struct mock_dw_apb_uart {
    uint32_t regs[32];
    bool busy_once;
    bool usr_read;
};

static uint32_t mock_dw_read32(void *ctx, uintptr_t addr)
{
    struct mock_dw_apb_uart *d = ctx;
    uint32_t idx = (uint32_t)((addr - 0x2000U) >> 2);

    if (idx == 2U && d->busy_once) {
        d->busy_once = false;
        return 0x07U; /* Synopsys Busy Detect */
    }
    if (idx == 31U) {
        d->usr_read = true;
        return 0U;
    }
    return idx < 32U ? d->regs[idx] : 0U;
}

static void mock_dw_write32(void *ctx, uintptr_t addr, uint32_t val)
{
    struct mock_dw_apb_uart *d = ctx;
    uint32_t idx = (uint32_t)((addr - 0x2000U) >> 2);

    if (idx < 32U) {
        d->regs[idx] = val;
    }
}

static bool test_sifive_and_dw_apb_uart_bus_adapters(void)
{
    struct mock_sifive_uart sf;
    struct micros_tty_hw_mmio_ops sf_mmio = {
        .read32 = mock_sifive_read32,
        .write32 = mock_sifive_write32,
        .context = &sf,
    };
    struct micros_tty_hw_bus hw;
    struct micros_tty_uart_bus hw_bus = {
        .read = micros_tty_hw_bus_read,
        .write = micros_tty_hw_bus_write,
        .context = &hw,
    };
    struct micros_tty_state term;
    struct micros_tty_uart_state ustate;
    struct micros_tty_uart_drain_effects drain;
    struct micros_tty_uart_output_effects out_eff;
    const uint8_t *in_bytes = NULL;
    size_t in_count = 0U;
    uint8_t *out_span = NULL;
    size_t out_cap = 0U;

    memset(&sf, 0, sizeof(sf));
    /* Seed one stale byte that FCR RX-clear during init must flush. */
    sf.rx_fifo[sf.rx_head++] = '!';
    micros_tty_hw_bus_init(&hw, MICROS_UART_KIND_SIFIVE, 0x1000U, 0U, 4U, &sf_mmio);
    EXPECT_TRUE(
        micros_tty_state_initialize(&term) == MICROS_TTY_CORE_OK
        && micros_tty_uart_initialize(&ustate, &hw_bus, &term) == MICROS_TTY_UART_OK
        && sf.rx_tail == sf.rx_head
        && (sf.txctrl & 1U) == 1U
        && (sf.rxctrl & 1U) == 1U
        && sf.ie == 2U /* RXWM enabled, TXWM disabled */
    );

    /* Queue 2 RX bytes, then invoke output_drained() & commit_output() (both read LSR):
     * verify IP.RXWM is checked non-destructively (rx_tail stays 0 until drain() runs!). */
    sf.rx_head = 0;
    sf.rx_tail = 0;
    sf.rx_fifo[sf.rx_head++] = 'o';
    sf.rx_fifo[sf.rx_head++] = 'k';
    {
        bool drained = false;

        EXPECT_TRUE(
            micros_tty_uart_output_drained(&ustate, &hw_bus, &term, &drained)
                == MICROS_TTY_UART_OK
            && drained
            && sf.rx_tail == 0U
        );
    }
    EXPECT_TRUE(
        micros_tty_uart_output_span(&ustate, &out_span, &out_cap) == MICROS_TTY_UART_OK
        && out_cap >= 2U
    );
    out_span[0] = 'H';
    out_span[1] = 'i';
    EXPECT_TRUE(
        micros_tty_uart_commit_output(&ustate, &hw_bus, 0U, 2U, &out_eff) == MICROS_TTY_UART_OK
        && sf.rx_tail == 0U /* LSR read during commit_output must NOT pop RXDATA! */
        && sf.tx_count == 1U
        && sf.tx_log[0] == 'H'
        && sf.ie == 3U /* RXWM | TXWM */
    );
    /* First drain prioritizes RXWM and drains both 'o','k'; second drain sends 'i' & clears TXWM. */
    EXPECT_TRUE(
        micros_tty_uart_drain(&ustate, &hw_bus, &term, &drain) == MICROS_TTY_UART_OK
        && micros_tty_uart_input_span(&ustate, &in_bytes, &in_count) == MICROS_TTY_UART_OK
        && in_count == 2U
        && in_bytes[0] == 'o'
        && in_bytes[1] == 'k'
        && micros_tty_uart_consume_input(&ustate, &hw_bus, 2U) == MICROS_TTY_UART_OK
        && micros_tty_uart_drain(&ustate, &hw_bus, &term, &drain) == MICROS_TTY_UART_OK
        && sf.tx_count == 2U
        && sf.tx_log[1] == 'i'
        && sf.ie == 2U /* TXWM cleared once ring drained */
    );

    /* Verify Synopsys DW-APB 32-bit reg-shift=2, firmware baud preservation, and USR busy clear. */
    {
        struct mock_dw_apb_uart dw;
        struct micros_tty_hw_mmio_ops dw_mmio = {
            .read32 = mock_dw_read32,
            .write32 = mock_dw_write32,
            .context = &dw,
        };

        memset(&dw, 0, sizeof(dw));
        dw.regs[0] = 0x0dU; /* Firmware baud divisor LSB (e.g. 13 for JH7110 24 MHz) */
        dw.regs[2] = 0x01U; /* NO_PENDING after USR clear */
        dw.regs[5] = 0x60U; /* LSR idle */
        dw.busy_once = true;
        micros_tty_hw_bus_init(&hw, MICROS_UART_KIND_DW_APB, 0x2000U, 2U, 4U, &dw_mmio);
        EXPECT_TRUE(
            micros_tty_uart_initialize(&ustate, &hw_bus, &term) == MICROS_TTY_UART_OK
            && dw.usr_read
            && dw.regs[0] == 0x0dU /* DLAB write swallowed; firmware baud untouched! */
            && dw.regs[1] == 0x05U /* IER at reg-shift=2 (offset 0x04) */
            && dw.regs[3] == 0x03U /* LCR 8N1 at offset 0x0c */
        );

        /* ADR-0263: strided/32-bit physical SoC NS16550A also preserves firmware baud divisor */
        memset(&dw, 0, sizeof(dw));
        dw.regs[0] = 0x51U; /* Firmware baud divisor LSB (e.g. PolarFire 150 MHz -> 81) */
        dw.regs[2] = 0x01U; /* NO_PENDING */
        dw.regs[5] = 0x60U; /* LSR idle */
        micros_tty_hw_bus_init(&hw, MICROS_UART_KIND_NS16550A, 0x2000U, 2U, 4U, &dw_mmio);
        EXPECT_TRUE(
            micros_tty_uart_initialize(&ustate, &hw_bus, &term) == MICROS_TTY_UART_OK
            && !dw.usr_read
            && dw.regs[0] == 0x51U /* DLAB write swallowed; firmware baud untouched! */
            && dw.regs[1] == 0x05U
            && dw.regs[3] == 0x03U
        );
    }
    return true;
}

int main(void)
{
    return (
        test_read_completion_and_collection()
        && test_cancel_and_grant_failure()
        && test_write_completion_and_overlap()
        && test_caller_phase_and_request_order()
        && test_immediate_read_and_reply_owned_collection()
        && test_revoked_retained_read_preserves_input()
        && test_rejected_and_reused_submit_ids()
        && test_read_submission_validates_full_grant_range()
        && test_pending_write_cancel_and_reuse()
        && test_pending_write_refill_or_rejection()
        && test_initial_copy_rejection_before_and_after_prefix()
        && test_input_transfers_at_full_boundary()
        && test_console_nonblocking_read_and_raw_output()
        && test_pending_read_adopts_timed_mode()
        && test_timed_poll_deadline()
        && test_rejected_eof_read_keeps_delimiter()
        && test_flow_and_winsize_changed()
        && test_sifive_and_dw_apb_uart_bus_adapters()
        && micros_tty_output_drain_test_run()
    ) ? 0 : 1;
}
