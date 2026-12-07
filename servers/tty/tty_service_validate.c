#include "tty_service_internal.h"

#include <stddef.h>
#include <stdint.h>

bool tty_service_endpoint_is_valid(micros_endpoint_t endpoint)
{
    return (
        endpoint != MICROS_ENDPOINT_NONE
        && endpoint != MICROS_ENDPOINT_ANY
    );
}

static bool tty_service_request_is_clear(
    const struct micros_tty_service_request *request
)
{
    return (
        !request->active
        && !request->nonblocking
        && request->request_id == 0
        && request->grant == 0
        && request->grant_offset == 0
        && request->count == 0
        && request->deadline == 0
        && request->admitted_at == 0 && request->interval == 0
    );
}

static bool tty_service_completion_is_clear(
    const struct micros_tty_service_completion *completion
)
{
    return (
        !completion->active
        && completion->result == MICROS_TTY_RESULT_OK
        && completion->read_timing == 0
        && completion->request_id == 0
        && completion->transferred_count == 0
        && completion->deadline == 0
    );
}

static bool tty_service_completion_is_valid(
    const struct micros_tty_service_completion *completion
)
{
    if (!completion->active) {
        return tty_service_completion_is_clear(completion);
    }
    if (
        completion->request_id == 0
    ) {
        return false;
    }
    return (
        (
            completion->result == MICROS_TTY_RESULT_OK
            && completion->transferred_count <= MICROS_TTY_TRANSFER_MAX
        )
        || (completion->result == MICROS_TTY_RESULT_GRANT && completion->transferred_count == 0)
        || (completion->result == MICROS_TTY_RESULT_TIMED_WAIT && completion->transferred_count == 0
            && completion->read_timing != 0 && completion->read_timing <= UINT8_MAX)
    );
}

static bool tty_service_write_request_is_valid(const struct micros_tty_service_write_request *request)
{
    if (!request->active) {
        return request->request_id == 0 && request->grant == 0 && request->grant_offset == 0
            && request->count == 0 && request->consumed == 0;
    }
    return request->request_id != 0 && request->grant != MICROS_GRANT_NONE
        && request->count != 0 && request->count <= MICROS_TTY_WRITE_CAPACITY
        && request->consumed < request->count
        && request->count <= UINT64_MAX - request->grant_offset;
}

bool tty_service_request_id_is_used(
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
        state->initialization_magic
            != MICROS_TTY_SERVICE_INITIALIZATION_MAGIC
        || !tty_service_endpoint_is_valid(state->self_endpoint)
        || state->vfs_endpoint == MICROS_ENDPOINT_ANY
        || micros_tty_state_validate_metadata(&state->terminal)
            != MICROS_TTY_CORE_OK
        || (
            state->pending_read.active
            && (
                state->pending_read.request_id == 0
                || state->pending_read.grant == MICROS_GRANT_NONE
                || state->pending_read.count == 0
                || (state->pending_read.deadline != 0 && !state->pending_read.nonblocking)
                || (state->pending_read.deadline == 0 && state->pending_read.interval != 0)
                || state->pending_read.count
                    > MICROS_TTY_TRANSFER_MAX
                || UINT64_MAX - state->pending_read.grant_offset
                    < state->pending_read.count
            )
        )
        || (
            !state->pending_read.active
            && !tty_service_request_is_clear(&state->pending_read)
        )
        || !tty_service_completion_is_valid(
            &state->read_completion
        )
        || !tty_service_completion_is_valid(
            &state->write_completion
        )
        || state->write_completion.read_timing != 0
        || state->write_completion.deadline != 0
        || state->write_completion.result == MICROS_TTY_RESULT_TIMED_WAIT
        || (state->write_completion.active && state->write_completion.result == MICROS_TTY_RESULT_OK
            && state->write_completion.transferred_count == 0)
        || (state->read_completion.read_timing != 0
            && state->read_completion.deadline == 0)
        || (state->read_completion.deadline != 0 && state->read_completion.read_timing == 0
            && (state->read_completion.result != MICROS_TTY_RESULT_OK || state->read_completion.transferred_count == 0))
        || (state->read_completion.read_timing != 0
            && state->read_completion.result != MICROS_TTY_RESULT_TIMED_WAIT
            && (state->read_completion.result != MICROS_TTY_RESULT_OK
                || state->read_completion.transferred_count == 0
                || (state->read_completion.read_timing & 0xffU) == 0
                || (state->read_completion.read_timing >> 8) <= state->read_completion.transferred_count))
        || !tty_service_write_request_is_valid(&state->pending_write)
        || (
            state->pending_read.active
            && state->read_completion.active
        )
        || state->terminal.read_staging_length != 0 || state->terminal.read_staging_eof
        || (
            state->pending_write.active
            && state->write_completion.active
        )
        || (
            state->vfs_endpoint == MICROS_ENDPOINT_NONE
            && (
                state->pending_read.active
                || state->pending_write.active
                || state->read_completion.active
                || state->write_completion.active
            )
        )
        || (
            !state->owned
            && (
                state->pending_read.active
                || state->pending_write.active
                || state->read_completion.active
                || state->write_completion.active
            )
        )
    ) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    read_id = state->pending_read.active ? state->pending_read.request_id : state->read_completion.request_id;
    write_id = state->pending_write.active ? state->pending_write.request_id : state->write_completion.request_id;
    if (read_id != 0 && read_id == write_id) {
        return MICROS_TTY_SERVICE_ERROR_INVARIANT;
    }
    return MICROS_TTY_SERVICE_OK;
}

enum micros_tty_service_error micros_tty_service_validate(
    const struct micros_tty_service_state *state
)
{
    enum micros_tty_service_error error =
        micros_tty_service_validate_metadata(state);

    if (error != MICROS_TTY_SERVICE_OK) {
        return error;
    }
    return micros_tty_state_validate(&state->terminal) == MICROS_TTY_CORE_OK
        ? MICROS_TTY_SERVICE_OK
        : MICROS_TTY_SERVICE_ERROR_INVARIANT;
}
