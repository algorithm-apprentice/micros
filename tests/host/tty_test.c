#include "servers/tty/tty_core.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

bool tty_handoff_test_run(void);
bool micros_plic_test_run(void);
bool tty_control_test_run(void);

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

static uint32_t read_u32_le(const uint8_t *bytes)
{
    return (
        (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24
    );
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
    struct micros_ipc_message message;

    memset(&message, 0, sizeof(message));
    message.source = UINT32_C(0x00001005);
    message.type = type;
    message.reply_token = UINT64_C(0x55);
    write_u32_le(&message.payload[0], TTY_PROTOCOL_VERSION);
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
    struct micros_ipc_message message;

    memset(&message, 0, sizeof(message));
    message.source = UINT32_C(0x00001005);
    message.type = type;
    message.reply_token = UINT64_C(0x66);
    write_u32_le(&message.payload[0], TTY_PROTOCOL_VERSION);
    write_u64_le(&message.payload[8], request_id);
    return message;
}

static bool test_protocol_contract(void)
{
    struct micros_ipc_message message = submit_request(
        TTY_MESSAGE_SUBMIT_READ,
        UINT64_C(7),
        UINT32_C(0x1234),
        UINT64_C(9),
        UINT64_C(17)
    );
    struct micros_tty_request request;
    struct micros_tty_request sentinel;

    EXPECT_TRUE(
        TTY_PROTOCOL_VERSION == 1
        && TTY_INPUT_CAPACITY == 256
        && TTY_TRANSFER_MAX == 4096
        && TTY_WRITE_CAPACITY == 4096
        && MICROS_TTY_UART_VIRTUAL_BASE
            == UINT64_C(0x000000007fffe000)
        && MICROS_TTY_UART_PHYSICAL_BASE
            == UINT64_C(0x0000000010000000)
        && MICROS_TTY_UART_MAPPED_LENGTH == UINT64_C(0x1000)
        && MICROS_TTY_UART_IRQ_SOURCE == 10
    );
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_OK
        && request.type == TTY_MESSAGE_SUBMIT_READ
        && request.source == message.source
        && request.reply_token == message.reply_token
        && request.request_id == 7
        && request.grant == UINT32_C(0x1234)
        && request.grant_offset == 9
        && request.count == 17
    );

    message = submit_request(
        TTY_MESSAGE_SUBMIT_WRITE,
        UINT64_C(8),
        UINT32_C(0x4321),
        UINT64_C(11),
        UINT64_C(19)
    );
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_OK
        && request.type == TTY_MESSAGE_SUBMIT_WRITE
        && request.request_id == 8
        && request.grant == UINT32_C(0x4321)
        && request.grant_offset == 11
        && request.count == 19
    );

    message = identity_request(TTY_MESSAGE_CANCEL, 9);
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_OK
        && request.type == TTY_MESSAGE_CANCEL
        && request.request_id == 9
        && request.grant_offset == 0
        && request.count == 0
    );
    message = identity_request(TTY_MESSAGE_COLLECT, 10);
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_OK
        && request.type == TTY_MESSAGE_COLLECT
        && request.request_id == 10
    );

    memset(&sentinel, 0xa5, sizeof(sentinel));
    request = sentinel;
    message.type = UINT32_C(0x000200ff);
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_BAD_TYPE
        && memcmp(&request, &sentinel, sizeof(request)) == 0
    );
    message = identity_request(TTY_MESSAGE_CANCEL, 10);
    write_u32_le(&message.payload[0], 2);
    request = sentinel;
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_BAD_VERSION
        && memcmp(&request, &sentinel, sizeof(request)) == 0
    );
    message = submit_request(
        TTY_MESSAGE_SUBMIT_READ,
        10,
        3,
        0,
        1
    );
    message.payload[20] = 1;
    request = sentinel;
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_MALFORMED
        && memcmp(&request, &sentinel, sizeof(request)) == 0
    );
    message = identity_request(TTY_MESSAGE_COLLECT, 10);
    message.payload[47] = 1;
    request = sentinel;
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_MALFORMED
        && memcmp(&request, &sentinel, sizeof(request)) == 0
    );
    message = identity_request(TTY_MESSAGE_CANCEL, 10);
    message.reply_token = 0;
    request = sentinel;
    EXPECT_TRUE(
        tty_decode_request(&message, &request)
            == TTY_PROTOCOL_INVARIANT
        && memcmp(&request, &sentinel, sizeof(request)) == 0
    );
    return true;
}

static bool test_result_contract(void)
{
    struct micros_ipc_message result;
    struct micros_ipc_message sentinel;

    memset(&sentinel, 0xa5, sizeof(sentinel));
    result = sentinel;
    EXPECT_TRUE(
        tty_build_result(
            TTY_MESSAGE_COLLECT,
            TTY_RESULT_OK,
            UINT64_C(0x0102030405060708),
            UINT64_C(37),
            &result
        ) == TTY_CORE_OK
        && result.source == 0
        && result.type == TTY_MESSAGE_RESULT
        && result.reply_token == 0
        && read_u32_le(&result.payload[0])
            == TTY_PROTOCOL_VERSION
        && read_u32_le(&result.payload[4])
            == TTY_MESSAGE_COLLECT
        && (int32_t)read_u32_le(&result.payload[8])
            == TTY_RESULT_OK
        && read_u32_le(&result.payload[12]) == 0
        && read_u64_le(&result.payload[16])
            == UINT64_C(0x0102030405060708)
        && read_u64_le(&result.payload[24]) == 37
        && read_u64_le(&result.payload[32]) == 0
        && read_u64_le(&result.payload[40]) == 0
    );
    result = sentinel;
    EXPECT_TRUE(
        tty_build_result(
            TTY_MESSAGE_SUBMIT_WRITE,
            TTY_RESULT_BUSY,
            41,
            1,
            &result
        ) == TTY_CORE_ERROR_ARGUMENT
        && memcmp(&result, &sentinel, sizeof(result)) == 0
    );
    result = sentinel;
    EXPECT_TRUE(
        tty_build_result(
            TTY_MESSAGE_SUBMIT_WRITE,
            (enum micros_tty_result)-12,
            41,
            0,
            &result
        ) == TTY_CORE_ERROR_ARGUMENT
        && memcmp(&result, &sentinel, sizeof(result)) == 0
    );
    return true;
}

static bool receive_expected_echo(
    struct micros_tty_state *state,
    uint8_t byte,
    const char *expected,
    size_t expected_count
)
{
    struct tty_effects effects;

    EXPECT_TRUE(
        tty_receive_byte(state, byte, &effects) == TTY_CORE_OK
        && effects.echo_count == expected_count
        && (expected_count == 0 || memcmp(effects.echo, expected, expected_count) == 0)
    );
    return true;
}

static bool test_canonical_input_and_staged_read(void)
{
    struct micros_tty_state state;
    uint64_t staged = UINT64_MAX;

    EXPECT_TRUE(
        tty_state_initialize(&state) == TTY_CORE_OK
        && tty_state_validate(&state) == TTY_CORE_OK
        && !tty_read_is_ready(&state, 1, false)
    );

    EXPECT_TRUE(
        receive_expected_echo(&state, 'a', "a", 1)
        && receive_expected_echo(&state, 'b', "b", 1)
        && receive_expected_echo(&state, 0x7f, "\b \b", 3)
        && receive_expected_echo(&state, 'c', "c", 1)
        && receive_expected_echo(&state, '\r', "\n", 1)
        && receive_expected_echo(&state, 0x01, NULL, 0)
        && tty_read_is_ready(&state, 1, false)
        && state.ldisc.input_count == 3
        && state.ldisc.completed_line_count == 1
        && state.ldisc.current_line_length == 0
    );

    EXPECT_TRUE(
        tty_read_stage(&state, 2, false, &staged)
            == TTY_CORE_OK
        && staged == 2
        && state.read_staging_length == 2
        && state.read_staging[0] == 'a'
        && state.read_staging[1] == 'c'
        && state.ldisc.input_count == 3
        && tty_read_commit(&state) == TTY_CORE_OK
        && state.ldisc.input_count == 1
        && state.ldisc.completed_line_count == 1
    );
    staged = UINT64_MAX;
    EXPECT_TRUE(
        tty_read_stage(&state, TTY_TRANSFER_MAX, false, &staged)
            == TTY_CORE_OK
        && staged == 1
        && state.read_staging[0] == '\n'
        && tty_read_commit(&state) == TTY_CORE_OK
        && state.ldisc.input_count == 0
        && state.ldisc.completed_line_count == 0
        && !tty_read_is_ready(&state, 1, false)
        && tty_state_validate(&state) == TTY_CORE_OK
    );
    {
        struct tty_effects effects;

        EXPECT_TRUE(
            tty_receive_byte(&state, 'x', &effects) == TTY_CORE_OK
            && state.ldisc.current_line_length == 1
            && tty_receive_byte(&state, 0x03, &effects) == TTY_CORE_OK
            && effects.echo_count == 3 && effects.echo[0] == '^' && effects.echo[1] == 'C'
            && effects.echo[2] == '\n' && effects.signal_event == TTY_EVENT_SIGINT
            && state.ldisc.current_line_length == 0 && state.ldisc.input_count == 0
            && tty_receive_byte(&state, 'y', &effects) == TTY_CORE_OK
            && tty_receive_byte(&state, 0x1c, &effects) == TTY_CORE_OK
            && effects.echo_count == 3 && effects.echo[0] == '^' && effects.echo[1] == '\\'
            && effects.echo[2] == '\n' && effects.signal_event == TTY_EVENT_SIGQUIT
            && state.ldisc.current_line_length == 0
            && tty_receive_byte(&state, 0x1a, &effects) == TTY_CORE_OK
            && effects.echo_count == 3 && effects.echo[0] == '^' && effects.echo[1] == 'Z'
            && effects.echo[2] == '\n' && effects.signal_event == TTY_EVENT_SIGTSTP
            && tty_state_validate(&state) == TTY_CORE_OK
        );
    }
    return true;
}

static bool test_read_discard_preserves_input(void)
{
    struct micros_tty_state state;
    struct tty_effects effects;
    uint64_t staged = 0;

    EXPECT_TRUE(
        tty_state_initialize(&state) == TTY_CORE_OK
        && tty_receive_byte(&state, 'o', &effects)
            == TTY_CORE_OK
        && tty_receive_byte(&state, 'k', &effects)
            == TTY_CORE_OK
        && tty_receive_byte(&state, '\n', &effects)
            == TTY_CORE_OK
        && tty_read_stage(&state, 8, false, &staged)
            == TTY_CORE_OK
        && staged == 3
        && tty_read_discard(&state) == TTY_CORE_OK
        && state.ldisc.input_count == 3
        && state.ldisc.completed_line_count == 1
        && state.read_staging_length == 0
        && tty_read_stage(&state, 8, false, &staged)
            == TTY_CORE_OK
        && staged == 3
        && memcmp(state.read_staging, "ok\n", 3) == 0
    );
    return true;
}

static bool test_full_canonical_input_bounds(void)
{
    struct micros_tty_state state;
    struct tty_effects effects;
    uint64_t staged = 0;
    size_t index;

    EXPECT_TRUE(
        tty_state_initialize(&state) == TTY_CORE_OK
    );
    for (index = 0; index < TTY_INPUT_CAPACITY; ++index) {
        EXPECT_TRUE(
            tty_receive_byte(&state, 'x', &effects)
                == TTY_CORE_OK
        );
    }
    EXPECT_TRUE(
        state.ldisc.input_count == TTY_INPUT_CAPACITY
        && state.ldisc.current_line_length == TTY_INPUT_CAPACITY
        && tty_receive_byte(&state, 'y', &effects)
            == TTY_CORE_OK
        && state.ldisc.input_count == TTY_INPUT_CAPACITY
        && state.input_drop_count == 1
        && effects.echo_count == 0
        && tty_receive_byte(&state, '\n', &effects)
            == TTY_CORE_OK
        && state.ldisc.input_count == TTY_INPUT_CAPACITY
        && state.ldisc.completed_line_count == 0
        && state.input_drop_count == 2
        && tty_read_stage(&state, 1, false, &staged) == TTY_CORE_ERROR_NOT_READY
        && tty_receive_byte(&state, '\b', &effects) == TTY_CORE_OK
        && effects.echo_count == 3 && state.ldisc.input_count == TTY_INPUT_CAPACITY - 1
        && tty_receive_byte(&state, '\n', &effects)
            == TTY_CORE_OK
        && state.input_drop_count == 2
        && state.ldisc.completed_line_count == 1
        && tty_read_stage(
            &state,
            TTY_TRANSFER_MAX,
            false, &staged
        ) == TTY_CORE_OK
        && staged == TTY_INPUT_CAPACITY
        && state.read_staging[TTY_INPUT_CAPACITY - 1]
            == '\n'
        && tty_state_validate(&state) == TTY_CORE_OK
    );
    return true;
}

static bool test_echo_loss_preserves_accepted_input(void)
{
    struct micros_tty_state state;
    struct tty_effects effects;

    EXPECT_TRUE(
        tty_state_initialize(&state) == TTY_CORE_OK
        && tty_receive_byte(&state, 'x', &effects)
            == TTY_CORE_OK
        && tty_record_echo_drop(&state, 1) == TTY_CORE_OK
        && state.echo_drop_count == 1 && state.ldisc.input_count == 1
        && state.ldisc.input[state.ldisc.input_head].byte == 'x'
        && effects.echo_count == 1 && effects.echo[0] == 'x'
        && tty_state_validate(&state) == TTY_CORE_OK
    );
    return true;
}

static bool test_failure_preservation_and_invariants(void)
{
    struct micros_tty_state state;
    struct micros_tty_state snapshot;
    struct tty_effects effects;
    struct tty_effects effects_sentinel;
    uint64_t staged = UINT64_MAX;
    uint64_t staged_sentinel = staged;

    EXPECT_TRUE(
        tty_state_initialize(&state) == TTY_CORE_OK
    );
    state.receive_error_count = UINT64_MAX;
    EXPECT_TRUE(
        tty_record_receive_error(&state)
            == TTY_CORE_OK
        && state.receive_error_count == UINT64_MAX
    );
    snapshot = state;
    memset(&effects_sentinel, 0xa5, sizeof(effects_sentinel));
    effects = effects_sentinel;
    EXPECT_TRUE(
        tty_read_stage(&state, 0, false, &staged)
            == TTY_CORE_ERROR_ARGUMENT
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && staged == staged_sentinel
        && tty_receive_byte(NULL, 'x', &effects) == TTY_CORE_ERROR_ARGUMENT
        && memcmp(
            &effects,
            &effects_sentinel,
            sizeof(effects)
        ) == 0
        && tty_read_stage(&state, 1, false, &staged)
            == TTY_CORE_ERROR_NOT_READY
        && staged == staged_sentinel
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    state.ldisc.input_count = TTY_INPUT_CAPACITY + 1;
    EXPECT_TRUE(
        tty_state_validate(&state)
            == TTY_CORE_ERROR_INVARIANT
    );
    return true;
}

static bool test_selected_read_prefix(void)
{
    struct micros_tty_state state;
    struct micros_tty_state snapshot;
    struct tty_effects effects;
    uint64_t staged = UINT64_MAX;
    size_t index;

    EXPECT_TRUE(tty_state_initialize(&state) == TTY_CORE_OK);
    state.ldisc.input_head = TTY_INPUT_CAPACITY - 2;
    for (index = 0; index < 5; ++index) {
        EXPECT_TRUE(tty_receive_byte(&state, 'a', &effects) == TTY_CORE_OK);
    }
    EXPECT_TRUE(tty_receive_byte(&state, '\n', &effects) == TTY_CORE_OK);
    state.ldisc.input[2].flags = UINT8_C(0x80);
    EXPECT_TRUE(tty_state_validate(&state) == TTY_CORE_ERROR_INVARIANT);
    snapshot = state;
    EXPECT_TRUE(
        tty_read_stage(&state, 6, false, &staged) == TTY_CORE_ERROR_INVARIANT
        && staged == UINT64_MAX
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    EXPECT_TRUE(
        tty_read_stage(&state, 2, false, &staged) == TTY_CORE_OK
        && staged == 2
        && memcmp(state.read_staging, "aa", 2) == 0
        && tty_read_discard(&state) == TTY_CORE_OK
        && state.ldisc.input_count == 6
        && memcmp(state.read_staging, "aa", 2) == 0
        && tty_read_stage(&state, 2, false, &staged) == TTY_CORE_OK
        && tty_read_commit(&state) == TTY_CORE_OK
        && state.ldisc.input_head == 0
        && state.ldisc.input_count == 4
        && state.ldisc.completed_line_count == 1
        && state.ldisc.input[2].flags == UINT8_C(0x80)
        && tty_state_validate(&state) == TTY_CORE_ERROR_INVARIANT
    );
    return true;
}

static bool test_staged_prefix_preflight(void)
{
    struct micros_tty_state valid;
    struct micros_tty_state state;
    struct micros_tty_state snapshot;
    struct tty_effects effects;
    uint64_t staged = 0;
    size_t fault;

    EXPECT_TRUE(
        tty_state_initialize(&valid) == TTY_CORE_OK
        && tty_receive_byte(&valid, 'a', &effects) == TTY_CORE_OK
        && tty_receive_byte(&valid, 'b', &effects) == TTY_CORE_OK
        && tty_receive_byte(&valid, '\n', &effects) == TTY_CORE_OK
        && tty_read_stage(&valid, 3, false, &staged) == TTY_CORE_OK
        && staged == 3
    );
    for (fault = 0; fault < 5; ++fault) {
        state = valid;
        switch (fault) {
        case 0:
            state.read_staging[2] ^= 1;
            break;
        case 1:
            state.ldisc.input[2].flags = UINT8_C(0x80);
            break;
        case 2:
            state.ldisc.input[0].flags = TTY_INPUT_END_OF_LINE;
            break;
        case 3:
            state.ldisc.completed_line_count = 2;
            break;
        default:
            state.ldisc.current_line_length = 1;
            break;
        }
        snapshot = state;
        EXPECT_TRUE(
            tty_read_commit(&state) == TTY_CORE_ERROR_INVARIANT
            && memcmp(&state, &snapshot, sizeof(state)) == 0
            && tty_read_discard(&state) == TTY_CORE_ERROR_INVARIANT
            && memcmp(&state, &snapshot, sizeof(state)) == 0
        );
    }
    state = valid;
    state.read_staging_length = 0;
    state.ldisc.input[2].flags = 0;
    snapshot = state;
    staged = UINT64_MAX;
    EXPECT_TRUE(
        tty_read_stage(&state, 3, false, &staged) == TTY_CORE_ERROR_INVARIANT
        && staged == UINT64_MAX
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    return true;
}

static bool test_erase_consumed_tail_preflight(void)
{
    struct micros_tty_state state;
    struct micros_tty_state snapshot;
    struct tty_effects effects;
    struct tty_effects unchanged = {.echo_count = 3, .echo = {1, 2, 3}};
    size_t fault;

    EXPECT_TRUE(
        tty_state_initialize(&state) == TTY_CORE_OK
        && tty_receive_byte(&state, '\n', &effects) == TTY_CORE_OK
        && tty_receive_byte(&state, 'x', &effects) == TTY_CORE_OK
    );
    for (fault = 0; fault < 3; ++fault) {
        state.ldisc.input[1].flags = fault == 0 ? TTY_INPUT_END_OF_LINE : UINT8_C(0x80);
        if (fault == 2) {
            state.ldisc.current_line_length = state.ldisc.input_count + 1;
        }
        snapshot = state;
        effects = unchanged;
        EXPECT_TRUE(
            tty_receive_byte(&state, '\b', &effects) == TTY_CORE_ERROR_INVARIANT
            && memcmp(&state, &snapshot, sizeof(state)) == 0
            && memcmp(&effects, &unchanged, sizeof(effects)) == 0
        );
    }
    return true;
}

static bool test_receive_status_saturates_independently(void)
{
    struct micros_tty_state state;
    struct micros_tty_state snapshot;

    EXPECT_TRUE(tty_state_initialize(&state) == TTY_CORE_OK);
    state.receive_error_count = UINT64_MAX - 2;
    state.input_drop_count = UINT64_MAX - 1;
    state.echo_drop_count = UINT64_MAX - 1;
    EXPECT_TRUE(
        tty_record_receive_status(&state, 1, 0) == TTY_CORE_OK
        && state.receive_error_count == UINT64_MAX - 1
        && state.input_drop_count == UINT64_MAX - 1
        && tty_record_receive_status(&state, 9, 2) == TTY_CORE_OK
        && state.receive_error_count == UINT64_MAX && state.input_drop_count == UINT64_MAX
        && tty_record_echo_drop(&state, 2) == TTY_CORE_OK
        && state.echo_drop_count == UINT64_MAX
    );
    state.ldisc.current_line_length = 1;
    snapshot = state;
    EXPECT_TRUE(
        tty_record_receive_status(&state, 1, 1) == TTY_CORE_ERROR_INVARIANT
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && tty_record_echo_drop(&state, 1) == TTY_CORE_ERROR_INVARIANT
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    return true;
}

int main(void)
{
    if (
        !micros_plic_test_run()
        || !tty_handoff_test_run()
        || !tty_control_test_run()
        || !test_protocol_contract()
        || !test_result_contract()
        || !test_canonical_input_and_staged_read()
        || !test_read_discard_preserves_input()
        || !test_full_canonical_input_bounds()
        || !test_echo_loss_preserves_accepted_input()
        || !test_failure_preservation_and_invariants()
        || !test_selected_read_prefix()
        || !test_staged_prefix_preflight()
        || !test_erase_consumed_tail_preflight()
        || !test_receive_status_saturates_independently()
    ) {
        return 1;
    }
    return 0;
}
