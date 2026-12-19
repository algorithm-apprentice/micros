#include "tty_service_internal.h"
#include "lib/runtime/memory.h"

#include <stddef.h>
#include <stdint.h>

static uint64_t read_deadline(const struct micros_tty_service_io *io, uint8_t time)
{
    return io->clock_read(io->context) + time * MICROS_TTY_TICKS_PER_DECISECOND;
}

static void tty_service_publish_read_completion(
    struct micros_tty_service_state *state,
    enum micros_tty_result result,
    uint64_t transferred_count,
    uint16_t timing,
    uint64_t deadline
)
{
    state->read_completion =
        (struct micros_tty_service_completion){
            .active = true,
            .read_timing = timing,
            .result = result,
            .request_id = state->pending_read.request_id,
            .transferred_count = transferred_count,
            .deadline = deadline,
        };
    tty_service_request_clear_bytes(
        &state->pending_read,
        sizeof(state->pending_read)
    );
}

enum micros_tty_service_error tty_service_start_read_timeout(
    struct micros_tty_service_state *state, const struct micros_tty_service_io *io, uint64_t *notification
)
{
    if (io == NULL || io->clock_read == NULL) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    uint8_t time = state->terminal.ldisc.termios.c_cc[MICROS_TERMIOS_VTIME];

    tty_service_publish_read_completion(state, MICROS_TTY_RESULT_TIMED_WAIT, 0, time, read_deadline(io, time));
    *notification = MICROS_TTY_EVENT_COMPLETION;
    return MICROS_TTY_SERVICE_OK;
}

/* Inspect only the prefix this read can consume. Unstamped bytes predate the
 * active timed mode; treat them as available when first examined. */
static size_t read_eligible_prefix(
    const struct micros_tty_state *terminal, size_t count, uint64_t now, uint64_t deadline,
    uint64_t interval, uint64_t admitted_at, uint64_t *last_arrival
)
{
    const struct micros_tty_ldisc *line = &terminal->ldisc;
    size_t eligible = 0;

    while (eligible < count && eligible < line->input_count) {
        size_t slot = (line->input_head + eligible) % MICROS_TTY_INPUT_CAPACITY;
        uint64_t arrival = terminal->input_ticks[slot];

        arrival = arrival == 0 ? now : arrival;
        if (arrival < admitted_at) {
            arrival = admitted_at;
        }
        if (deadline != 0 && arrival >= deadline) {
            break;
        }
        if (eligible != 0 && arrival < *last_arrival) {
            arrival = *last_arrival;
        }
        *last_arrival = arrival;
        if (interval != 0) {
            deadline = arrival + interval;
        }
        ++eligible;
    }
    return eligible;
}

enum micros_tty_service_error tty_service_complete_read_prevalidated(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    uint64_t *notification
)
{
    enum micros_tty_service_copy_result copy_result;
    enum micros_tty_core_error core_error;
    uint64_t staged_count;

    *notification = 0;
    if (
        !state->pending_read.active
        || (state->pending_read.deadline == 0
            && !micros_tty_read_is_ready(&state->terminal, state->pending_read.count,
                                        state->pending_read.nonblocking))
    ) {
        return MICROS_TTY_SERVICE_OK;
    }
    const struct micros_termios_wire *attrs = &state->terminal.ldisc.termios;
    uint8_t time = attrs->c_cc[MICROS_TERMIOS_VTIME];
    uint8_t minimum = attrs->c_cc[MICROS_TERMIOS_VMIN];
    bool timed_poll = state->pending_read.deadline != 0;
    bool interbyte = !state->pending_read.nonblocking && (attrs->c_lflag & MICROS_TERMIOS_ICANON) == 0
        && time != 0 && minimum != 0;
    uint8_t interval = timed_poll ? state->pending_read.interval : (interbyte ? time : 0);
    uint64_t count = state->pending_read.count;
    uint64_t arrival = 0;

    if (timed_poll || interbyte) {
        if (io == NULL || io->clock_read == NULL) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        /* A pending timed poll belongs to the noncanonical mode that started it. */
        count = (attrs->c_lflag & MICROS_TERMIOS_ICANON) != 0 ? 0 : read_eligible_prefix(
            &state->terminal, count, io->clock_read(io->context), state->pending_read.deadline,
            interval * MICROS_TTY_TICKS_PER_DECISECOND, state->pending_read.admitted_at, &arrival
        );
        if (count == 0) {
            tty_service_publish_read_completion(state, MICROS_TTY_RESULT_OK, 0, 0, 0);
            *notification = MICROS_TTY_EVENT_COMPLETION;
            return MICROS_TTY_SERVICE_OK;
        }
    }
    core_error = micros_tty_read_stage(
        &state->terminal,
        count,
        state->pending_read.nonblocking,
        &staged_count
    );
    if (core_error != MICROS_TTY_CORE_OK) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (staged_count == 0) {
        if (state->terminal.read_staging_eof) {
            copy_result = tty_service_copy_grant(
                io, MICROS_TTY_SERVICE_COPY_TO_VFS, state, state->pending_read.grant,
                state->pending_read.grant_offset + state->pending_read.count, NULL, 0
            );
        } else {
            tty_service_publish_read_completion(state, MICROS_TTY_RESULT_OK, 0, 0, 0);
            *notification = MICROS_TTY_EVENT_COMPLETION;
            return MICROS_TTY_SERVICE_OK;
        }
    } else {
        copy_result = tty_service_copy_grant(
            io,
            MICROS_TTY_SERVICE_COPY_TO_VFS,
            state,
            state->pending_read.grant,
            state->pending_read.grant_offset,
            state->terminal.read_staging,
            (size_t)staged_count
        );
    }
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
            0, 0, 0
        );
    } else {
        if (
            micros_tty_read_commit(&state->terminal)
                != MICROS_TTY_CORE_OK
        ) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        uint16_t timing = 0;
        uint64_t deadline = timed_poll && staged_count != 0 ? arrival : 0;

        if (interbyte && staged_count < minimum && staged_count < state->pending_read.count) {
            timing = (uint16_t)micros_termios_read_timing(minimum, time);
            deadline = arrival + time * MICROS_TTY_TICKS_PER_DECISECOND;
        }
        tty_service_publish_read_completion(state, MICROS_TTY_RESULT_OK, staged_count, timing, deadline);
    }
    *notification = MICROS_TTY_EVENT_COMPLETION;
    return MICROS_TTY_SERVICE_OK;
}

enum micros_tty_service_error micros_tty_service_complete_read(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    uint64_t *notification
)
{
    enum micros_tty_service_error service_error;

    if (state == NULL || notification == NULL) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    *notification = 0;
    service_error = micros_tty_service_validate_metadata(state);
    if (service_error != MICROS_TTY_SERVICE_OK) {
        return service_error;
    }
    return tty_service_complete_read_prevalidated(state, io, notification);
}

enum micros_tty_service_error micros_tty_service_receive_byte(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    uint8_t byte,
    uint64_t arrival,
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
    const struct micros_tty_ldisc *ld = &state->terminal.ldisc;
    if (ld->input_count > previous_count) {
        size_t index = (ld->input_head + previous_count) % MICROS_TTY_INPUT_CAPACITY;

        state->terminal.input_ticks[index] = arrival;
    }
    if (effects.output_flow_changed) {
        if (micros_tty_uart_set_output_stopped(
                io->uart, io->bus, &state->terminal, state->terminal.ldisc.output_stopped
            ) != MICROS_TTY_UART_OK) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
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
    if (effects.output_flow_changed && !state->terminal.ldisc.output_stopped && state->pending_write.active) {
        uint64_t write_notification = 0;

        error = tty_service_complete_write_prevalidated(state, io, &write_notification);
        if (error != MICROS_TTY_SERVICE_OK) {
            return error;
        }
        *notification |= write_notification;
    }
    *notification |= effects.signal_event;
    if (previous_count < MICROS_TTY_INPUT_CAPACITY && state->terminal.ldisc.input_count == MICROS_TTY_INPUT_CAPACITY) {
        uint64_t read_notification = 0;

        error = tty_service_complete_read_prevalidated(state, io, &read_notification);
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
    uint64_t admitted_at = 0;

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
    if (request->deadline != 0) {
        if (io == NULL || io->clock_read == NULL) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        if (state->terminal.ldisc.input_count == 0
            && (state->terminal.ldisc.termios.c_lflag & MICROS_TERMIOS_ICANON) == 0
            && io->clock_read(io->context) < request->deadline) {
            return tty_service_prepare_reply(request->reply_token, request->type, MICROS_TTY_RESULT_AGAIN,
                                             request->request_id, 0, action);
        }
    } else if (!micros_tty_read_is_ready(&state->terminal, request->count, nonblocking)) {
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
                if (io == NULL || io->clock_read == NULL) {
                    return MICROS_TTY_SERVICE_ERROR_INVARIANT;
                }
                micros_tty_result_set_read_timing(&action->message, time, read_deadline(io, time));
            }
            return error;
        }
    }
    const struct micros_termios_wire *attrs = &state->terminal.ldisc.termios;
    if (!nonblocking && (attrs->c_lflag & MICROS_TERMIOS_ICANON) == 0
        && attrs->c_cc[MICROS_TERMIOS_VMIN] != 0 && attrs->c_cc[MICROS_TERMIOS_VTIME] != 0) {
        if (io == NULL || io->clock_read == NULL) {
            return MICROS_TTY_SERVICE_ERROR_INVARIANT;
        }
        admitted_at = io->clock_read(io->context);
    }
    tty_service_request_clear_bytes(&state->pending_read, sizeof(state->pending_read));
    state->pending_read.active = true;
    state->pending_read.nonblocking = nonblocking;
    state->pending_read.request_id = request->request_id;
    state->pending_read.grant = request->grant;
    state->pending_read.grant_offset = request->grant_offset;
    state->pending_read.count = request->count;
    state->pending_read.deadline = request->deadline;
    state->pending_read.admitted_at = admitted_at;
    state->pending_read.interval = request->interval;
    error = tty_service_complete_read_prevalidated(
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

/* ---- Write submission & completion ---- */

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
            .transferred_count = result == MICROS_TTY_SERVICE_COPY_REJECTED ? 0U : request->count,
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
        if (count == 0U) {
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
            micros_tty_uart_commit_output(
                io->uart, io->bus, state->terminal.ldisc.termios.c_oflag, count, &effects
            ) != MICROS_TTY_UART_OK
            || effects.consumed_source > count
            || micros_tty_record_receive_status(&state->terminal, effects.receive_errors, 0U)
                != MICROS_TTY_CORE_OK
        ) {
            return MICROS_TTY_SERVICE_COPY_INVARIANT;
        }
        if (effects.consumed_source == 0U) {
            return MICROS_TTY_SERVICE_COPY_OK;
        }
        request->consumed += effects.consumed_source;
    }
    return MICROS_TTY_SERVICE_COPY_OK;
}

enum micros_tty_service_error tty_service_complete_write_prevalidated(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    uint64_t *notification
)
{
    enum micros_tty_service_copy_result result;

    *notification = 0U;
    if (!state->pending_write.active) {
        return MICROS_TTY_SERVICE_OK;
    }
    if (!tty_service_io_is_valid(state, io)) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    result = progress_write(state, io, &state->pending_write);
    if (result == MICROS_TTY_SERVICE_COPY_INVARIANT) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (result == MICROS_TTY_SERVICE_COPY_REJECTED
        || state->pending_write.consumed == state->pending_write.count) {
        publish_write_completion(state, &state->pending_write, result);
        tty_service_request_clear_bytes(&state->pending_write, sizeof(state->pending_write));
        *notification = MICROS_TTY_EVENT_COMPLETION;
    }
    return MICROS_TTY_SERVICE_OK;
}

enum micros_tty_service_error micros_tty_service_complete_write(
    struct micros_tty_service_state *state,
    const struct micros_tty_service_io *io,
    uint64_t *notification
)
{
    enum micros_tty_service_error error;

    if (state == NULL || notification == NULL) {
        return MICROS_TTY_SERVICE_ERROR_ARGUMENT;
    }
    *notification = 0U;
    error = micros_tty_service_validate_metadata(state);
    if (error != MICROS_TTY_SERVICE_OK || !state->pending_write.active) {
        return error;
    }
    return tty_service_complete_write_prevalidated(state, io, notification);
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
            request->reply_token, request->type, MICROS_TTY_RESULT_BUSY,
            request->request_id, 0U, action
        );
    }
    result = tty_service_copy_grant(
        io, MICROS_TTY_SERVICE_COPY_FROM_VFS, state, request->grant,
        request->grant_offset + request->count, NULL, 0U
    );
    if (result != MICROS_TTY_SERVICE_COPY_OK && result != MICROS_TTY_SERVICE_COPY_REJECTED) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (result == MICROS_TTY_SERVICE_COPY_REJECTED) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_GRANT,
            request->request_id, 0U, action
        );
    }
    error = micros_tty_service_validate_metadata(state);
    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    if (!tty_service_io_is_valid(state, io)) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    tty_service_request_clear_bytes(&candidate, sizeof(candidate));
    candidate.active = true;
    candidate.request_id = request->request_id;
    candidate.grant = request->grant;
    candidate.grant_offset = request->grant_offset;
    candidate.count = request->count;
    result = progress_write(state, io, &candidate);
    if (result == MICROS_TTY_SERVICE_COPY_INVARIANT) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    if (result == MICROS_TTY_SERVICE_COPY_REJECTED && candidate.consumed == 0U) {
        return tty_service_prepare_reply(
            request->reply_token, request->type, MICROS_TTY_RESULT_GRANT,
            request->request_id, 0U, action
        );
    }
    completed = result == MICROS_TTY_SERVICE_COPY_REJECTED || candidate.consumed == candidate.count;
    if (completed) {
        publish_write_completion(state, &candidate, result);
    } else {
        (void)micros_runtime_memcpy(&state->pending_write, &candidate, sizeof(state->pending_write));
    }
    error = tty_service_prepare_reply(
        request->reply_token, request->type, MICROS_TTY_RESULT_OK,
        request->request_id, 0U, action
    );
    if (error == MICROS_TTY_SERVICE_OK && completed) {
        action->notification_after_reply = MICROS_TTY_EVENT_COMPLETION;
    }
    return error;
}
