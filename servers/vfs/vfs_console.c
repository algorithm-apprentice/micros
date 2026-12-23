#include "servers/vfs/vfs_internal.h"

#include "lib/vfs/vfs_protocol.h"

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
static enum vfs_core_error submit_test_drain(
    struct vfs_state *state,
    size_t pending_slot,
    uint64_t reply_token,
    uint64_t request_id,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
#endif

static void advance_tty_request_id(
    struct vfs_state *state,
    uint64_t request_id
)
{
    if (state->next_tty_request_id != request_id) {
        return;
    }
    state->next_tty_request_id =
        vfs_tty_request_id_successor(request_id);
}

enum vfs_core_error vfs_console_call(
    const struct vfs_io *io,
    const struct vfs_tty_request *request,
    struct vfs_tty_response *response
)
{
    if (
        io == NULL
        || io->tty_call == NULL
        || io->tty_call(
            io->context,
            request,
            response
        ) != VFS_BACKEND_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

bool vfs_console_path_is_selected(const uint8_t *path, uint32_t length)
{
    static const char name[] = "/dev/console";

    if (path == NULL || length != sizeof(name)) {
        return false;
    }
    for (size_t i = 0; i < sizeof(name); ++i) {
        if (path[i] != (uint8_t)name[i]) {
            return false;
        }
    }
    return true;
}

bool vfs_process_is_chrooted(
    const struct vfs_state *state,
    size_t process_slot
)
{
    if (
        state == NULL
        || process_slot >= VFS_PROCESS_CAPACITY
        || state->processes[process_slot].state != VFS_PROCESS_ACTIVE
    ) {
        return false;
    }
    uint16_t rv = state->processes[process_slot].root_vnode;

    return rv == 0 || !state->vnodes[rv - 1U].mount_root
        || state->processes[process_slot].root_mount_id != 0U;
}

bool vfs_console_path_selected_for(
    const struct vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
)
{
    return !vfs_process_is_chrooted(state, process_slot)
        && vfs_console_path_is_selected(path, length);
}

bool vfs_pty_path_selected_for(
    const struct vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
)
{
    return !vfs_process_is_chrooted(state, process_slot)
        && vfs_pty_path_is_selected(path, length);
}

bool vfs_ctty_path_selected_for(
    const struct vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
)
{
    return !vfs_process_is_chrooted(state, process_slot)
        && vfs_ctty_path_is_selected(path, length);
}

void vfs_console_open(
    struct vfs_state *state, size_t process_slot, size_t descriptor, size_t open_file_slot,
    const struct vfs_request *request, struct vfs_result_action *action
)
{
    struct vfs_process_record *process = &state->processes[process_slot];
    uint32_t flags = request->open_flags;

    if ((flags & VFS_OPEN_DIRECTORY) != 0) {
        vfs_prepare_result(request, VFS_RESULT_NOT_DIRECTORY, action);
        return;
    }
    if ((flags & VFS_OPEN_EXEC) != 0) {
        vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
        return;
    }
    if ((flags & VFS_OPEN_EXCLUSIVE) != 0) {
        vfs_prepare_result(request, VFS_RESULT_EXISTS, action);
        return;
    }
    if (process->euid != 0 && !(vfs_has_console(state, process)
                               && vfs_ctty_path_selected_for(
                                   state, process_slot, state->client_page, request->path_length
                               ))) {
        vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
        return;
    }
    state->open_files[open_file_slot] = (struct vfs_open_file){
        .state = VFS_OPEN_FILE_ACTIVE,
        .kind = VFS_OBJECT_CONSOLE,
        .access = flags & VFS_ACCESS_DEFINED_MASK,
        .open_flags = flags & (VFS_ACCESS_DEFINED_MASK | VFS_STATUS_SETTABLE_MASK),
        .reference_count = 1,
    };
    process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1);
    process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptor;
    action->mode = VFS_MODE_CHAR | 0600;
}

enum vfs_core_error vfs_console_handle_read(
    struct vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    enum vfs_result *immediate_result,
    struct vfs_result_action *action
)
{
    bool nonblocking = (request->flags & VFS_READ_FLAG_NONBLOCK) != 0
        || (state->open_files[open_file_slot].open_flags & VFS_OPEN_NONBLOCK) != 0;
    struct vfs_tty_request tty_request = {
        .operation = VFS_TTY_SUBMIT_READ,
        .flags = nonblocking ? TTY_READ_FLAG_NONBLOCK : 0,
        .request_id = state->next_tty_request_id,
        .count = request->count,
        .deadline = request->read_deadline,
        .interval = request->read_interval,
    };
    struct vfs_tty_response response = {0};
    enum vfs_result result;
    grant_t grant = GRANT_NONE;

    if (tty_request.deadline != 0) {
        tty_request.flags |= TTY_READ_FLAG_DEADLINE;
    }

    if (vfs_is_background_tty(state, process_slot, &state->open_files[open_file_slot])) {
        (void)vfs_park_bg_job(
            state, process_slot, &state->open_files[open_file_slot], request, false, io, immediate_result
        );
        return VFS_CORE_OK;
    }

    size_t active_slot = vfs_find_active_tty_pending(state);
    size_t free_slot = vfs_find_free_pending_slot(state);

    if (
        vfs_validate_application_range(
            request,
            io,
            GRANT_PERMISSION_WRITE,
            &result
        ) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        *immediate_result = result;
        return VFS_CORE_OK;
    }
    if (free_slot >= VFS_PENDING_OPERATION_CAPACITY) {
        *immediate_result = VFS_RESULT_BUSY;
        return VFS_CORE_OK;
    }
    if (active_slot < VFS_PENDING_OPERATION_CAPACITY) {
        if (state->next_pending_seq == 0) {
            *immediate_result = VFS_RESULT_NO_SPACE;
            return VFS_CORE_OK;
        }
        state->pending_ops[free_slot] = (struct vfs_pending_operation){
            .state = VFS_PENDING_TTY_READ_QUEUED,
            .process_slot = (uint16_t)process_slot,
            .descriptor = (uint16_t)request->descriptor,
            .open_file = (uint16_t)open_file_slot,
            .endpoint = request->source,
            .flags = nonblocking ? TTY_READ_FLAG_NONBLOCK : 0,
            .reply_token = request->reply_token,
            .application_grant = request->grant,
            .tty_grant = GRANT_NONE,
            .application_offset = request->grant_offset,
            .count = request->count,
            .enqueue_seq = state->next_pending_seq++,
            .file_offset = request->read_deadline,
            .read_interval = request->read_interval,
        };
        *immediate_result = VFS_RESULT_OK;
        return VFS_CORE_OK;
    }
    if (state->next_tty_request_id == 0) {
        *immediate_result = VFS_RESULT_NO_SPACE;
        return VFS_CORE_OK;
    }
    state->tty_page_owner = VFS_PAGE_SYNCHRONOUS;
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->tty_endpoint,
            state->tty_page,
            request->count,
            GRANT_PERMISSION_WRITE,
            &grant,
            &result
        ) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        state->tty_page_owner = VFS_PAGE_FREE;
        *immediate_result = result;
        return VFS_CORE_OK;
    }
    tty_request.grant = grant;
    if (
        vfs_console_call(io, &tty_request, &response)
            != VFS_CORE_OK
        || response.request_id != tty_request.request_id
        || response.transferred_count != 0
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    advance_tty_request_id(state, tty_request.request_id);
    if (response.result != TTY_RESULT_OK) {
        if (vfs_revoke_backend_grant(io, grant) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        state->tty_page_owner = VFS_PAGE_FREE;
        if (response.result == TTY_RESULT_AGAIN && nonblocking) {
            *immediate_result = VFS_RESULT_AGAIN;
        } else if (response.result == TTY_RESULT_TIMED_WAIT && !nonblocking) {
            *immediate_result = VFS_RESULT_OK;
            vfs_prepare_result(request, VFS_RESULT_TIMED_WAIT, action);
            action->mode = response.read_timing;
            action->position = response.deadline;
        } else {
            return VFS_CORE_ERROR_INVARIANT;
        }
        return VFS_CORE_OK;
    }
    state->pending_ops[free_slot] =
        (struct vfs_pending_operation){
            .state =
                VFS_PENDING_TTY_READ_WAIT_COMPLETION,
            .process_slot = (uint16_t)process_slot,
            .descriptor = (uint16_t)request->descriptor,
            .open_file = (uint16_t)open_file_slot,
            .endpoint = request->source,
            .reply_token = request->reply_token,
            .application_grant = request->grant,
            .tty_grant = grant,
            .application_offset = request->grant_offset,
            .count = request->count,
            .request_id = tty_request.request_id,
        };
    state->tty_page_owner = VFS_PAGE_TTY_READ;
    *immediate_result = VFS_RESULT_OK;
    return VFS_CORE_OK;
}

static enum vfs_core_error prepare_console_write_transfer(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_tty_request *tty_request,
    grant_t *grant,
    enum vfs_result *result
)
{
    enum vfs_client_result copy_result;

    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->tty_page_owner = VFS_PAGE_SYNCHRONOUS;
    copy_result = io->client_copy(
        io->context,
        VFS_CLIENT_FROM_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        state->tty_page,
        request->count
    );
    if (copy_result == VFS_CLIENT_REJECTED) {
        state->tty_page_owner = VFS_PAGE_FREE;
        *result = VFS_RESULT_GRANT;
        return VFS_CORE_OK;
    }
    if (copy_result != VFS_CLIENT_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (state->next_tty_request_id == 0) {
        state->tty_page_owner = VFS_PAGE_FREE;
        *result = VFS_RESULT_NO_SPACE;
        return VFS_CORE_OK;
    }
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->tty_endpoint,
            state->tty_page,
            request->count,
            GRANT_PERMISSION_READ,
            grant,
            result
        ) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != VFS_RESULT_OK) {
        state->tty_page_owner = VFS_PAGE_FREE;
        return VFS_CORE_OK;
    }
    tty_request->grant = *grant;
    return VFS_CORE_OK;
}

static enum vfs_core_error submit_console_write(
    const struct vfs_io *io,
    const struct vfs_tty_request *tty_request,
    struct vfs_tty_response *response
)
{
    if (
        vfs_console_call(io, tty_request, response)
            != VFS_CORE_OK
        || response->request_id != tty_request->request_id
        || response->transferred_count != 0
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error publish_console_write(
    struct vfs_state *state,
    size_t pending_slot,
    size_t process_slot,
    size_t open_file_slot,
    const struct vfs_request *request,
    const struct vfs_tty_request *tty_request,
    const struct vfs_tty_response *response,
    grant_t grant,
    enum vfs_result *immediate_result
)
{
    if (response->result != TTY_RESULT_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->tty_page_owner = VFS_PAGE_TTY_WRITE;
    advance_tty_request_id(state, tty_request->request_id);
    state->pending_ops[pending_slot] =
        (struct vfs_pending_operation){
            .state =
                VFS_PENDING_TTY_WRITE_WAIT_COMPLETION,
            .process_slot = (uint16_t)process_slot,
            .descriptor = (uint16_t)request->descriptor,
            .open_file = (uint16_t)open_file_slot,
            .endpoint = request->source,
            .reply_token = request->reply_token,
            .application_grant = GRANT_NONE,
            .tty_grant = grant,
            .count = request->count,
            .request_id = tty_request->request_id,
        };
    *immediate_result = VFS_RESULT_OK;
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_console_handle_write(
    struct vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    bool allow_bg,
    enum vfs_result *immediate_result
)
{
    struct vfs_tty_request tty_request = {
        .operation = VFS_TTY_SUBMIT_WRITE,
        .request_id = state->next_tty_request_id,
        .count = request->count,
    };
    struct vfs_tty_response response = {0};
    enum vfs_core_error error;
    enum vfs_result result = VFS_RESULT_OK;
    grant_t grant = GRANT_NONE;
    size_t active_slot;
    size_t free_slot;

    if (!allow_bg && state->console_tostop
        && vfs_is_background_tty(state, process_slot, &state->open_files[open_file_slot])) {
        error = vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result);
        if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
            if (error == VFS_CORE_OK) {
                *immediate_result = result;
            }
            return error;
        }
        (void)vfs_park_bg_job(
            state, process_slot, &state->open_files[open_file_slot], request, true, io, immediate_result
        );
        return VFS_CORE_OK;
    }

    free_slot = vfs_find_free_pending_slot(state);
    if (free_slot >= VFS_PENDING_OPERATION_CAPACITY) {
        *immediate_result = VFS_RESULT_BUSY;
        return VFS_CORE_OK;
    }
    active_slot = vfs_find_active_tty_pending(state);
    if (active_slot < VFS_PENDING_OPERATION_CAPACITY) {
        error = vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result);
        if (error != VFS_CORE_OK) {
            return error;
        }
        if (result != VFS_RESULT_OK) {
            *immediate_result = result;
            return VFS_CORE_OK;
        }
        if (state->next_pending_seq == 0) {
            *immediate_result = VFS_RESULT_NO_SPACE;
            return VFS_CORE_OK;
        }
        state->pending_ops[free_slot] = (struct vfs_pending_operation){
            .state = VFS_PENDING_TTY_WRITE_QUEUED,
            .process_slot = (uint16_t)process_slot,
            .descriptor = (uint16_t)request->descriptor,
            .open_file = (uint16_t)open_file_slot,
            .endpoint = request->source,
            .reply_token = request->reply_token,
            .application_grant = request->grant,
            .tty_grant = GRANT_NONE,
            .application_offset = request->grant_offset,
            .count = request->count,
            .enqueue_seq = state->next_pending_seq++,
        };
        *immediate_result = VFS_RESULT_OK;
        return VFS_CORE_OK;
    }

    error = prepare_console_write_transfer(
        state,
        request,
        io,
        &tty_request,
        &grant,
        &result
    );
    if (error != VFS_CORE_OK) {
        return error;
    }
    if (result != VFS_RESULT_OK) {
        *immediate_result = result;
        return VFS_CORE_OK;
    }
    error = submit_console_write(io, &tty_request, &response);
    if (error != VFS_CORE_OK) {
        return error;
    }
    return publish_console_write(
        state,
        free_slot,
        process_slot,
        open_file_slot,
        request,
        &tty_request,
        &response,
        grant,
        immediate_result
    );
}

static void clear_pending_slot(struct vfs_state *state, size_t slot)
{
    vfs_zero_bytes(&state->pending_ops[slot], sizeof(state->pending_ops[slot]));
}

static void set_pending_debt_slot(
    struct vfs_state *state,
    size_t slot,
    enum vfs_pending_state debt
)
{
    clear_pending_slot(state, slot);
    state->pending_ops[slot].state = debt;
}

static size_t find_next_queued_tty_slot(const struct vfs_state *state)
{
    size_t best = VFS_PENDING_OPERATION_CAPACITY;
    uint64_t best_seq = UINT64_MAX;

    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        const struct vfs_pending_operation *p = &state->pending_ops[i];

        if (vfs_pending_is_tty_queued_state(p->state) && p->enqueue_seq < best_seq) {
            best = i;
            best_seq = p->enqueue_seq;
        }
    }
    return best;
}

enum vfs_core_error vfs_console_pump_queued(
    struct vfs_state *state,
    const struct vfs_io *io
)
{
    while (vfs_find_active_tty_pending(state) >= VFS_PENDING_OPERATION_CAPACITY) {
        size_t slot = find_next_queued_tty_slot(state);
        struct vfs_pending_operation q;
        struct vfs_request req;
        struct vfs_result_action immediate_action;
        enum vfs_result immediate_result = VFS_RESULT_OK;
        enum vfs_core_error error;

        if (slot >= VFS_PENDING_OPERATION_CAPACITY) {
            return VFS_CORE_OK;
        }
        vfs_copy_bytes(&q, &state->pending_ops[slot], sizeof(q));
        clear_pending_slot(state, slot);
        vfs_zero_bytes(&req, sizeof(req));
        vfs_zero_bytes(&immediate_action, sizeof(immediate_action));
        req.version = VFS_PROTOCOL_VERSION;
        req.source = q.endpoint;
        req.reply_token = q.reply_token;
        req.descriptor = q.descriptor;
        req.grant = q.application_grant;
        req.grant_offset = q.application_offset;
        req.count = (uint32_t)q.count;
        if (q.state == VFS_PENDING_TTY_READ_QUEUED) {
            req.type = VFS_MESSAGE_READ;
            req.flags = (q.flags & TTY_READ_FLAG_NONBLOCK) != 0 ? VFS_READ_FLAG_NONBLOCK : 0;
            req.read_deadline = q.file_offset;
            req.read_interval = q.read_interval;
            error = vfs_console_handle_read(
                state, q.process_slot, q.open_file, &req, io, &immediate_result, &immediate_action
            );
        } else {
            req.type = VFS_MESSAGE_WRITE;
            error = vfs_console_handle_write(
                state, q.process_slot, q.open_file, &req, io, true, &immediate_result
            );
        }
        if (error != VFS_CORE_OK) {
            return error;
        }
        if (immediate_result != VFS_RESULT_OK) {
            vfs_prepare_result(&req, immediate_result, &immediate_action);
        }
        if (immediate_action.active) {
            if (io == NULL || io->reply_application == NULL
                || io->reply_application(io->context, &immediate_action) != VFS_BACKEND_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return VFS_CORE_OK;
}

static void prepare_pending_action(
    const struct vfs_pending_operation *pending,
    uint32_t request_type,
    uint64_t transferred_count,
    struct vfs_result_action *action
)
{
    vfs_zero_bytes(action, sizeof(*action));
    action->active = true;
    action->reply_token = pending->reply_token;
    action->request_type = request_type;
    action->result = VFS_RESULT_OK;
    action->transferred_count = transferred_count;
}

static enum vfs_core_error collect_tty_completion(
    struct vfs_state *state,
    size_t active_slot,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_pending_operation pending;
    struct vfs_tty_request request;
    struct vfs_tty_response response;
    enum vfs_client_result copy_result;

    vfs_copy_bytes(&pending, &state->pending_ops[active_slot], sizeof(pending));
    vfs_zero_bytes(&request, sizeof(request));
    request.operation = VFS_TTY_COLLECT;
    request.request_id = pending.request_id;
    vfs_zero_bytes(&response, sizeof(response));

    if (
        vfs_console_call(io, &request, &response)
            != VFS_CORE_OK
        || response.request_id != pending.request_id
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (
        pending.state
            == VFS_PENDING_TTY_READ_WAIT_COMPLETION
    ) {
        if (
            (response.result != TTY_RESULT_OK && response.result != TTY_RESULT_TIMED_WAIT)
            || (response.result == TTY_RESULT_TIMED_WAIT
                && (response.read_timing == 0 || response.read_timing > UINT8_MAX
                    || response.transferred_count != 0))
            || response.transferred_count > pending.count
            || (response.result == TTY_RESULT_OK && response.read_timing != 0
                && (!vfs_read_timing_is_valid(response.read_timing, response.transferred_count)
                    || response.transferred_count >= pending.count))
            || vfs_revoke_backend_grant(
                io,
                pending.tty_grant
            ) != VFS_CORE_OK
            || io->client_copy == NULL
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        state->tty_page_owner = VFS_PAGE_FREE;
        if (response.transferred_count != 0) {
            copy_result = io->client_copy(
                io->context, VFS_CLIENT_TO_APPLICATION, pending.endpoint,
                pending.application_grant, pending.application_offset, state->tty_page,
                response.transferred_count
            );
            if (copy_result != VFS_CLIENT_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
        clear_pending_slot(state, active_slot);
        prepare_pending_action(
            &pending,
            VFS_MESSAGE_READ,
            response.transferred_count,
            action
        );
        if (response.result == TTY_RESULT_TIMED_WAIT) {
            action->result = VFS_RESULT_TIMED_WAIT;
        }
        action->mode = response.read_timing;
        action->position = response.deadline;
        return vfs_console_pump_queued(state, io);
    }
    if (
        pending.state
            == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
    ) {
        if (response.result != TTY_RESULT_OK || response.transferred_count != pending.count
            || response.read_timing != 0 || response.deadline != 0
            || vfs_revoke_backend_grant(io, pending.tty_grant) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        state->tty_page_owner = VFS_PAGE_FREE;
        clear_pending_slot(state, active_slot);
        prepare_pending_action(
            &pending,
            VFS_MESSAGE_WRITE,
            response.transferred_count,
            action
        );
        return vfs_console_pump_queued(state, io);
    }
    return VFS_CORE_ERROR_INVARIANT;
}

enum vfs_core_error vfs_console_cancel_or_collect(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    bool *debt,
    struct vfs_tty_response *completion
)
{
    size_t slot = vfs_find_tty_pending_by_endpoint(state, endpoint);
    struct vfs_pending_operation pending;
    struct vfs_tty_request request;
    struct vfs_tty_response response;

    *debt = false;
    if (completion != NULL) {
        vfs_zero_bytes(completion, sizeof(*completion));
    }
    if (slot >= VFS_PENDING_OPERATION_CAPACITY) {
        return VFS_CORE_OK;
    }
    vfs_copy_bytes(&pending, &state->pending_ops[slot], sizeof(pending));
    vfs_zero_bytes(&request, sizeof(request));
    request.request_id = pending.request_id;
    vfs_zero_bytes(&response, sizeof(response));
    switch (pending.state) {
    case VFS_PENDING_TTY_READ_QUEUED:
    case VFS_PENDING_TTY_WRITE_QUEUED:
        clear_pending_slot(state, slot);
        return VFS_CORE_OK;
    case VFS_PENDING_TTY_READ_WAIT_COMPLETION:
        request.operation = VFS_TTY_CANCEL;
        if (
            vfs_console_call(io, &request, &response)
                != VFS_CORE_OK
            || response.request_id != pending.request_id
            || response.transferred_count != 0
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (response.result == TTY_RESULT_REQUEST) {
            request.operation = VFS_TTY_COLLECT;
            if (
                vfs_console_call(io, &request, &response)
                    != VFS_CORE_OK
                || (response.result != TTY_RESULT_OK && response.result != TTY_RESULT_TIMED_WAIT)
                || response.request_id != pending.request_id
                || response.transferred_count > pending.count
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            *debt = true;
            if (completion != NULL) {
                *completion = response;
            }
        } else if (response.result != TTY_RESULT_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (
            vfs_revoke_backend_grant(io, pending.tty_grant)
                != VFS_CORE_OK
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        state->tty_page_owner = VFS_PAGE_FREE;
        if (*debt) {
            set_pending_debt_slot(
                state,
                slot,
                VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
            );
            return VFS_CORE_OK;
        }
        clear_pending_slot(state, slot);
        return vfs_console_pump_queued(state, io);
    case VFS_PENDING_TTY_WRITE_WAIT_COMPLETION:
        request.operation = VFS_TTY_CANCEL;
        if (
            vfs_console_call(io, &request, &response)
                != VFS_CORE_OK
            || response.request_id != pending.request_id
            || response.transferred_count != 0
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (response.result == TTY_RESULT_REQUEST) {
            request.operation = VFS_TTY_COLLECT;
            if (vfs_console_call(io, &request, &response) != VFS_CORE_OK
                || response.result != TTY_RESULT_OK
                || response.request_id != pending.request_id
                || response.transferred_count != pending.count) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            *debt = true;
            if (completion != NULL) {
                *completion = response;
            }
        } else if (response.result != TTY_RESULT_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (vfs_revoke_backend_grant(io, pending.tty_grant) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        state->tty_page_owner = VFS_PAGE_FREE;
        if (*debt) {
            set_pending_debt_slot(state, slot, VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT);
            return VFS_CORE_OK;
        }
        clear_pending_slot(state, slot);
        return vfs_console_pump_queued(state, io);
    case VFS_PENDING_NONE:
    case VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT:
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    case VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE:
#endif
    case VFS_PENDING_MFS_READ_ASYNC:
    case VFS_PENDING_MFS_WRITE_ASYNC:
    case VFS_PENDING_MFS_READ_QUEUED:
    case VFS_PENDING_MFS_WRITE_QUEUED:
    case VFS_PENDING_MFS_CANCELLED:
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_ERROR_INVARIANT;
}

enum vfs_core_error vfs_console_cleanup_pending_operation(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    bool *debt
)
{
    bool any_debt = false;

    *debt = false;
    while (vfs_endpoint_has_tty_pending(state, endpoint)) {
        bool one_debt = false;

        if (vfs_console_cancel_or_collect(state, endpoint, io, &one_debt, NULL) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (one_debt) {
            any_debt = true;
        }
    }
    *debt = any_debt;
    return VFS_CORE_OK;
}

static uint64_t expected_tty_event(
    enum vfs_pending_state state
)
{
    switch (state) {
    case VFS_PENDING_TTY_READ_WAIT_COMPLETION:
    case VFS_PENDING_TTY_WRITE_WAIT_COMPLETION:
    case VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT:
        return TTY_EVENT_COMPLETION;
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    case VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE:
        return TTY_EVENT_WRITABLE;
#endif
    case VFS_PENDING_NONE:
    case VFS_PENDING_TTY_READ_QUEUED:
    case VFS_PENDING_TTY_WRITE_QUEUED:
    case VFS_PENDING_MFS_READ_ASYNC:
    case VFS_PENDING_MFS_WRITE_ASYNC:
    case VFS_PENDING_MFS_READ_QUEUED:
    case VFS_PENDING_MFS_WRITE_QUEUED:
    case VFS_PENDING_MFS_CANCELLED:
        return 0;
    }
}

enum vfs_core_error vfs_console_handle_notification(
    struct vfs_state *state,
    uint64_t events,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    uint64_t signal_events = events & TTY_EVENT_SIGNAL_MASK;
    uint64_t io_events = events & ~TTY_EVENT_SIGNAL_MASK;
    size_t active_slot = vfs_find_active_tty_pending(state);
    enum vfs_pending_state active_state = active_slot < VFS_PENDING_OPERATION_CAPACITY
        ? state->pending_ops[active_slot].state : VFS_PENDING_NONE;

    if (
        events == 0
        || (events & ~(TTY_EVENT_COMPLETION | TTY_EVENT_WRITABLE
                       | TTY_EVENT_SIGNAL_MASK)) != 0
        || (io_events != 0 && io_events != expected_tty_event(active_state))
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    vfs_zero_bytes(action, sizeof(*action));
    if (signal_events != 0 && io != NULL && io->notify_pm != NULL) {
        uint64_t pm_events = 0;

        if ((signal_events & TTY_EVENT_SIGINT) != 0) {
            pm_events |= VFS_PM_EVENT_SIGINT;
        }
        if ((signal_events & TTY_EVENT_SIGQUIT) != 0) {
            pm_events |= VFS_PM_EVENT_SIGQUIT;
        }
        if ((signal_events & TTY_EVENT_SIGTSTP) != 0) {
            pm_events |= VFS_PM_EVENT_SIGTSTP;
        }
        if ((signal_events & TTY_EVENT_SIGWINCH) != 0) {
            pm_events |= VFS_PM_EVENT_SIGWINCH;
        }
        if (pm_events != 0) {
            (void)io->notify_pm(io->context, pm_events);
        }
    }
    if ((io_events & TTY_EVENT_COMPLETION) != 0) {
        if (active_state == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT) {
            clear_pending_slot(state, active_slot);
            if (vfs_console_pump_queued(state, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else if (
            active_state == VFS_PENDING_TTY_READ_WAIT_COMPLETION
            || active_state == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        ) {
            if (
                collect_tty_completion(state, active_slot, io, action)
                    != VFS_CORE_OK
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    if ((io_events & TTY_EVENT_WRITABLE) != 0) {
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
        if (active_state == VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE) {
            uint64_t reply_token =
                state->pending_ops[active_slot].reply_token;
            uint64_t request_id =
                state->pending_ops[active_slot].request_id;

            if (
                submit_test_drain(
                    state,
                    active_slot,
                    reply_token,
                    request_id,
                    io,
                    action
                ) != VFS_CORE_OK
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            return VFS_CORE_ERROR_INVARIANT;
        }
#else
        return VFS_CORE_ERROR_INVARIANT;
#endif
    }
    return VFS_CORE_OK;
}

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
static void prepare_test_drain_action(
    uint64_t reply_token,
    enum vfs_result result,
    struct vfs_result_action *action
)
{
    vfs_zero_bytes(action, sizeof(*action));
    action->active = true;
    action->reply_token = reply_token;
    action->request_type = VFS_TEST_MESSAGE_DRAIN;
    action->result = result;
}

static enum vfs_core_error submit_test_drain(
    struct vfs_state *state,
    size_t pending_slot,
    uint64_t reply_token,
    uint64_t request_id,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_tty_request request;
    struct vfs_tty_response response;

    vfs_zero_bytes(&request, sizeof(request));
    request.operation = VFS_TTY_TEST_DRAIN;
    request.request_id = request_id;
    vfs_zero_bytes(&response, sizeof(response));

    if (
        vfs_console_call(io, &request, &response)
            != VFS_CORE_OK
        || response.request_id != request_id
        || response.transferred_count != 0
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (response.result == TTY_RESULT_BUSY) {
        state->pending_ops[pending_slot] =
            (struct vfs_pending_operation){
                .state =
                    VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE,
                .reply_token = reply_token,
                .application_grant = GRANT_NONE,
                .tty_grant = GRANT_NONE,
                .request_id = request_id,
            };
        return VFS_CORE_OK;
    }
    if (response.result != TTY_RESULT_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    advance_tty_request_id(state, request_id);
    clear_pending_slot(state, pending_slot);
    /* Test quiescence drain: release unmapped clean page cache frames before baseline check. */
    vfs_pcache_drop_clean(state, io);
    prepare_test_drain_action(
        reply_token,
        VFS_RESULT_OK,
        action
    );
    return vfs_console_pump_queued(state, io);
}

enum vfs_core_error vfs_console_begin_test_drain(
    struct vfs_state *state,
    uint64_t reply_token,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    size_t free_slot = vfs_find_free_pending_slot(state);

    if (
        vfs_find_active_tty_pending(state) < VFS_PENDING_OPERATION_CAPACITY
        || free_slot >= VFS_PENDING_OPERATION_CAPACITY
    ) {
        prepare_test_drain_action(
            reply_token,
            VFS_RESULT_BUSY,
            action
        );
        return VFS_CORE_OK;
    }
    if (state->next_tty_request_id == 0) {
        prepare_test_drain_action(
            reply_token,
            VFS_RESULT_NO_SPACE,
            action
        );
        return VFS_CORE_OK;
    }
    if (
        submit_test_drain(
            state,
            free_slot,
            reply_token,
            state->next_tty_request_id,
            io,
            action
        ) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}
#endif

/* ---- Terminal control dispatch (consolidated from vfs_tty_ioctl.c) ---- */

enum vfs_core_error vfs_copy_tty_control_buffer(
    const struct vfs_request *request, const struct vfs_io *io,
    enum vfs_client_direction direction, void *buffer, size_t size, struct vfs_result_action *action
)
{
    if (request->count < size || request->count > VFS_TRANSFER_MAX || request->grant == 0
        || request->grant == GRANT_NONE || request->grant_offset > UINT64_MAX - size) {
        action->result = VFS_RESULT_MALFORMED;
        return VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    enum vfs_client_result result = io->client_copy(
        io->context, direction, request->source, request->grant, request->grant_offset, buffer,
        size
    );

    if (result == VFS_CLIENT_REJECTED) {
        action->result = VFS_RESULT_GRANT;
    }
    return result == VFS_CLIENT_INVARIANT ? VFS_CORE_ERROR_INVARIANT : VFS_CORE_OK;
}

static enum vfs_result tty_control_result(enum tty_result result)
{
    switch (result) {
    case TTY_RESULT_OK:
        return VFS_RESULT_OK;
    case TTY_RESULT_AGAIN:
        return VFS_RESULT_TRY_DRAIN;
    case TTY_RESULT_BUSY:
        return VFS_RESULT_BUSY;
    case TTY_RESULT_MALFORMED:
        return VFS_RESULT_MALFORMED;
    case TTY_RESULT_GRANT:
    case TTY_RESULT_PENDING:
    case TTY_RESULT_TIMED_WAIT:
    case TTY_RESULT_REQUEST:
    case TTY_RESULT_STATE:
    case TTY_RESULT_CALLER:
    case TTY_RESULT_BAD_VERSION:
    case TTY_RESULT_BAD_TYPE:
        return VFS_RESULT_IO;
    }
    return VFS_RESULT_IO;
}

static enum vfs_core_error exchange_control(
    const struct vfs_io *io,
    const struct vfs_tty_request *request, struct vfs_tty_response *response,
    struct vfs_result_action *action
)
{
    if (vfs_console_call(io, request, response) != VFS_CORE_OK
        || response->request_id != request->request_id) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    action->result = tty_control_result(response->result);
    return VFS_CORE_OK;
}

static enum vfs_core_error control_attributes(
    struct vfs_state *state, const struct vfs_request *request,
    const struct vfs_io *io, struct vfs_tty_request *tty_request,
    struct vfs_result_action *action
)
{
    bool get = tty_request->operation == VFS_TTY_GET_TERMIOS;
    struct vfs_tty_response response;
    enum vfs_result grant_result;
    enum vfs_core_error error;

    vfs_zero_bytes(&response, sizeof(response));
    if (state->client_page_owner != VFS_PAGE_FREE) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    bool next_tostop = false;
    if (get) {
        error = vfs_validate_application_range(request, io, GRANT_PERMISSION_WRITE, &action->result);
    } else {
        error = vfs_copy_tty_control_buffer(request, io, VFS_CLIENT_FROM_APPLICATION, state->client_page,
                                            request->count, action);
        if (error == VFS_CORE_OK && action->result == VFS_RESULT_OK) {
            next_tostop = ((((const struct termios_wire *)state->client_page)->c_lflag)
                           & TERMIOS_TOSTOP) != 0;
        }
    }
    if (error != VFS_CORE_OK || action->result != VFS_RESULT_OK) {
        return error;
    }
    state->client_page_owner = VFS_PAGE_SYNCHRONOUS;
    tty_request->count = request->count;
    error = vfs_create_backend_grant(
        state, io, state->tty_endpoint, state->client_page, request->count,
        get ? GRANT_PERMISSION_WRITE : GRANT_PERMISSION_READ, &tty_request->grant, &grant_result
    );
    if (error != VFS_CORE_OK || grant_result != VFS_RESULT_OK) {
        state->client_page_owner = VFS_PAGE_FREE;
        if (error == VFS_CORE_OK) {
            action->result = grant_result;
        }
        return error;
    }
    error = exchange_control(io, tty_request, &response, action);
    enum vfs_core_error revoke = vfs_revoke_backend_grant(io, tty_request->grant);

    state->client_page_owner = VFS_PAGE_FREE;
    if (error != VFS_CORE_OK || revoke != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (!get && action->result == VFS_RESULT_OK) {
        state->console_tostop = next_tostop;
        if (request->count == sizeof(state->console_termios)) {
            vfs_copy_bytes(
                &state->console_termios,
                state->client_page,
                sizeof(state->console_termios)
            );
            state->console_termios_cached = true;
        }
    }
    if (get && action->result == VFS_RESULT_OK) {
        error = vfs_copy_tty_control_buffer(request, io, VFS_CLIENT_TO_APPLICATION, state->client_page,
                                            request->count, action);
        if (error == VFS_CORE_OK && action->result == VFS_RESULT_OK) {
            action->transferred_count = request->count;
        }
    }
    return error;
}

static enum vfs_core_error control_window(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io, struct vfs_tty_request *tty_request,
    struct vfs_result_action *action
)
{
    bool get = tty_request->operation == VFS_TTY_GET_WINSIZE;
    struct tty_winsize_wire window;
    struct vfs_tty_response response;
    enum vfs_core_error error;

    vfs_zero_bytes(&response, sizeof(response));
    if (!get) {
        error = vfs_copy_tty_control_buffer(request, io, VFS_CLIENT_FROM_APPLICATION, &window,
                                            sizeof(window), action);
        if (error != VFS_CORE_OK || action->result != VFS_RESULT_OK) {
            return error;
        }
        tty_request->count = tty_winsize_pack(&window);
    }
    error = exchange_control(io, tty_request, &response, action);
    if (!get && error == VFS_CORE_OK && action->result == VFS_RESULT_OK) {
        state->console_winsize = window;
        state->console_winsize_cached = true;
    }
    if (!get && error == VFS_CORE_OK && action->result == VFS_RESULT_OK
        && response.transferred_count != 0 && state->ctty_sid != 0
        && io != NULL && io->notify_pm != NULL && !io->notify_pm(io->context, VFS_PM_EVENT_SIGWINCH)) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (get && error == VFS_CORE_OK && action->result == VFS_RESULT_OK) {
        window = tty_winsize_unpack(response.transferred_count);
        error = vfs_copy_tty_control_buffer(request, io, VFS_CLIENT_TO_APPLICATION, &window,
                                            sizeof(window), action);
        if (error == VFS_CORE_OK && action->result == VFS_RESULT_OK) {
            action->transferred_count = sizeof(window);
        }
    }
    return error;
}

enum vfs_core_error vfs_tty_handle_ioctl(
    struct vfs_state *state, size_t process_slot, const struct vfs_request *request,
    const struct vfs_io *io, bool allow_bg, struct vfs_result_action *action
)
{
    static const uint8_t name[] = "/dev/console";
    struct vfs_open_file *file;
    size_t open_slot;
    enum vfs_result result = vfs_resolve_descriptor(state, process_slot, request->descriptor,
                                                           &open_slot, &file);
    /* Controls complete synchronously and never occupy the data request slots. */
    struct vfs_tty_request tty_request;
    struct vfs_tty_response response;
    size_t size = 0;
    uint64_t max_argument = 0;
    bool mutating = false;
    bool variable_size = false;
    bool pty;

    vfs_zero_bytes(&tty_request, sizeof(tty_request));
    tty_request.request_id = UINT64_MAX;
    vfs_prepare_result(request, result, action);
    if (result != VFS_RESULT_OK) {
        return VFS_CORE_OK;
    }
    if (
        file->kind == VFS_OBJECT_VIRTUAL
        && file->virt_subkind == VFS_VIRT_SUB_NONE
        && vfs_fb_input_is_special(file->special)
    ) {
        return vfs_fb_input_ioctl(state, process_slot, file, request, io, action);
    }
    pty = vfs_kind_is_pty(file->kind);
    if (request->command == VFS_TTY_IOCTL_GRANTPT
        || request->command == VFS_TTY_IOCTL_UNLOCKPT
        || request->command == VFS_TTY_IOCTL_PTSNAME) {
        if (!pty) {
            action->result = VFS_RESULT_MALFORMED;
            return VFS_CORE_OK;
        }
    } else if (!pty && file->kind != VFS_OBJECT_CONSOLE) {
        action->result = VFS_RESULT_NOT_TTY;
        return VFS_CORE_OK;
    }
    switch ((enum vfs_tty_ioctl_command)request->command) {
    case VFS_TTY_IOCTL_TCGETS:
        tty_request.operation = VFS_TTY_GET_TERMIOS;
        size = sizeof(struct termios_wire);
        break;
    case VFS_TTY_IOCTL_TCSETS:
    case VFS_TTY_IOCTL_TCSETSW:
    case VFS_TTY_IOCTL_TCSETSF:
        tty_request.operation = VFS_TTY_SET_TERMIOS;
        tty_request.flags = request->command - VFS_TTY_IOCTL_TCSETS;
        size = sizeof(struct termios_wire);
        mutating = true;
        break;
    case VFS_TTY_IOCTL_TCFLSH:
        tty_request.operation = VFS_TTY_FLUSH;
        tty_request.flags = (uint32_t)request->grant_offset;
        max_argument = TERMIOS_TCIOFLUSH;
        mutating = true;
        break;
    case VFS_TTY_IOCTL_TCFLOW:
        tty_request.operation = VFS_TTY_FLOW;
        tty_request.flags = (uint32_t)request->grant_offset;
        max_argument = TERMIOS_TCION;
        mutating = true;
        break;
    case VFS_TTY_IOCTL_TCDRAIN:
    case VFS_TTY_IOCTL_TCSBRK:
        tty_request.operation = VFS_TTY_DRAIN;
        max_argument = request->command == VFS_TTY_IOCTL_TCSBRK ? 1 : 0;
        mutating = true;
        break;
    case VFS_TTY_IOCTL_TIOCGWINSZ:
    case VFS_TTY_IOCTL_TIOCSWINSZ:
        tty_request.operation = request->command == VFS_TTY_IOCTL_TIOCGWINSZ
            ? VFS_TTY_GET_WINSIZE : VFS_TTY_SET_WINSIZE;
        size = sizeof(struct tty_winsize_wire);
        mutating = request->command == VFS_TTY_IOCTL_TIOCSWINSZ;
        break;
    case VFS_TTY_IOCTL_TTYNAME:
        variable_size = true;
        break;
    case VFS_TTY_IOCTL_PTSNAME:
    case VFS_TTY_IOCTL_GRANTPT:
    case VFS_TTY_IOCTL_UNLOCKPT:
        variable_size = request->command == VFS_TTY_IOCTL_PTSNAME;
        break;
    case VFS_TTY_IOCTL_TCGETSID:
        break;
    case VFS_TTY_IOCTL_VT_GETSTATE:
    case VFS_TTY_IOCTL_VT_ACTIVATE:
    case VFS_TTY_IOCTL_VT_WAITACTIVE:
    case VFS_TTY_IOCTL_FB_GET_FIX:
    case VFS_TTY_IOCTL_FB_GET_VAR:
    case VFS_TTY_IOCTL_FB_PUT_VAR:
    case VFS_TTY_IOCTL_EV_GET_NAME:
    default:
        action->result = VFS_RESULT_NOT_SUPPORTED;
        return VFS_CORE_OK;
    }
    if (!variable_size
        && (size != request->count
            || (size != 0
                ? (request->grant == 0 || request->grant == GRANT_NONE
                   || request->grant_offset > UINT64_MAX - size)
                : (request->grant != 0 || request->grant_offset > max_argument)))) {
        action->result = VFS_RESULT_MALFORMED;
        return VFS_CORE_OK;
    }
    if (mutating && !allow_bg && vfs_is_background_tty(state, process_slot, file)) {
        enum vfs_result park_result = VFS_RESULT_OK;

        if (size != 0) {
            enum vfs_core_error grant_error = vfs_validate_application_range(
                request, io, GRANT_PERMISSION_READ, &action->result
            );

            if (grant_error != VFS_CORE_OK || action->result != VFS_RESULT_OK) {
                return grant_error;
            }
        }
        if (vfs_park_bg_job(state, process_slot, file, request, true, io, &park_result)) {
            vfs_zero_bytes(action, sizeof(*action));
        } else {
            action->result = park_result;
        }
        return VFS_CORE_OK;
    }
    if (pty) {
        return vfs_pty_ioctl(state, process_slot, file, request, io, action);
    }
    if (request->command == VFS_TTY_IOCTL_TTYNAME) {
        char buffer[sizeof(name)];

        vfs_copy_bytes(buffer, name, sizeof(name));
        if (request->count < sizeof(name)) {
            action->result = VFS_RESULT_RANGE;
            return VFS_CORE_OK;
        }
        enum vfs_core_error error = vfs_copy_tty_control_buffer(
            request, io, VFS_CLIENT_TO_APPLICATION, buffer, sizeof(buffer), action
        );

        if (error == VFS_CORE_OK && action->result == VFS_RESULT_OK) {
            action->transferred_count = sizeof(buffer);
        }
        return error;
    }
    if (request->command == VFS_TTY_IOCTL_TCGETSID) {
        const struct vfs_process_record *process = &state->processes[process_slot];

        if (!vfs_has_console(state, process)) {
            action->result = VFS_RESULT_NOT_TTY;
        } else {
            action->position = state->ctty_sid;
        }
        return VFS_CORE_OK;
    }
    if (tty_request.operation == VFS_TTY_GET_TERMIOS || tty_request.operation == VFS_TTY_SET_TERMIOS) {
        return control_attributes(state, request, io, &tty_request, action);
    }
    if (tty_request.operation == VFS_TTY_GET_WINSIZE || tty_request.operation == VFS_TTY_SET_WINSIZE) {
        return control_window(state, request, io, &tty_request, action);
    }
    vfs_zero_bytes(&response, sizeof(response));
    return exchange_control(io, &tty_request, &response, action);
}
