#include "servers/tty/tty_core.h"

#include "lib/runtime/memory.h"
#include "lib/tty/tty_ldisc.h"

#include <stddef.h>

#define TTY_INITIALIZATION_MAGIC \
    UINT64_C(0x4d4943524f535454)

static void zero_bytes(void *value, size_t size)
{
    micros_runtime_memset(value, 0, size);
}

static bool bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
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

static bool request_type_is_known(uint32_t type)
{
    return (
        type == TTY_MESSAGE_SUBMIT_READ
        || type == TTY_MESSAGE_SUBMIT_WRITE
        || type == TTY_MESSAGE_CANCEL
        || type == TTY_MESSAGE_COLLECT
        || type == TTY_MESSAGE_GET_TERMIOS
        || type == TTY_MESSAGE_SET_TERMIOS
        || type == TTY_MESSAGE_FLUSH
        || type == TTY_MESSAGE_GET_WINSIZE
        || type == TTY_MESSAGE_SET_WINSIZE
        || type == TTY_MESSAGE_DRAIN
        || type == TTY_MESSAGE_FLOW
        || type == TTY_MESSAGE_CLOCK
        || type == TTY_MESSAGE_POLL
    );
}

static bool result_is_defined(enum micros_tty_result result)
{
    return (
        result >= TTY_RESULT_TIMED_WAIT
        && result <= TTY_RESULT_OK
    );
}

static void saturating_add(uint64_t *value, uint64_t increment)
{
    if (UINT64_MAX - *value < increment) {
        *value = UINT64_MAX;
    } else {
        *value += increment;
    }
}

_Static_assert((int)TTY_INPUT_CAPACITY == (int)TTY_LDISC_INPUT_CAPACITY,
               "console uses the shared input capacity");

bool tty_read_is_ready(
    const struct micros_tty_state *state,
    uint64_t requested_count,
    bool nonblocking
)
{
    if (state == NULL) {
        return false;
    }
    if (nonblocking && (state->ldisc.termios.c_lflag & TERMIOS_ICANON) == 0) {
        return state->ldisc.input_count != 0
            || (state->ldisc.termios.c_cc[TERMIOS_VMIN] == 0
                && state->ldisc.termios.c_cc[TERMIOS_VTIME] == 0);
    }
    return tty_ldisc_read_ready(&state->ldisc, requested_count, NULL, NULL, NULL);
}

enum tty_protocol_status tty_decode_request(
    const struct micros_ipc_message *message,
    struct micros_tty_request *request
)
{
    struct micros_tty_request decoded;
    uint32_t version;
    uint32_t flags;
    bool has_grant;
    bool has_count_only;
    bool allow_flags;
    bool timed_poll;

    if (message == NULL || request == NULL) {
        return TTY_PROTOCOL_INVARIANT;
    }
    if (!request_type_is_known(message->type)) {
        return TTY_PROTOCOL_BAD_TYPE;
    }

    version = read_u32_le(&message->payload[0]);
    if (version != TTY_PROTOCOL_VERSION) {
        return TTY_PROTOCOL_BAD_VERSION;
    }
    flags = read_u32_le(&message->payload[4]);
    timed_poll = message->type == TTY_MESSAGE_SUBMIT_READ && (flags & TTY_READ_FLAG_DEADLINE) != 0;
    has_grant = (
        message->type == TTY_MESSAGE_SUBMIT_READ
        || message->type == TTY_MESSAGE_SUBMIT_WRITE
        || message->type == TTY_MESSAGE_GET_TERMIOS
        || message->type == TTY_MESSAGE_SET_TERMIOS
    );
    has_count_only = (message->type == TTY_MESSAGE_SET_WINSIZE);
    allow_flags = (
        message->type == TTY_MESSAGE_SET_TERMIOS
        || message->type == TTY_MESSAGE_FLUSH
        || message->type == TTY_MESSAGE_FLOW
    );
    if (
        (!allow_flags && (flags & ~(message->type == TTY_MESSAGE_SUBMIT_READ
                                   ? (TTY_READ_FLAG_NONBLOCK | TTY_READ_FLAG_DEADLINE) : 0U)) != 0)
        || (timed_poll && ((flags & TTY_READ_FLAG_NONBLOCK) == 0 || read_u64_le(message->payload + 40) == 0))
        || (
            has_grant
            && (
                !bytes_are_zero(&message->payload[timed_poll ? 21 : 20], timed_poll ? 3 : 4)
                || (!timed_poll && !bytes_are_zero(&message->payload[40], 8))
            )
        )
        || (
            has_count_only
            && (
                !bytes_are_zero(&message->payload[16], 16)
                || !bytes_are_zero(&message->payload[40], 8)
            )
        )
        || (
            !has_grant && !has_count_only
            && !bytes_are_zero(&message->payload[16], 32)
        )
    ) {
        return TTY_PROTOCOL_MALFORMED;
    }
    if (message->reply_token == 0) {
        return TTY_PROTOCOL_INVARIANT;
    }

    zero_bytes(&decoded, sizeof(decoded));
    decoded.type = message->type;
    decoded.flags = flags;
    decoded.source = message->source;
    decoded.reply_token = message->reply_token;
    decoded.request_id = read_u64_le(&message->payload[8]);
    if (timed_poll) {
        decoded.deadline = read_u64_le(message->payload + 40);
        decoded.interval = message->payload[20];
    }
    if (has_grant) {
        decoded.grant = read_u32_le(&message->payload[16]);
        decoded.grant_offset = read_u64_le(&message->payload[24]);
        decoded.count = read_u64_le(&message->payload[32]);
    } else if (has_count_only) {
        decoded.count = read_u64_le(&message->payload[32]);
    }
    (void)micros_runtime_memcpy(request, &decoded, sizeof(*request));
    return TTY_PROTOCOL_OK;
}

enum tty_core_error tty_build_result(
    uint32_t request_type,
    enum micros_tty_result result,
    uint64_t request_id,
    uint64_t transferred_count,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;
    bool full_u64_payload = (request_type == TTY_MESSAGE_GET_WINSIZE
                             || request_type == TTY_MESSAGE_CLOCK);

    if (
        message == NULL
        || (request_type & MICROS_IPC_TYPE_KERNEL_MASK) != 0
        || !result_is_defined(result)
        || (!full_u64_payload && transferred_count > TTY_TRANSFER_MAX)
        || (
            result != TTY_RESULT_OK
            && transferred_count != 0
        )
    ) {
        return TTY_CORE_ERROR_ARGUMENT;
    }
    if (
        result == TTY_RESULT_OK
        && (
            !request_type_is_known(request_type)
            || request_id == 0
            || (
                request_type == TTY_MESSAGE_COLLECT
                || request_type == TTY_MESSAGE_GET_TERMIOS
                || request_type == TTY_MESSAGE_GET_WINSIZE
                || request_type == TTY_MESSAGE_CLOCK
                    ? false
                    : (request_type == TTY_MESSAGE_SET_WINSIZE
                           || request_type == TTY_MESSAGE_POLL
                           ? (transferred_count > 1)
                           : (transferred_count != 0))
            )
        )
    ) {
        return TTY_CORE_ERROR_ARGUMENT;
    }

    zero_bytes(&built, sizeof(built));
    built.type = TTY_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], TTY_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], request_type);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    write_u64_le(&built.payload[16], request_id);
    write_u64_le(&built.payload[24], transferred_count);
    (void)micros_runtime_memcpy(message, &built, sizeof(*message));
    return TTY_CORE_OK;
}

void tty_result_set_read_timing(struct micros_ipc_message *message, uint32_t timing, uint64_t deadline)
{
    write_u32_le(message->payload + 32, timing);
    write_u64_le(message->payload + 40, deadline);
}

enum tty_core_error tty_state_initialize(
    struct micros_tty_state *state
)
{
    if (state == NULL) {
        return TTY_CORE_ERROR_ARGUMENT;
    }
    zero_bytes(state, sizeof(*state));
    state->initialization_magic = TTY_INITIALIZATION_MAGIC;
    tty_ldisc_init(&state->ldisc);
    return TTY_CORE_OK;
}

static bool staged_prefix_is_valid(const struct micros_tty_state *state);

enum tty_core_error tty_state_validate_metadata(
    const struct micros_tty_state *state
)
{
    if (state == NULL) {
        return TTY_CORE_ERROR_ARGUMENT;
    }
    if (state->initialization_magic != TTY_INITIALIZATION_MAGIC
        || !tty_ldisc_validate_metadata(&state->ldisc)) {
        return TTY_CORE_ERROR_INVARIANT;
    }
    size_t consumed = (size_t)state->read_staging_length + (state->read_staging_eof ? 1U : 0U);
    bool canonical = (state->ldisc.termios.c_lflag & TERMIOS_ICANON) != 0;

    if (consumed > state->ldisc.input_count
        || (canonical && consumed > state->ldisc.input_count - state->ldisc.current_line_length)
        || (!canonical && state->read_staging_eof)) {
        return TTY_CORE_ERROR_INVARIANT;
    }
    return TTY_CORE_OK;
}

enum tty_core_error tty_state_validate(const struct micros_tty_state *state)
{
    enum tty_core_error error = tty_state_validate_metadata(state);

    if (error != TTY_CORE_OK) {
        return error;
    }
    if (!tty_ldisc_validate(&state->ldisc)
        || ((state->read_staging_length != 0 || state->read_staging_eof) && !staged_prefix_is_valid(state))) {
        return TTY_CORE_ERROR_INVARIANT;
    }
    return TTY_CORE_OK;
}

enum tty_core_error tty_receive_byte(
    struct micros_tty_state *state,
    uint8_t byte,
    struct tty_effects *effects
)
{
    struct tty_ldisc_effects input;
    enum tty_core_error error = tty_state_validate_metadata(state);

    if (effects == NULL) {
        return TTY_CORE_ERROR_ARGUMENT;
    }
    if (error != TTY_CORE_OK) {
        return error;
    }
    if (!tty_ldisc_input_byte(&state->ldisc, byte, &input)) {
        return TTY_CORE_ERROR_INVARIANT;
    }
    if (input.input_dropped) {
        saturating_add(&state->input_drop_count, 1);
    }
    *effects = (struct tty_effects){
        .echo_count = input.echo_count, .echo = {input.echo[0], input.echo[1], input.echo[2]},
        .signal_event = input.signal_event, .output_flow_changed = input.output_flow_changed,
    };
    return TTY_CORE_OK;
}

enum tty_core_error tty_record_receive_error(
    struct micros_tty_state *state
)
{
    return tty_record_receive_status(state, 1, 0);
}

enum tty_core_error tty_record_receive_status(
    struct micros_tty_state *state,
    uint64_t errors,
    uint64_t drops
)
{
    enum tty_core_error error;

    if (state == NULL) {
        return TTY_CORE_ERROR_ARGUMENT;
    }
    error = tty_state_validate_metadata(state);
    if (error != TTY_CORE_OK) {
        return error;
    }
    saturating_add(&state->receive_error_count, errors);
    saturating_add(&state->input_drop_count, drops);
    return TTY_CORE_OK;
}

enum tty_core_error tty_record_echo_drop(
    struct micros_tty_state *state,
    uint64_t count
)
{
    enum tty_core_error error = tty_state_validate_metadata(state);

    if (error != TTY_CORE_OK) {
        return error;
    }
    saturating_add(&state->echo_drop_count, count);
    return TTY_CORE_OK;
}

enum tty_core_error tty_read_stage(
    struct micros_tty_state *state,
    uint64_t requested_count,
    bool nonblocking,
    uint64_t *staged_count
)
{
    size_t bytes;
    size_t entries;
    enum tty_core_error error = tty_state_validate_metadata(state);

    if (requested_count == 0 || requested_count > TTY_TRANSFER_MAX || staged_count == NULL) {
        return TTY_CORE_ERROR_ARGUMENT;
    }
    if (error != TTY_CORE_OK) {
        return error;
    }
    if (state->read_staging_length != 0 || state->read_staging_eof) {
        return TTY_CORE_ERROR_STATE;
    }
    if (!tty_read_is_ready(state, requested_count, nonblocking)) {
        return TTY_CORE_ERROR_NOT_READY;
    }
    if (!tty_ldisc_read_stage(&state->ldisc, state->read_staging, requested_count, &bytes, &entries)) {
        return TTY_CORE_ERROR_INVARIANT;
    }
    state->read_staging_length = (uint16_t)bytes;
    state->read_staging_eof = entries > bytes;
    *staged_count = bytes;
    return TTY_CORE_OK;
}

static bool staged_prefix_is_valid(const struct micros_tty_state *state)
{
    const struct micros_tty_ldisc *ld = &state->ldisc;
    size_t bytes = state->read_staging_length;
    size_t entries = bytes + (state->read_staging_eof ? 1U : 0U);
    bool delimiter = false;

    for (size_t i = 0; i < entries; ++i) {
        const struct tty_ldisc_entry *entry =
            &ld->input[(ld->input_head + i) % TTY_LDISC_INPUT_CAPACITY];

        if (i == bytes) {
            if (entry->flags != TTY_LDISC_FLAG_EOF || entry->byte != 0) {
                return false;
            }
        } else if ((entry->flags != 0
                    && (entry->flags != TTY_LDISC_FLAG_EOL || i + 1U != entries
                        || (ld->termios.c_lflag & TERMIOS_ICANON) == 0))
                   || entry->byte != state->read_staging[i]) {
            return false;
        }
        delimiter = entry->flags != 0;
    }
    if ((ld->termios.c_lflag & TERMIOS_ICANON) == 0) {
        return true;
    }
    size_t remaining = ld->input_count - entries - ld->current_line_length;
    size_t completed = ld->completed_line_count - (delimiter ? 1U : 0U);

    return completed <= remaining && (completed != 0 || remaining == 0);
}

static enum tty_core_error finish_read(struct micros_tty_state *state, bool consume)
{
    enum tty_core_error error = tty_state_validate_metadata(state);

    if (error != TTY_CORE_OK) {
        return error;
    }
    if (state->read_staging_length == 0 && !state->read_staging_eof) {
        return TTY_CORE_ERROR_STATE;
    }
    if (!staged_prefix_is_valid(state)) {
        return TTY_CORE_ERROR_INVARIANT;
    }
    if (consume) {
        size_t entries = (size_t)state->read_staging_length + (state->read_staging_eof ? 1U : 0U);

        tty_ldisc_read_commit(&state->ldisc, entries);
    }
    state->read_staging_length = 0;
    state->read_staging_eof = false;
    return TTY_CORE_OK;
}

enum tty_core_error tty_read_discard(struct micros_tty_state *state)
{
    return finish_read(state, false);
}

enum tty_core_error tty_read_commit(struct micros_tty_state *state)
{
    return finish_read(state, true);
}
