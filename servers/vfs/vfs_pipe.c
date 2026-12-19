#include "servers/vfs/vfs_internal.h"

static bool pipe_is_idle(const struct micros_vfs_pipe *pipe)
{
    return pipe->reader_count == 0
        && pipe->writer_count == 0
        && pipe->open_waiter_first == 0;
}

static bool ready(const struct micros_vfs_pipe *pipe, uint32_t type, uint32_t count)
{
    if (type == MICROS_VFS_MESSAGE_READ) {
        return pipe->count != 0 || pipe->writer_count == 0;
    }
    return pipe->reader_count == 0 || count <= MICROS_VFS_PIPE_BUF - (uint32_t)pipe->count;
}

static bool pipe_shape_is_valid(const struct micros_vfs_pipe *pipe)
{
    return pipe->count <= MICROS_VFS_PIPE_BUF
        && pipe->head < MICROS_VFS_PIPE_BUF
        && pipe->reserved == 0
        && pipe->vnode <= MICROS_VFS_VNODE_CAPACITY
        && (pipe->first_waiter == 0) == (pipe->last_waiter == 0)
        && pipe->first_waiter <= MICROS_VFS_PROCESS_CAPACITY
        && pipe->last_waiter <= MICROS_VFS_PROCESS_CAPACITY
        && (pipe->open_waiter_first == 0) == (pipe->open_waiter_last == 0)
        && pipe->open_waiter_first <= MICROS_VFS_PROCESS_CAPACITY
        && pipe->open_waiter_last <= MICROS_VFS_PROCESS_CAPACITY
        && (pipe->vnode != 0 || pipe->open_waiter_first == 0);
}

static bool open_waiter_owner_is_valid(
    const struct micros_vfs_state *state, uint16_t reference, size_t process_slot
)
{
    const struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    const struct micros_vfs_pipe_waiter *waiter = &state->waiters[process_slot].pipe;
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint32_t access = waiter->count & MICROS_VFS_ACCESS_DEFINED_MASK;

    return pipe->vnode != 0
        && process->waiter_kind == MICROS_VFS_WAITER_PIPE
        && vfs_bytes_are_zero(
            (const uint8_t *)&state->waiters[process_slot] + sizeof(*waiter),
            sizeof(state->waiters[process_slot]) - sizeof(*waiter)
        )
        && waiter->type == MICROS_VFS_MESSAGE_OPEN
        && waiter->pipe == reference
        && waiter->reply_token != 0
        && waiter->grant == 0
        && waiter->grant_offset == 0
        && waiter->descriptor < MICROS_VFS_MOUNT_CAPACITY
        && state->mounts[waiter->descriptor].kind != MICROS_VFS_MOUNT_KIND_FREE
        && (waiter->count & ~(MICROS_VFS_ACCESS_DEFINED_MASK
                              | MICROS_VFS_STATUS_SETTABLE_MASK
                              | MICROS_VFS_OPEN_CLOEXEC
                              | MICROS_VFS_OPEN_CLOFORK)) == 0
        && (waiter->count & MICROS_VFS_OPEN_NONBLOCK) == 0
        && (access == MICROS_VFS_ACCESS_READ || access == MICROS_VFS_ACCESS_WRITE)
        && process->state == MICROS_VFS_PROCESS_ACTIVE
        && process->endpoint == waiter->endpoint
        && (state->pending.state == MICROS_VFS_PENDING_NONE
            || state->pending.endpoint != waiter->endpoint);
}

static bool io_waiter_owner_is_valid(
    const struct micros_vfs_state *state, uint16_t reference, size_t process_slot
)
{
    const struct micros_vfs_pipe_waiter *waiter = &state->waiters[process_slot].pipe;
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    bool read = waiter->type == MICROS_VFS_MESSAGE_READ;
    uint32_t required = read ? MICROS_VFS_ACCESS_READ : MICROS_VFS_ACCESS_WRITE;
    uint16_t file_ref;
    const struct micros_vfs_open_file *file;

    if (
        process->waiter_kind != MICROS_VFS_WAITER_PIPE
        || !vfs_bytes_are_zero(
            (const uint8_t *)&state->waiters[process_slot] + sizeof(*waiter),
            sizeof(state->waiters[process_slot]) - sizeof(*waiter)
        )
        || (!read && waiter->type != MICROS_VFS_MESSAGE_WRITE)
        || waiter->pipe != reference
        || waiter->count == 0
        || waiter->count > MICROS_VFS_PIPE_BUF
        || waiter->reply_token == 0
        || waiter->grant == 0
        || waiter->grant == MICROS_GRANT_NONE
        || UINT64_MAX - waiter->grant_offset < waiter->count
        || process->state != MICROS_VFS_PROCESS_ACTIVE
        || process->endpoint != waiter->endpoint
        || waiter->descriptor >= MICROS_VFS_DESCRIPTOR_CAPACITY
        || (state->pending.state != MICROS_VFS_PENDING_NONE
            && state->pending.endpoint == waiter->endpoint)
    ) {
        return false;
    }
    file_ref = process->descriptors[waiter->descriptor];
    if (!vfs_reference_is_valid(file_ref, MICROS_VFS_OPEN_FILE_CAPACITY)) {
        return false;
    }
    file = &state->open_files[file_ref - 1];
    return file->state == MICROS_VFS_OPEN_FILE_ACTIVE
        && file->kind == MICROS_VFS_OBJECT_PIPE
        && file->pipe == reference
        && (file->access & required) != 0;
}

static bool waiter_links_are_valid(
    const struct micros_vfs_state *state, uint16_t reference, size_t process_slot
)
{
    const struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    const struct micros_vfs_pipe_waiter *waiter = &state->waiters[process_slot].pipe;
    bool is_open = waiter->type == MICROS_VFS_MESSAGE_OPEN;
    uint16_t head = is_open ? pipe->open_waiter_first : pipe->first_waiter;
    uint16_t tail = is_open ? pipe->open_waiter_last : pipe->last_waiter;
    uint16_t self = (uint16_t)(process_slot + 1);
    uint16_t previous = waiter->previous;
    uint16_t next = waiter->next;

    if (previous == self || next == self || previous > MICROS_VFS_PROCESS_CAPACITY
        || next > MICROS_VFS_PROCESS_CAPACITY || (previous == next && next != 0)) {
        return false;
    }
    const struct micros_vfs_pipe_waiter *before =
        previous == 0 ? NULL : &state->waiters[previous - 1].pipe;
    const struct micros_vfs_pipe_waiter *after =
        next == 0 ? NULL : &state->waiters[next - 1].pipe;

    return (before == NULL ? head == self
            : (head != self && state->processes[previous - 1].waiter_kind == MICROS_VFS_WAITER_PIPE
                && before->next == self && before->pipe == reference
                && before->type == waiter->type))
        && (after == NULL ? tail == self
            : (tail != self && state->processes[next - 1].waiter_kind == MICROS_VFS_WAITER_PIPE
                && after->previous == self && after->pipe == reference
                && after->type == waiter->type));
}

static void enqueue_io(
    struct micros_vfs_state *state, uint16_t reference, size_t process_slot,
    const struct micros_vfs_request *request
)
{
    struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    uint16_t waiter_ref = (uint16_t)(process_slot + 1);

    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_PIPE;
    state->waiters[process_slot].pipe = (struct micros_vfs_pipe_waiter){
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
        state->waiters[pipe->last_waiter - 1].pipe.next = waiter_ref;
    } else {
        pipe->first_waiter = waiter_ref;
    }
    pipe->last_waiter = waiter_ref;
}

static void enqueue_open(
    struct micros_vfs_state *state, uint16_t reference, size_t process_slot,
    uint8_t mount_id, const struct micros_vfs_request *request
)
{
    struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    uint16_t waiter_ref = (uint16_t)(process_slot + 1);

    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_PIPE;
    state->waiters[process_slot].pipe = (struct micros_vfs_pipe_waiter){
        .reply_token = request->reply_token,
        .endpoint = request->source,
        .count = request->open_flags
            & (MICROS_VFS_ACCESS_DEFINED_MASK
                | MICROS_VFS_STATUS_SETTABLE_MASK
                | MICROS_VFS_OPEN_CLOEXEC
                | MICROS_VFS_OPEN_CLOFORK),
        .type = MICROS_VFS_MESSAGE_OPEN,
        .pipe = reference,
        .descriptor = mount_id,
        .previous = pipe->open_waiter_last,
    };
    if (pipe->open_waiter_last != 0) {
        state->waiters[pipe->open_waiter_last - 1].pipe.next = waiter_ref;
    } else {
        pipe->open_waiter_first = waiter_ref;
    }
    pipe->open_waiter_last = waiter_ref;
}

static void unlink_waiter(struct micros_vfs_state *state, size_t process_slot)
{
    struct micros_vfs_pipe_waiter *waiter = &state->waiters[process_slot].pipe;
    struct micros_vfs_pipe *pipe = &state->pipes[waiter->pipe - 1];
    bool is_open = waiter->type == MICROS_VFS_MESSAGE_OPEN;
    uint16_t *head = is_open ? &pipe->open_waiter_first : &pipe->first_waiter;
    uint16_t *tail = is_open ? &pipe->open_waiter_last : &pipe->last_waiter;

    if (waiter->previous == 0) {
        *head = waiter->next;
    } else {
        state->waiters[waiter->previous - 1].pipe.next = waiter->next;
    }
    if (waiter->next == 0) {
        *tail = waiter->previous;
    } else {
        state->waiters[waiter->next - 1].pipe.previous = waiter->previous;
    }
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_NONE;
    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
}

static enum micros_vfs_core_error maybe_reclaim_pipe(
    struct micros_vfs_state *state, size_t slot, const struct micros_vfs_io *io,
    bool *reclaimed
)
{
    struct micros_vfs_pipe *pipe = &state->pipes[slot];
    uint16_t vnode;

    if (reclaimed != NULL) {
        *reclaimed = false;
    }
    if (!pipe_is_idle(pipe)) {
        return MICROS_VFS_CORE_OK;
    }
    if (pipe->first_waiter != 0 || pipe->last_waiter != 0) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vnode = pipe->vnode;
    vfs_zero_bytes(pipe, sizeof(*pipe));
    if (reclaimed != NULL) {
        *reclaimed = true;
    }
    if (vnode != 0) {
        return vfs_release_vnode_reference(state, vnode - 1, io);
    }
    return MICROS_VFS_CORE_OK;
}

static bool pipe_has_open_waiter(
    const struct micros_vfs_state *state, const struct micros_vfs_pipe *pipe, uint32_t access
)
{
    for (uint16_t ref = pipe->open_waiter_first; ref != 0; ref = state->waiters[ref - 1].pipe.next) {
        if ((state->waiters[ref - 1].pipe.count & MICROS_VFS_ACCESS_DEFINED_MASK) == access) {
            return true;
        }
    }
    return false;
}

static bool open_waiter_is_ready(
    const struct micros_vfs_pipe *pipe, uint32_t open_flags
)
{
    uint32_t access = open_flags & MICROS_VFS_ACCESS_DEFINED_MASK;

    if (access == MICROS_VFS_ACCESS_READ) {
        return pipe->writer_count > 0;
    }
    if (access == MICROS_VFS_ACCESS_WRITE) {
        return pipe->reader_count > 0;
    }
    return false;
}

static enum micros_vfs_core_error wake_openers(
    struct micros_vfs_state *state, uint16_t reference, const struct micros_vfs_io *io
)
{
    struct micros_vfs_pipe *pipe = &state->pipes[reference - 1];
    uint16_t ref = pipe->open_waiter_first;

    while (ref != 0) {
        size_t process_slot = ref - 1;
        uint16_t next = state->waiters[process_slot].pipe.next;
        struct micros_vfs_pipe_waiter waiter;
        struct micros_vfs_process_record *process = &state->processes[process_slot];
        struct micros_vfs_request req;
        struct micros_vfs_result_action action;
        uint32_t access;
        size_t descriptor;
        size_t open_file_slot;

        vfs_copy_bytes(&waiter, &state->waiters[process_slot].pipe, sizeof(waiter));
        vfs_zero_bytes(&req, sizeof(req));
        req.type = MICROS_VFS_MESSAGE_OPEN;
        req.source = waiter.endpoint;
        req.reply_token = waiter.reply_token;
        req.open_flags = waiter.count;
        access = waiter.count & MICROS_VFS_ACCESS_DEFINED_MASK;

        if (!open_waiter_owner_is_valid(state, reference, process_slot)
            || !waiter_links_are_valid(state, reference, process_slot)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (!open_waiter_is_ready(pipe, waiter.count)) {
            ref = next;
            continue;
        }
        if (io == NULL || io->reply_application == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        unlink_waiter(state, process_slot);
        if (!vfs_find_free_descriptor(state, process_slot, 0, &descriptor)) {
            vfs_prepare_result(&req, MICROS_VFS_RESULT_DESCRIPTOR_LIMIT, &action);
        } else if (!vfs_find_free_open_files(state, 1, &open_file_slot)) {
            vfs_prepare_result(&req, MICROS_VFS_RESULT_OPEN_FILE_LIMIT, &action);
        } else if (
            (access == MICROS_VFS_ACCESS_READ && pipe->reader_count == UINT16_MAX)
            || (access == MICROS_VFS_ACCESS_WRITE && pipe->writer_count == UINT16_MAX)
        ) {
            vfs_prepare_result(&req, MICROS_VFS_RESULT_NO_SPACE, &action);
        } else {
            state->open_files[open_file_slot] = (struct micros_vfs_open_file){
                .state = MICROS_VFS_OPEN_FILE_ACTIVE,
                .kind = MICROS_VFS_OBJECT_PIPE,
                .pipe_mount_id = (uint8_t)waiter.descriptor,
                .access = access,
                .open_flags = access | (waiter.count & MICROS_VFS_STATUS_SETTABLE_MASK),
                .reference_count = 1,
                .pipe = reference,
            };
            process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1);
            process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(waiter.count);
            if (access == MICROS_VFS_ACCESS_READ) {
                ++pipe->reader_count;
            } else {
                ++pipe->writer_count;
            }
            vfs_prepare_result(&req, MICROS_VFS_RESULT_OK, &action);
            action.descriptor = (uint32_t)descriptor;
            action.mode = state->vnodes[pipe->vnode - 1].mode;
        }
        if (io->reply_application(io->context, &action) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        ref = next;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_pipe_handle_fifo_open(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t vnode_slot,
    uint8_t mount_id,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint32_t access = request->open_flags & MICROS_VFS_ACCESS_DEFINED_MASK;
    bool nonblock = (request->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0;
    uint16_t vnode_ref = (uint16_t)(vnode_slot + 1);
    size_t pipe_slot = MICROS_VFS_PIPE_CAPACITY;
    size_t free_slot = MICROS_VFS_PIPE_CAPACITY;
    struct micros_vfs_pipe *pipe;
    bool has_reader;
    bool has_writer;
    bool needs_block;
    size_t descriptor;
    size_t open_file_slot;
    uint16_t reference;
    enum micros_vfs_core_error error;

    for (size_t index = 0; index < MICROS_VFS_PIPE_CAPACITY; ++index) {
        if (state->pipes[index].vnode == vnode_ref) {
            pipe_slot = index;
            break;
        }
        if (free_slot == MICROS_VFS_PIPE_CAPACITY && pipe_is_idle(&state->pipes[index])) {
            free_slot = index;
        }
    }
    pipe = pipe_slot < MICROS_VFS_PIPE_CAPACITY ? &state->pipes[pipe_slot] : NULL;
    has_reader = pipe != NULL
        && (pipe->reader_count > 0 || pipe_has_open_waiter(state, pipe, MICROS_VFS_ACCESS_READ));
    has_writer = pipe != NULL
        && (pipe->writer_count > 0 || pipe_has_open_waiter(state, pipe, MICROS_VFS_ACCESS_WRITE));

    if (access == MICROS_VFS_ACCESS_WRITE && nonblock && !has_reader) {
        if (vfs_release_vnode_reference(state, vnode_slot, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_DEVICE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (pipe == NULL) {
        if (free_slot == MICROS_VFS_PIPE_CAPACITY) {
            if (vfs_release_vnode_reference(state, vnode_slot, io) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
            return MICROS_VFS_CORE_OK;
        }
        pipe_slot = free_slot;
        pipe = &state->pipes[pipe_slot];
        if (!pipe_shape_is_valid(pipe) || pipe->head != 0 || pipe->count != 0
            || pipe->first_waiter != 0 || pipe->last_waiter != 0 || pipe->vnode != 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    reference = (uint16_t)(pipe_slot + 1);
    needs_block = !nonblock
        && ((access == MICROS_VFS_ACCESS_READ && !has_writer)
            || (access == MICROS_VFS_ACCESS_WRITE && !has_reader));

    if (needs_block) {
        if (io == NULL || io->reply_application == NULL
            || process->waiter_kind != MICROS_VFS_WAITER_NONE
            || !vfs_bytes_are_zero(
                &state->waiters[process_slot], sizeof(state->waiters[process_slot])
            )) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (pipe->vnode == 0) {
            pipe->vnode = vnode_ref;
        } else if (vfs_release_vnode_reference(state, vnode_slot, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        enqueue_open(state, reference, process_slot, mount_id, request);
        return MICROS_VFS_CORE_OK;
    }

    {
        enum micros_vfs_result fifo_err = MICROS_VFS_RESULT_OK;

        if (!vfs_find_free_descriptor(state, process_slot, 0, &descriptor)) {
            fifo_err = MICROS_VFS_RESULT_DESCRIPTOR_LIMIT;
        } else if (!vfs_find_free_open_files(state, 1, &open_file_slot)) {
            fifo_err = MICROS_VFS_RESULT_OPEN_FILE_LIMIT;
        } else if (
            ((access & MICROS_VFS_ACCESS_READ) != 0 && pipe->reader_count == UINT16_MAX)
            || ((access & MICROS_VFS_ACCESS_WRITE) != 0 && pipe->writer_count == UINT16_MAX)
        ) {
            fifo_err = MICROS_VFS_RESULT_NO_SPACE;
        }
        if (fifo_err != MICROS_VFS_RESULT_OK) {
            if (vfs_release_vnode_reference(state, vnode_slot, io) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, fifo_err, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    if (pipe->vnode == 0) {
        pipe->vnode = vnode_ref;
    } else if (vfs_release_vnode_reference(state, vnode_slot, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->open_files[open_file_slot] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE,
        .kind = MICROS_VFS_OBJECT_PIPE,
        .pipe_mount_id = mount_id,
        .access = access,
        .open_flags = access | (request->open_flags & MICROS_VFS_STATUS_SETTABLE_MASK),
        .reference_count = 1,
        .pipe = reference,
    };
    process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1);
    process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(request->open_flags);
    if ((access & MICROS_VFS_ACCESS_READ) != 0) {
        ++pipe->reader_count;
    }
    if ((access & MICROS_VFS_ACCESS_WRITE) != 0) {
        ++pipe->writer_count;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptor;
    action->mode = state->vnodes[vnode_slot].mode;
    error = wake_openers(state, reference, io);
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    return vfs_pipe_wake(state, reference, io);
}

enum micros_vfs_core_error vfs_pipe_cancel_wait(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_io *io,
    uint16_t *reference
)
{
    const struct micros_vfs_pipe_waiter *waiter = &state->waiters[process_slot].pipe;
    bool is_open;
    bool reclaimed = false;
    enum micros_vfs_core_error error;

    if (state->processes[process_slot].waiter_kind != MICROS_VFS_WAITER_PIPE) {
        *reference = 0;
        return MICROS_VFS_CORE_OK;
    }
    *reference = waiter->pipe;
    if (*reference == 0) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    is_open = waiter->type == MICROS_VFS_MESSAGE_OPEN;
    if (!vfs_reference_is_valid(*reference, MICROS_VFS_PIPE_CAPACITY)
        || !pipe_shape_is_valid(&state->pipes[*reference - 1])
        || !(is_open ? open_waiter_owner_is_valid(state, *reference, process_slot)
                     : io_waiter_owner_is_valid(state, *reference, process_slot))
        || !waiter_links_are_valid(state, *reference, process_slot)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    unlink_waiter(state, process_slot);
    if (is_open) {
        error = maybe_reclaim_pipe(state, *reference - 1, io, &reclaimed);
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        if (reclaimed) {
            *reference = 0;
        }
    }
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
    if (!read && pipe->reader_count == 0) {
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
        vfs_copy_bytes(local, pipe->bytes + start, first);
        vfs_copy_bytes(local + first, pipe->bytes, count - first);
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
        vfs_copy_bytes(pipe->bytes + start, local, first);
        vfs_copy_bytes(pipe->bytes, local + first, count - first);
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
        const struct micros_vfs_pipe_waiter *waiter = &state->waiters[process_slot].pipe;
        struct micros_vfs_result_action action;

        if (waiter->previous != 0 || !io_waiter_owner_is_valid(state, reference, process_slot)
            || !waiter_links_are_valid(state, reference, process_slot)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (!ready(pipe, waiter->type, waiter->count)) {
            break;
        }
        if (io == NULL || io->reply_application == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        struct micros_vfs_request request;

        vfs_zero_bytes(&request, sizeof(request));
        request.type = waiter->type;
        request.source = waiter->endpoint;
        request.reply_token = waiter->reply_token;
        request.grant = waiter->grant;
        request.grant_offset = waiter->grant_offset;
        request.count = waiter->count;
        if (transfer_ready(state, pipe, &request, io, &action) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        unlink_waiter(state, process_slot);
        if (io->reply_application(io->context, &action) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return vfs_poll_wake(state, io);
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
    bool nonblock = (open_file->open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0
        || (request->flags & MICROS_VFS_READ_FLAG_NONBLOCK) != 0;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;

    if (!pipe_shape_is_valid(pipe)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (pipe->first_waiter != 0) {
        size_t first = pipe->first_waiter - 1;

        if (state->waiters[first].pipe.previous != 0 || !io_waiter_owner_is_valid(state, reference, first)
            || !waiter_links_are_valid(state, reference, first)
            || ready(pipe, state->waiters[first].pipe.type, state->waiters[first].pipe.count)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    if ((read && pipe->writer_count == 0 && pipe->count == 0) || (!read && pipe->reader_count == 0)) {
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
            && state->waiters[pipe->first_waiter - 1].pipe.type == request->type)) {
        if (nonblock) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_AGAIN, action);
            return MICROS_VFS_CORE_OK;
        }
        if (io->reply_application == NULL
            || state->processes[process_slot].waiter_kind != MICROS_VFS_WAITER_NONE
            || !vfs_bytes_are_zero(&state->waiters[process_slot], sizeof(state->waiters[process_slot]))) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (pipe->last_waiter != 0) {
            size_t last = pipe->last_waiter - 1;

            if (!io_waiter_owner_is_valid(state, reference, last) || !waiter_links_are_valid(state, reference, last)
                || state->waiters[last].pipe.next != 0 || state->waiters[last].pipe.type != request->type) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        enqueue_io(state, reference, process_slot, request);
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
    bool reclaimed = false;
    enum micros_vfs_core_error error;

    if (!pipe_shape_is_valid(pipe)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if ((access & MICROS_VFS_ACCESS_READ) != 0) {
        if (pipe->reader_count == 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        --pipe->reader_count;
    }
    if ((access & MICROS_VFS_ACCESS_WRITE) != 0) {
        if (pipe->writer_count == 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        --pipe->writer_count;
    }
    error = maybe_reclaim_pipe(state, slot, io, &reclaimed);
    if (error != MICROS_VFS_CORE_OK || reclaimed) {
        return error;
    }
    if (pipe->reader_count == 0 && pipe->writer_count == 0) {
        if (pipe->first_waiter != 0 || pipe->last_waiter != 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_zero_bytes(pipe->bytes, sizeof(pipe->bytes));
        pipe->head = 0;
        pipe->count = 0;
        return MICROS_VFS_CORE_OK;
    }
    return vfs_pipe_wake(state, (uint16_t)(slot + 1), io);
}

bool vfs_pipe_state_is_valid(const struct micros_vfs_state *state)
{
    bool queued[MICROS_VFS_PROCESS_CAPACITY];
    bool seen_vnode[MICROS_VFS_VNODE_CAPACITY];

    vfs_zero_bytes(queued, sizeof(queued));
    vfs_zero_bytes(seen_vnode, sizeof(seen_vnode));

    for (size_t slot = 0; slot < MICROS_VFS_PIPE_CAPACITY; ++slot) {
        const struct micros_vfs_pipe *pipe = &state->pipes[slot];
        uint32_t observed_readers = 0;
        uint32_t observed_writers = 0;
        uint16_t previous = 0;
        uint32_t type = 0;

        if (pipe_is_idle(pipe)) {
            if (pipe->vnode != 0 || pipe->head != 0 || pipe->count != 0
                || pipe->first_waiter != 0 || pipe->last_waiter != 0
                || pipe->open_waiter_first != 0 || pipe->open_waiter_last != 0
                || pipe->reserved != 0) {
                return false;
            }
            continue;
        }
        if (state->phase != MICROS_VFS_PHASE_MOUNTED || !pipe_shape_is_valid(pipe)) {
            return false;
        }
        if (pipe->vnode != 0) {
            const struct micros_vfs_vnode *vnode = &state->vnodes[pipe->vnode - 1];

            if (vnode->state != MICROS_VFS_VNODE_ACTIVE
                || !vfs_mode_is_fifo(vnode->mode)
                || seen_vnode[pipe->vnode - 1]) {
                return false;
            }
            seen_vnode[pipe->vnode - 1] = true;
        }
        for (size_t open_slot = 0; open_slot < MICROS_VFS_OPEN_FILE_CAPACITY; ++open_slot) {
            const struct micros_vfs_open_file *file = &state->open_files[open_slot];

            if (file->state != MICROS_VFS_OPEN_FILE_ACTIVE
                || file->kind != MICROS_VFS_OBJECT_PIPE
                || file->pipe != slot + 1) {
                continue;
            }
            if ((file->access & MICROS_VFS_ACCESS_READ) != 0) {
                ++observed_readers;
            }
            if ((file->access & MICROS_VFS_ACCESS_WRITE) != 0) {
                ++observed_writers;
            }
        }
        if (observed_readers != pipe->reader_count || observed_writers != pipe->writer_count) {
            return false;
        }
        if (pipe->vnode == 0 && (observed_readers > 1 || observed_writers > 1)) {
            return false;
        }
        if (pipe->reader_count == 0 && pipe->writer_count == 0
            && (pipe->head != 0 || pipe->count != 0
                || pipe->first_waiter != 0 || pipe->last_waiter != 0)) {
            return false;
        }
        for (uint16_t ref = pipe->first_waiter; ref != 0; ref = state->waiters[ref - 1].pipe.next) {
            if (!vfs_reference_is_valid(ref, MICROS_VFS_PROCESS_CAPACITY) || queued[ref - 1]) {
                return false;
            }
            const struct micros_vfs_pipe_waiter *waiter = &state->waiters[ref - 1].pipe;

            if (!io_waiter_owner_is_valid(state, (uint16_t)(slot + 1), ref - 1)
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
        previous = 0;
        for (uint16_t ref = pipe->open_waiter_first; ref != 0; ref = state->waiters[ref - 1].pipe.next) {
            if (!vfs_reference_is_valid(ref, MICROS_VFS_PROCESS_CAPACITY) || queued[ref - 1]) {
                return false;
            }
            const struct micros_vfs_pipe_waiter *waiter = &state->waiters[ref - 1].pipe;

            if (!open_waiter_owner_is_valid(state, (uint16_t)(slot + 1), ref - 1)
                || waiter->previous != previous
                || open_waiter_is_ready(pipe, waiter->count)) {
                return false;
            }
            queued[ref - 1] = true;
            previous = ref;
        }
        if (pipe->open_waiter_last != previous) {
            return false;
        }
    }
    for (size_t slot = 0; slot < MICROS_VFS_PROCESS_CAPACITY; ++slot) {
        if (!queued[slot] && state->processes[slot].waiter_kind == MICROS_VFS_WAITER_PIPE) {
            return false;
        }
    }
    return true;
}
