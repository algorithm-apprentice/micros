#include "tty_service_internal.h"

#include <stddef.h>
#include <stdint.h>

static void publish_write_completion(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_write_request *request,
    enum micros_tty_service_copy_result result
)
{
    state->write_completion =
        (struct micros_tty_service_completion){
            .active = true,
            .result = result == MICROS_TTY_SERVICE_COPY_REJECTED
                ? MICROS_TTY_RESULT_GRANT : MICROS_TTY_RESULT_OK,
            .request_id = request->request_id,
            .transferred_count = result == MICROS_TTY_SERVICE_COPY_REJECTED ? 0 : request->count,
        };
}

static enum micros_tty_service_copy_result progress_write(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    struct micros_tty_service_write_request *request
)
{
    while (request->consumed < request->count) {
        struct micros_tty_uart_output_effects effects;
        enum micros_tty_service_copy_result result;
        uint8_t *span;
        size_t count;

        if (micros_tty_uart_output_span(io->uart, &span, &count) != MICROS_TTY_UART_OK) {
            return MICROS_TTY_SERVICE_COPY_INVARIANT;
        }
        if (count == 0) {
            return MICROS_TTY_SERVICE_COPY_OK;
        }
        if (count > request->count - request->consumed) {
            count = (size_t)(request->count - request->consumed);
        }
        result = tty_service_copy_grant(
            io, MICROS_TTY_SERVICE_COPY_FROM_VFS, state, request->grant,
            request->grant_offset + request->consumed, span, count
        );
        if (result != MICROS_TTY_SERVICE_COPY_OK) {
            return result == MICROS_TTY_SERVICE_COPY_REJECTED
                ? result : MICROS_TTY_SERVICE_COPY_INVARIANT;
        }
        if (
            micros_tty_uart_commit_output(io->uart, io->bus, state->terminal.ldisc.termios.c_oflag,
                                          count, &effects) != MICROS_TTY_UART_OK
            || effects.consumed_source > count
            || micros_tty_record_receive_status(&state->terminal, effects.receive_errors, 0) != MICROS_TTY_CORE_OK
        ) {
            return MICROS_TTY_SERVICE_COPY_INVARIANT;
        }
        if (effects.consumed_source == 0) {
            return MICROS_TTY_SERVICE_COPY_OK;
        }
        request->consumed += effects.consumed_source;
    }
    return MICROS_TTY_SERVICE_COPY_OK;
}

enum micros_tty_service_error micros_tty_service_complete_write(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    uint64_t *notification
)
{
    enum micros_tty_service_copy_result result;
    enum micros_tty_service_error error;

    if (state == NULL || notification == NULL) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    *notification = 0;
    error = micros_tty_service_validate_metadata(state);
    if (error != MICROS_TTY_SERVICE_OK || !state->pending_write.active) {
        return error;
    }
    if (!tty_service_io_is_valid(state, io)) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    result = progress_write(state, io, &state->pending_write);
    if (result == MICROS_TTY_SERVICE_COPY_INVARIANT) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (result == MICROS_TTY_SERVICE_COPY_REJECTED || state->pending_write.consumed == state->pending_write.count) {
        publish_write_completion(state, &state->pending_write, result);
        tty_service_request_clear_bytes(&state->pending_write, sizeof(state->pending_write));
        *notification = MICROS_TTY_EVENT_COMPLETION;
    }
    return micros_tty_service_validate_metadata(state);
}

enum micros_tty_service_error tty_service_handle_submit_write(
    struct micros_tty_service_state *state,
    const struct micros_tty_request *request,
    const struct micros_tty_service_io *io,
    struct micros_tty_service_reply_action *action
)
{
    struct micros_tty_service_write_request candidate;
    enum micros_tty_service_copy_result result;
    enum micros_tty_service_error error;
    bool completed;

    error = tty_service_validate_submit(state, request, action);
    if (error != MICROS_TTY_SERVICE_OK || action->active) {
        return error;
    }
    if (state->pending_write.active || state->write_completion.active) {
        error = micros_tty_service_validate_metadata(state);
        if (error != MICROS_TTY_SERVICE_OK) {
            return error;
        }
        return tty_service_prepare_reply(
            request->reply_token,
            request->type,
            MICROS_TTY_RESULT_BUSY,
            request->request_id,
            0,
            action
        );
    }
    result = tty_service_copy_grant(
        io,
        MICROS_TTY_SERVICE_COPY_FROM_VFS,
        state,
        request->grant,
        request->grant_offset + request->count,
        NULL,
        0
    );
    if (result != MICROS_TTY_SERVICE_COPY_OK && result != MICROS_TTY_SERVICE_COPY_REJECTED) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (result == MICROS_TTY_SERVICE_COPY_REJECTED) {
        return tty_service_prepare_reply(
            request->reply_token,
            request->type,
            MICROS_TTY_RESULT_GRANT,
            request->request_id,
            0,
            action
        );
    }
    error = micros_tty_service_validate_metadata(state);
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    if (!tty_service_io_is_valid(state, io)) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    candidate = (struct micros_tty_service_write_request){
        .active = true, .request_id = request->request_id, .grant = request->grant,
        .grant_offset = request->grant_offset, .count = request->count,
    };
    result = progress_write(state, io, &candidate);
    if (result == MICROS_TTY_SERVICE_COPY_INVARIANT) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (result == MICROS_TTY_SERVICE_COPY_REJECTED && candidate.consumed == 0) {
        return tty_service_prepare_reply(
            request->reply_token,
            request->type,
            MICROS_TTY_RESULT_GRANT,
            request->request_id,
            0,
            action
        );
    }
    completed = result == MICROS_TTY_SERVICE_COPY_REJECTED || candidate.consumed == candidate.count;
    if (completed) {
        publish_write_completion(state, &candidate, result);
    } else {
        state->pending_write = candidate;
    }
    error = tty_service_prepare_reply(
        request->reply_token, request->type, MICROS_TTY_RESULT_OK, request->request_id, 0, action
    );
    if (error == MICROS_TTY_SERVICE_OK && completed) {
        action->notification_after_reply = MICROS_TTY_EVENT_COMPLETION;
    }
    return error;
}
