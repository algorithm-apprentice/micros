#include "servers/tty/tty_core.h"

#include "lib/tty/tty_ldisc.h"

#include <stddef.h>

#define MICROS_TTY_INITIALIZATION_MAGIC \
    UINT64_C(0x4d4943524f535454)

static void zero_bytes(void *value, size_t size)
{
    uint8_t *bytes = value;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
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
        type == MICROS_TTY_MESSAGE_SUBMIT_READ
        || type == MICROS_TTY_MESSAGE_SUBMIT_WRITE
        || type == MICROS_TTY_MESSAGE_CANCEL
        || type == MICROS_TTY_MESSAGE_COLLECT
        || type == MICROS_TTY_MESSAGE_GET_TERMIOS
        || type == MICROS_TTY_MESSAGE_SET_TERMIOS
        || type == MICROS_TTY_MESSAGE_FLUSH
        || type == MICROS_TTY_MESSAGE_GET_WINSIZE
        || type == MICROS_TTY_MESSAGE_SET_WINSIZE
    );
}

static bool result_is_defined(enum micros_tty_result result)
{
    return (
        result >= MICROS_TTY_RESULT_PENDING
        && result <= MICROS_TTY_RESULT_OK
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

static size_t input_index(
    const struct micros_tty_state *state,
    size_t offset
)
{
    return (
        (size_t)state->input_head + offset
    ) % MICROS_TTY_INPUT_CAPACITY;
}

bool micros_tty_input_has_line(const struct micros_tty_state *state)
{
    return state != NULL && state->completed_line_count != 0;
}

bool micros_tty_read_is_ready(
    const struct micros_tty_state *state,
    uint64_t requested_count
)
{
    if (state == NULL) {
        return false;
    }
    if ((state->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0) {
        return state->completed_line_count != 0;
    }
    {
        uint8_t vmin = state->termios.c_cc[MICROS_TERMIOS_VMIN];
        uint8_t vtime = state->termios.c_cc[MICROS_TERMIOS_VTIME];
        uint64_t target;

        if (vmin == 0 && vtime == 0) {
            return true;
        }
        if (vmin == 0) {
            return state->input_count != 0;
        }
        target = requested_count < (uint64_t)vmin ? requested_count : (uint64_t)vmin;
        if (vtime == 0) {
            return state->input_count >= target;
        }
        return state->input_count >= 1U;
    }
}

void micros_tty_flush_input(struct micros_tty_state *state)
{
    if (state == NULL) {
        return;
    }
    zero_bytes(state->input, sizeof(state->input));
    state->input_head = 0;
    state->input_count = 0;
    state->current_line_length = 0;
    state->completed_line_count = 0;
}

void micros_tty_set_termios(
    struct micros_tty_state *state,
    const struct micros_termios_wire *termios,
    bool flush_input
)
{
    bool was_canon;
    bool now_canon;

    if (state == NULL || termios == NULL) {
        return;
    }
    was_canon = (state->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0;
    state->termios = *termios;
    now_canon = (state->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0;
    if (flush_input) {
        micros_tty_flush_input(state);
    } else if (was_canon != now_canon) {
        uint16_t completed = 0;
        uint16_t current = 0;

        if (!now_canon) {
            uint16_t w = 0;

            for (uint16_t i = 0; i < state->input_count; ++i) {
                struct micros_tty_input_entry e = state->input[input_index(state, i)];

                if ((e.flags & MICROS_TTY_INPUT_END_OF_FILE) != 0) {
                    continue;
                }
                e.flags = 0;
                state->input[input_index(state, w++)] = e;
            }
            state->input_count = w;
        } else {
            uint8_t veol = state->termios.c_cc[MICROS_TERMIOS_VEOL];

            for (uint16_t i = 0; i < state->input_count; ++i) {
                struct micros_tty_input_entry *e = &state->input[input_index(state, i)];

                if (e->byte == '\n' || (veol != MICROS_TERMIOS_VDISABLE && e->byte == veol)) {
                    e->flags = MICROS_TTY_INPUT_END_OF_LINE;
                } else {
                    e->flags = 0;
                }
            }
        }
        for (uint16_t i = 0; i < state->input_count; ++i) {
            if ((state->input[input_index(state, i)].flags & (MICROS_TTY_INPUT_END_OF_LINE | MICROS_TTY_INPUT_END_OF_FILE)) != 0) {
                ++completed;
                current = 0;
            } else {
                ++current;
            }
        }
        state->completed_line_count = completed;
        state->current_line_length = current;
    }
}

enum micros_tty_protocol_status micros_tty_decode_request(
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

    if (message == NULL || request == NULL) {
        return MICROS_TTY_PROTOCOL_INVARIANT;
    }
    if (!request_type_is_known(message->type)) {
        return MICROS_TTY_PROTOCOL_BAD_TYPE;
    }

    version = read_u32_le(&message->payload[0]);
    if (version != MICROS_TTY_PROTOCOL_VERSION) {
        return MICROS_TTY_PROTOCOL_BAD_VERSION;
    }
    flags = read_u32_le(&message->payload[4]);
    has_grant = (
        message->type == MICROS_TTY_MESSAGE_SUBMIT_READ
        || message->type == MICROS_TTY_MESSAGE_SUBMIT_WRITE
        || message->type == MICROS_TTY_MESSAGE_GET_TERMIOS
        || message->type == MICROS_TTY_MESSAGE_SET_TERMIOS
    );
    has_count_only = (message->type == MICROS_TTY_MESSAGE_SET_WINSIZE);
    allow_flags = (
        message->type == MICROS_TTY_MESSAGE_SET_TERMIOS
        || message->type == MICROS_TTY_MESSAGE_FLUSH
    );
    if (
        (!allow_flags && flags != 0)
        || (
            has_grant
            && (
                !bytes_are_zero(&message->payload[20], 4)
                || !bytes_are_zero(&message->payload[40], 8)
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
        return MICROS_TTY_PROTOCOL_MALFORMED;
    }
    if (message->reply_token == 0) {
        return MICROS_TTY_PROTOCOL_INVARIANT;
    }

    zero_bytes(&decoded, sizeof(decoded));
    decoded.type = message->type;
    decoded.flags = flags;
    decoded.source = message->source;
    decoded.reply_token = message->reply_token;
    decoded.request_id = read_u64_le(&message->payload[8]);
    if (has_grant) {
        decoded.grant = read_u32_le(&message->payload[16]);
        decoded.grant_offset = read_u64_le(&message->payload[24]);
        decoded.count = read_u64_le(&message->payload[32]);
    } else if (has_count_only) {
        decoded.count = read_u64_le(&message->payload[32]);
    }
    *request = decoded;
    return MICROS_TTY_PROTOCOL_OK;
}

enum micros_tty_core_error micros_tty_build_result(
    uint32_t request_type,
    enum micros_tty_result result,
    uint64_t request_id,
    uint64_t transferred_count,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;
    bool winsize_payload = (request_type == MICROS_TTY_MESSAGE_GET_WINSIZE);

    if (
        message == NULL
        || (request_type & MICROS_IPC_TYPE_KERNEL_MASK) != 0
        || !result_is_defined(result)
        || (!winsize_payload && transferred_count > MICROS_TTY_TRANSFER_MAX)
        || (
            result != MICROS_TTY_RESULT_OK
            && transferred_count != 0
        )
    ) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }
    if (
        result == MICROS_TTY_RESULT_OK
        && (
            !request_type_is_known(request_type)
            || request_id == 0
            || (
                request_type == MICROS_TTY_MESSAGE_COLLECT
                || request_type == MICROS_TTY_MESSAGE_GET_TERMIOS
                || request_type == MICROS_TTY_MESSAGE_GET_WINSIZE
                    ? false
                    : (transferred_count != 0)
            )
        )
    ) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }

    zero_bytes(&built, sizeof(built));
    built.type = MICROS_TTY_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], request_type);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    write_u64_le(&built.payload[16], request_id);
    write_u64_le(&built.payload[24], transferred_count);
    *message = built;
    return MICROS_TTY_CORE_OK;
}

enum micros_tty_core_error micros_tty_state_initialize(
    struct micros_tty_state *state
)
{
    if (state == NULL) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }
    zero_bytes(state, sizeof(*state));
    state->initialization_magic = MICROS_TTY_INITIALIZATION_MAGIC;
    micros_tty_termios_init_default(&state->termios);
    micros_tty_winsize_init_default(&state->winsize);
    return MICROS_TTY_CORE_OK;
}

static bool input_counts_are_valid(
    size_t count,
    size_t completed,
    size_t current
)
{
    return (
        current <= count
        && completed <= count - current
        && (completed != 0 || current == count)
    );
}

enum micros_tty_core_error micros_tty_state_validate_metadata(
    const struct micros_tty_state *state
)
{
    bool canon;

    if (state == NULL) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }
    canon = (state->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0;
    if (
        state->initialization_magic
            != MICROS_TTY_INITIALIZATION_MAGIC
        || state->input_head >= MICROS_TTY_INPUT_CAPACITY
        || state->input_count > MICROS_TTY_INPUT_CAPACITY
        || state->current_line_length
            > MICROS_TTY_INPUT_CAPACITY
        || state->completed_line_count
            > MICROS_TTY_INPUT_CAPACITY
        || state->read_staging_length
            > MICROS_TTY_INPUT_CAPACITY
        || !input_counts_are_valid(
            state->input_count,
            state->completed_line_count,
            state->current_line_length
        )
        || (
            canon
                ? (state->read_staging_length > state->input_count - state->current_line_length)
                : (state->read_staging_length > state->input_count)
        )
    ) {
        return MICROS_TTY_CORE_ERROR_INVARIANT;
    }
    return MICROS_TTY_CORE_OK;
}

enum micros_tty_core_error micros_tty_state_validate(
    const struct micros_tty_state *state
)
{
    size_t index;
    size_t current_line_length = 0;
    size_t completed_line_count = 0;
    size_t first_line_length = 0;
    bool found_first_line = false;
    bool canon;
    enum micros_tty_core_error error =
        micros_tty_state_validate_metadata(state);

    if (error != MICROS_TTY_CORE_OK) {
        return error;
    }
    canon = (state->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0;

    for (index = 0; index < state->input_count; ++index) {
        const struct micros_tty_input_entry *entry =
            &state->input[input_index(state, index)];

        if ((entry->flags & ~(MICROS_TTY_INPUT_END_OF_LINE | MICROS_TTY_INPUT_END_OF_FILE)) != 0) {
            return MICROS_TTY_CORE_ERROR_INVARIANT;
        }
        if ((entry->flags & (MICROS_TTY_INPUT_END_OF_LINE | MICROS_TTY_INPUT_END_OF_FILE)) != 0) {
            ++completed_line_count;
            current_line_length = 0;
            if (!found_first_line) {
                first_line_length = index + 1;
                found_first_line = true;
            }
        } else {
            ++current_line_length;
        }
    }
    if (
        completed_line_count != state->completed_line_count
        || current_line_length != state->current_line_length
    ) {
        return MICROS_TTY_CORE_ERROR_INVARIANT;
    }

    if (state->read_staging_length != 0) {
        if (
            canon
            && (
                !found_first_line
                || state->read_staging_length > first_line_length
            )
        ) {
            return MICROS_TTY_CORE_ERROR_INVARIANT;
        }
        for (index = 0; index < state->read_staging_length; ++index) {
            if (
                state->read_staging[index]
                != state->input[input_index(state, index)].byte
            ) {
                return MICROS_TTY_CORE_ERROR_INVARIANT;
            }
        }
    }

    return MICROS_TTY_CORE_OK;
}

static bool tty_cc_matches(const struct micros_tty_state *state, size_t idx, uint8_t byte)
{
    uint8_t cc = state->termios.c_cc[idx];

    return cc != MICROS_TERMIOS_VDISABLE && byte == cc;
}

enum micros_tty_core_error micros_tty_receive_byte(
    struct micros_tty_state *state,
    uint8_t byte,
    struct micros_tty_effects *effects
)
{
    struct micros_tty_effects committed_effects;
    enum micros_tty_core_error error;
    size_t tail;
    uint32_t iflag;
    uint32_t lflag;
    bool echo;

    if (state == NULL || effects == NULL) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }
    error = micros_tty_state_validate_metadata(state);
    if (error != MICROS_TTY_CORE_OK) {
        return error;
    }
    zero_bytes(&committed_effects, sizeof(committed_effects));
    iflag = state->termios.c_iflag;
    lflag = state->termios.c_lflag;
    echo = (lflag & MICROS_TERMIOS_ECHO) != 0;

    if ((iflag & MICROS_TERMIOS_ISTRIP) != 0) {
        byte &= 0x7fU;
    }
    if (byte == '\r') {
        if ((iflag & MICROS_TERMIOS_IGNCR) != 0) {
            *effects = committed_effects;
            return MICROS_TTY_CORE_OK;
        }
        if ((iflag & MICROS_TERMIOS_ICRNL) != 0) {
            byte = '\n';
        }
    } else if (byte == '\n' && (iflag & MICROS_TERMIOS_INLCR) != 0) {
        byte = '\r';
    }

    if ((lflag & MICROS_TERMIOS_ISIG) != 0) {
        uint8_t sig = 0;
        uint8_t sym = 0;

        if (tty_cc_matches(state, MICROS_TERMIOS_VINTR, byte)) {
            sig = (uint8_t)MICROS_TTY_EVENT_SIGINT;
            sym = 'C';
        } else if (tty_cc_matches(state, MICROS_TERMIOS_VQUIT, byte)) {
            sig = (uint8_t)MICROS_TTY_EVENT_SIGQUIT;
            sym = '\\';
        } else if (tty_cc_matches(state, MICROS_TERMIOS_VSUSP, byte)) {
            sig = (uint8_t)MICROS_TTY_EVENT_SIGTSTP;
            sym = 'Z';
        }
        if (sig != 0) {
            if ((lflag & MICROS_TERMIOS_NOFLSH) == 0) {
                while (state->current_line_length != 0) {
                    tail = input_index(state, state->input_count - 1);
                    if (state->input[tail].flags != 0) {
                        return MICROS_TTY_CORE_ERROR_INVARIANT;
                    }
                    --state->input_count;
                    --state->current_line_length;
                    state->input[tail].byte = 0;
                    state->input[tail].flags = 0;
                }
            }
            committed_effects.signal_event = sig;
            if (echo) {
                committed_effects.echo_count = 3;
                committed_effects.echo[0] = '^';
                committed_effects.echo[1] = sym;
                committed_effects.echo[2] = '\n';
            }
            *effects = committed_effects;
            return MICROS_TTY_CORE_OK;
        }
    }

    if ((lflag & MICROS_TERMIOS_ICANON) == 0) {
        if (state->input_count == MICROS_TTY_INPUT_CAPACITY) {
            saturating_add(&state->input_drop_count, 1);
        } else {
            tail = input_index(state, state->input_count);
            state->input[tail].byte = byte;
            state->input[tail].flags = 0;
            ++state->input_count;
            ++state->current_line_length;
            if (echo) {
                committed_effects.echo_count = 1;
                committed_effects.echo[0] = byte;
            }
        }
        *effects = committed_effects;
        return MICROS_TTY_CORE_OK;
    }

    if (byte == '\n' || tty_cc_matches(state, MICROS_TERMIOS_VEOL, byte)) {
        if (state->input_count == MICROS_TTY_INPUT_CAPACITY) {
            saturating_add(&state->input_drop_count, 1);
        } else {
            tail = input_index(state, state->input_count);
            state->input[tail].byte = byte;
            state->input[tail].flags = MICROS_TTY_INPUT_END_OF_LINE;
            ++state->input_count;
            ++state->completed_line_count;
            state->current_line_length = 0;
            if (echo || (byte == '\n' && (lflag & MICROS_TERMIOS_ECHONL) != 0)) {
                committed_effects.echo_count = 1;
                committed_effects.echo[0] = byte;
            }
        }
    } else if (
        tty_cc_matches(state, MICROS_TERMIOS_VERASE, byte)
        || (state->termios.c_cc[MICROS_TERMIOS_VERASE] == 0x7fU && byte == '\b')
    ) {
        if (state->current_line_length != 0) {
            tail = input_index(state, state->input_count - 1);
            if (state->input[tail].flags != 0) {
                return MICROS_TTY_CORE_ERROR_INVARIANT;
            }
            --state->input_count;
            --state->current_line_length;
            state->input[tail].byte = 0;
            state->input[tail].flags = 0;
            if (echo && (lflag & MICROS_TERMIOS_ECHOE) != 0) {
                committed_effects.echo_count = 3;
                committed_effects.echo[0] = '\b';
                committed_effects.echo[1] = ' ';
                committed_effects.echo[2] = '\b';
            } else if (echo) {
                committed_effects.echo_count = 1;
                committed_effects.echo[0] = byte;
            }
        }
    } else if (tty_cc_matches(state, MICROS_TERMIOS_VKILL, byte)) {
        if (state->current_line_length != 0) {
            while (state->current_line_length != 0) {
                tail = input_index(state, state->input_count - 1);
                if (state->input[tail].flags != 0) {
                    return MICROS_TTY_CORE_ERROR_INVARIANT;
                }
                --state->input_count;
                --state->current_line_length;
                state->input[tail].byte = 0;
                state->input[tail].flags = 0;
            }
            if (echo && (lflag & MICROS_TERMIOS_ECHOK) != 0) {
                committed_effects.echo_count = 1;
                committed_effects.echo[0] = '\n';
            }
        }
    } else if (tty_cc_matches(state, MICROS_TERMIOS_VEOF, byte)) {
        if (state->input_count == MICROS_TTY_INPUT_CAPACITY) {
            saturating_add(&state->input_drop_count, 1);
        } else {
            tail = input_index(state, state->input_count);
            state->input[tail].byte = 0;
            state->input[tail].flags = MICROS_TTY_INPUT_END_OF_FILE;
            ++state->input_count;
            ++state->completed_line_count;
            state->current_line_length = 0;
        }
    } else if (byte == '\t' || byte >= 0x20) {
        if (state->input_count == MICROS_TTY_INPUT_CAPACITY) {
            saturating_add(&state->input_drop_count, 1);
        } else {
            tail = input_index(state, state->input_count);
            state->input[tail].byte = byte;
            state->input[tail].flags = 0;
            ++state->input_count;
            ++state->current_line_length;
            if (echo) {
                committed_effects.echo_count = 1;
                committed_effects.echo[0] = byte;
            }
        }
    }

    *effects = committed_effects;
    return MICROS_TTY_CORE_OK;
}

enum micros_tty_core_error micros_tty_record_receive_error(
    struct micros_tty_state *state
)
{
    return micros_tty_record_receive_status(state, 1, 0);
}

enum micros_tty_core_error micros_tty_record_receive_status(
    struct micros_tty_state *state,
    uint64_t errors,
    uint64_t drops
)
{
    enum micros_tty_core_error error;

    if (state == NULL) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }
    error = micros_tty_state_validate_metadata(state);
    if (error != MICROS_TTY_CORE_OK) {
        return error;
    }
    saturating_add(&state->receive_error_count, errors);
    saturating_add(&state->input_drop_count, drops);
    return MICROS_TTY_CORE_OK;
}

enum micros_tty_core_error micros_tty_record_echo_drop(
    struct micros_tty_state *state,
    uint64_t count
)
{
    enum micros_tty_core_error error = micros_tty_state_validate_metadata(state);

    if (error != MICROS_TTY_CORE_OK) {
        return error;
    }
    saturating_add(&state->echo_drop_count, count);
    return MICROS_TTY_CORE_OK;
}

enum micros_tty_core_error micros_tty_read_stage(
    struct micros_tty_state *state,
    uint64_t requested_count,
    uint64_t *staged_count
)
{
    enum micros_tty_core_error error;
    size_t selected = 0;
    size_t consumed = 0;
    size_t index;
    bool ends_line = false;
    bool saw_eof = false;
    bool canon;

    if (
        state == NULL
        || staged_count == NULL
        || requested_count == 0
        || requested_count > MICROS_TTY_TRANSFER_MAX
    ) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }
    error = micros_tty_state_validate_metadata(state);
    if (error != MICROS_TTY_CORE_OK) {
        return error;
    }
    if (state->read_staging_length != 0 || state->read_staging_eof) {
        return MICROS_TTY_CORE_ERROR_STATE;
    }
    if (!micros_tty_read_is_ready(state, requested_count)) {
        return MICROS_TTY_CORE_ERROR_NOT_READY;
    }
    canon = (state->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0;

    if (!canon) {
        for (index = 0; index < state->input_count && index < requested_count; ++index) {
            state->read_staging[index] = state->input[input_index(state, index)].byte;
            ++selected;
        }
        state->read_staging_length = (uint16_t)selected;
        state->read_staging_eof = false;
        *staged_count = selected;
        return MICROS_TTY_CORE_OK;
    }

    for (
        index = 0;
        index < state->input_count && selected < requested_count;
        ++index
    ) {
        const struct micros_tty_input_entry *entry =
            &state->input[input_index(state, index)];

        if ((entry->flags & ~(MICROS_TTY_INPUT_END_OF_LINE | MICROS_TTY_INPUT_END_OF_FILE)) != 0) {
            return MICROS_TTY_CORE_ERROR_INVARIANT;
        }
        ++consumed;
        if ((entry->flags & MICROS_TTY_INPUT_END_OF_FILE) != 0) {
            ends_line = true;
            saw_eof = true;
            break;
        }
        ++selected;
        if ((entry->flags & MICROS_TTY_INPUT_END_OF_LINE) != 0) {
            ends_line = true;
            break;
        }
    }
    if (!input_counts_are_valid(
        state->input_count - consumed,
        state->completed_line_count - (ends_line ? 1 : 0),
        state->current_line_length
    )) {
        return MICROS_TTY_CORE_ERROR_INVARIANT;
    }

    for (index = 0; index < selected; ++index) {
        state->read_staging[index] =
            state->input[input_index(state, index)].byte;
    }
    state->read_staging_length = (uint16_t)selected;
    state->read_staging_eof = saw_eof;
    *staged_count = selected;
    return MICROS_TTY_CORE_OK;
}

static bool staged_prefix_is_valid(const struct micros_tty_state *state)
{
    size_t index;
    size_t consumed = (size_t)state->read_staging_length + (state->read_staging_eof ? 1U : 0U);
    bool canon = (state->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0;
    bool ends_line = false;

    if (consumed > state->input_count) {
        return false;
    }
    for (index = 0; index < consumed; ++index) {
        const struct micros_tty_input_entry *entry =
            &state->input[input_index(state, index)];

        ends_line = (entry->flags & (MICROS_TTY_INPUT_END_OF_LINE | MICROS_TTY_INPUT_END_OF_FILE)) != 0;
        if (
            (entry->flags & ~(MICROS_TTY_INPUT_END_OF_LINE | MICROS_TTY_INPUT_END_OF_FILE)) != 0
            || ((entry->flags & MICROS_TTY_INPUT_END_OF_FILE) == 0
                && index < state->read_staging_length
                && entry->byte != state->read_staging[index])
            || (canon && ends_line && index + 1 != consumed)
        ) {
            return false;
        }
    }
    if (!canon) {
        return true;
    }
    return input_counts_are_valid(
        state->input_count - consumed,
        state->completed_line_count - (ends_line ? 1 : 0),
        state->current_line_length
    );
}

enum micros_tty_core_error micros_tty_read_discard(
    struct micros_tty_state *state
)
{
    enum micros_tty_core_error error;

    if (state == NULL) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }
    error = micros_tty_state_validate_metadata(state);
    if (error != MICROS_TTY_CORE_OK) {
        return error;
    }
    if (state->read_staging_length == 0 && !state->read_staging_eof) {
        return MICROS_TTY_CORE_ERROR_STATE;
    }
    if (!staged_prefix_is_valid(state)) {
        return MICROS_TTY_CORE_ERROR_INVARIANT;
    }
    state->read_staging_length = 0;
    state->read_staging_eof = false;
    return MICROS_TTY_CORE_OK;
}

enum micros_tty_core_error micros_tty_read_commit(
    struct micros_tty_state *state
)
{
    enum micros_tty_core_error error;
    size_t committed;
    size_t index;

    if (state == NULL) {
        return MICROS_TTY_CORE_ERROR_ARGUMENT;
    }
    error = micros_tty_state_validate_metadata(state);
    if (error != MICROS_TTY_CORE_OK) {
        return error;
    }
    if (state->read_staging_length == 0 && !state->read_staging_eof) {
        return MICROS_TTY_CORE_ERROR_STATE;
    }
    if (!staged_prefix_is_valid(state)) {
        return MICROS_TTY_CORE_ERROR_INVARIANT;
    }

    committed = (size_t)state->read_staging_length + (state->read_staging_eof ? 1U : 0U);
    for (index = 0; index < committed; ++index) {
        struct micros_tty_input_entry *entry =
            &state->input[input_index(state, index)];

        if ((entry->flags & (MICROS_TTY_INPUT_END_OF_LINE | MICROS_TTY_INPUT_END_OF_FILE)) != 0) {
            if (state->completed_line_count > 0) {
                --state->completed_line_count;
            }
        }
        entry->byte = 0;
        entry->flags = 0;
    }
    state->input_head = (uint16_t)input_index(state, committed);
    state->input_count = (uint16_t)(state->input_count - committed);
    if (state->completed_line_count == 0) {
        state->current_line_length = state->input_count;
    }
    state->read_staging_length = 0;
    state->read_staging_eof = false;
    return MICROS_TTY_CORE_OK;
}
