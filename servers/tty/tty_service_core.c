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
    const struct micros_tty_service_completion *completion
)
{
    return (
        !completion->active
        && completion->result == MICROS_TTY_RESULT_OK
        && completion->read_timing == 0U
        && completion->request_id == 0U
        && completion->transferred_count == 0U
        && completion->deadline == 0U
    );
}

static bool tty_service_completion_is_valid(
    const struct micros_tty_service_completion *completion
)
{
    if (!completion->active) {
        return tty_service_completion_is_clear(completion);
    }
    if (completion->request_id == 0U) {
        return false;
    }
    return (
        (completion->result == MICROS_TTY_RESULT_OK
         && completion->transferred_count <= MICROS_TTY_TRANSFER_MAX)
        || (completion->result == MICROS_TTY_RESULT_GRANT && completion->transferred_count == 0U)
        || (completion->result == MICROS_TTY_RESULT_TIMED_WAIT
            && completion->transferred_count == 0U
            && completion->read_timing != 0U
            && completion->read_timing <= UINT8_MAX)
    );
}

static bool tty_service_write_request_is_valid(
    const struct micros_tty_service_write_request *request
)
{
    if (!request->active) {
        return request->request_id == 0U && request->grant == 0U && request->grant_offset == 0U
            && request->count == 0U && request->consumed == 0U;
    }
    return request->request_id != 0U && request->grant != MICROS_GRANT_NONE
        && request->count != 0U && request->count <= MICROS_TTY_WRITE_CAPACITY
        && request->consumed < request->count
        && request->count <= UINT64_MAX - request->grant_offset;
}

static bool tty_service_request_id_is_used(
    const struct micros_tty_service_state *state,
    uint64_t request_id
)
{
    return (state->pending_read.active && state->pending_read.request_id == request_id)
        || (state->pending_write.active && state->pending_write.request_id == request_id)
        || (state->read_completion.active && state->read_completion.request_id == request_id)
        || (state->write_completion.active && state->write_completion.request_id == request_id);
}

bool tty_service_io_is_valid(
    const struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io
)
{
    return state != NULL && io != NULL && io->copy != NULL && io->uart != NULL && io->bus != NULL
        && io->bus->read != NULL && io->bus->write != NULL
        && micros_tty_uart_validate_metadata(io->uart, &state->terminal) == MICROS_TTY_UART_OK;
}

enum micros_tty_service_error micros_tty_service_validate_metadata(
    const struct micros_tty_service_state *state
)
{
    uint64_t read_id;
    uint64_t write_id;

    if (state == NULL) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    if (
        state->initialization_magic != MICROS_TTY_SERVICE_INITIALIZATION_MAGIC
        || !tty_service_endpoint_is_valid(state->self_endpoint)
        || state->vfs_endpoint == MICROS_ENDPOINT_ANY
        || micros_tty_state_validate_metadata(&state->terminal) != MICROS_TTY_CORE_OK
        || (
            state->pending_read.active
            && (
                state->pending_read.request_id == 0U
                || state->pending_read.grant == MICROS_GRANT_NONE
                || state->pending_read.count == 0U
                || (state->pending_read.deadline != 0U && !state->pending_read.nonblocking)
                || (state->pending_read.deadline == 0U && state->pending_read.interval != 0U)
                || state->pending_read.count > MICROS_TTY_TRANSFER_MAX
                || UINT64_MAX - state->pending_read.grant_offset < state->pending_read.count
            )
        )
        || (!state->pending_read.active && !tty_service_request_is_clear(&state->pending_read))
        || !tty_service_completion_is_valid(&state->read_completion)
        || !tty_service_completion_is_valid(&state->write_completion)
        || state->write_completion.read_timing != 0U
        || state->write_completion.deadline != 0U
        || state->write_completion.result == MICROS_TTY_RESULT_TIMED_WAIT
        || (state->write_completion.active && state->write_completion.result == MICROS_TTY_RESULT_OK
            && state->write_completion.transferred_count == 0U)
        || (state->read_completion.read_timing != 0U && state->read_completion.deadline == 0U)
        || (state->read_completion.deadline != 0U && state->read_completion.read_timing == 0U
            && (state->read_completion.result != MICROS_TTY_RESULT_OK
                || state->read_completion.transferred_count == 0U))
        || (state->read_completion.read_timing != 0U
            && state->read_completion.result != MICROS_TTY_RESULT_TIMED_WAIT
            && (state->read_completion.result != MICROS_TTY_RESULT_OK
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
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    read_id = state->pending_read.active
        ? state->pending_read.request_id : state->read_completion.request_id;
    write_id = state->pending_write.active
        ? state->pending_write.request_id : state->write_completion.request_id;
    if (read_id != 0U && read_id == write_id) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    return MICROS_TTY_SERVICE_OK;
}

enum micros_tty_service_error micros_tty_service_validate(
    const struct micros_tty_service_state *state
)
{
    enum micros_tty_service_error error = micros_tty_service_validate_metadata(state);

    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    return micros_tty_state_validate(&state->terminal) == MICROS_TTY_CORE_OK
        ? MICROS_TTY_SERVICE_OK
        : MICROS_TTY_SERVICE_ERROR_INVARIANT;
}

void tty_service_request_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

enum micros_tty_service_error tty_service_prepare_reply(
    uint64_t reply_token,
    uint32_t request_type,
    enum micros_tty_result result,
    uint64_t request_id,
    uint64_t transferred_count,
    struct micros_tty_service_reply_action *action
)
{
    struct micros_tty_service_reply_action candidate;

    tty_service_request_clear_bytes(&candidate, sizeof(candidate));
    if (
        reply_token == 0U
        || micros_tty_build_result(
            request_type, result, request_id, transferred_count, &candidate.message
        ) != MICROS_TTY_CORE_OK
    ) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    candidate.active = true;
    candidate.reply_token = reply_token;
    (void)micros_runtime_memcpy(action, &candidate, sizeof(*action));
    return MICROS_TTY_SERVICE_OK;
}

static enum micros_tty_service_error tty_service_prepare_protocol_reply(
    const struct micros_ipc_message *message,
    enum micros_tty_protocol_status status,
    struct micros_tty_service_reply_action *action
)
{
    enum micros_tty_result result;

    switch (status) {
    case MICROS_TTY_PROTOCOL_BAD_TYPE:
        result = MICROS_TTY_RESULT_BAD_TYPE;
        break;
    case MICROS_TTY_PROTOCOL_BAD_VERSION:
        result = MICROS_TTY_RESULT_BAD_VERSION;
        break;
    case MICROS_TTY_PROTOCOL_MALFORMED:
        result = MICROS_TTY_RESULT_MALFORMED;
        break;
    case MICROS_TTY_PROTOCOL_INVARIANT:
    case MICROS_TTY_PROTOCOL_OK:
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    return tty_service_prepare_reply(
        message->reply_token, message->type, result, 0U, 0U, action
    );
}

enum micros_tty_service_copy_result tty_service_copy_grant(
    const struct micros_tty_service_io *io,
    enum micros_tty_service_copy_direction direction,
    const struct micros_tty_service_state *state,
    micros_grant_t grant,
    uint64_t grant_offset,
    uint8_t *local,
    size_t length
)
{
    if (io == NULL || io->copy == NULL) {
        return MICROS_TTY_SERVICE_COPY_INVARIANT;
    }
    return io->copy(
        io->context, direction, state->vfs_endpoint, grant, grant_offset, local, length
    );
}

enum micros_tty_service_error tty_service_validate_submit(
    const struct micros_tty_service_state *state,
    const struct micros_tty_request *request,
    struct micros_tty_service_reply_action *action
)
{
    if (request->request_id == 0U) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED,
            request->request_id, 0U, action
        );
    }
    if (tty_service_request_id_is_used(state, request->request_id)) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_REQUEST,
            request->request_id, 0U, action
        );
    }
    if (
        request->count == 0U
        || request->count > MICROS_TTY_TRANSFER_MAX
        || UINT64_MAX - request->grant_offset < request->count
    ) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED,
            request->request_id, 0U, action
        );
    }
    return MICROS_TTY_SERVICE_OK;
}

static enum micros_tty_service_error tty_service_handle_cancel(
    struct micros_tty_service_state *state,
    const struct micros_tty_request *request,
    struct micros_tty_service_reply_action *action
)
{
    enum micros_tty_service_error error;
    bool read;
    bool write;

    if (request->request_id == 0U) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED, 0U, 0U, action
        );
    }
    read = state->pending_read.active && state->pending_read.request_id == request->request_id;
    write = state->pending_write.active && state->pending_write.request_id == request->request_id;
    if (!read && !write) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_REQUEST,
            request->request_id, 0U, action
        );
    }
    error = micros_tty_service_validate_metadata(state);
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    if (read) {
        tty_service_request_clear_bytes(&state->pending_read, sizeof(state->pending_read));
    } else {
        tty_service_request_clear_bytes(&state->pending_write, sizeof(state->pending_write));
    }
    return tty_service_prepare_reply(
        request->reply_token, request->type, MICROS_TTY_RESULT_OK,
        request->request_id, 0U, action
    );
}

static enum micros_tty_service_error tty_service_handle_collect(
    struct micros_tty_service_state *state,
    const struct micros_tty_request *request,
    struct micros_tty_service_reply_action *action
)
{
    const struct micros_tty_service_completion *completion;
    enum micros_tty_service_release release;
    enum micros_tty_service_error error;

    if (request->request_id == 0U) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED, 0U, 0U, action
        );
    }
    if (
        (state->pending_read.active && state->pending_read.request_id == request->request_id)
        || (state->pending_write.active && state->pending_write.request_id == request->request_id)
    ) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_PENDING,
            request->request_id, 0U, action
        );
    }
    if (state->read_completion.active && state->read_completion.request_id == request->request_id) {
        completion = &state->read_completion;
        release = MICROS_TTY_SERVICE_RELEASE_READ;
    } else if (
        state->write_completion.active
        && state->write_completion.request_id == request->request_id
    ) {
        completion = &state->write_completion;
        release = MICROS_TTY_SERVICE_RELEASE_WRITE;
    } else {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_REQUEST,
            request->request_id, 0U, action
        );
    }
    error = micros_tty_service_validate_metadata(state);
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    error = tty_service_prepare_reply(
        request->reply_token, request->type, completion->result,
        request->request_id, completion->transferred_count, action
    );
    if (error == MICROS_TTY_SERVICE_OK) {
        micros_tty_result_set_read_timing(
            &action->message, completion->read_timing, completion->deadline
        );
        action->release = release;
        action->release_request_id = request->request_id;
    }
    return error;
}

enum micros_tty_service_error micros_tty_service_commit_reply(
    struct micros_tty_service_state *state,
    struct micros_tty_service_reply_action *action,
    uint64_t *notification
)
{
    struct micros_tty_service_completion *completion;
    enum micros_tty_service_error error;

    if (
        state == NULL
        || action == NULL
        || notification == NULL
        || !action->active
        || action->reply_token == 0U
    ) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    error = micros_tty_service_validate_metadata(state);
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    switch (action->release) {
    case MICROS_TTY_SERVICE_RELEASE_NONE:
        completion = NULL;
        break;
    case MICROS_TTY_SERVICE_RELEASE_READ:
        completion = &state->read_completion;
        break;
    case MICROS_TTY_SERVICE_RELEASE_WRITE:
        completion = &state->write_completion;
        break;
    default:
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (completion != NULL) {
        if (!completion->active || completion->request_id != action->release_request_id) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        tty_service_request_clear_bytes(completion, sizeof(*completion));
    }
    *notification = action->notification_after_reply;
    tty_service_request_clear_bytes(action, sizeof(*action));
    return MICROS_TTY_SERVICE_OK;
}

/* ---- Termios control & service call dispatch ---- */

static enum micros_tty_result output_drain_status(
    struct micros_tty_service_state *state, const struct micros_tty_service_io *io
)
{
    bool drained;

    if (state->pending_write.active) {
        return MICROS_TTY_RESULT_AGAIN;
    }
    if (io == NULL || micros_tty_uart_output_drained(io->uart, io->bus, &state->terminal, &drained)
        != MICROS_TTY_UART_OK) {
        return MICROS_TTY_RESULT_STATE;
    }
    return drained ? MICROS_TTY_RESULT_OK : MICROS_TTY_RESULT_AGAIN;
}

static enum micros_tty_service_error tty_service_handle_termios_ctl(
    struct micros_tty_service_state *state,
    const struct micros_tty_request *request,
    const struct micros_tty_service_io *io,
    struct micros_tty_service_reply_action *action
)
{
    enum micros_tty_service_error metadata = micros_tty_service_validate_metadata(state);

    if (metadata != MICROS_TTY_SERVICE_OK) {
        return metadata;
    }
    if (request->request_id == 0) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED, 0, 0, action
        );
    }
    if (request->type == MICROS_TTY_MESSAGE_GET_TERMIOS) {
        struct micros_termios_wire wire;
        enum micros_tty_service_copy_result copy_res;

        (void)micros_runtime_memcpy(&wire, &state->terminal.ldisc.termios, sizeof(wire));

        if (request->grant == MICROS_GRANT_NONE || request->count != sizeof(wire)
            || request->grant_offset > UINT64_MAX - sizeof(wire)) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED,
                request->request_id, 0, action
            );
        }
        copy_res = tty_service_copy_grant(
            io, MICROS_TTY_SERVICE_COPY_TO_VFS, state,
            request->grant, request->grant_offset, (uint8_t *)&wire, sizeof(wire)
        );
        if (copy_res == MICROS_TTY_SERVICE_COPY_INVARIANT) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        return tty_service_prepare_reply(
            request->reply_token,
            request->type,
            copy_res == MICROS_TTY_SERVICE_COPY_OK ? MICROS_TTY_RESULT_OK : MICROS_TTY_RESULT_GRANT,
            request->request_id,
            copy_res == MICROS_TTY_SERVICE_COPY_OK ? sizeof(wire) : 0,
            action
        );
    }
    if (request->type == MICROS_TTY_MESSAGE_SET_TERMIOS) {
        struct micros_termios_wire wire;
        enum micros_tty_service_copy_result copy_res;
        uint64_t notification = 0;

        if (
            request->grant == MICROS_GRANT_NONE
            || request->count != sizeof(wire)
            || request->grant_offset > UINT64_MAX - sizeof(wire)
            || request->flags > MICROS_TERMIOS_TCSAFLUSH
        ) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED,
                request->request_id, 0, action
            );
        }
        copy_res = tty_service_copy_grant(
            io, MICROS_TTY_SERVICE_COPY_FROM_VFS, state,
            request->grant, request->grant_offset, (uint8_t *)&wire, sizeof(wire)
        );
        if (copy_res == MICROS_TTY_SERVICE_COPY_INVARIANT) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        if (copy_res != MICROS_TTY_SERVICE_COPY_OK) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, MICROS_TTY_RESULT_GRANT,
                request->request_id, 0, action
            );
        }
        if (wire.c_ispeed > MICROS_TERMIOS_B115200 || wire.c_ospeed > MICROS_TERMIOS_B115200) {
            return tty_service_prepare_reply(request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED,
                                             request->request_id, 0, action);
        }
        if (request->flags != MICROS_TERMIOS_TCSANOW) {
            enum micros_tty_result drain = output_drain_status(state, io);

            if (drain != MICROS_TTY_RESULT_OK) {
                return tty_service_prepare_reply(request->reply_token, request->type, drain,
                                                 request->request_id, 0, action);
            }
        }
        bool flush = request->flags == MICROS_TERMIOS_TCSAFLUSH;

        if (flush && micros_tty_uart_flush(io->uart, io->bus, MICROS_TERMIOS_TCIFLUSH) != MICROS_TTY_UART_OK) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        if (flush || ((state->terminal.ldisc.termios.c_lflag ^ wire.c_lflag) & MICROS_TERMIOS_ICANON) != 0) {
            tty_service_request_clear_bytes(state->terminal.input_ticks, sizeof(state->terminal.input_ticks));
        }
        micros_tty_ldisc_set_termios(&state->terminal.ldisc, &wire, flush);
        if (tty_service_prepare_reply(
                request->reply_token, request->type, MICROS_TTY_RESULT_OK,
                request->request_id, 0, action
            ) != MICROS_TTY_SERVICE_OK) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        if (state->pending_read.active) {
            bool timed_wait;

            (void)micros_tty_ldisc_read_ready(&state->terminal.ldisc, state->pending_read.count,
                                             &timed_wait, NULL, NULL);
            if (timed_wait) {
                if (tty_service_start_read_timeout(state, io, &notification) != MICROS_TTY_SERVICE_OK) {
                    return MICROS_TTY_SERVICE_ERROR_INVARIANT;
                }
            } else if (tty_service_complete_read_prevalidated(state, io, &notification) != MICROS_TTY_SERVICE_OK) {
                return MICROS_TTY_SERVICE_ERROR_INVARIANT;
            }
        }
        action->notification_after_reply |= notification;
        return MICROS_TTY_SERVICE_OK;
    }
    if (request->type == MICROS_TTY_MESSAGE_FLUSH) {
        if (request->flags > MICROS_TERMIOS_TCIOFLUSH) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED,
                request->request_id, 0, action
            );
        }
        if (request->flags != MICROS_TERMIOS_TCIFLUSH && state->pending_write.active) {
            return tty_service_prepare_reply(request->reply_token, request->type, MICROS_TTY_RESULT_BUSY,
                                             request->request_id, 0, action);
        }
        if (io == NULL || micros_tty_uart_flush(io->uart, io->bus, request->flags) != MICROS_TTY_UART_OK) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        if (request->flags != MICROS_TERMIOS_TCOFLUSH) {
            micros_tty_ldisc_flush_input(&state->terminal.ldisc);
        }
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_OK,
            request->request_id, 0, action
        );
    }
    if (request->type == MICROS_TTY_MESSAGE_GET_WINSIZE) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_OK,
            request->request_id, micros_winsize_pack(&state->terminal.ldisc.winsize), action
        );
    }
    if (request->type == MICROS_TTY_MESSAGE_SET_WINSIZE) {
        uint64_t previous = micros_winsize_pack(&state->terminal.ldisc.winsize);

        state->terminal.ldisc.winsize = micros_winsize_unpack(request->count);
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_OK,
            request->request_id, request->count != previous ? 1 : 0, action
        );
    }
    if (request->type == MICROS_TTY_MESSAGE_DRAIN) {
        return tty_service_prepare_reply(request->reply_token, request->type, output_drain_status(state, io),
                                         request->request_id, 0, action);
    }
    if (request->type == MICROS_TTY_MESSAGE_CLOCK) {
        if (io == NULL || io->clock_read == NULL) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_OK,
            request->request_id, io->clock_read(io->context), action
        );
    }
    if (request->type == MICROS_TTY_MESSAGE_POLL) {
        uint64_t ready = (
            state->terminal.read_staging_length != 0
            || state->terminal.read_staging_eof
            || micros_tty_read_is_ready(&state->terminal, 1, false)
        ) ? 1 : 0;

        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_OK,
            request->request_id, ready, action
        );
    }
    if (request->type == MICROS_TTY_MESSAGE_FLOW) {
        uint64_t notification = 0;

        if (request->flags > MICROS_TERMIOS_TCION) {
            return tty_service_prepare_reply(
                request->reply_token, request->type, MICROS_TTY_RESULT_MALFORMED,
                request->request_id, 0, action
            );
        }
        if (io == NULL) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        if (request->flags == MICROS_TERMIOS_TCOOFF || request->flags == MICROS_TERMIOS_TCOON) {
            bool stop = request->flags == MICROS_TERMIOS_TCOOFF;

            state->terminal.ldisc.output_stopped = stop;
            if (micros_tty_uart_set_output_stopped(io->uart, io->bus, &state->terminal, stop) != MICROS_TTY_UART_OK) {
                return MICROS_TTY_SERVICE_ERROR_INVARIANT;
            }
            if (!stop && state->pending_write.active
                && tty_service_complete_write_prevalidated(state, io, &notification) != MICROS_TTY_SERVICE_OK) {
                return MICROS_TTY_SERVICE_ERROR_INVARIANT;
            }
        } else {
            uint8_t ch = state->terminal.ldisc.termios.c_cc[
                request->flags == MICROS_TERMIOS_TCIOFF ? MICROS_TERMIOS_VSTOP : MICROS_TERMIOS_VSTART
            ];

            if (ch != MICROS_TERMIOS_VDISABLE) {
                struct micros_tty_uart_output_effects out;

                if (micros_tty_uart_echo(io->uart, io->bus, 0, ch, &out) != MICROS_TTY_UART_OK
                    || out.consumed_source > 1
                    || micros_tty_record_receive_status(&state->terminal, out.receive_errors, 0) != MICROS_TTY_CORE_OK
                    || micros_tty_record_echo_drop(&state->terminal, out.consumed_source == 0) != MICROS_TTY_CORE_OK) {
                    return MICROS_TTY_SERVICE_ERROR_INVARIANT;
                }
            }
        }
        if (tty_service_prepare_reply(
                request->reply_token, request->type, MICROS_TTY_RESULT_OK,
                request->request_id, 0, action
            ) != MICROS_TTY_SERVICE_OK) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        action->notification_after_reply |= notification;
        return MICROS_TTY_SERVICE_OK;
    }
    return MICROS_TTY_SERVICE_ERROR_INVARIANT;
}

enum micros_tty_service_error micros_tty_service_initialize(
    struct micros_tty_service_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t vfs_endpoint
)
{
    if (
        state == NULL
        || !tty_service_endpoint_is_valid(self_endpoint)
        || vfs_endpoint == MICROS_ENDPOINT_ANY
    ) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    tty_service_request_clear_bytes(state, sizeof(*state));
    state->initialization_magic =
        MICROS_TTY_SERVICE_INITIALIZATION_MAGIC;
    state->self_endpoint = self_endpoint;
    state->vfs_endpoint = vfs_endpoint;
    if (
        micros_tty_state_initialize(&state->terminal)
            != MICROS_TTY_CORE_OK
    ) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    return MICROS_TTY_SERVICE_OK;
}

enum micros_tty_service_error micros_tty_service_commit_ownership(
    struct micros_tty_service_state *state
)
{
    enum micros_tty_service_error error;

    if (state == NULL) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    error = micros_tty_service_validate(state);
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    if (state->owned) {
        return MICROS_TTY_SERVICE_ERROR_STATE;
    }
    state->owned = true;
    return MICROS_TTY_SERVICE_OK;
}

enum micros_tty_service_error micros_tty_service_handle_call(
    struct micros_tty_service_state *state,
    const struct micros_ipc_message *message,
    const struct micros_tty_service_io *io,
    struct micros_tty_service_reply_action *action
)
{
    struct micros_tty_request request;
    enum micros_tty_protocol_status status;
    enum micros_tty_service_error error;
    uint64_t notification = 0;

    if (
        state == NULL
        || message == NULL
        || action == NULL
        || message->reply_token == 0
        || (message->type & MICROS_IPC_TYPE_KERNEL_MASK) != 0
    ) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    tty_service_request_clear_bytes(action, sizeof(*action));
    status = micros_tty_decode_request(message, &request);
    if (status != MICROS_TTY_PROTOCOL_OK) {
        return status == MICROS_TTY_PROTOCOL_INVARIANT
            ? MICROS_TTY_SERVICE_ERROR_INVARIANT
            : tty_service_prepare_protocol_reply(message, status, action);
    }
    if (request.source != state->vfs_endpoint) {
        return tty_service_prepare_reply(
            request.reply_token,
            request.type,
            MICROS_TTY_RESULT_CALLER,
            request.request_id,
            0,
            action
        );
    }
    if (!state->owned) {
        return tty_service_prepare_reply(
            request.reply_token,
            request.type,
            MICROS_TTY_RESULT_STATE,
            request.request_id,
            0,
            action
        );
    }
    switch (request.type) {
    case MICROS_TTY_MESSAGE_SUBMIT_READ:
        error = tty_service_handle_submit_read(state, &request, io, action);
        break;
    case MICROS_TTY_MESSAGE_SUBMIT_WRITE:
        error = tty_service_handle_submit_write(state, &request, io, action);
        break;
    case MICROS_TTY_MESSAGE_CANCEL:
        return tty_service_handle_cancel(state, &request, action);
    case MICROS_TTY_MESSAGE_COLLECT:
        return tty_service_handle_collect(state, &request, action);
    case MICROS_TTY_MESSAGE_GET_TERMIOS:
    case MICROS_TTY_MESSAGE_SET_TERMIOS:
    case MICROS_TTY_MESSAGE_FLUSH:
    case MICROS_TTY_MESSAGE_GET_WINSIZE:
    case MICROS_TTY_MESSAGE_SET_WINSIZE:
    case MICROS_TTY_MESSAGE_DRAIN:
    case MICROS_TTY_MESSAGE_FLOW:
    case MICROS_TTY_MESSAGE_CLOCK:
    case MICROS_TTY_MESSAGE_POLL:
        return tty_service_handle_termios_ctl(state, &request, io, action);
    default:
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    if (action->active && (action->message.payload[8] | action->message.payload[9]
                          | action->message.payload[10] | action->message.payload[11]) == 0) {
        error = request.type == MICROS_TTY_MESSAGE_SUBMIT_READ
            ? tty_service_complete_write_prevalidated(state, io, &notification)
            : tty_service_complete_read_prevalidated(state, io, &notification);
        if (error != MICROS_TTY_SERVICE_OK) {
            return error;
        }
        action->notification_after_reply |= notification;
    }
    return MICROS_TTY_SERVICE_OK;
}
