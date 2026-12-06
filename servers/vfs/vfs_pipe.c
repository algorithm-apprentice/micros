#include "servers/vfs/vfs_internal.h"

static bool ready(const struct micros_vfs_pipe *pipe, uint32_t type, uint32_t count)
{
    if (type == MICROS_VFS_MESSAGE_READ) {
        return pipe->count != 0 || pipe->writer == 0;
    }
    return pipe->reader == 0 || count <= MICROS_VFS_PIPE_BUF - (uint32_t)pipe->count;
}

static bool pipe_shape_is_valid(const struct micros_vfs_pipe *pipe)
{
    return pipe->count <= MICROS_VFS_PIPE_BUF && pipe->head < MICROS_VFS_PIPE_BUF
        && (pipe->first_waiter == 0) == (pipe->last_waiter == 0)
        && pipe->first_waiter <= MICROS_VFS_PROCESS_CAPACITY
        && pipe->last_waiter <= MICROS_VFS_PROCESS_CAPACITY;
}

static bool waiter_owner_is_valid(
    const struct micros_vfs_state *state, uint16_t reference, size_t process_slot
)
{
    const struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    const struct micros_vfs_pipe_waiter *waiter = &state->pipe_waiters[process_slot];
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    bool read = waiter->type == MICROS_VFS_MESSAGE_READ;
    uint16_t end = read ? pipe->reader : pipe->writer;

    return (read || waiter->type == MICROS_VFS_MESSAGE_WRITE) && waiter->pipe == reference
        && waiter->count != 0 && waiter->count <= MICROS_VFS_PIPE_BUF
        && waiter->reply_token != 0 && waiter->grant != 0 && waiter->grant != MICROS_GRANT_NONE
        && UINT64_MAX - waiter->grant_offset >= waiter->count
        && process->state == MICROS_VFS_PROCESS_ACTIVE && process->endpoint == waiter->endpoint
        && waiter->descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY
        && end != 0 && process->descriptors[waiter->descriptor] == end
        && (state->pending.state == MICROS_VFS_PENDING_NONE || state->pending.endpoint != waiter->endpoint);
}

static bool waiter_links_are_valid(
    const struct micros_vfs_state *state, uint16_t reference, size_t process_slot
)
{
    const struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    const struct micros_vfs_pipe_waiter *waiter = &state->pipe_waiters[process_slot];
    uint16_t self = (uint16_t)(process_slot + 1);
    uint16_t previous = waiter->previous;
    uint16_t next = waiter->next;

    if (previous == self || next == self || previous > MICROS_VFS_PROCESS_CAPACITY
        || next > MICROS_VFS_PROCESS_CAPACITY || (previous == next && next != 0)) {
        return false;
    }
    const struct micros_vfs_pipe_waiter *before = previous == 0 ? NULL : &state->pipe_waiters[previous - 1];
    const struct micros_vfs_pipe_waiter *after = next == 0 ? NULL : &state->pipe_waiters[next - 1];

    return (before == NULL ? pipe->first_waiter == self
            : (pipe->first_waiter != self && before->next == self && before->pipe == reference
                && before->type == waiter->type))
        && (after == NULL ? pipe->last_waiter == self
            : (pipe->last_waiter != self && after->previous == self && after->pipe == reference
                && after->type == waiter->type));
}

static void enqueue(
    struct micros_vfs_state *state, uint16_t reference, size_t process_slot,
    const struct micros_vfs_request *request
)
{
    struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    uint16_t waiter_ref = (uint16_t)(process_slot + 1);

    state->pipe_waiters[process_slot] = (struct micros_vfs_pipe_waiter){
        .reply_token = request->reply_token,
        .endpoint = request->source,
        .grant = request->grant,
        .grant_offset = request->grant_offset,
        .count = request->count,
        .type = request->type,
        .pipe = reference,
        .descriptor = (uint16_t)request->descriptor,
        .previous = pipe->last_waiter,
    };
    if (pipe->last_waiter != 0) {
        state->pipe_waiters[pipe->last_waiter - 1].next = waiter_ref;
    } else {
        pipe->first_waiter = waiter_ref;
    }
    pipe->last_waiter = waiter_ref;
}

static void unlink_waiter(struct micros_vfs_state *state, size_t process_slot)
{
    struct micros_vfs_pipe_waiter *waiter = &state->pipe_waiters[process_slot];
    struct micros_vfs_pipe *pipe = &state->pipes[waiter->pipe - 1];

    if (waiter->previous == 0) {
        pipe->first_waiter = waiter->next;
    } else {
        state->pipe_waiters[waiter->previous - 1].next = waiter->next;
    }
    if (waiter->next == 0) {
        pipe->last_waiter = waiter->previous;
    } else {
        state->pipe_waiters[waiter->next - 1].previous = waiter->previous;
    }
    vfs_zero_bytes(waiter, sizeof(*waiter));
}

enum micros_vfs_core_error vfs_pipe_cancel_wait(
    struct micros_vfs_state *state, size_t process_slot, uint16_t *reference
)
{
    const struct micros_vfs_pipe_waiter *waiter = &state->pipe_waiters[process_slot];

    *reference = waiter->pipe;
    if (*reference == 0) {
        return vfs_bytes_are_zero(waiter, sizeof(*waiter)) ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (!vfs_reference_is_valid(*reference, MICROS_VFS_PIPE_CAPACITY)
        || !pipe_shape_is_valid(&state->pipes[*reference - 1])
        || !waiter_owner_is_valid(state, *reference, process_slot)
        || !waiter_links_are_valid(state, *reference, process_slot)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    unlink_waiter(state, process_slot);
    return MICROS_VFS_CORE_OK;
}

/* Perform one checked copy. A wrapped span uses the VFS-owned client page.
 * Only successful copies advance the ring; a rejected grant loses no bytes. */
static enum micros_vfs_core_error transfer_ready(
    struct micros_vfs_state *state, struct micros_vfs_pipe *pipe,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    bool read = request->type == MICROS_VFS_MESSAGE_READ;
    size_t count = request->count;
    size_t start = pipe->head;
    enum micros_vfs_client_result copied;

    if (read && count > pipe->count) {
        count = pipe->count;
    }
    if (!read && pipe->reader == 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BROKEN_PIPE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (count == 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL || state->client_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (!read) {
        start = (start + pipe->count) % MICROS_VFS_PIPE_BUF;
    }
    size_t first = MICROS_VFS_PIPE_BUF - start;
    bool wraps = first < count;
    uint8_t *local = wraps ? state->client_page : pipe->bytes + start;

    if (wraps) {
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    }
    if (wraps && read) {
        __builtin_memcpy(local, pipe->bytes + start, first);
        __builtin_memcpy(local + first, pipe->bytes, count - first);
    }
    copied = io->client_copy(io->context,
        read ? MICROS_VFS_CLIENT_TO_APPLICATION : MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->grant, request->grant_offset, local, count);
    if (copied == MICROS_VFS_CLIENT_REJECTED) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (copied != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (wraps && !read) {
        __builtin_memcpy(pipe->bytes + start, local, first);
        __builtin_memcpy(pipe->bytes, local + first, count - first);
    }
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (read) {
        pipe->count -= (uint16_t)count;
        pipe->head = (uint16_t)((start + count) % MICROS_VFS_PIPE_BUF);
    } else {
        pipe->count += (uint16_t)count;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = count;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_pipe_wake(
    struct micros_vfs_state *state, uint16_t reference, const struct micros_vfs_io *io
)
{
    if (!vfs_reference_is_valid(reference, MICROS_VFS_PIPE_CAPACITY)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];

    if (!pipe_shape_is_valid(pipe)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    while (pipe->first_waiter != 0) {
        size_t process_slot = pipe->first_waiter - 1;
        const struct micros_vfs_pipe_waiter *waiter = &state->pipe_waiters[process_slot];
        struct micros_vfs_result_action action;

        if (waiter->previous != 0 || !waiter_owner_is_valid(state, reference, process_slot)
            || !waiter_links_are_valid(state, reference, process_slot)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (!ready(pipe, waiter->type, waiter->count)) {
            break;
        }
        if (io == NULL || io->reply_application == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        const struct micros_vfs_request request = {
            .type = waiter->type, .source = waiter->endpoint, .reply_token = waiter->reply_token,
            .grant = waiter->grant, .grant_offset = waiter->grant_offset, .count = waiter->count,
        };
        if (transfer_ready(state, pipe, &request, io, &action) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        unlink_waiter(state, process_slot);
        if (io->reply_application(io->context, &action) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_pipe_handle_transfer(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint16_t reference = open_file->pipe;
    struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    bool read = request->type == MICROS_VFS_MESSAGE_READ;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;

    if (!pipe_shape_is_valid(pipe)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (pipe->first_waiter != 0) {
        size_t first = pipe->first_waiter - 1;

        if (state->pipe_waiters[first].previous != 0 || !waiter_owner_is_valid(state, reference, first)
            || !waiter_links_are_valid(state, reference, first)
            || ready(pipe, state->pipe_waiters[first].type, state->pipe_waiters[first].count)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    if ((read && pipe->writer == 0 && pipe->count == 0) || (!read && pipe->reader == 0)) {
        return transfer_ready(state, pipe, request, io, action);
    }
    if (request->grant == 0 || request->grant == MICROS_GRANT_NONE
        || UINT64_MAX - request->grant_offset < request->count) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_validate_application_range(request, io,
        read ? MICROS_GRANT_PERMISSION_WRITE : MICROS_GRANT_PERMISSION_READ, &result);
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!ready(pipe, request->type, request->count)
        || (pipe->first_waiter != 0
            && state->pipe_waiters[pipe->first_waiter - 1].type == request->type)) {
        if (io->reply_application == NULL
            || !vfs_bytes_are_zero(&state->pipe_waiters[process_slot], sizeof(state->pipe_waiters[process_slot]))) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (pipe->last_waiter != 0) {
            size_t last = pipe->last_waiter - 1;

            if (!waiter_owner_is_valid(state, reference, last) || !waiter_links_are_valid(state, reference, last)
                || state->pipe_waiters[last].next != 0 || state->pipe_waiters[last].type != request->type) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        enqueue(state, reference, process_slot, request);
        return MICROS_VFS_CORE_OK;
    }
    error = transfer_ready(state, pipe, request, io, action);
    return error == MICROS_VFS_CORE_OK ? vfs_pipe_wake(state, reference, io) : error;
}

enum micros_vfs_core_error vfs_pipe_release_end(
    struct micros_vfs_state *state, size_t slot, uint32_t access, const struct micros_vfs_io *io
)
{
    struct micros_vfs_pipe *pipe = &state->pipes[slot];

    if (!pipe_shape_is_valid(pipe)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (access == MICROS_VFS_ACCESS_READ) {
        pipe->reader = 0;
    } else {
        pipe->writer = 0;
    }
    if (pipe->reader == 0 && pipe->writer == 0) {
        if (pipe->first_waiter != 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_zero_bytes(pipe, sizeof(*pipe));
        return MICROS_VFS_CORE_OK;
    }
    return vfs_pipe_wake(state, (uint16_t)(slot + 1), io);
}

bool vfs_pipe_state_is_valid(const struct micros_vfs_state *state)
{
    bool queued[MICROS_VFS_PROCESS_CAPACITY] = {false};

    for (size_t slot = 0; slot < MICROS_VFS_PIPE_CAPACITY; ++slot) {
        const struct micros_vfs_pipe *pipe = &state->pipes[slot];
        uint16_t refs[] = {pipe->reader, pipe->writer};
        uint16_t previous = 0;
        uint32_t type = 0;

        if (pipe->reader == 0 && pipe->writer == 0) {
            if (pipe->head != 0 || pipe->count != 0 || pipe->first_waiter != 0 || pipe->last_waiter != 0) {
                return false;
            }
            continue;
        }
        if (state->phase != MICROS_VFS_PHASE_MOUNTED || !pipe_shape_is_valid(pipe)) {
            return false;
        }
        for (size_t end = 0; end < 2; ++end) {
            if (refs[end] == 0) {
                continue;
            }
            if (!vfs_reference_is_valid(refs[end], MICROS_VFS_OPEN_FILE_CAPACITY)) {
                return false;
            }
            const struct micros_vfs_open_file *file = &state->open_files[refs[end] - 1];
            uint32_t access = end == 0 ? MICROS_VFS_ACCESS_READ : MICROS_VFS_ACCESS_WRITE;

            if (file->state != MICROS_VFS_OPEN_FILE_ACTIVE || file->kind != MICROS_VFS_OBJECT_PIPE
                || file->pipe != slot + 1 || file->access != access) {
                return false;
            }
        }
        for (uint16_t ref = pipe->first_waiter; ref != 0; ref = state->pipe_waiters[ref - 1].next) {
            if (!vfs_reference_is_valid(ref, MICROS_VFS_PROCESS_CAPACITY) || queued[ref - 1]) {
                return false;
            }
            const struct micros_vfs_pipe_waiter *waiter = &state->pipe_waiters[ref - 1];

            if (!waiter_owner_is_valid(state, (uint16_t)(slot + 1), ref - 1)
                || (previous != 0 && waiter->type != type) || waiter->previous != previous
                || (previous == 0 && ready(pipe, waiter->type, waiter->count))) {
                return false;
            }
            queued[ref - 1] = true;
            previous = ref;
            type = waiter->type;
        }
        if (pipe->last_waiter != previous) {
            return false;
        }
    }
    for (size_t slot = 0; slot < MICROS_VFS_PROCESS_CAPACITY; ++slot) {
        const struct micros_vfs_pipe_waiter *waiter = &state->pipe_waiters[slot];

        if (!queued[slot] && !vfs_bytes_are_zero(waiter, sizeof(*waiter))) {
            return false;
        }
    }
    return true;
}
