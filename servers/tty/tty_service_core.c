#include "tty_service_internal.h"

#include <stddef.h>
#include <stdint.h>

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
        struct micros_termios_wire wire = state->terminal.ldisc.termios;
        enum micros_tty_service_copy_result copy_res;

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
            } else if (micros_tty_service_complete_read(state, io, &notification) != MICROS_TTY_SERVICE_OK) {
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
                && micros_tty_service_complete_write(state, io, &notification) != MICROS_TTY_SERVICE_OK) {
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
            ? micros_tty_service_complete_write(state, io, &notification)
            : micros_tty_service_complete_read(state, io, &notification);
        if (error != MICROS_TTY_SERVICE_OK) {
            return error;
        }
        action->notification_after_reply |= notification;
    }
    return MICROS_TTY_SERVICE_OK;
}
