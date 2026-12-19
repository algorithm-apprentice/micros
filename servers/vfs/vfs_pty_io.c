#include "servers/vfs/vfs_internal.h"

_Static_assert(2 * MICROS_VFS_PTY_OUTPUT_CAPACITY <= MICROS_VFS_TRANSFER_MAX,
               "PTY copy and output conversion must fit in the client page");
_Static_assert(MICROS_VFS_TRANSFER_MAX <= UINT16_MAX, "PTY write progress must fit the waiter");

static bool pty_read_queue(enum micros_vfs_pty_queue queue)
{
    return queue == MICROS_VFS_PTY_MASTER_READ || queue == MICROS_VFS_PTY_SLAVE_READ;
}

static bool pty_queue_matches(enum micros_vfs_pty_queue queue, enum micros_vfs_object_kind kind)
{
    return queue < MICROS_VFS_PTY_QUEUE_COUNT
        && (queue <= MICROS_VFS_PTY_MASTER_WRITE
            ? kind == MICROS_VFS_OBJECT_PTY_MASTER : kind == MICROS_VFS_OBJECT_PTY_SLAVE);
}

static bool pty_input_can_progress(const struct micros_tty_ldisc *line)
{
    return line->input_count < MICROS_TTY_LDISC_INPUT_CAPACITY
        || ((line->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0 && line->completed_line_count == 0);
}

static bool pty_ready(
    const struct micros_vfs_pty *pair, enum micros_vfs_pty_queue queue, uint32_t count, bool nonblocking,
    bool waiting_for_input_space
)
{
    switch (queue) {
    case MICROS_VFS_PTY_MASTER_READ:
        return (pair->output_count != 0 && !pair->line.output_stopped) || pair->slave_closed;
    case MICROS_VFS_PTY_MASTER_WRITE:
        return pair->slave_closed || pty_input_can_progress(&pair->line)
            || (!waiting_for_input_space
                && ((pair->line.termios.c_lflag & MICROS_TERMIOS_ISIG) != 0
                    || (pair->line.termios.c_iflag & MICROS_TERMIOS_IXON) != 0));
    case MICROS_VFS_PTY_SLAVE_READ:
        if (!pair->master_open) {
            return true;
        }
        if (nonblocking && (pair->line.termios.c_lflag & MICROS_TERMIOS_ICANON) == 0) {
            return pair->line.input_count != 0;
        }
        return micros_tty_ldisc_read_ready(&pair->line, count, NULL, NULL, NULL);
    case MICROS_VFS_PTY_SLAVE_WRITE:
        return !pair->master_open || pair->output_count < MICROS_VFS_PTY_OUTPUT_CAPACITY;
    case MICROS_VFS_PTY_QUEUE_COUNT:
        break;
    }
    return false;
}

static enum micros_vfs_client_result pty_copy(
    const struct micros_vfs_io *io, const struct micros_vfs_request *request,
    bool read, uint8_t *page, size_t count
)
{
    if (count == 0) {
        return MICROS_VFS_CLIENT_OK;
    }
    return io->client_copy(io->context, read ? MICROS_VFS_CLIENT_TO_APPLICATION : MICROS_VFS_CLIENT_FROM_APPLICATION,
                           request->source, request->grant, request->grant_offset, page, count);
}

static bool pty_read_clock(const struct micros_vfs_io *io, uint64_t *now)
{
    struct micros_vfs_tty_request request;
    struct micros_vfs_tty_response response;

    vfs_zero_bytes(&request, sizeof(request));
    request.operation = MICROS_VFS_TTY_CLOCK;
    request.request_id = UINT64_MAX;
    vfs_zero_bytes(&response, sizeof(response));

    if (vfs_console_call(io, &request, &response) != MICROS_VFS_CORE_OK
        || response.request_id != UINT64_MAX || response.result != MICROS_TTY_RESULT_OK) {
        return false;
    }
    *now = response.transferred_count;
    return true;
}

static void pty_clear_ticks(struct micros_vfs_pty *pair)
{
    pair->tick_base = 0;
    vfs_zero_bytes(pair->input_tick_delta, sizeof(pair->input_tick_delta));
}

static uint64_t pty_read_tick(const struct micros_vfs_pty *pair, size_t slot)
{
    uint32_t delta = pair->input_tick_delta[slot];

    return delta == 0 ? 0 : pair->tick_base + (uint64_t)(delta - 1U);
}

static void pty_record_tick(struct micros_vfs_pty *pair, size_t slot, uint64_t arrival)
{
    if (arrival == 0) {
        pair->input_tick_delta[slot] = 0;
        return;
    }
    if (pair->tick_base == 0 || pair->line.input_count <= 1) {
        pair->tick_base = arrival;
        pair->input_tick_delta[slot] = 1U;
        return;
    }
    if (arrival < pair->tick_base) {
        pair->input_tick_delta[slot] = 1U;
        return;
    }
    if (arrival - pair->tick_base >= (uint64_t)UINT32_MAX - 1U) {
        uint64_t new_base = arrival > UINT32_C(0x80000000) ? arrival - UINT32_C(0x80000000) : 1U;

        for (size_t k = 0; k + 1U < pair->line.input_count; ++k) {
            size_t idx = (pair->line.input_head + k) % MICROS_TTY_LDISC_INPUT_CAPACITY;

            if (pair->input_tick_delta[idx] != 0) {
                uint64_t ts = pair->tick_base + (uint64_t)(pair->input_tick_delta[idx] - 1U);

                pair->input_tick_delta[idx] = ts >= new_base ? (uint32_t)(ts - new_base) + 1U : 0U;
            }
        }
        pair->tick_base = new_base;
    }
    pair->input_tick_delta[slot] = (uint32_t)(arrival - pair->tick_base) + 1U;
}

static void pty_commit_input(struct micros_vfs_pty *pair, size_t entries)
{
    for (size_t k = 0; k < entries; ++k) {
        pair->input_tick_delta[(pair->line.input_head + k) % MICROS_TTY_LDISC_INPUT_CAPACITY] = 0;
    }
    micros_tty_ldisc_read_commit(&pair->line, entries);
    if (pair->line.input_count == 0) {
        pair->tick_base = 0;
    }
}

static size_t pty_read_eligible_prefix(
    const struct micros_vfs_pty *pair, size_t count, uint64_t now, uint64_t deadline,
    uint64_t interval, uint64_t admitted_at, uint64_t *last_arrival
)
{
    const struct micros_tty_ldisc *line = &pair->line;
    size_t eligible = 0;

    while (eligible < count && eligible < line->input_count) {
        size_t slot = (line->input_head + eligible) % MICROS_TTY_LDISC_INPUT_CAPACITY;
        uint64_t arrival = pty_read_tick(pair, slot);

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

static void pty_append_output(struct micros_vfs_pty *pair, const uint8_t *bytes, size_t count)
{
    size_t tail = ((size_t)pair->output_head + (size_t)pair->output_count)
        % MICROS_VFS_PTY_OUTPUT_CAPACITY;
    size_t first = MICROS_VFS_PTY_OUTPUT_CAPACITY - tail;

    if (first > count) {
        first = count;
    }
    vfs_copy_bytes(&pair->output[tail], bytes, first);
    if (count > first) {
        vfs_copy_bytes(pair->output, bytes + first, count - first);
    }
    pair->output_count += (uint16_t)count;
}

static enum micros_vfs_core_error pty_perform_read(
    struct micros_vfs_state *state, struct micros_vfs_pty *pair, enum micros_vfs_pty_queue queue,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    bool nonblocking, uint64_t admitted_at, struct micros_vfs_result_action *action
)
{
    uint8_t *buffer = state->client_page;
    size_t bytes = 0;
    size_t entries = 0;
    uint32_t timing_mode = 0;
    uint64_t timing_position = 0;

    if (queue == MICROS_VFS_PTY_MASTER_READ) {
        size_t first = MICROS_VFS_PTY_OUTPUT_CAPACITY - (size_t)pair->output_head;

        bytes = pair->output_count < request->count ? pair->output_count : request->count;
        if (first > bytes) {
            first = bytes;
        }
        vfs_copy_bytes(buffer, &pair->output[pair->output_head], first);
        if (bytes > first) {
            vfs_copy_bytes(buffer + first, pair->output, bytes - first);
        }
    } else {
        const struct micros_termios_wire *attrs = &pair->line.termios;
        uint8_t time = attrs->c_cc[MICROS_TERMIOS_VTIME];
        uint8_t minimum = attrs->c_cc[MICROS_TERMIOS_VMIN];
        bool timed_poll = request->read_deadline != 0;
        bool interbyte = !nonblocking && !timed_poll && pair->master_open
            && (attrs->c_lflag & MICROS_TERMIOS_ICANON) == 0 && time != 0 && minimum != 0;
        uint8_t interval = timed_poll ? request->read_interval : (interbyte ? time : 0);
        size_t limit = request->count;
        uint64_t arrival = 0;

        if (timed_poll || interbyte) {
            uint64_t now;

            if (!pty_read_clock(io, &now)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (timed_poll && pair->line.input_count == 0
                && (attrs->c_lflag & MICROS_TERMIOS_ICANON) == 0
                && pair->master_open && now < request->read_deadline) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_AGAIN, action);
                return MICROS_VFS_CORE_OK;
            }
            limit = (attrs->c_lflag & MICROS_TERMIOS_ICANON) != 0 ? 0
                : pty_read_eligible_prefix(
                    pair, limit, now, request->read_deadline,
                    (uint64_t)interval * MICROS_TTY_TICKS_PER_DECISECOND, admitted_at, &arrival
                );
            if (limit == 0) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
                return MICROS_VFS_CORE_OK;
            }
        }
        if (pair->master_open || pair->line.completed_line_count != 0
            || (attrs->c_lflag & MICROS_TERMIOS_ICANON) == 0) {
            if (!micros_tty_ldisc_read_stage(&pair->line, buffer, limit, &bytes, &entries)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (timed_poll && bytes != 0) {
            timing_position = arrival;
        } else if (interbyte && bytes != 0 && bytes < minimum && bytes < request->count) {
            timing_mode = (uint32_t)micros_termios_read_timing(minimum, time);
            timing_position = arrival + (uint64_t)time * MICROS_TTY_TICKS_PER_DECISECOND;
        }
    }
    enum micros_vfs_client_result result = pty_copy(io, request, true, buffer, bytes);

    if (result != MICROS_VFS_CLIENT_OK) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return result == MICROS_VFS_CLIENT_REJECTED ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (queue == MICROS_VFS_PTY_MASTER_READ) {
        pair->output_head = (uint16_t)((pair->output_head + bytes) % MICROS_VFS_PTY_OUTPUT_CAPACITY);
        pair->output_count -= (uint16_t)bytes;
    } else {
        pty_commit_input(pair, entries);
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = bytes;
    action->mode = timing_mode;
    action->position = timing_position;
    return MICROS_VFS_CORE_OK;
}

static size_t pty_input_copy_limit(const struct micros_tty_ldisc *line)
{
    /* Batching also lets an overlong line reach its delimiter without
     * a safecopy for every ordinary byte that is discarded. */
    if ((line->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0 && line->completed_line_count == 0) {
        return MICROS_TTY_LDISC_INPUT_CAPACITY;
    }
    size_t space = MICROS_TTY_LDISC_INPUT_CAPACITY - line->input_count;

    return space != 0 ? space : 1;
}

static bool pty_feed_slave(struct micros_vfs_pty *pair, const uint8_t *input, size_t *count, const struct micros_vfs_io *io)
{
    size_t accepted = 0;
    bool stamp_ticks = (pair->line.termios.c_lflag & MICROS_TERMIOS_ICANON) == 0
        && pair->line.termios.c_cc[MICROS_TERMIOS_VTIME] != 0;
    uint64_t arrival = 0;

    if (stamp_ticks && !pty_read_clock(io, &arrival)) {
        return false;
    }
    while (accepted < *count) {
        struct micros_tty_ldisc_effects effects;
        uint8_t output[2 * sizeof(effects.echo)];
        size_t converted;
        uint16_t previous_count = pair->line.input_count;

        if (!pty_input_can_progress(&pair->line) && !micros_tty_ldisc_is_immediate_control(&pair->line, input[accepted])) {
            break;
        }
        if (!micros_tty_ldisc_stream_byte(&pair->line, input[accepted], &effects) || effects.input_dropped) {
            return false;
        }
        if (effects.signal_event != 0) {
            if ((pair->line.termios.c_lflag & MICROS_TERMIOS_NOFLSH) == 0) {
                pair->output_head = pair->output_count = 0;
                pty_clear_ticks(pair);
            }
            if (!vfs_pty_post_signal(pair, effects.signal_event, io)) {
                return false;
            }
        } else if (stamp_ticks && pair->line.input_count > previous_count) {
            size_t slot = (pair->line.input_head + previous_count) % MICROS_TTY_LDISC_INPUT_CAPACITY;

            pty_record_tick(pair, slot, arrival);
        }
        micros_tty_ldisc_output_bytes(&pair->line, effects.echo, effects.echo_count, output,
                                     sizeof(output), NULL, &converted);
        /* Echo never blocks input or leaves a partial editing sequence. */
        if (converted <= (size_t)(MICROS_VFS_PTY_OUTPUT_CAPACITY - pair->output_count)) {
            pty_append_output(pair, output, converted);
        }
        ++accepted;
    }
    *count = accepted;
    return true;
}

static enum micros_vfs_core_error pty_perform_write(
    struct micros_vfs_state *state, struct micros_vfs_pty *pair, enum micros_vfs_pty_queue queue,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    if (queue == MICROS_VFS_PTY_MASTER_WRITE ? pair->slave_closed : !pair->master_open) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_IO, action);
        return MICROS_VFS_CORE_OK;
    }
    size_t count = request->count;
    size_t cap = queue == MICROS_VFS_PTY_MASTER_WRITE ? pty_input_copy_limit(&pair->line)
        : (size_t)(MICROS_VFS_PTY_OUTPUT_CAPACITY - pair->output_count);

    if (count > cap) {
        count = cap;
    }
    enum micros_vfs_client_result result = pty_copy(io, request, false, state->client_page, count);

    if (result != MICROS_VFS_CLIENT_OK) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return result == MICROS_VFS_CLIENT_REJECTED ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (queue == MICROS_VFS_PTY_MASTER_WRITE) {
        if (!pty_feed_slave(pair, state->client_page, &count, io)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else {
        uint8_t *converted = state->client_page + MICROS_VFS_PTY_OUTPUT_CAPACITY;
        size_t produced;

        micros_tty_ldisc_output_bytes(&pair->line, state->client_page, count, converted, cap, &count, &produced);
        pty_append_output(pair, converted, produced);
    }
    vfs_prepare_result(request, count == 0 ? MICROS_VFS_RESULT_AGAIN : MICROS_VFS_RESULT_OK, action);
    action->transferred_count = count;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error pty_perform(
    struct micros_vfs_state *state, struct micros_vfs_pty *pair, enum micros_vfs_pty_queue queue,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    bool nonblocking, uint64_t admitted_at, struct micros_vfs_result_action *action
)
{
    if (io == NULL || io->client_copy == NULL || state->client_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (pair->output_head >= MICROS_VFS_PTY_OUTPUT_CAPACITY || pair->output_count > MICROS_VFS_PTY_OUTPUT_CAPACITY
        || !micros_tty_ldisc_validate_metadata(&pair->line)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    enum micros_vfs_core_error error = pty_read_queue(queue)
        ? pty_perform_read(state, pair, queue, request, io, nonblocking, admitted_at, action)
        : pty_perform_write(state, pair, queue, request, io, action);

    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    return error;
}

static enum micros_vfs_core_error pty_progress(
    struct micros_vfs_state *state, struct micros_vfs_pty *pair, enum micros_vfs_pty_queue queue,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    bool nonblocking, uint64_t admitted_at, uint16_t *committed, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_request suffix;

    vfs_copy_bytes(&suffix, request, sizeof(suffix));

    suffix.count -= *committed;
    suffix.grant_offset += *committed;
    while (pty_ready(pair, queue, suffix.count, nonblocking, false)) {
        enum micros_vfs_core_error error = pty_perform(
            state, pair, queue, &suffix, io, nonblocking, admitted_at, action
        );

        if (error != MICROS_VFS_CORE_OK || pty_read_queue(queue)) {
            return error;
        }
        if (action->result == MICROS_VFS_RESULT_AGAIN) {
            break;
        }
        if (action->result != MICROS_VFS_RESULT_OK) {
            /* A committed prefix remains a successful transfer on mate close
             * or rejection of a subsequent grant copy. */
            if (*committed != 0) {
                action->result = MICROS_VFS_RESULT_OK;
                action->transferred_count = *committed;
            }
            return MICROS_VFS_CORE_OK;
        }
        *committed += (uint16_t)action->transferred_count;
        if (*committed == request->count) {
            action->transferred_count = *committed;
            return MICROS_VFS_CORE_OK;
        }
        suffix.count = request->count - *committed;
        suffix.grant_offset = request->grant_offset + *committed;
    }
    if (nonblocking) {
        vfs_prepare_result(request, *committed == 0 ? MICROS_VFS_RESULT_AGAIN : MICROS_VFS_RESULT_OK, action);
        action->transferred_count = *committed;
    } else {
        vfs_zero_bytes(action, sizeof(*action));
    }
    return MICROS_VFS_CORE_OK;
}

static bool pty_enqueue(
    struct micros_vfs_state *state, uint16_t reference, enum micros_vfs_pty_queue queue,
    size_t process_slot, const struct micros_vfs_request *request, uint16_t committed, uint64_t admitted_at
)
{
    struct micros_vfs_pty *pair = &state->ptys[reference - 1];
    uint16_t previous = pair->last_waiter[queue];
    uint16_t slot = (uint16_t)(process_slot + 1);

    if (previous == 0) {
        if (pair->first_waiter[queue] != 0) {
            return false;
        }
    } else if (!vfs_reference_is_valid(previous, MICROS_VFS_PROCESS_CAPACITY) || previous == slot
               || state->processes[previous - 1].waiter_kind != MICROS_VFS_WAITER_PTY
               || state->waiters[previous - 1].pty.pair != reference
               || state->waiters[previous - 1].pty.queue != queue
               || state->waiters[previous - 1].pty.next != 0) {
        return false;
    }
    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_PTY;
    state->waiters[process_slot].pty = (struct micros_vfs_pty_waiter){
        .reply_token = request->reply_token, .grant_offset = request->grant_offset,
        .admitted_at = admitted_at, .endpoint = request->source, .grant = request->grant,
        .count = (uint16_t)request->count, .committed = committed, .descriptor = (uint16_t)request->descriptor,
        .pair = reference, .queue = queue, .previous = previous,
    };
    if (previous == 0) {
        pair->first_waiter[queue] = slot;
    } else {
        state->waiters[previous - 1].pty.next = slot;
    }
    pair->last_waiter[queue] = slot;
    return true;
}

static void pty_unlink_waiter(struct micros_vfs_state *state, size_t process_slot)
{
    struct micros_vfs_pty_waiter *waiter = &state->waiters[process_slot].pty;
    struct micros_vfs_pty *pair = &state->ptys[waiter->pair - 1];

    if (waiter->previous == 0) {
        pair->first_waiter[waiter->queue] = waiter->next;
    } else {
        state->waiters[waiter->previous - 1].pty.next = waiter->next;
    }
    if (waiter->next == 0) {
        pair->last_waiter[waiter->queue] = waiter->previous;
    } else {
        state->waiters[waiter->next - 1].pty.previous = waiter->previous;
    }
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_NONE;
    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
}

static struct micros_vfs_request pty_restore_request(const struct micros_vfs_pty_waiter *waiter)
{
    return (struct micros_vfs_request){
        .type = pty_read_queue(waiter->queue) ? MICROS_VFS_MESSAGE_READ : MICROS_VFS_MESSAGE_WRITE,
        .reply_token = waiter->reply_token, .source = waiter->endpoint,
        .descriptor = waiter->descriptor, .grant = waiter->grant,
        .grant_offset = waiter->grant_offset, .count = waiter->count,
    };
}

static bool pty_waiter_is_owned(const struct micros_vfs_state *state, size_t slot)
{
    const struct micros_vfs_pty_waiter *waiter = &state->waiters[slot].pty;
    const struct micros_vfs_process_record *process = &state->processes[slot];
    uint16_t fd = waiter->descriptor;
    uint32_t access = pty_read_queue(waiter->queue) ? MICROS_VFS_ACCESS_READ : MICROS_VFS_ACCESS_WRITE;

    if (process->waiter_kind != MICROS_VFS_WAITER_PTY
        || !vfs_bytes_are_zero(waiter->reserved, sizeof(waiter->reserved))
        || !vfs_reference_is_valid(waiter->pair, MICROS_VFS_PTY_CAPACITY) || fd >= MICROS_VFS_DESCRIPTOR_CAPACITY
        || !vfs_reference_is_valid(process->descriptors[fd], MICROS_VFS_OPEN_FILE_CAPACITY)
        || process->state != MICROS_VFS_PROCESS_ACTIVE || process->endpoint != waiter->endpoint
        || waiter->reply_token == 0 || waiter->count == 0
        || waiter->count > MICROS_VFS_TRANSFER_MAX || waiter->grant == 0 || waiter->grant == MICROS_GRANT_NONE
        || waiter->count > UINT64_MAX - waiter->grant_offset || waiter->committed >= waiter->count
        || (waiter->waiting_for_input_space && waiter->queue != MICROS_VFS_PTY_MASTER_WRITE)
        || (pty_read_queue(waiter->queue) && waiter->committed != 0)
        || (waiter->queue != MICROS_VFS_PTY_SLAVE_READ && waiter->admitted_at != 0)) {
        return false;
    }
    const struct micros_vfs_open_file *file = &state->open_files[process->descriptors[fd] - 1];

    return file->state == MICROS_VFS_OPEN_FILE_ACTIVE && pty_queue_matches(waiter->queue, file->kind)
        && file->pty == waiter->pair && (file->access & access) != 0;
}

static bool pty_waiter_links_are_valid(const struct micros_vfs_state *state, uint16_t reference)
{
    const struct micros_vfs_pty_waiter *waiter = &state->waiters[reference - 1].pty;
    const struct micros_vfs_pty *pair = &state->ptys[waiter->pair - 1];
    uint16_t previous = waiter->previous;
    uint16_t next = waiter->next;

    if (previous == 0) {
        if (pair->first_waiter[waiter->queue] != reference) {
            return false;
        }
    } else if (!vfs_reference_is_valid(previous, MICROS_VFS_PROCESS_CAPACITY) || previous == reference
               || state->processes[previous - 1].waiter_kind != MICROS_VFS_WAITER_PTY
               || state->waiters[previous - 1].pty.next != reference
               || state->waiters[previous - 1].pty.queue != waiter->queue
               || state->waiters[previous - 1].pty.pair != waiter->pair) {
        return false;
    }
    return next == 0 ? pair->last_waiter[waiter->queue] == reference
        : vfs_reference_is_valid(next, MICROS_VFS_PROCESS_CAPACITY) && next != reference && next != previous
            && state->processes[next - 1].waiter_kind == MICROS_VFS_WAITER_PTY
            && state->waiters[next - 1].pty.previous == reference
            && state->waiters[next - 1].pty.queue == waiter->queue
            && state->waiters[next - 1].pty.pair == waiter->pair;
}

enum micros_vfs_core_error vfs_pty_wake(
    struct micros_vfs_state *state, uint16_t reference, const struct micros_vfs_io *io
)
{
    if (!vfs_reference_is_valid(reference, MICROS_VFS_PTY_CAPACITY)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    struct micros_vfs_pty *pair = &state->ptys[reference - 1];
    bool progress;

    do {
        progress = false;
        for (enum micros_vfs_pty_queue q = 0; q < MICROS_VFS_PTY_QUEUE_COUNT; ++q) {
            uint16_t head = pair->first_waiter[q];

            if (head == 0) {
                continue;
            }
            if (!vfs_reference_is_valid(head, MICROS_VFS_PROCESS_CAPACITY) || !pty_waiter_is_owned(state, head - 1)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            struct micros_vfs_pty_waiter *waiter = &state->waiters[head - 1].pty;

            if (waiter->queue != q || waiter->pair != reference || waiter->previous != 0
                || !pty_waiter_links_are_valid(state, head)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (!pty_ready(pair, q, waiter->count - waiter->committed, false, waiter->waiting_for_input_space)) {
                if (q == MICROS_VFS_PTY_SLAVE_READ && pair->master_open) {
                    bool timed_wait = false;
                    uint8_t time = 0;

                    (void)micros_tty_ldisc_read_ready(&pair->line, waiter->count, &timed_wait, NULL, &time);
                    if (timed_wait) {
                        uint64_t now;
                        struct micros_vfs_request request = pty_restore_request(waiter);
                        struct micros_vfs_result_action action;

                        if (io == NULL || io->reply_application == NULL || !pty_read_clock(io, &now)) {
                            return MICROS_VFS_CORE_ERROR_INVARIANT;
                        }
                        vfs_prepare_result(&request, MICROS_VFS_RESULT_TIMED_WAIT, &action);
                        action.mode = time;
                        action.position = now + (uint64_t)time * MICROS_TTY_TICKS_PER_DECISECOND;
                        pty_unlink_waiter(state, head - 1);
                        if (io->reply_application(io->context, &action) != MICROS_VFS_BACKEND_OK) {
                            return MICROS_VFS_CORE_ERROR_INVARIANT;
                        }
                        progress = true;
                    }
                }
                continue;
            }
            struct micros_vfs_request request = pty_restore_request(waiter);
            struct micros_vfs_result_action action;
            uint16_t committed_before = waiter->committed;

            if (io == NULL || io->reply_application == NULL
                || pty_progress(state, pair, q, &request, io, false, waiter->admitted_at, &waiter->committed, &action)
                    != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (!action.active) {
                waiter->waiting_for_input_space = q == MICROS_VFS_PTY_MASTER_WRITE;
                progress = progress || waiter->committed != committed_before;
                continue;
            }
            pty_unlink_waiter(state, head - 1);
            if (io->reply_application(io->context, &action) != MICROS_VFS_BACKEND_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            progress = true;
        }
    } while (progress);
    return vfs_poll_wake(state, io);
}

enum micros_vfs_core_error vfs_pty_cancel(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_io *io, bool interrupted
)
{
    if (state->processes[process_slot].waiter_kind != MICROS_VFS_WAITER_PTY) {
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_pty_waiter *waiter = &state->waiters[process_slot].pty;
    uint16_t reference = waiter->pair;

    if (reference == 0 || !pty_waiter_is_owned(state, process_slot)
        || !pty_waiter_links_are_valid(state, (uint16_t)(process_slot + 1))
        || (interrupted && (io == NULL || io->reply_application == NULL))) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    struct micros_vfs_request request = pty_restore_request(waiter);
    uint16_t committed = waiter->committed;

    pty_unlink_waiter(state, process_slot);
    if (!interrupted) {
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_result_action action;

    vfs_prepare_result(&request, committed == 0 ? MICROS_VFS_RESULT_INTERRUPTED : MICROS_VFS_RESULT_OK, &action);
    action.transferred_count = committed;
    if (io->reply_application(io->context, &action) != MICROS_VFS_BACKEND_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return vfs_pty_wake(state, reference, io);
}

enum micros_vfs_core_error vfs_pty_transfer(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io, bool allow_bg,
    struct micros_vfs_result_action *action
)
{
    uint16_t reference = file->pty;
    struct micros_vfs_pty *pair = &state->ptys[reference - 1];
    bool read = request->type == MICROS_VFS_MESSAGE_READ;
    bool nonblock = (file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0
        || (request->flags & MICROS_VFS_READ_FLAG_NONBLOCK) != 0;
    enum micros_vfs_pty_queue queue = file->kind == MICROS_VFS_OBJECT_PTY_MASTER
        ? (read ? MICROS_VFS_PTY_MASTER_READ : MICROS_VFS_PTY_MASTER_WRITE)
        : (read ? MICROS_VFS_PTY_SLAVE_READ : MICROS_VFS_PTY_SLAVE_WRITE);
    enum micros_vfs_result result;
    enum micros_vfs_core_error error = vfs_validate_application_range(request, io,
        read ? MICROS_GRANT_PERMISSION_WRITE : MICROS_GRANT_PERMISSION_READ, &result);

    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (!allow_bg && vfs_is_background_tty(state, process_slot, file)
        && (read || (pair->line.termios.c_lflag & MICROS_TERMIOS_TOSTOP) != 0)) {
        if (vfs_park_bg_job(state, process_slot, file, request, !read, io, &result)) {
            vfs_zero_bytes(action, sizeof(*action));
        } else {
            vfs_prepare_result(request, result, action);
        }
        return MICROS_VFS_CORE_OK;
    }
    if (queue == MICROS_VFS_PTY_SLAVE_READ && request->read_deadline != 0) {
        if (pair->first_waiter[queue] != 0) {
            uint64_t now;

            if (!pty_read_clock(io, &now)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(
                request,
                now < request->read_deadline
                    && (pair->line.termios.c_lflag & MICROS_TERMIOS_ICANON) == 0
                    ? MICROS_VFS_RESULT_AGAIN : MICROS_VFS_RESULT_OK,
                action
            );
            return MICROS_VFS_CORE_OK;
        }
        error = pty_perform(state, pair, queue, request, io, true, 0, action);
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        return action->result == MICROS_VFS_RESULT_OK && action->transferred_count != 0
            ? vfs_pty_wake(state, reference, io) : MICROS_VFS_CORE_OK;
    }
    uint64_t admitted_at = 0;
    if (queue == MICROS_VFS_PTY_SLAVE_READ && !nonblock && pair->master_open
        && (pair->line.termios.c_lflag & MICROS_TERMIOS_ICANON) == 0
        && pair->line.termios.c_cc[MICROS_TERMIOS_VMIN] != 0
        && pair->line.termios.c_cc[MICROS_TERMIOS_VTIME] != 0) {
        if (!pty_read_clock(io, &admitted_at)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    uint16_t committed = 0;
    bool first = pair->first_waiter[queue] == 0;

    if (first) {
        if (queue == MICROS_VFS_PTY_SLAVE_READ && !nonblock && pair->master_open
            && !pty_ready(pair, queue, request->count, false, false)) {
            bool timed_wait = false;
            uint8_t time = 0;

            (void)micros_tty_ldisc_read_ready(&pair->line, request->count, &timed_wait, NULL, &time);
            if (timed_wait) {
                uint64_t now;

                if (!pty_read_clock(io, &now)) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                vfs_prepare_result(request, MICROS_VFS_RESULT_TIMED_WAIT, action);
                action->mode = time;
                action->position = now + (uint64_t)time * MICROS_TTY_TICKS_PER_DECISECOND;
                return MICROS_VFS_CORE_OK;
            }
        }
        error = pty_progress(state, pair, queue, request, io, nonblock, admitted_at, &committed, action);
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        if (action->active) {
            return action->result == MICROS_VFS_RESULT_OK ? vfs_pty_wake(state, reference, io) : MICROS_VFS_CORE_OK;
        }
    }
    if (nonblock) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_AGAIN, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io->reply_application == NULL || state->processes[process_slot].waiter_kind != MICROS_VFS_WAITER_NONE
        || !pty_enqueue(state, reference, queue, process_slot, request, committed, admitted_at)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->waiters[process_slot].pty.waiting_for_input_space = first && queue == MICROS_VFS_PTY_MASTER_WRITE;
    vfs_zero_bytes(action, sizeof(*action));
    return committed != 0 ? vfs_pty_wake(state, reference, io) : MICROS_VFS_CORE_OK;
}

bool vfs_pty_state_is_valid(const struct micros_vfs_state *state)
{
    bool seen[MICROS_VFS_PROCESS_CAPACITY];
    uint16_t masters[MICROS_VFS_PTY_CAPACITY];
    uint16_t slaves[MICROS_VFS_PTY_CAPACITY];

    vfs_zero_bytes(seen, sizeof(seen));
    vfs_zero_bytes(masters, sizeof(masters));
    vfs_zero_bytes(slaves, sizeof(slaves));

    for (size_t i = 0; i < MICROS_VFS_OPEN_FILE_CAPACITY; ++i) {
        const struct micros_vfs_open_file *file = &state->open_files[i];

        if (file->state == MICROS_VFS_OPEN_FILE_ACTIVE && vfs_kind_is_pty(file->kind)) {
            if (!vfs_pty_file_is_valid(state, file)) {
                return false;
            }
            if (file->kind == MICROS_VFS_OBJECT_PTY_MASTER) {
                ++masters[file->pty - 1];
            } else {
                ++slaves[file->pty - 1];
            }
        }
    }
    for (size_t i = 0; i < MICROS_VFS_PTY_CAPACITY; ++i) {
        const struct micros_vfs_pty *pair = &state->ptys[i];

        if ((uint16_t)pair->master_open != masters[i] || pair->slave_refs != slaves[i]) {
            return false;
        }
        if ((pair->session == 0) != (pair->foreground == 0)
            || (pair->hangup_session == 0 && pair->hangup_group != 0)
            || (pair->input_signals & ~MICROS_TTY_EVENT_SIGNAL_MASK) != 0
            || (pair->input_signal_group != 0) != (pair->input_signals != 0 && pair->session == 0)
            || (pair->input_signal_group != 0 && pair->hangup_session == 0)
            || (pair->session != 0 && (!pair->master_open || !pair->unlocked || pair->hangup_session != 0))) {
            return false;
        }
        if (masters[i] == 0 && slaves[i] == 0) {
            size_t fields = offsetof(struct micros_vfs_pty, master_open);

            if (pair->session != 0 || !vfs_bytes_are_zero((const uint8_t *)pair + fields, sizeof(*pair) - fields)) {
                return false;
            }
            continue;
        }
        if (pair->output_head >= MICROS_VFS_PTY_OUTPUT_CAPACITY || pair->output_count > MICROS_VFS_PTY_OUTPUT_CAPACITY
            || !micros_tty_ldisc_validate(&pair->line)
            || ((pair->line.input_count == 0
                 || (pair->line.termios.c_lflag & MICROS_TERMIOS_ICANON) != 0
                 || pair->line.termios.c_cc[MICROS_TERMIOS_VTIME] == 0)
                && pair->tick_base != 0)
            || (pair->slave_refs != 0 && (!pair->granted || !pair->unlocked || pair->slave_closed))
            || (!pair->master_open && pair->output_count != 0)) {
            return false;
        }
        for (size_t k = 0; k < MICROS_TTY_LDISC_INPUT_CAPACITY; ++k) {
            size_t off = (k + MICROS_TTY_LDISC_INPUT_CAPACITY - pair->line.input_head) % MICROS_TTY_LDISC_INPUT_CAPACITY;

            if (pair->input_tick_delta[k] != 0 && (pair->tick_base == 0 || off >= pair->line.input_count)) {
                return false;
            }
        }
        for (size_t q = 0; q < MICROS_VFS_PTY_QUEUE_COUNT; ++q) {
            uint16_t previous = 0;

            for (uint16_t ref = pair->first_waiter[q]; ref != 0; ref = state->waiters[ref - 1].pty.next) {
                if (!vfs_reference_is_valid(ref, MICROS_VFS_PROCESS_CAPACITY) || seen[ref - 1]
                    || !pty_waiter_is_owned(state, ref - 1)) {
                    return false;
                }
                const struct micros_vfs_pty_waiter *waiter = &state->waiters[ref - 1].pty;

                if (waiter->queue != q || waiter->pair != i + 1 || waiter->previous != previous
                    || state->pending.endpoint == waiter->endpoint) {
                    return false;
                }
                seen[ref - 1] = true;
                previous = ref;
            }
            if (previous != pair->last_waiter[q]) {
                return false;
            }
        }
    }
    for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
        if (!seen[i] && state->processes[i].waiter_kind == MICROS_VFS_WAITER_PTY) {
            return false;
        }
    }
    return true;
}
