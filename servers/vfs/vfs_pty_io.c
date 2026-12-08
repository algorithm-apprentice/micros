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

static void pty_append_output(struct micros_vfs_pty *pair, const uint8_t *bytes, size_t count)
{
    size_t tail = (pair->output_head + pair->output_count) % MICROS_VFS_PTY_OUTPUT_CAPACITY;

    for (size_t i = 0; i < count; ++i) {
        pair->output[(tail + i) % MICROS_VFS_PTY_OUTPUT_CAPACITY] = bytes[i];
    }
    pair->output_count += (uint16_t)count;
}

static enum micros_vfs_core_error pty_perform_read(
    struct micros_vfs_state *state, struct micros_vfs_pty *pair, enum micros_vfs_pty_queue queue,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    uint8_t *buffer = state->client_page;
    size_t bytes = 0;
    size_t entries = 0;

    if (queue == MICROS_VFS_PTY_MASTER_READ) {
        bytes = pair->output_count < request->count ? pair->output_count : request->count;
        for (size_t i = 0; i < bytes; ++i) {
            buffer[i] = pair->output[(pair->output_head + i) % MICROS_VFS_PTY_OUTPUT_CAPACITY];
        }
    } else if (pair->master_open || pair->line.completed_line_count != 0
               || (pair->line.termios.c_lflag & MICROS_TERMIOS_ICANON) == 0) {
        if (!micros_tty_ldisc_read_stage(&pair->line, buffer, request->count, &bytes, &entries)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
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
        micros_tty_ldisc_read_commit(&pair->line, entries);
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = bytes;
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

    while (accepted < *count) {
        struct micros_tty_ldisc_effects effects;
        uint8_t output[2 * sizeof(effects.echo)];
        size_t converted;

        if (!pty_input_can_progress(&pair->line) && !micros_tty_ldisc_is_immediate_control(&pair->line, input[accepted])) {
            break;
        }
        if (!micros_tty_ldisc_stream_byte(&pair->line, input[accepted], &effects) || effects.input_dropped) {
            return false;
        }
        if (effects.signal_event != 0) {
            if ((pair->line.termios.c_lflag & MICROS_TERMIOS_NOFLSH) == 0) {
                pair->output_head = pair->output_count = 0;
            }
            if (!vfs_pty_post_signal(pair, effects.signal_event, io)) {
                return false;
            }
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
    const struct micros_vfs_request *request, const struct micros_vfs_io *io, struct micros_vfs_result_action *action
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
    enum micros_vfs_core_error error = pty_read_queue(queue) ? pty_perform_read(state, pair, queue, request, io, action)
        : pty_perform_write(state, pair, queue, request, io, action);

    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    return error;
}

static enum micros_vfs_core_error pty_progress(
    struct micros_vfs_state *state, struct micros_vfs_pty *pair, enum micros_vfs_pty_queue queue,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    bool nonblocking, uint16_t *committed, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_request suffix = *request;

    suffix.count -= *committed;
    suffix.grant_offset += *committed;
    while (pty_ready(pair, queue, suffix.count, nonblocking, false)) {
        enum micros_vfs_core_error error = pty_perform(state, pair, queue, &suffix, io, action);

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
    size_t process_slot, const struct micros_vfs_request *request, uint16_t committed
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
               || state->pty_waiters[previous - 1].pair != reference
               || state->pty_waiters[previous - 1].queue != queue || state->pty_waiters[previous - 1].next != 0) {
        return false;
    }
    state->pty_waiters[process_slot] = (struct micros_vfs_pty_waiter){
        .reply_token = request->reply_token, .grant_offset = request->grant_offset,
        .endpoint = request->source, .grant = request->grant,
        .count = request->count, .committed = committed, .descriptor = (uint16_t)request->descriptor,
        .pair = reference, .queue = queue, .previous = previous,
    };
    if (previous == 0) {
        pair->first_waiter[queue] = slot;
    } else {
        state->pty_waiters[previous - 1].next = slot;
    }
    pair->last_waiter[queue] = slot;
    return true;
}

static void pty_unlink_waiter(struct micros_vfs_state *state, struct micros_vfs_pty_waiter *waiter)
{
    struct micros_vfs_pty *pair = &state->ptys[waiter->pair - 1];

    if (waiter->previous == 0) {
        pair->first_waiter[waiter->queue] = waiter->next;
    } else {
        state->pty_waiters[waiter->previous - 1].next = waiter->next;
    }
    if (waiter->next == 0) {
        pair->last_waiter[waiter->queue] = waiter->previous;
    } else {
        state->pty_waiters[waiter->next - 1].previous = waiter->previous;
    }
    vfs_zero_bytes(waiter, sizeof(*waiter));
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
    const struct micros_vfs_pty_waiter *waiter = &state->pty_waiters[slot];
    const struct micros_vfs_process_record *process = &state->processes[slot];
    uint16_t fd = waiter->descriptor;
    uint32_t access = pty_read_queue(waiter->queue) ? MICROS_VFS_ACCESS_READ : MICROS_VFS_ACCESS_WRITE;

    if (!vfs_reference_is_valid(waiter->pair, MICROS_VFS_PTY_CAPACITY) || fd >= MICROS_VFS_DESCRIPTOR_CAPACITY
        || !vfs_reference_is_valid(process->descriptors[fd], MICROS_VFS_OPEN_FILE_CAPACITY)
        || process->state != MICROS_VFS_PROCESS_ACTIVE || process->endpoint != waiter->endpoint
        || waiter->reply_token == 0 || waiter->count == 0
        || waiter->count > MICROS_VFS_TRANSFER_MAX || waiter->grant == 0 || waiter->grant == MICROS_GRANT_NONE
        || waiter->count > UINT64_MAX - waiter->grant_offset || waiter->committed >= waiter->count
        || (waiter->waiting_for_input_space && waiter->queue != MICROS_VFS_PTY_MASTER_WRITE)
        || (pty_read_queue(waiter->queue) && waiter->committed != 0)) {
        return false;
    }
    const struct micros_vfs_open_file *file = &state->open_files[process->descriptors[fd] - 1];

    return file->state == MICROS_VFS_OPEN_FILE_ACTIVE && pty_queue_matches(waiter->queue, file->kind)
        && file->pty == waiter->pair && (file->access & access) != 0;
}

static bool pty_waiter_links_are_valid(const struct micros_vfs_state *state, uint16_t reference)
{
    const struct micros_vfs_pty_waiter *waiter = &state->pty_waiters[reference - 1];
    const struct micros_vfs_pty *pair = &state->ptys[waiter->pair - 1];
    uint16_t previous = waiter->previous;
    uint16_t next = waiter->next;

    if (previous == 0) {
        if (pair->first_waiter[waiter->queue] != reference) {
            return false;
        }
    } else if (!vfs_reference_is_valid(previous, MICROS_VFS_PROCESS_CAPACITY) || previous == reference
               || state->pty_waiters[previous - 1].next != reference
               || state->pty_waiters[previous - 1].queue != waiter->queue
               || state->pty_waiters[previous - 1].pair != waiter->pair) {
        return false;
    }
    return next == 0 ? pair->last_waiter[waiter->queue] == reference
        : vfs_reference_is_valid(next, MICROS_VFS_PROCESS_CAPACITY) && next != reference && next != previous
            && state->pty_waiters[next - 1].previous == reference
            && state->pty_waiters[next - 1].queue == waiter->queue
            && state->pty_waiters[next - 1].pair == waiter->pair;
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
            struct micros_vfs_pty_waiter *waiter = &state->pty_waiters[head - 1];

            if (waiter->queue != q || waiter->pair != reference || waiter->previous != 0
                || !pty_waiter_links_are_valid(state, head)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (!pty_ready(pair, q, waiter->count - waiter->committed, false, waiter->waiting_for_input_space)) {
                continue;
            }
            struct micros_vfs_request request = pty_restore_request(waiter);
            struct micros_vfs_result_action action;
            uint16_t committed_before = waiter->committed;

            if (io == NULL || io->reply_application == NULL
                || pty_progress(state, pair, q, &request, io, false, &waiter->committed, &action) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (!action.active) {
                waiter->waiting_for_input_space = q == MICROS_VFS_PTY_MASTER_WRITE;
                progress = progress || waiter->committed != committed_before;
                continue;
            }
            pty_unlink_waiter(state, waiter);
            if (io->reply_application(io->context, &action) != MICROS_VFS_BACKEND_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            progress = true;
        }
    } while (progress);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_pty_cancel(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_io *io, bool interrupted
)
{
    struct micros_vfs_pty_waiter *waiter = &state->pty_waiters[process_slot];
    uint16_t reference = waiter->pair;

    if (reference == 0) {
        return MICROS_VFS_CORE_OK;
    }
    if (!pty_waiter_is_owned(state, process_slot)
        || !pty_waiter_links_are_valid(state, (uint16_t)(process_slot + 1))
        || (interrupted && (io == NULL || io->reply_application == NULL))) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    struct micros_vfs_request request = pty_restore_request(waiter);
    uint16_t committed = waiter->committed;

    pty_unlink_waiter(state, waiter);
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
    uint16_t committed = 0;
    bool first = pair->first_waiter[queue] == 0;

    if (first) {
        error = pty_progress(state, pair, queue, request, io, nonblock, &committed, action);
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
    if (io->reply_application == NULL || state->pty_waiters[process_slot].pair != 0
        || !pty_enqueue(state, reference, queue, process_slot, request, committed)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->pty_waiters[process_slot].waiting_for_input_space = first && queue == MICROS_VFS_PTY_MASTER_WRITE;
    vfs_zero_bytes(action, sizeof(*action));
    return committed != 0 ? vfs_pty_wake(state, reference, io) : MICROS_VFS_CORE_OK;
}

bool vfs_pty_state_is_valid(const struct micros_vfs_state *state)
{
    bool seen[MICROS_VFS_PROCESS_CAPACITY] = {false};
    uint16_t masters[MICROS_VFS_PTY_CAPACITY] = {0};
    uint16_t slaves[MICROS_VFS_PTY_CAPACITY] = {0};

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
            || (pair->slave_refs != 0 && (!pair->granted || !pair->unlocked || pair->slave_closed))
            || (!pair->master_open && pair->output_count != 0)) {
            return false;
        }
        for (size_t q = 0; q < MICROS_VFS_PTY_QUEUE_COUNT; ++q) {
            uint16_t previous = 0;

            for (uint16_t ref = pair->first_waiter[q]; ref != 0; ref = state->pty_waiters[ref - 1].next) {
                if (!vfs_reference_is_valid(ref, MICROS_VFS_PROCESS_CAPACITY) || seen[ref - 1]
                    || !pty_waiter_is_owned(state, ref - 1)) {
                    return false;
                }
                const struct micros_vfs_pty_waiter *waiter = &state->pty_waiters[ref - 1];

                if (waiter->queue != q || waiter->pair != i + 1 || waiter->previous != previous
                    || state->pipe_waiters[ref - 1].reply_token != 0
                    || state->processes[ref - 1].bg_ttin_pending || state->pending.endpoint == waiter->endpoint) {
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
        if (!seen[i] && !vfs_bytes_are_zero(&state->pty_waiters[i], sizeof(state->pty_waiters[i]))) {
            return false;
        }
    }
    return true;
}
