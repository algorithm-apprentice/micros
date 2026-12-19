#include "tty_service_internal.h"
#include "lib/runtime/memory.h"

#include <stddef.h>
#include <stdint.h>

/* ---- Shared request, reply, and validation helpers ---- */

static bool tty_service_endpoint_is_valid(micros_endpoint_t endpoint)
{
    return (endpoint != MICROS_ENDPOINT_NONE && endpoint != MICROS_ENDPOINT_ANY);
}

static bool tty_service_request_is_clear(
    const struct micros_tty_service_request *request
)
{
    return (
        !request->active
        && !request->nonblocking
        && request->request_id == 0U
        && request->grant == 0U
        && request->grant_offset == 0U
        && request->count == 0U
        && request->deadline == 0U
        && request->admitted_at == 0U
        && request->interval == 0U
    );
}

static bool tty_service_completion_is_clear(
    const struct tty_service_completion *completion
)
{
    return (
        !completion->active
        && completion->result == TTY_RESULT_OK
        && completion->read_timing == 0U
        && completion->request_id == 0U
        && completion->transferred_count == 0U
        && completion->deadline == 0U
    );
}

static bool tty_service_completion_is_valid(
    const struct tty_service_completion *completion
)
{
    if (!completion->active) {
        return tty_service_completion_is_clear(completion);
    }
    if (completion->request_id == 0U) {
        return false;
    }
    return (
        (completion->result == TTY_RESULT_OK
         && completion->transferred_count <= TTY_TRANSFER_MAX)
        || (completion->result == TTY_RESULT_GRANT && completion->transferred_count == 0U)
        || (completion->result == TTY_RESULT_TIMED_WAIT
            && completion->transferred_count == 0U
            && completion->read_timing != 0U
            && completion->read_timing <= UINT8_MAX)
    );
}

static bool tty_service_write_request_is_valid(
    const struct tty_service_write_request *request
)
{
    if (!request->active) {
        return request->request_id == 0U && request->grant == 0U && request->grant_offset == 0U
            && request->count == 0U && request->consumed == 0U;
    }
    return request->request_id != 0U && request->grant != MICROS_GRANT_NONE
        && request->count != 0U && request->count <= TTY_WRITE_CAPACITY
        && request->consumed < request->count
        && request->count <= UINT64_MAX - request->grant_offset;
}

static bool tty_service_request_id_is_used(
    const struct tty_service_state *state,
    uint64_t request_id
)
{
    return (state->pending_read.active && state->pending_read.request_id == request_id)
        || (state->pending_write.active && state->pending_write.request_id == request_id)
        || (state->read_completion.active && state->read_completion.request_id == request_id)
        || (state->write_completion.active && state->write_completion.request_id == request_id);
}

bool tty_service_io_is_valid(
    const struct tty_service_state *state,
    const struct tty_service_io *io
)
{
    return state != NULL && io != NULL && io->copy != NULL && io->uart != NULL && io->bus != NULL
        && io->bus->read != NULL && io->bus->write != NULL
        && tty_uart_validate_metadata(io->uart, &state->terminal) == TTY_UART_OK;
}

enum tty_service_error tty_service_validate_metadata(
    const struct tty_service_state *state
)
{
    uint64_t read_id;
    uint64_t write_id;

    if (state == NULL) {
        return TTY_SERVICE_ERROR_ARGUMENT;
    }
    if (
        state->initialization_magic != TTY_SERVICE_INITIALIZATION_MAGIC
        || !tty_service_endpoint_is_valid(state->self_endpoint)
        || state->vfs_endpoint == MICROS_ENDPOINT_ANY
        || tty_state_validate_metadata(&state->terminal) != TTY_CORE_OK
        || (
            state->pending_read.active
            && (
                state->pending_read.request_id == 0U
                || state->pending_read.grant == MICROS_GRANT_NONE
                || state->pending_read.count == 0U
                || (state->pending_read.deadline != 0U && !state->pending_read.nonblocking)
                || (state->pending_read.deadline == 0U && state->pending_read.interval != 0U)
                || state->pending_read.count > TTY_TRANSFER_MAX
                || UINT64_MAX - state->pending_read.grant_offset < state->pending_read.count
            )
        )
        || (!state->pending_read.active && !tty_service_request_is_clear(&state->pending_read))
        || !tty_service_completion_is_valid(&state->read_completion)
        || !tty_service_completion_is_valid(&state->write_completion)
        || state->write_completion.read_timing != 0U
        || state->write_completion.deadline != 0U
        || state->write_completion.result == TTY_RESULT_TIMED_WAIT
        || (state->write_completion.active && state->write_completion.result == TTY_RESULT_OK
            && state->write_completion.transferred_count == 0U)
        || (state->read_completion.read_timing != 0U && state->read_completion.deadline == 0U)
        || (state->read_completion.deadline != 0U && state->read_completion.read_timing == 0U
            && (state->read_completion.result != TTY_RESULT_OK
                || state->read_completion.transferred_count == 0U))
        || (state->read_completion.read_timing != 0U
            && state->read_completion.result != TTY_RESULT_TIMED_WAIT
            && (state->read_completion.result != TTY_RESULT_OK
                || state->read_completion.transferred_count == 0U
                || (state->read_completion.read_timing & 0xffU) == 0U
                || (state->read_completion.read_timing >> 8)
                    <= state->read_completion.transferred_count))
        || !tty_service_write_request_is_valid(&state->pending_write)
        || (state->pending_read.active && state->read_completion.active)
        || state->terminal.read_staging_length != 0U
        || state->terminal.read_staging_eof
        || (state->pending_write.active && state->write_completion.active)
        || (
            state->vfs_endpoint == MICROS_ENDPOINT_NONE
            && (state->pending_read.active || state->pending_write.active
                || state->read_completion.active || state->write_completion.active)
        )
        || (
            !state->owned
            && (state->pending_read.active || state->pending_write.active
                || state->read_completion.active || state->write_completion.active)
        )
    ) {
        return TTY_SERVICE_ERROR_INVARIANT;
    }
    read_id = state->pending_read.active
        ? state->pending_read.request_id : state->read_completion.request_id;
    write_id = state->pending_write.active
        ? state->pending_write.request_id : state->write_completion.request_id;
    if (read_id != 0U && read_id == write_id) {
        return TTY_SERVICE_ERROR_INVARIANT;
    }
    return TTY_SERVICE_OK;
}

enum tty_service_error micros_tty_service_validate(
    const struct tty_service_state *state
)
{
    enum tty_service_error error = tty_service_validate_metadata(state);

    if (error != TTY_SERVICE_OK) {
        return error;
    }
    return tty_state_validate(&state->terminal) == TTY_CORE_OK
        ? TTY_SERVICE_OK
        : TTY_SERVICE_ERROR_INVARIANT;
}

void tty_service_request_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

enum tty_service_error tty_service_prepare_reply(
    uint64_t reply_token,
    uint32_t request_type,
    enum micros_tty_result result,
    uint64_t request_id,
    uint64_t transferred_count,
    struct tty_service_reply_action *action
)
{
    struct tty_service_reply_action candidate;

    tty_service_request_clear_bytes(&candidate, sizeof(candidate));
    if (
        reply_token == 0U
        || tty_build_result(
            request_type, result, request_id, transferred_count, &candidate.message
        ) != TTY_CORE_OK
    ) {
        return TTY_SERVICE_ERROR_INVARIANT;
    }
    candidate.active = true;
    candidate.reply_token = reply_token;
    (void)micros_runtime_memcpy(action, &candidate, sizeof(*action));
    return TTY_SERVICE_OK;
}

static enum tty_service_error tty_service_prepare_protocol_reply(
    const struct micros_ipc_message *message,
    enum tty_protocol_status status,
    struct tty_service_reply_action *action
)
{
    enum micros_tty_result result;

    switch (status) {
    case TTY_PROTOCOL_BAD_TYPE:
        result = TTY_RESULT_BAD_TYPE;
        break;
    case TTY_PROTOCOL_BAD_VERSION:
        result = TTY_RESULT_BAD_VERSION;
        break;
    case TTY_PROTOCOL_MALFORMED:
        result = TTY_RESULT_MALFORMED;
        break;
    case TTY_PROTOCOL_INVARIANT:
    case TTY_PROTOCOL_OK:
        return TTY_SERVICE_ERROR_INVARIANT;
    }
    return tty_service_prepare_reply(
        message->reply_token, message->type, result, 0U, 0U, action
    );
}

enum tty_service_copy_result tty_service_copy_grant(
    const struct tty_service_io *io,
    enum tty_service_copy_direction direction,
    const struct tty_service_state *state,
    micros_grant_t grant,
    uint64_t grant_offset,
    uint8_t *local,
    size_t length
)
{
    if (io == NULL || io->copy == NULL) {
        return TTY_SERVICE_COPY_INVARIANT;
    }
    return io->copy(
        io->context, direction, state->vfs_endpoint, grant, grant_offset, local, length
    );
}

enum tty_service_error tty_service_validate_submit(
    const struct tty_service_state *state,
    const struct micros_tty_request *request,
    struct tty_service_reply_action *action
)
{
    if (request->request_id == 0U) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_MALFORMED,
            request->request_id, 0U, action
        );
    }
    if (tty_service_request_id_is_used(state, request->request_id)) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_REQUEST,
            request->request_id, 0U, action
        );
    }
    if (
        request->count == 0U
        || request->count > TTY_TRANSFER_MAX
        || UINT64_MAX - request->grant_offset < request->count
    ) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_MALFORMED,
            request->request_id, 0U, action
        );
    }
    return TTY_SERVICE_OK;
}

static enum tty_service_error tty_service_handle_cancel(
    struct tty_service_state *state,
    const struct micros_tty_request *request,
    struct tty_service_reply_action *action
)
{
    enum tty_service_error error;
    bool read;
    bool write;

    if (request->request_id == 0U) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_MALFORMED, 0U, 0U, action
        );
    }
    read = state->pending_read.active && state->pending_read.request_id == request->request_id;
    write = state->pending_write.active && state->pending_write.request_id == request->request_id;
    if (!read && !write) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_REQUEST,
            request->request_id, 0U, action
        );
    }
    error = tty_service_validate_metadata(state);
    if (error != TTY_SERVICE_OK) {
        return error;
    }
    if (read) {
        tty_service_request_clear_bytes(&state->pending_read, sizeof(state->pending_read));
    } else {
        tty_service_request_clear_bytes(&state->pending_write, sizeof(state->pending_write));
    }
    return tty_service_prepare_reply(
        request->reply_token, request->type, TTY_RESULT_OK,
        request->request_id, 0U, action
    );
}

static enum tty_service_error tty_service_handle_collect(
    struct tty_service_state *state,
    const struct micros_tty_request *request,
    struct tty_service_reply_action *action
)
{
    const struct tty_service_completion *completion;
    enum tty_service_release release;
    enum tty_service_error error;

    if (request->request_id == 0U) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_MALFORMED, 0U, 0U, action
        );
    }
    if (
        (state->pending_read.active && state->pending_read.request_id == request->request_id)
        || (state->pending_write.active && state->pending_write.request_id == request->request_id)
    ) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_PENDING,
            request->request_id, 0U, action
        );
    }
    if (state->read_completion.active && state->read_completion.request_id == request->request_id) {
        completion = &state->read_completion;
        release = TTY_SERVICE_RELEASE_READ;
    } else if (
        state->write_completion.active
        && state->write_completion.request_id == request->request_id
    ) {
        completion = &state->write_completion;
        release = TTY_SERVICE_RELEASE_WRITE;
    } else {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_REQUEST,
            request->request_id, 0U, action
        );
    }
    error = tty_service_validate_metadata(state);
    if (error != TTY_SERVICE_OK) {
        return error;
    }
    error = tty_service_prepare_reply(
        request->reply_token, request->type, completion->result,
        request->request_id, completion->transferred_count, action
    );
    if (error == TTY_SERVICE_OK) {
        tty_result_set_read_timing(
            &action->message, completion->read_timing, completion->deadline
        );
        action->release = release;
        action->release_request_id = request->request_id;
    }
    return error;
}

enum tty_service_error tty_service_commit_reply(
    struct tty_service_state *state,
    struct tty_service_reply_action *action,
    uint64_t *notification
)
{
    struct tty_service_completion *completion;
    enum tty_service_error error;

    if (
        state == NULL
        || action == NULL
        || notification == NULL
        || !action->active
        || action->reply_token == 0U
    ) {
        return TTY_SERVICE_ERROR_ARGUMENT;
    }
    error = tty_service_validate_metadata(state);
    if (error != TTY_SERVICE_OK) {
        return error;
    }
    switch (action->release) {
    case TTY_SERVICE_RELEASE_NONE:
        completion = NULL;
        break;
    case TTY_SERVICE_RELEASE_READ:
        completion = &state->read_completion;
        break;
    case TTY_SERVICE_RELEASE_WRITE:
        completion = &state->write_completion;
        break;
    default:
        return TTY_SERVICE_ERROR_INVARIANT;
    }
    if (completion != NULL) {
        if (!completion->active || completion->request_id != action->release_request_id) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        tty_service_request_clear_bytes(completion, sizeof(*completion));
    }
    *notification = action->notification_after_reply;
    tty_service_request_clear_bytes(action, sizeof(*action));
    return TTY_SERVICE_OK;
}

/* ---- Termios control & service call dispatch ---- */

static enum micros_tty_result output_drain_status(
    struct tty_service_state *state, const struct tty_service_io *io
)
{
    bool drained;

    if (state->pending_write.active) {
        return TTY_RESULT_AGAIN;
    }
    if (io == NULL || tty_uart_output_drained(io->uart, io->bus, &state->terminal, &drained)
        != TTY_UART_OK) {
        return TTY_RESULT_STATE;
    }
    return drained ? TTY_RESULT_OK : TTY_RESULT_AGAIN;
}

static enum tty_service_error tty_service_handle_termios_ctl(
    struct tty_service_state *state,
    const struct micros_tty_request *request,
    const struct tty_service_io *io,
    struct tty_service_reply_action *action
)
{
    enum tty_service_error metadata = tty_service_validate_metadata(state);

    if (metadata != TTY_SERVICE_OK) {
        return metadata;
    }
    if (request->request_id == 0) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_MALFORMED, 0, 0, action
        );
    }
    if (request->type == TTY_MESSAGE_GET_TERMIOS) {
        struct termios_wire wire;
        enum tty_service_copy_result copy_res;

        (void)micros_runtime_memcpy(&wire, &state->terminal.ldisc.termios, sizeof(wire));

        if (request->grant == MICROS_GRANT_NONE || request->count != sizeof(wire)
            || request->grant_offset > UINT64_MAX - sizeof(wire)) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, TTY_RESULT_MALFORMED,
                request->request_id, 0, action
            );
        }
        copy_res = tty_service_copy_grant(
            io, TTY_SERVICE_COPY_TO_VFS, state,
            request->grant, request->grant_offset, (uint8_t *)&wire, sizeof(wire)
        );
        if (copy_res == TTY_SERVICE_COPY_INVARIANT) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        return tty_service_prepare_reply(
            request->reply_token,
            request->type,
            copy_res == TTY_SERVICE_COPY_OK ? TTY_RESULT_OK : TTY_RESULT_GRANT,
            request->request_id,
            copy_res == TTY_SERVICE_COPY_OK ? sizeof(wire) : 0,
            action
        );
    }
    if (request->type == TTY_MESSAGE_SET_TERMIOS) {
        struct termios_wire wire;
        enum tty_service_copy_result copy_res;
        uint64_t notification = 0;

        if (
            request->grant == MICROS_GRANT_NONE
            || request->count != sizeof(wire)
            || request->grant_offset > UINT64_MAX - sizeof(wire)
            || request->flags > TERMIOS_TCSAFLUSH
        ) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, TTY_RESULT_MALFORMED,
                request->request_id, 0, action
            );
        }
        copy_res = tty_service_copy_grant(
            io, TTY_SERVICE_COPY_FROM_VFS, state,
            request->grant, request->grant_offset, (uint8_t *)&wire, sizeof(wire)
        );
        if (copy_res == TTY_SERVICE_COPY_INVARIANT) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        if (copy_res != TTY_SERVICE_COPY_OK) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, TTY_RESULT_GRANT,
                request->request_id, 0, action
            );
        }
        if (wire.c_ispeed > TERMIOS_B115200 || wire.c_ospeed > TERMIOS_B115200) {
            return tty_service_prepare_reply(request->reply_token, request->type, TTY_RESULT_MALFORMED,
                                             request->request_id, 0, action);
        }
        if (request->flags != TERMIOS_TCSANOW) {
            enum micros_tty_result drain = output_drain_status(state, io);

            if (drain != TTY_RESULT_OK) {
                return tty_service_prepare_reply(request->reply_token, request->type, drain,
                                                 request->request_id, 0, action);
            }
        }
        bool flush = request->flags == TERMIOS_TCSAFLUSH;

        if (flush && tty_uart_flush(io->uart, io->bus, TERMIOS_TCIFLUSH) != TTY_UART_OK) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        if (flush || ((state->terminal.ldisc.termios.c_lflag ^ wire.c_lflag) & TERMIOS_ICANON) != 0) {
            tty_service_request_clear_bytes(state->terminal.input_ticks, sizeof(state->terminal.input_ticks));
        }
        tty_ldisc_set_termios(&state->terminal.ldisc, &wire, flush);
        if (tty_service_prepare_reply(
                request->reply_token, request->type, TTY_RESULT_OK,
                request->request_id, 0, action
            ) != TTY_SERVICE_OK) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        if (state->pending_read.active) {
            bool timed_wait;

            (void)tty_ldisc_read_ready(&state->terminal.ldisc, state->pending_read.count,
                                             &timed_wait, NULL, NULL);
            if (timed_wait) {
                if (tty_service_start_read_timeout(state, io, &notification) != TTY_SERVICE_OK) {
                    return TTY_SERVICE_ERROR_INVARIANT;
                }
            } else if (tty_service_complete_read_prevalidated(state, io, &notification) != TTY_SERVICE_OK) {
                return TTY_SERVICE_ERROR_INVARIANT;
            }
        }
        action->notification_after_reply |= notification;
        return TTY_SERVICE_OK;
    }
    if (request->type == TTY_MESSAGE_FLUSH) {
        if (request->flags > TERMIOS_TCIOFLUSH) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, TTY_RESULT_MALFORMED,
                request->request_id, 0, action
            );
        }
        if (request->flags != TERMIOS_TCIFLUSH && state->pending_write.active) {
            return tty_service_prepare_reply(request->reply_token, request->type, TTY_RESULT_BUSY,
                                             request->request_id, 0, action);
        }
        if (io == NULL || tty_uart_flush(io->uart, io->bus, request->flags) != TTY_UART_OK) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        if (request->flags != TERMIOS_TCOFLUSH) {
            tty_ldisc_flush_input(&state->terminal.ldisc);
        }
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_OK,
            request->request_id, 0, action
        );
    }
    if (request->type == TTY_MESSAGE_GET_WINSIZE) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_OK,
            request->request_id, micros_winsize_pack(&state->terminal.ldisc.winsize), action
        );
    }
    if (request->type == TTY_MESSAGE_SET_WINSIZE) {
        uint64_t previous = micros_winsize_pack(&state->terminal.ldisc.winsize);

        state->terminal.ldisc.winsize = micros_winsize_unpack(request->count);
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_OK,
            request->request_id, request->count != previous ? 1 : 0, action
        );
    }
    if (request->type == TTY_MESSAGE_DRAIN) {
        return tty_service_prepare_reply(request->reply_token, request->type, output_drain_status(state, io),
                                         request->request_id, 0, action);
    }
    if (request->type == TTY_MESSAGE_CLOCK) {
        if (io == NULL || io->clock_read == NULL) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_OK,
            request->request_id, io->clock_read(io->context), action
        );
    }
    if (request->type == TTY_MESSAGE_POLL) {
        uint64_t ready = (
            state->terminal.read_staging_length != 0
            || state->terminal.read_staging_eof
            || tty_read_is_ready(&state->terminal, 1, false)
        ) ? 1 : 0;

        return tty_service_prepare_reply(
            request->reply_token, request->type, TTY_RESULT_OK,
            request->request_id, ready, action
        );
    }
    if (request->type == TTY_MESSAGE_FLOW) {
        uint64_t notification = 0;

        if (request->flags > TERMIOS_TCION) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, TTY_RESULT_MALFORMED,
                request->request_id, 0, action
            );
        }
        if (io == NULL) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        if (request->flags == TERMIOS_TCOOFF || request->flags == TERMIOS_TCOON) {
            bool stop = request->flags == TERMIOS_TCOOFF;

            state->terminal.ldisc.output_stopped = stop;
            if (tty_uart_set_output_stopped(io->uart, io->bus, &state->terminal, stop) != TTY_UART_OK) {
                return TTY_SERVICE_ERROR_INVARIANT;
            }
            if (!stop && state->pending_write.active
                && tty_service_complete_write_prevalidated(state, io, &notification) != TTY_SERVICE_OK) {
                return TTY_SERVICE_ERROR_INVARIANT;
            }
        } else {
            uint8_t ch = state->terminal.ldisc.termios.c_cc[
                request->flags == TERMIOS_TCIOFF ? TERMIOS_VSTOP : TERMIOS_VSTART
            ];

            if (ch != TERMIOS_VDISABLE) {
                struct tty_uart_output_effects out;

                if (tty_uart_echo(io->uart, io->bus, 0, ch, &out) != TTY_UART_OK
                    || out.consumed_source > 1
                    || tty_record_receive_status(&state->terminal, out.receive_errors, 0) != TTY_CORE_OK
                    || tty_record_echo_drop(&state->terminal, out.consumed_source == 0) != TTY_CORE_OK) {
                    return TTY_SERVICE_ERROR_INVARIANT;
                }
            }
        }
        if (tty_service_prepare_reply(
                request->reply_token, request->type, TTY_RESULT_OK,
                request->request_id, 0, action
            ) != TTY_SERVICE_OK) {
            return TTY_SERVICE_ERROR_INVARIANT;
        }
        action->notification_after_reply |= notification;
        return TTY_SERVICE_OK;
    }
    return TTY_SERVICE_ERROR_INVARIANT;
}

enum tty_service_error tty_service_initialize(
    struct tty_service_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t vfs_endpoint
)
{
    if (
        state == NULL
        || !tty_service_endpoint_is_valid(self_endpoint)
        || vfs_endpoint == MICROS_ENDPOINT_ANY
    ) {
        return TTY_SERVICE_ERROR_ARGUMENT;
    }
    tty_service_request_clear_bytes(state, sizeof(*state));
    state->initialization_magic =
        TTY_SERVICE_INITIALIZATION_MAGIC;
    state->self_endpoint = self_endpoint;
    state->vfs_endpoint = vfs_endpoint;
    if (
        tty_state_initialize(&state->terminal)
            != TTY_CORE_OK
    ) {
        return TTY_SERVICE_ERROR_INVARIANT;
    }
    return TTY_SERVICE_OK;
}

enum tty_service_error tty_service_commit_ownership(
    struct tty_service_state *state
)
{
    enum tty_service_error error;

    if (state == NULL) {
        return TTY_SERVICE_ERROR_ARGUMENT;
    }
    error = micros_tty_service_validate(state);
    if (error != TTY_SERVICE_OK) {
        return error;
    }
    if (state->owned) {
        return TTY_SERVICE_ERROR_STATE;
    }
    state->owned = true;
    return TTY_SERVICE_OK;
}

enum tty_service_error tty_service_handle_call(
    struct tty_service_state *state,
    const struct micros_ipc_message *message,
    const struct tty_service_io *io,
    struct tty_service_reply_action *action
)
{
    struct micros_tty_request request;
    enum tty_protocol_status status;
    enum tty_service_error error;
    uint64_t notification = 0;

    if (
        state == NULL
        || message == NULL
        || action == NULL
        || message->reply_token == 0
        || (message->type & MICROS_IPC_TYPE_KERNEL_MASK) != 0
    ) {
        return TTY_SERVICE_ERROR_ARGUMENT;
    }
    tty_service_request_clear_bytes(action, sizeof(*action));
    status = tty_decode_request(message, &request);
    if (status != TTY_PROTOCOL_OK) {
        return status == TTY_PROTOCOL_INVARIANT
            ? TTY_SERVICE_ERROR_INVARIANT
            : tty_service_prepare_protocol_reply(message, status, action);
    }
    if (request.source != state->vfs_endpoint) {
        return tty_service_prepare_reply(
            request.reply_token,
            request.type,
            TTY_RESULT_CALLER,
            request.request_id,
            0,
            action
        );
    }
    if (!state->owned) {
        return tty_service_prepare_reply(
            request.reply_token,
            request.type,
            TTY_RESULT_STATE,
            request.request_id,
            0,
            action
        );
    }
    switch (request.type) {
    case TTY_MESSAGE_SUBMIT_READ:
        error = tty_service_handle_submit_read(state, &request, io, action);
        break;
    case TTY_MESSAGE_SUBMIT_WRITE:
        error = tty_service_handle_submit_write(state, &request, io, action);
        break;
    case TTY_MESSAGE_CANCEL:
        return tty_service_handle_cancel(state, &request, action);
    case TTY_MESSAGE_COLLECT:
        return tty_service_handle_collect(state, &request, action);
    case TTY_MESSAGE_GET_TERMIOS:
    case TTY_MESSAGE_SET_TERMIOS:
    case TTY_MESSAGE_FLUSH:
    case TTY_MESSAGE_GET_WINSIZE:
    case TTY_MESSAGE_SET_WINSIZE:
    case TTY_MESSAGE_DRAIN:
    case TTY_MESSAGE_FLOW:
    case TTY_MESSAGE_CLOCK:
    case TTY_MESSAGE_POLL:
        return tty_service_handle_termios_ctl(state, &request, io, action);
    default:
        return TTY_SERVICE_ERROR_INVARIANT;
    }
    if (error != TTY_SERVICE_OK) {
        return error;
    }
    if (action->active && (action->message.payload[8] | action->message.payload[9]
                          | action->message.payload[10] | action->message.payload[11]) == 0) {
        error = request.type == TTY_MESSAGE_SUBMIT_READ
            ? tty_service_complete_write_prevalidated(state, io, &notification)
            : tty_service_complete_read_prevalidated(state, io, &notification);
        if (error != TTY_SERVICE_OK) {
            return error;
        }
        action->notification_after_reply |= notification;
    }
    return TTY_SERVICE_OK;
}
