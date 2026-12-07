#include "tty_service_internal.h"

#include <stddef.h>
#include <stdint.h>

void tty_service_publish_read_completion(
    struct micros_tty_service_state *state,
    enum micros_tty_result result,
    uint64_t transferred_count
)
{
    const struct micros_termios_wire *termios = &state->terminal.ldisc.termios;
    uint8_t minimum = termios->c_cc[MICROS_TERMIOS_VMIN];
    uint8_t time = termios->c_cc[MICROS_TERMIOS_VTIME];
    uint16_t timing = 0;

    if (result == MICROS_TTY_RESULT_OK && transferred_count != 0
        && !state->pending_read.nonblocking && (termios->c_lflag & MICROS_TERMIOS_ICANON) == 0
        && transferred_count < minimum && transferred_count < state->pending_read.count) {
        timing = time == 0 ? 0 : (uint16_t)micros_termios_read_timing(minimum, time);
    } else if (result == MICROS_TTY_RESULT_TIMED_WAIT) {
        timing = time;
    }
    state->read_completion =
        (struct micros_tty_service_completion){
            .active = true,
            .read_timing = timing,
            .result = result,
            .request_id = state->pending_read.request_id,
            .transferred_count = transferred_count,
        };
    tty_service_request_clear_bytes(
        &state->pending_read,
        sizeof(state->pending_read)
    );
}

enum micros_tty_service_error micros_tty_service_complete_read(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    uint64_t *notification
)
{
    enum micros_tty_service_copy_result copy_result;
    enum micros_tty_service_error service_error;
    enum micros_tty_core_error core_error;
    uint64_t staged_count;

    if (state == NULL || notification == NULL) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    *notification = 0;
    service_error = micros_tty_service_validate_metadata(state);
    if (service_error != MICROS_TTY_SERVICE_OK) {
        return service_error;
    }
    if (
        !state->pending_read.active
        || !micros_tty_read_is_ready(&state->terminal, state->pending_read.count,
                                     state->pending_read.nonblocking)
    ) {
        return MICROS_TTY_SERVICE_OK;
    }
    core_error = micros_tty_read_stage(
        &state->terminal,
        state->pending_read.count,
        state->pending_read.nonblocking,
        &staged_count
    );
    if (core_error != MICROS_TTY_CORE_OK) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (staged_count == 0) {
        if (state->terminal.read_staging_eof) {
            if (micros_tty_read_commit(&state->terminal) != MICROS_TTY_CORE_OK) {
                return MICROS_TTY_SERVICE_ERROR_INVARIANT;
            }
        }
        tty_service_publish_read_completion(state, MICROS_TTY_RESULT_OK, 0);
        *notification = MICROS_TTY_EVENT_COMPLETION;
        return micros_tty_service_validate_metadata(state);
    }
    copy_result = tty_service_copy_grant(
        io,
        MICROS_TTY_SERVICE_COPY_TO_VFS,
        state,
        state->pending_read.grant,
        state->pending_read.grant_offset,
        state->terminal.read_staging,
        (size_t)staged_count
    );
    if (copy_result == MICROS_TTY_SERVICE_COPY_INVARIANT) {
        (void)micros_tty_read_discard(&state->terminal);
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (copy_result == MICROS_TTY_SERVICE_COPY_REJECTED) {
        if (
            micros_tty_read_discard(&state->terminal)
                != MICROS_TTY_CORE_OK
        ) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        tty_service_publish_read_completion(
            state,
            MICROS_TTY_RESULT_GRANT,
            0
        );
    } else {
        if (
            micros_tty_read_commit(&state->terminal)
                != MICROS_TTY_CORE_OK
        ) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        tty_service_publish_read_completion(
            state,
            MICROS_TTY_RESULT_OK,
            staged_count
        );
    }
    *notification = MICROS_TTY_EVENT_COMPLETION;
    return micros_tty_service_validate_metadata(state);
}

enum micros_tty_service_error micros_tty_service_receive_byte(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    uint8_t byte,
    uint64_t *notification
)
{
    struct micros_tty_effects effects;
    enum micros_tty_service_error error;
    uint16_t previous_count;

    if (state == NULL || notification == NULL) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    *notification = 0;
    error = micros_tty_service_validate_metadata(state);
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    if (!state->owned) {
        return MICROS_TTY_SERVICE_ERROR_STATE;
    }
    if (!tty_service_io_is_valid(state, io)) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    previous_count = state->terminal.ldisc.input_count;
    if (micros_tty_receive_byte(&state->terminal, byte, &effects) != MICROS_TTY_CORE_OK
        || effects.echo_count > sizeof(effects.echo)) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    for (size_t index = 0; index < effects.echo_count; ++index) {
        struct micros_tty_uart_output_effects output;
        uint64_t dropped;
        uint32_t oflag = state->terminal.ldisc.termios.c_oflag;
        uint8_t byte_echoed = effects.echo[index];

        if (micros_tty_uart_echo(io->uart, io->bus, oflag, byte_echoed, &output) != MICROS_TTY_UART_OK
            || output.consumed_source > 1) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        dropped = output.consumed_source == 0;
        if (dropped != 0 && byte_echoed == '\n'
            && (oflag & MICROS_TERMIOS_DEFAULT_OFLAG) == MICROS_TERMIOS_DEFAULT_OFLAG) {
            ++dropped;
        }
        if (micros_tty_record_receive_status(&state->terminal, output.receive_errors, 0) != MICROS_TTY_CORE_OK
            || micros_tty_record_echo_drop(&state->terminal, dropped) != MICROS_TTY_CORE_OK) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
    }
    *notification = effects.signal_event;
    if (previous_count < MICROS_TTY_INPUT_CAPACITY && state->terminal.ldisc.input_count == MICROS_TTY_INPUT_CAPACITY) {
        uint64_t read_notification = 0;

        error = micros_tty_service_complete_read(state, io, &read_notification);
        *notification |= read_notification;
        return error;
    }
    return MICROS_TTY_SERVICE_OK;
}

enum micros_tty_service_error tty_service_handle_submit_read(
    struct micros_tty_service_state *state,
    const struct micros_tty_request *request,
    const struct micros_tty_service_io *io,
    struct micros_tty_service_reply_action *action
)
{
    enum micros_tty_service_copy_result copy_result;
    enum micros_tty_service_error error;
    uint64_t notification;
    bool nonblocking = (request->flags & MICROS_TTY_READ_FLAG_NONBLOCK) != 0;

    error = tty_service_validate_submit(state, request, action);
    if (error != MICROS_TTY_SERVICE_OK || action->active) {
        return error;
    }
    if (
        state->pending_read.active
        || state->read_completion.active
    ) {
        return tty_service_prepare_reply(
            request->reply_token,
            request->type,
            MICROS_TTY_RESULT_BUSY,
            request->request_id,
            0,
            action
        );
    }
    copy_result = tty_service_copy_grant(
        io,
        MICROS_TTY_SERVICE_COPY_TO_VFS,
        state,
        request->grant,
        request->grant_offset + request->count,
        NULL,
        0
    );
    if (copy_result == MICROS_TTY_SERVICE_COPY_INVARIANT) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (copy_result == MICROS_TTY_SERVICE_COPY_REJECTED) {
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
    if (!micros_tty_read_is_ready(&state->terminal, request->count, nonblocking)) {
        bool timed_wait;
        uint8_t time;

        (void)micros_tty_ldisc_read_ready(&state->terminal.ldisc, request->count, &timed_wait, NULL, &time);
        if (nonblocking || timed_wait) {
            error = tty_service_prepare_reply(
                request->reply_token, request->type,
                nonblocking ? MICROS_TTY_RESULT_AGAIN : MICROS_TTY_RESULT_TIMED_WAIT,
                request->request_id, 0, action
            );
            if (error == MICROS_TTY_SERVICE_OK && !nonblocking) {
                micros_tty_result_set_read_timing(&action->message, time);
            }
            return error;
        }
    }
    state->pending_read =
        (struct micros_tty_service_request){
            .active = true,
            .nonblocking = nonblocking,
            .request_id = request->request_id,
            .grant = request->grant,
            .grant_offset = request->grant_offset,
            .count = request->count,
        };
    error = micros_tty_service_complete_read(
        state,
        io,
        &notification
    );
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    error = tty_service_prepare_reply(
        request->reply_token,
        request->type,
        MICROS_TTY_RESULT_OK,
        request->request_id,
        0,
        action
    );
    if (error == MICROS_TTY_SERVICE_OK) {
        action->notification_after_reply = notification;
    }
    return error;
}
