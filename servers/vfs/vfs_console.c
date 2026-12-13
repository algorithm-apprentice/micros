#include "servers/vfs/vfs_internal.h"

#include "lib/vfs/vfs_protocol.h"

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
static enum micros_vfs_core_error submit_test_drain(
    struct micros_vfs_state *state,
    uint64_t reply_token,
    uint64_t request_id,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
#endif

static void advance_tty_request_id(
    struct micros_vfs_state *state,
    uint64_t request_id
)
{
    if (state->next_tty_request_id != request_id) {
        return;
    }
    state->next_tty_request_id =
        vfs_tty_request_id_successor(request_id);
}

enum micros_vfs_core_error vfs_console_call(
    const struct micros_vfs_io *io,
    const struct micros_vfs_tty_request *request,
    struct micros_vfs_tty_response *response
)
{
    if (
        io == NULL
        || io->tty_call == NULL
        || io->tty_call(
            io->context,
            request,
            response
        ) != MICROS_VFS_BACKEND_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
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
    const struct micros_vfs_state *state,
    size_t process_slot
)
{
    if (
        state == NULL
        || process_slot >= MICROS_VFS_PROCESS_CAPACITY
        || state->processes[process_slot].state != MICROS_VFS_PROCESS_ACTIVE
    ) {
        return false;
    }
    uint16_t rv = state->processes[process_slot].root_vnode;

    return rv == 0 || !state->vnodes[rv - 1U].mount_root
        || state->processes[process_slot].root_mount_id != 0U;
}

bool vfs_console_path_selected_for(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
)
{
    return !vfs_process_is_chrooted(state, process_slot)
        && vfs_console_path_is_selected(path, length);
}

bool vfs_pty_path_selected_for(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
)
{
    return !vfs_process_is_chrooted(state, process_slot)
        && vfs_pty_path_is_selected(path, length);
}

bool vfs_ctty_path_selected_for(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
)
{
    return !vfs_process_is_chrooted(state, process_slot)
        && vfs_ctty_path_is_selected(path, length);
}

void vfs_console_open(
    struct micros_vfs_state *state, size_t process_slot, size_t descriptor, size_t open_file_slot,
    const struct micros_vfs_request *request, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint32_t flags = request->open_flags;

    if ((flags & MICROS_VFS_OPEN_DIRECTORY) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_DIRECTORY, action);
        return;
    }
    if ((flags & MICROS_VFS_OPEN_EXEC) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
        return;
    }
    if ((flags & MICROS_VFS_OPEN_EXCLUSIVE) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_EXISTS, action);
        return;
    }
    if (process->euid != 0 && !(vfs_has_console(state, process)
                               && vfs_ctty_path_selected_for(
                                   state, process_slot, state->client_page, request->path_length
                               ))) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
        return;
    }
    state->open_files[open_file_slot] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE,
        .kind = MICROS_VFS_OBJECT_CONSOLE,
        .access = flags & MICROS_VFS_ACCESS_DEFINED_MASK,
        .open_flags = flags & (MICROS_VFS_ACCESS_DEFINED_MASK | MICROS_VFS_STATUS_SETTABLE_MASK),
        .reference_count = 1,
    };
    process->descriptors[descriptor] = (uint16_t)(open_file_slot + 1);
    process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptor;
    action->mode = MICROS_VFS_MODE_CHAR | 0600;
}

enum micros_vfs_core_error vfs_console_handle_read(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *immediate_result,
    struct micros_vfs_result_action *action
)
{
    bool nonblocking = (request->flags & MICROS_VFS_READ_FLAG_NONBLOCK) != 0
        || (state->open_files[open_file_slot].open_flags & MICROS_VFS_OPEN_NONBLOCK) != 0;
    struct micros_vfs_tty_request tty_request = {
        .operation = MICROS_VFS_TTY_SUBMIT_READ,
        .flags = nonblocking ? MICROS_TTY_READ_FLAG_NONBLOCK : 0,
        .request_id = state->next_tty_request_id,
        .count = request->count,
        .deadline = request->read_deadline,
        .interval = request->read_interval,
    };
    struct micros_vfs_tty_response response = {0};
    enum micros_vfs_result result;
    micros_grant_t grant = MICROS_GRANT_NONE;

    if (tty_request.deadline != 0) {
        tty_request.flags |= MICROS_TTY_READ_FLAG_DEADLINE;
    }

    if (vfs_is_background_tty(state, process_slot, &state->open_files[open_file_slot])) {
        (void)vfs_park_bg_job(
            state, process_slot, &state->open_files[open_file_slot], request, false, io, immediate_result
        );
        return MICROS_VFS_CORE_OK;
    }

    if (
        vfs_validate_application_range(
            request,
            io,
            MICROS_GRANT_PERMISSION_WRITE,
            &result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        *immediate_result = result;
        return MICROS_VFS_CORE_OK;
    }
    if (state->next_tty_request_id == 0) {
        *immediate_result = MICROS_VFS_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->tty_endpoint,
            state->backend_page,
            request->count,
            MICROS_GRANT_PERMISSION_WRITE,
            &grant,
            &result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        *immediate_result = result;
        return MICROS_VFS_CORE_OK;
    }
    tty_request.grant = grant;
    if (
        vfs_console_call(io, &tty_request, &response)
            != MICROS_VFS_CORE_OK
        || response.request_id != tty_request.request_id
        || response.transferred_count != 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    advance_tty_request_id(state, tty_request.request_id);
    if (response.result != MICROS_TTY_RESULT_OK) {
        if (vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        if (response.result == MICROS_TTY_RESULT_AGAIN && nonblocking) {
            *immediate_result = MICROS_VFS_RESULT_AGAIN;
        } else if (response.result == MICROS_TTY_RESULT_TIMED_WAIT && !nonblocking) {
            *immediate_result = MICROS_VFS_RESULT_OK;
            vfs_prepare_result(request, MICROS_VFS_RESULT_TIMED_WAIT, action);
            action->mode = response.read_timing;
            action->position = response.deadline;
        } else {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        return MICROS_VFS_CORE_OK;
    }
    state->pending =
        (struct micros_vfs_pending_operation){
            .state =
                MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION,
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
    state->backend_page_owner = MICROS_VFS_PAGE_TTY_READ;
    *immediate_result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error prepare_console_write_transfer(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_tty_request *tty_request,
    micros_grant_t *grant,
    enum micros_vfs_result *result
)
{
    enum micros_vfs_client_result copy_result;

    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    copy_result = io->client_copy(
        io->context,
        MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        state->backend_page,
        request->count
    );
    if (copy_result == MICROS_VFS_CLIENT_REJECTED) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_GRANT;
        return MICROS_VFS_CORE_OK;
    }
    if (copy_result != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (state->next_tty_request_id == 0) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->tty_endpoint,
            state->backend_page,
            request->count,
            MICROS_GRANT_PERMISSION_READ,
            grant,
            result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_OK;
    }
    tty_request->grant = *grant;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error submit_console_write(
    const struct micros_vfs_io *io,
    const struct micros_vfs_tty_request *tty_request,
    struct micros_vfs_tty_response *response
)
{
    if (
        vfs_console_call(io, tty_request, response)
            != MICROS_VFS_CORE_OK
        || response->request_id != tty_request->request_id
        || response->transferred_count != 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error publish_console_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_tty_request *tty_request,
    const struct micros_vfs_tty_response *response,
    micros_grant_t grant,
    enum micros_vfs_result *immediate_result
)
{
    if (response->result != MICROS_TTY_RESULT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_TTY_WRITE;
    advance_tty_request_id(state, tty_request->request_id);
    state->pending =
        (struct micros_vfs_pending_operation){
            .state =
                MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION,
            .process_slot = (uint16_t)process_slot,
            .descriptor = (uint16_t)request->descriptor,
            .open_file = (uint16_t)open_file_slot,
            .endpoint = request->source,
            .reply_token = request->reply_token,
            .application_grant = MICROS_GRANT_NONE,
            .tty_grant = grant,
            .count = request->count,
            .request_id = tty_request->request_id,
        };
    *immediate_result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_console_handle_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    bool allow_bg,
    enum micros_vfs_result *immediate_result
)
{
    struct micros_vfs_tty_request tty_request = {
        .operation = MICROS_VFS_TTY_SUBMIT_WRITE,
        .request_id = state->next_tty_request_id,
        .count = request->count,
    };
    struct micros_vfs_tty_response response = {0};
    enum micros_vfs_core_error error;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    micros_grant_t grant = MICROS_GRANT_NONE;

    if (!allow_bg && state->console_tostop
        && vfs_is_background_tty(state, process_slot, &state->open_files[open_file_slot])) {
        error = vfs_validate_application_range(request, io, MICROS_GRANT_PERMISSION_READ, &result);
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                *immediate_result = result;
            }
            return error;
        }
        (void)vfs_park_bg_job(
            state, process_slot, &state->open_files[open_file_slot], request, true, io, immediate_result
        );
        return MICROS_VFS_CORE_OK;
    }

    error = prepare_console_write_transfer(
        state,
        request,
        io,
        &tty_request,
        &grant,
        &result
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        *immediate_result = result;
        return MICROS_VFS_CORE_OK;
    }
    error = submit_console_write(io, &tty_request, &response);
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    return publish_console_write(
        state,
        process_slot,
        open_file_slot,
        request,
        &tty_request,
        &response,
        grant,
        immediate_result
    );
}

static void clear_pending(struct micros_vfs_state *state)
{
    vfs_zero_bytes(&state->pending, sizeof(state->pending));
}

static void set_pending_debt(
    struct micros_vfs_state *state,
    enum micros_vfs_pending_state debt
)
{
    clear_pending(state);
    state->pending.state = debt;
}

static void prepare_pending_action(
    const struct micros_vfs_pending_operation *pending,
    uint32_t request_type,
    uint64_t transferred_count,
    struct micros_vfs_result_action *action
)
{
    vfs_zero_bytes(action, sizeof(*action));
    action->active = true;
    action->reply_token = pending->reply_token;
    action->request_type = request_type;
    action->result = MICROS_VFS_RESULT_OK;
    action->transferred_count = transferred_count;
}

static enum micros_vfs_core_error collect_tty_completion(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_pending_operation pending =
        state->pending;
    struct micros_vfs_tty_request request = {
        .operation = MICROS_VFS_TTY_COLLECT,
        .request_id = pending.request_id,
    };
    struct micros_vfs_tty_response response = {0};
    enum micros_vfs_client_result copy_result;

    if (
        vfs_console_call(io, &request, &response)
            != MICROS_VFS_CORE_OK
        || response.request_id != pending.request_id
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        pending.state
            == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION
    ) {
        if (
            (response.result != MICROS_TTY_RESULT_OK && response.result != MICROS_TTY_RESULT_TIMED_WAIT)
            || (response.result == MICROS_TTY_RESULT_TIMED_WAIT
                && (response.read_timing == 0 || response.read_timing > UINT8_MAX
                    || response.transferred_count != 0))
            || response.transferred_count > pending.count
            || (response.result == MICROS_TTY_RESULT_OK && response.read_timing != 0
                && (!micros_vfs_read_timing_is_valid(response.read_timing, response.transferred_count)
                    || response.transferred_count >= pending.count))
            || vfs_revoke_backend_grant(
                io,
                pending.tty_grant
            ) != MICROS_VFS_CORE_OK
            || io->client_copy == NULL
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        if (response.transferred_count != 0) {
            copy_result = io->client_copy(
                io->context, MICROS_VFS_CLIENT_TO_APPLICATION, pending.endpoint,
                pending.application_grant, pending.application_offset, state->backend_page,
                response.transferred_count
            );
            if (copy_result != MICROS_VFS_CLIENT_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        clear_pending(state);
        prepare_pending_action(
            &pending,
            MICROS_VFS_MESSAGE_READ,
            response.transferred_count,
            action
        );
        if (response.result == MICROS_TTY_RESULT_TIMED_WAIT) {
            action->result = MICROS_VFS_RESULT_TIMED_WAIT;
        }
        action->mode = response.read_timing;
        action->position = response.deadline;
        return MICROS_VFS_CORE_OK;
    }
    if (
        pending.state
            == MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
    ) {
        if (response.result != MICROS_TTY_RESULT_OK || response.transferred_count != pending.count
            || response.read_timing != 0 || response.deadline != 0
            || vfs_revoke_backend_grant(io, pending.tty_grant) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        clear_pending(state);
        prepare_pending_action(
            &pending,
            MICROS_VFS_MESSAGE_WRITE,
            response.transferred_count,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

enum micros_vfs_core_error vfs_console_cancel_or_collect(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    bool *debt,
    struct micros_vfs_tty_response *completion
)
{
    struct micros_vfs_pending_operation pending =
        state->pending;
    struct micros_vfs_tty_request request = {
        .request_id = pending.request_id,
    };
    struct micros_vfs_tty_response response = {0};

    *debt = false;
    if (completion != NULL) {
        *completion = (struct micros_vfs_tty_response){0};
    }
    if (
        pending.state == MICROS_VFS_PENDING_NONE
        || pending.endpoint != endpoint
    ) {
        return MICROS_VFS_CORE_OK;
    }
    switch (pending.state) {
    case MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION:
        request.operation = MICROS_VFS_TTY_CANCEL;
        if (
            vfs_console_call(io, &request, &response)
                != MICROS_VFS_CORE_OK
            || response.request_id != pending.request_id
            || response.transferred_count != 0
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (response.result == MICROS_TTY_RESULT_REQUEST) {
            request.operation = MICROS_VFS_TTY_COLLECT;
            if (
                vfs_console_call(io, &request, &response)
                    != MICROS_VFS_CORE_OK
                || (response.result != MICROS_TTY_RESULT_OK && response.result != MICROS_TTY_RESULT_TIMED_WAIT)
                || response.request_id != pending.request_id
                || response.transferred_count > pending.count
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            *debt = true;
            if (completion != NULL) {
                *completion = response;
            }
        } else if (response.result != MICROS_TTY_RESULT_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (
            vfs_revoke_backend_grant(io, pending.tty_grant)
                != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        if (*debt) {
            set_pending_debt(
                state,
                MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
            );
        } else {
            clear_pending(state);
        }
        return MICROS_VFS_CORE_OK;
    case MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION:
        request.operation = MICROS_VFS_TTY_CANCEL;
        if (
            vfs_console_call(io, &request, &response)
                != MICROS_VFS_CORE_OK
            || response.request_id != pending.request_id
            || response.transferred_count != 0
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (response.result == MICROS_TTY_RESULT_REQUEST) {
            request.operation = MICROS_VFS_TTY_COLLECT;
            if (vfs_console_call(io, &request, &response) != MICROS_VFS_CORE_OK
                || response.result != MICROS_TTY_RESULT_OK
                || response.request_id != pending.request_id
                || response.transferred_count != pending.count) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            *debt = true;
            if (completion != NULL) {
                *completion = response;
            }
        } else if (response.result != MICROS_TTY_RESULT_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (vfs_revoke_backend_grant(io, pending.tty_grant) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        if (*debt) {
            set_pending_debt(state, MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT);
        } else {
            clear_pending(state);
        }
        return MICROS_VFS_CORE_OK;
    case MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT:
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    case MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE:
#endif
    case MICROS_VFS_PENDING_NONE:
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

enum micros_vfs_core_error vfs_console_cleanup_pending_operation(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    bool *debt
)
{
    return vfs_console_cancel_or_collect(state, endpoint, io, debt, NULL);
}

static uint64_t expected_tty_event(
    enum micros_vfs_pending_state state
)
{
    switch (state) {
    case MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION:
    case MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION:
    case MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT:
        return MICROS_TTY_EVENT_COMPLETION;
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    case MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE:
        return MICROS_TTY_EVENT_WRITABLE;
#endif
    case MICROS_VFS_PENDING_NONE:
        return 0;
    }
    return 0;
}

enum micros_vfs_core_error vfs_console_handle_notification(
    struct micros_vfs_state *state,
    uint64_t events,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint64_t signal_events = events & MICROS_TTY_EVENT_SIGNAL_MASK;
    uint64_t io_events = events & ~MICROS_TTY_EVENT_SIGNAL_MASK;

    if (
        events == 0
        || (events & ~(MICROS_TTY_EVENT_COMPLETION | MICROS_TTY_EVENT_WRITABLE
                       | MICROS_TTY_EVENT_SIGNAL_MASK)) != 0
        || (io_events != 0 && io_events != expected_tty_event(state->pending.state))
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_zero_bytes(action, sizeof(*action));
    if (signal_events != 0 && io != NULL && io->notify_pm != NULL) {
        uint64_t pm_events = 0;

        if ((signal_events & MICROS_TTY_EVENT_SIGINT) != 0) {
            pm_events |= MICROS_VFS_PM_EVENT_SIGINT;
        }
        if ((signal_events & MICROS_TTY_EVENT_SIGQUIT) != 0) {
            pm_events |= MICROS_VFS_PM_EVENT_SIGQUIT;
        }
        if ((signal_events & MICROS_TTY_EVENT_SIGTSTP) != 0) {
            pm_events |= MICROS_VFS_PM_EVENT_SIGTSTP;
        }
        if ((signal_events & MICROS_TTY_EVENT_SIGWINCH) != 0) {
            pm_events |= MICROS_VFS_PM_EVENT_SIGWINCH;
        }
        if (pm_events != 0) {
            (void)io->notify_pm(io->context, pm_events);
        }
    }
    if ((io_events & MICROS_TTY_EVENT_COMPLETION) != 0) {
        if (
            state->pending.state
                == MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
        ) {
            clear_pending(state);
        } else if (
            state->pending.state
                == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION
            || state->pending.state
                == MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        ) {
            if (
                collect_tty_completion(state, io, action)
                    != MICROS_VFS_CORE_OK
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    if ((io_events & MICROS_TTY_EVENT_WRITABLE) != 0) {
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
        if (
            state->pending.state
                == MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE
        ) {
            uint64_t reply_token =
                state->pending.reply_token;
            uint64_t request_id =
                state->pending.request_id;

            if (
                submit_test_drain(
                    state,
                    reply_token,
                    request_id,
                    io,
                    action
                ) != MICROS_VFS_CORE_OK
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
#else
        return MICROS_VFS_CORE_ERROR_INVARIANT;
#endif
    }
    return MICROS_VFS_CORE_OK;
}

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
static void prepare_test_drain_action(
    uint64_t reply_token,
    enum micros_vfs_result result,
    struct micros_vfs_result_action *action
)
{
    vfs_zero_bytes(action, sizeof(*action));
    action->active = true;
    action->reply_token = reply_token;
    action->request_type = MICROS_VFS_TEST_MESSAGE_DRAIN;
    action->result = result;
}

static enum micros_vfs_core_error submit_test_drain(
    struct micros_vfs_state *state,
    uint64_t reply_token,
    uint64_t request_id,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_tty_request request = {
        .operation = MICROS_VFS_TTY_TEST_DRAIN,
        .request_id = request_id,
    };
    struct micros_vfs_tty_response response = {0};

    if (
        vfs_console_call(io, &request, &response)
            != MICROS_VFS_CORE_OK
        || response.request_id != request_id
        || response.transferred_count != 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response.result == MICROS_TTY_RESULT_BUSY) {
        state->pending =
            (struct micros_vfs_pending_operation){
                .state =
                    MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE,
                .reply_token = reply_token,
                .application_grant = MICROS_GRANT_NONE,
                .tty_grant = MICROS_GRANT_NONE,
                .request_id = request_id,
            };
        return MICROS_VFS_CORE_OK;
    }
    if (response.result != MICROS_TTY_RESULT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    advance_tty_request_id(state, request_id);
    clear_pending(state);
    prepare_test_drain_action(
        reply_token,
        MICROS_VFS_RESULT_OK,
        action
    );
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_console_begin_test_drain(
    struct micros_vfs_state *state,
    uint64_t reply_token,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        prepare_test_drain_action(
            reply_token,
            MICROS_VFS_RESULT_BUSY,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (state->next_tty_request_id == 0) {
        prepare_test_drain_action(
            reply_token,
            MICROS_VFS_RESULT_NO_SPACE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (
        submit_test_drain(
            state,
            reply_token,
            state->next_tty_request_id,
            io,
            action
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}
#endif
