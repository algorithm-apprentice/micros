#include "servers/vfs/vfs_namespace_internal.h"

static bool map_mutation_result(
    const struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
)
{
    if (!vfs_ramfs_response_fields_are_zero(response)) {
        return false;
    }
    if (response->failure != MICROS_VFS_RESULT_OK) {
        *result = response->failure;
        return true;
    }
    switch (response->result) {
    case MICROS_RAMFS_RESULT_NOT_FOUND:
        *result = MICROS_VFS_RESULT_NOT_FOUND;
        return true;
    case MICROS_RAMFS_RESULT_EXISTS:
        *result = MICROS_VFS_RESULT_EXISTS;
        return true;
    case MICROS_RAMFS_RESULT_NOT_DIRECTORY:
        *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
        return true;
    case MICROS_RAMFS_RESULT_IS_DIRECTORY:
        *result = MICROS_VFS_RESULT_IS_DIRECTORY;
        return true;
    case MICROS_RAMFS_RESULT_NOT_EMPTY:
        *result = MICROS_VFS_RESULT_NOT_EMPTY;
        return true;
    case MICROS_RAMFS_RESULT_NO_SPACE:
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return true;
    case MICROS_RAMFS_RESULT_RANGE:
        *result = MICROS_VFS_RESULT_RANGE;
        return true;
    case MICROS_RAMFS_RESULT_MALFORMED:
        *result = MICROS_VFS_RESULT_MALFORMED;
        return true;
    case MICROS_RAMFS_RESULT_BAD_TYPE:
    case MICROS_RAMFS_RESULT_BAD_VERSION:
    case MICROS_RAMFS_RESULT_CALLER:
    case MICROS_RAMFS_RESULT_STATE:
    case MICROS_RAMFS_RESULT_SYMLINK:
    case MICROS_RAMFS_RESULT_NODE:
    case MICROS_RAMFS_RESULT_GRANT:
    case MICROS_RAMFS_RESULT_REFERENCE:
    case MICROS_RAMFS_RESULT_OK:
        return false;
    }
    return false;
}

enum micros_vfs_core_error vfs_namespace_truncate_node(
    struct micros_vfs_state *state,
    uint64_t node,
    uint64_t new_size,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
)
{
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response;
    size_t vnode_slot;

    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_TRUNCATE;
    ramfs_request.node = node;
    ramfs_request.file_offset = new_size;
    vfs_zero_bytes(&response, sizeof(response));

    if (vfs_blk_node_is_pinned(state, node)) {
        *result = MICROS_VFS_RESULT_BUSY;
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_backend_call(state, io, &ramfs_request, &response) != MICROS_VFS_BACKEND_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response.result == MICROS_RAMFS_RESULT_OK) {
        if (response.node != 0 || response.file_size != new_size
            || response.position != 0 || response.count != 0 || response.mode != 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (vfs_find_vnode_by_node(state, node, &vnode_slot)) {
            state->vnodes[vnode_slot].size = new_size;
        }
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (!map_mutation_result(&response, result)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error copy_path_slice(
    struct micros_vfs_state *state,
    micros_endpoint_t source,
    micros_grant_t grant,
    uint64_t offset,
    uint32_t length,
    bool has_dirfd,
    uint32_t dirfd,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
)
{
    struct micros_vfs_request slice;

    vfs_zero_bytes(&slice, sizeof(slice));
    slice.source = source;
    slice.grant = grant;
    slice.grant_offset = offset;
    slice.path_length = length;
    slice.flags = has_dirfd ? MICROS_VFS_PATH_AT_DIRFD : 0U;
    slice.dirfd = has_dirfd ? dirfd : 0U;
    return vfs_copy_application_path(state, &slice, io, result);
}

static enum micros_vfs_core_error check_sticky_entry(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const struct micros_vfs_ramfs_response *parent,
    uint8_t parent_mid,
    const uint8_t *name,
    size_t name_length,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
)
{
    uint32_t parent_uid = (uint32_t)parent->position;
    struct micros_vfs_ramfs_response child;
    enum micros_vfs_result lookup_res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;
    bool need_sticky = (parent->mode & MICROS_VFS_MODE_ISVTX) != 0
        && process->euid != MICROS_CRED_UID_ROOT
        && process->euid != parent_uid;
    bool need_mount_check = state->dynamic_mount_count > 0U;
    bool need_pin_check = false;

    vfs_zero_bytes(&child, sizeof(child));

    for (size_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
        if (state->loops[i].in_use != 0U) {
            need_pin_check = true;
            break;
        }
    }
    if (!need_pin_check) {
        for (size_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
            if (state->crypts[i].in_use != 0U && state->crypts[i].backing_is_loop == 0U) {
                need_pin_check = true;
                break;
            }
        }
    }

    *result = MICROS_VFS_RESULT_OK;
    if (!need_sticky && !need_mount_check && !need_pin_check) {
        return MICROS_VFS_CORE_OK;
    }
    uint64_t lookup_root = (parent_mid == process->root_mount_id)
        ? state->vnodes[process->root_vnode - 1].node
        : state->mounts[parent_mid].root_node;

    error = vfs_namespace_lookup_child(
        state, parent->node, lookup_root,
        name, name_length, io, &child, &lookup_res
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (lookup_res != MICROS_VFS_RESULT_OK) {
        if (lookup_res != MICROS_VFS_RESULT_NOT_FOUND) {
            *result = lookup_res;
        }
        return MICROS_VFS_CORE_OK;
    }
    {
        uint32_t target_uid = (uint32_t)child.position;
        bool is_mp = need_mount_check && vfs_mount_is_mountpoint(state, parent_mid, child.node);
        bool is_pinned = need_pin_check && vfs_blk_node_is_pinned(state, child.node);

        if (vfs_putnode(state, io, child.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (is_mp || is_pinned) {
            *result = MICROS_VFS_RESULT_BUSY;
        } else if (need_sticky
                   && !vfs_cred_sticky_allows_delete(process, parent->mode, parent_uid, target_uid)) {
            *result = MICROS_VFS_RESULT_ACCESS;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error resolve_parent_and_name(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    bool strip_trailing_separators,
    const struct micros_vfs_io *io,
    uint8_t name[MICROS_VFS_NAME_MAX + 1],
    size_t *name_length,
    struct micros_vfs_ramfs_response *parent_out,
    enum micros_vfs_result *result,
    uint8_t *parent_mid_out
)
{
    struct micros_vfs_request parent_request;
    struct micros_vfs_ramfs_response parent_response;
    size_t parent_length;
    uint8_t parent_mid = 0U;
    enum micros_vfs_core_error error;

    size_t pslot = (size_t)(process - state->processes);

    vfs_copy_bytes(&parent_request, request, sizeof(parent_request));
    vfs_zero_bytes(&parent_response, sizeof(parent_response));

    if (parent_mid_out != NULL) {
        *parent_mid_out = 0U;
    }
    if (vfs_pty_path_selected_for(state, pslot, state->client_page, request->path_length)
        || vfs_ctty_path_selected_for(state, pslot, state->client_page, request->path_length)
        || vfs_virtual_path_is_selected(
            state, pslot, request, state->client_page, request->path_length
        )) {
        if ((state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL) == 0U
            && (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_REQUIRE_TMPPATH) != 0U) {
            *result = vfs_sandbox_trigger_pledge_violation(state, pslot, io);
            return MICROS_VFS_CORE_OK;
        }
        *result = MICROS_VFS_RESULT_ACCESS;
        return MICROS_VFS_CORE_OK;
    }
    enum extract_component_status extracted = vfs_ns_extract_final_component(
        state, request->path_length, strip_trailing_separators,
        name, name_length, &parent_length
    );

    if (extracted != EXTRACT_COMPONENT_OK) {
        if (extracted == EXTRACT_COMPONENT_TOO_LONG) {
            *result = MICROS_VFS_RESULT_RANGE;
        } else if (extracted == EXTRACT_COMPONENT_ROOT_ONLY) {
            *result = strip_trailing_separators
                ? MICROS_VFS_RESULT_BUSY : MICROS_VFS_RESULT_IS_DIRECTORY;
        } else {
            *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
        }
        return MICROS_VFS_CORE_OK;
    }
    bool parent_dirfd_search = false;
    parent_request.path_length = (uint32_t)parent_length;
    error = vfs_ns_lookup_parent_path(
        state, &parent_request, process, io, &parent_response, result, &parent_dirfd_search,
        &parent_mid
    );
    if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    if (!vfs_mode_is_directory(parent_response.mode) || !vfs_ns_create_name_is_valid(name, *name_length)) {
        if (vfs_putnode(state, io, parent_response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = vfs_mode_is_directory(parent_response.mode)
            ? MICROS_VFS_RESULT_MALFORMED : MICROS_VFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_CORE_OK;
    }
    if ((state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL) == 0U
        && (vfs_sandbox_unveil_is_active(state, pslot)
            || (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_REQUIRE_TMPPATH) != 0U)) {
        enum micros_vfs_result sb_res = MICROS_VFS_RESULT_OK;
        uint8_t req_p = state->active_unveil_req != 0U ? state->active_unveil_req : MICROS_UNVEIL_CREATE;
        bool target_is_dir = false;
        uint8_t check_mid = parent_mid;
        uint64_t check_node = parent_response.node;
        bool held_child = false;
        uint64_t child_node = 0U;

        if (vfs_sandbox_unveil_is_active(state, pslot)) {
            struct micros_vfs_ramfs_response child_resp;
            enum micros_vfs_result child_res = MICROS_VFS_RESULT_OK;
            uint64_t lookup_root = (parent_mid == process->root_mount_id)
                ? state->vnodes[process->root_vnode - 1U].node
                : state->mounts[parent_mid].root_node;

            vfs_zero_bytes(&child_resp, sizeof(child_resp));

            error = vfs_ns_ramfs_lookup_raw(
                state, parent_response.node, lookup_root, name, (uint32_t)(*name_length + 1U),
                true, true, io, &child_resp, &child_res, NULL
            );
            if (error != MICROS_VFS_CORE_OK) {
                (void)vfs_putnode(state, io, parent_response.node, 1);
                return error;
            }
            if (child_res == MICROS_VFS_RESULT_OK) {
                if (vfs_mode_is_directory(child_resp.mode)) {
                    uint8_t child_mid = 0U;

                    target_is_dir = true;
                    child_node = child_resp.node;
                    held_child = true;
                    if (vfs_mount_find_by_mountpoint(
                        state, state->container[pslot].mnt_ns, parent_mid, child_resp.node, &child_mid
                    )) {
                        check_mid = child_mid;
                        check_node = state->mounts[child_mid].root_node;
                    } else {
                        check_mid = parent_mid;
                        check_node = child_resp.node;
                    }
                } else if (vfs_putnode(state, io, child_resp.node, 1) != MICROS_VFS_CORE_OK) {
                    (void)vfs_putnode(state, io, parent_response.node, 1);
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
            }
        }
        error = vfs_namespace_check_unveil_node(
            state, pslot, check_mid, check_node, target_is_dir, true,
            parent_mid, parent_response.node, (const char *)name, *name_length,
            req_p, true, io, &sb_res
        );
        if (held_child && vfs_putnode(state, io, child_node, 1) != MICROS_VFS_CORE_OK) {
            (void)vfs_putnode(state, io, parent_response.node, 1);
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (error != MICROS_VFS_CORE_OK) {
            (void)vfs_putnode(state, io, parent_response.node, 1);
            return error;
        }
        if (sb_res != MICROS_VFS_RESULT_OK) {
            if (vfs_putnode(state, io, parent_response.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            *result = sb_res;
            return MICROS_VFS_CORE_OK;
        }
    }
    if (vfs_mount_is_readonly(state, parent_mid)) {
        if (vfs_putnode(state, io, parent_response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_READ_ONLY;
        return MICROS_VFS_CORE_OK;
    }
    if (
        !vfs_cred_check_permission(
            process, parent_response.mode,
            (uint32_t)parent_response.position, (uint32_t)(parent_response.position >> 32),
            parent_dirfd_search ? MICROS_VFS_W_OK : (MICROS_VFS_W_OK | MICROS_VFS_X_OK), false
        )
    ) {
        if (vfs_putnode(state, io, parent_response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_ACCESS;
        return MICROS_VFS_CORE_OK;
    }
    if (parent_mid_out != NULL) {
        *parent_mid_out = parent_mid;
    }
    vfs_copy_bytes(parent_out, &parent_response, sizeof(*parent_out));
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_mkfifo(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_ramfs_response parent_resp;
    struct micros_vfs_ramfs_response response;
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length = 0;
    uint32_t created_mode;
    uint32_t created_uid;
    uint32_t created_gid;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&parent_resp, sizeof(parent_resp));
    vfs_zero_bytes(&response, sizeof(response));
    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    error = vfs_ns_prepare_mkdir_request(state, request, io, &result, action);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    error = vfs_ns_require_missing_mkdir_target(state, process, request, io, &result, action);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_NOT_FOUND) {
        return error;
    }
    error = resolve_parent_and_name(
        state, process, request, false, io, name, &name_length, &parent_resp, &result, NULL
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    vfs_cred_apply_create_attrs(
        process, parent_resp.mode, (uint32_t)(parent_resp.position >> 32), false, request->mode,
        &created_mode, &created_uid, &created_gid
    );
    error = vfs_ns_call_create(
        state, MICROS_VFS_RAMFS_MKFIFO, parent_resp.node, name, name_length,
        MICROS_RAMFS_MODE_FIFO | created_mode, created_uid, created_gid, io, &response, &result
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (vfs_putnode(state, io, parent_resp.node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_ramfs_response_fields_are_zero(&response)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_unlink_or_rmdir(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    bool is_rmdir = request->type == MICROS_VFS_MESSAGE_RMDIR;
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length = 0;
    struct micros_vfs_ramfs_response parent_resp;
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    bool called;

    vfs_zero_bytes(&parent_resp, sizeof(parent_resp));
    vfs_zero_bytes(&response, sizeof(response));
    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    if (request->descriptor != 0 || request->count != 0 || request->open_flags != 0
        || request->mode != 0 || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0 || request->seek_offset != 0
        || request->path_length < 2 || request->path_length > MICROS_VFS_PATH_MAX) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    uint8_t parent_mid = 0U;

    error = resolve_parent_and_name(
        state, process, request, is_rmdir, io, name, &name_length, &parent_resp, &result,
        &parent_mid
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    error = check_sticky_entry(
        state, process, &parent_resp, parent_mid, name, name_length, io, &result
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, parent_resp.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    vfs_copy_bytes(state->client_page, name, name_length);
    state->client_page[name_length] = 0;
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (vfs_node_is_tmpfs(parent_resp.node)) {
        grant = MICROS_GRANT_NONE;
    } else {
        error = vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, state->client_page, name_length + 1,
            MICROS_GRANT_PERMISSION_READ, &grant, &result
        );
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (vfs_putnode(state, io, parent_resp.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
    }
    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = is_rmdir ? MICROS_VFS_RAMFS_RMDIR : MICROS_VFS_RAMFS_UNLINK;
    ramfs_request.node = parent_resp.node;
    ramfs_request.grant = grant;
    ramfs_request.length = (uint32_t)(name_length + 1);
    ramfs_request.path = vfs_node_is_tmpfs(parent_resp.node) ? state->client_page : NULL;
    called = vfs_backend_call(state, io, &ramfs_request, &response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || vfs_putnode(state, io, parent_resp.node, 1) != MICROS_VFS_CORE_OK
        || !called) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (response.result == MICROS_RAMFS_RESULT_OK) {
        if (!vfs_ramfs_response_fields_are_zero(&response)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!map_mutation_result(&response, &result)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_rename(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint8_t *old_name = vfs_ns_name_buf0;
    uint8_t *new_name = vfs_ns_name_buf1;
    size_t old_name_len = 0;
    size_t new_name_len = 0;
    struct micros_vfs_ramfs_response old_parent_resp;
    struct micros_vfs_ramfs_response new_parent_resp;
    uint64_t old_parent = 0;
    uint64_t new_parent = 0;
    struct micros_vfs_request slice;
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    size_t total_names;
    bool old_has_trailing_slash;
    bool new_has_trailing_slash;
    bool called;

    vfs_zero_bytes(&old_parent_resp, sizeof(old_parent_resp));
    vfs_zero_bytes(&new_parent_resp, sizeof(new_parent_resp));
    vfs_zero_bytes(&response, sizeof(response));
    vfs_zero_bytes(old_name, MICROS_VFS_NAME_MAX + 1U);
    vfs_zero_bytes(new_name, MICROS_VFS_NAME_MAX + 1U);

    if (request->descriptor != 0 || request->open_flags != 0 || request->mode != 0
        || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0 || request->seek_offset != 0
        || request->path_length < 2 || request->count < 2
        || request->path_length > MICROS_VFS_TRANSFER_MAX
        || request->count > MICROS_VFS_TRANSFER_MAX - request->path_length
        || UINT64_MAX - request->grant_offset < request->path_length + request->count) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    error = copy_path_slice(
        state, request->source, request->grant, request->grant_offset,
        request->path_length,
        (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0, request->dirfd,
        io, &result
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    old_has_trailing_slash = state->client_page[request->path_length - 2] == '/';
    uint8_t old_mid = 0U;
    uint8_t new_mid = 0U;

    vfs_copy_bytes(&slice, request, sizeof(slice));
    slice.flags &= MICROS_VFS_PATH_AT_DIRFD;
    slice.dirfd2 = 0;
    error = resolve_parent_and_name(
        state, process, &slice, true, io, old_name, &old_name_len, &old_parent_resp, &result,
        &old_mid
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    old_parent = old_parent_resp.node;
    error = copy_path_slice(
        state, request->source, request->grant, request->grant_offset + request->path_length,
        request->count,
        (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0, request->dirfd2,
        io, &result
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (vfs_putnode(state, io, old_parent, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    new_has_trailing_slash = state->client_page[request->count - 2] == '/';
    slice.path_length = request->count;
    slice.flags = (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0
        ? MICROS_VFS_PATH_AT_DIRFD : 0;
    slice.dirfd = (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0
        ? request->dirfd2 : 0;
    error = resolve_parent_and_name(
        state, process, &slice, true, io, new_name, &new_name_len, &new_parent_resp, &result,
        &new_mid
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, old_parent, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    new_parent = new_parent_resp.node;
    if (old_mid != new_mid) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
            || vfs_putnode(state, io, old_parent, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_EXDEV, action);
        return MICROS_VFS_CORE_OK;
    }
    error = check_sticky_entry(
        state, process, &old_parent_resp, old_mid, old_name, old_name_len, io, &result
    );
    if (error == MICROS_VFS_CORE_OK && result == MICROS_VFS_RESULT_OK) {
        error = check_sticky_entry(
            state, process, &new_parent_resp, new_mid, new_name, new_name_len, io, &result
        );
    }
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
            || vfs_putnode(state, io, old_parent, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (old_has_trailing_slash || new_has_trailing_slash) {
        struct micros_vfs_ramfs_response old_target;
        uint64_t lookup_root = (old_mid == process->root_mount_id)
            ? state->vnodes[process->root_vnode - 1].node
            : state->mounts[old_mid].root_node;

        vfs_zero_bytes(&old_target, sizeof(old_target));

        error = vfs_namespace_lookup_child(
            state, old_parent, lookup_root,
            old_name, old_name_len, io, &old_target, &result
        );
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
                || vfs_putnode(state, io, old_parent, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        if (vfs_putnode(state, io, old_target.node, 1) != MICROS_VFS_CORE_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (!vfs_mode_is_directory(old_target.mode)) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
                || vfs_putnode(state, io, old_parent, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_DIRECTORY, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    total_names = old_name_len + 1 + new_name_len + 1;
    vfs_copy_bytes(state->client_page, old_name, old_name_len);
    state->client_page[old_name_len] = 0;
    vfs_copy_bytes(&state->client_page[old_name_len + 1], new_name, new_name_len);
    state->client_page[old_name_len + 1 + new_name_len] = 0;
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (!state->mfs_root && !vfs_node_is_tmpfs(old_parent)) {
        error = vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, state->client_page, total_names,
            MICROS_GRANT_PERMISSION_READ, &grant, &result
        );
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
                || vfs_putnode(state, io, old_parent, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
    }
    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_RENAME;
    ramfs_request.start = old_parent;
    ramfs_request.root = new_parent;
    ramfs_request.grant = grant;
    ramfs_request.length = (uint32_t)(old_name_len + 1);
    ramfs_request.count = (uint32_t)(new_name_len + 1);
    ramfs_request.path = (state->mfs_root || vfs_node_is_tmpfs(old_parent)) ? state->client_page : NULL;
    called = vfs_backend_call(state, io, &ramfs_request, &response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
        || vfs_putnode(state, io, old_parent, 1) != MICROS_VFS_CORE_OK
        || !called) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (response.result == MICROS_RAMFS_RESULT_OK) {
        if (!vfs_ramfs_response_fields_are_zero(&response)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (!vfs_node_is_tmpfs(old_parent)) {
            vfs_mount_note_root_rename(state);
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!map_mutation_result(&response, &result)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_link(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint8_t *new_name = vfs_ns_name_buf0;
    size_t new_name_len = 0;
    struct micros_vfs_ramfs_response new_parent_resp;
    uint64_t new_parent = 0;
    struct micros_vfs_request slice;
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response target_response;
    struct micros_vfs_ramfs_response response;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    bool called;

    vfs_zero_bytes(&new_parent_resp, sizeof(new_parent_resp));
    vfs_zero_bytes(&target_response, sizeof(target_response));
    vfs_zero_bytes(&response, sizeof(response));
    vfs_zero_bytes(new_name, MICROS_VFS_NAME_MAX + 1U);

    if (request->descriptor != 0 || request->open_flags != 0 || request->mode != 0
        || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0 || request->seek_offset != 0
        || request->path_length < 2 || request->count < 2
        || request->path_length > MICROS_VFS_TRANSFER_MAX
        || request->count > MICROS_VFS_TRANSFER_MAX - request->path_length
        || UINT64_MAX - request->grant_offset < request->path_length + request->count) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    error = copy_path_slice(
        state, request->source, request->grant, request->grant_offset,
        request->path_length,
        (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0, request->dirfd,
        io, &result
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    uint8_t target_mid = 0U;
    uint8_t new_mid = 0U;

    vfs_copy_bytes(&slice, request, sizeof(slice));
    slice.flags &= MICROS_VFS_PATH_AT_DIRFD;
    slice.dirfd2 = 0;
    error = vfs_ns_lookup_path_mount(
        state, &slice, process, (request->flags & MICROS_VFS_PATH_NOFOLLOW) != 0,
        io, &target_response, &result, &target_mid
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (vfs_mode_is_directory(target_response.mode)) {
        if (vfs_putnode(state, io, target_response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_IS_DIRECTORY, action);
        return MICROS_VFS_CORE_OK;
    }
    /* fs.protected_hardlinks: non-root may only hardlink own files or readable+writable non-setid regular files. */
    if (process->euid != MICROS_CRED_UID_ROOT) {
        uint32_t target_uid = (uint32_t)target_response.position;
        uint32_t target_gid = (uint32_t)(target_response.position >> 32);
        bool is_regular =
            (target_response.mode & MICROS_RAMFS_MODE_TYPE_MASK) == MICROS_RAMFS_MODE_REGULAR;
        bool no_setid =
            (target_response.mode & (MICROS_VFS_MODE_ISUID | MICROS_VFS_MODE_ISGID)) == 0;
        bool can_rw = vfs_cred_check_permission(
            process, target_response.mode, target_uid, target_gid,
            MICROS_VFS_R_OK | MICROS_VFS_W_OK, false
        );

        if (process->euid != target_uid && !(is_regular && no_setid && can_rw)) {
            if (vfs_putnode(state, io, target_response.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    error = copy_path_slice(
        state, request->source, request->grant, request->grant_offset + request->path_length,
        request->count,
        (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0, request->dirfd2,
        io, &result
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (vfs_putnode(state, io, target_response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    slice.path_length = request->count;
    slice.flags = (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0
        ? MICROS_VFS_PATH_AT_DIRFD : 0;
    slice.dirfd = (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0
        ? request->dirfd2 : 0;
    error = resolve_parent_and_name(
        state, process, &slice, false, io, new_name, &new_name_len, &new_parent_resp, &result,
        &new_mid
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, target_response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    new_parent = new_parent_resp.node;
    if (target_mid != new_mid) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
            || vfs_putnode(state, io, target_response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_EXDEV, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!state->mfs_root && !vfs_node_is_tmpfs(new_parent)) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
            || vfs_putnode(state, io, target_response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_copy_bytes(state->client_page, new_name, new_name_len);
    state->client_page[new_name_len] = 0;
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (vfs_node_is_tmpfs(new_parent)) {
        grant = MICROS_GRANT_NONE;
    } else {
        error = vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, state->client_page, new_name_len + 1,
            MICROS_GRANT_PERMISSION_READ, &grant, &result
        );
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
                || vfs_putnode(state, io, target_response.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
    }
    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_LINK;
    ramfs_request.node = new_parent;
    ramfs_request.start = target_response.node;
    ramfs_request.grant = grant;
    ramfs_request.length = (uint32_t)(new_name_len + 1);
    ramfs_request.path = vfs_node_is_tmpfs(new_parent) ? state->client_page : NULL;
    called = vfs_backend_call(state, io, &ramfs_request, &response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || vfs_putnode(state, io, new_parent, 1) != MICROS_VFS_CORE_OK
        || vfs_putnode(state, io, target_response.node, 1) != MICROS_VFS_CORE_OK
        || !called) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (response.result == MICROS_RAMFS_RESULT_OK) {
        if (!vfs_ramfs_response_fields_are_zero(&response)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!map_mutation_result(&response, &result)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_truncate(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&response, sizeof(response));

    if (request->descriptor != 0 || request->count != 0 || request->open_flags != 0
        || request->mode != 0 || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0
        || request->path_length < 2 || request->path_length > MICROS_VFS_PATH_MAX) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->seek_offset < 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    uint8_t trunc_mid = 0U;

    error = vfs_ns_lookup_path_mount(state, request, process, false, io, &response, &result, &trunc_mid);
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (vfs_mode_is_directory(response.mode)) {
        result = MICROS_VFS_RESULT_IS_DIRECTORY;
    } else if (vfs_mode_is_fifo(response.mode) || vfs_mode_is_socket(response.mode)) {
        result = MICROS_VFS_RESULT_NOT_SEEKABLE;
    } else if (vfs_mount_is_readonly(state, trunc_mid)) {
        result = MICROS_VFS_RESULT_READ_ONLY;
    } else if (
        !vfs_cred_check_permission(
            process, response.mode,
            (uint32_t)response.position, (uint32_t)(response.position >> 32),
            MICROS_VFS_W_OK, false
        )
    ) {
        result = MICROS_VFS_RESULT_ACCESS;
    } else if (
        (uint64_t)request->seek_offset
            > state->process_rlimits[process_slot][MICROS_PM_RLIMIT_FSIZE].cur
    ) {
        result = MICROS_VFS_RESULT_FILE_TOO_LARGE;
    } else if (
        (uint64_t)request->seek_offset > vfs_node_file_size_limit(state, response.node)
    ) {
        result = MICROS_VFS_RESULT_RANGE;
    } else {
        error = vfs_namespace_truncate_node(
            state, response.node, (uint64_t)request->seek_offset, io, &result
        );
    }
    if (vfs_putnode(state, io, response.node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_symlink(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_ramfs_response parent_resp;
    struct micros_vfs_ramfs_response response;
    uint8_t *target = vfs_ns_name_buf1;
    uint8_t *name = vfs_ns_name_buf0;
    size_t target_len;
    size_t name_len = 0;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&parent_resp, sizeof(parent_resp));
    vfs_zero_bytes(&response, sizeof(response));
    vfs_zero_bytes(target, MICROS_VFS_SYMLINK_MAX + 1U);
    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    if (request->descriptor != 0 || request->open_flags != 0 || request->mode != 0
        || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0 || request->seek_offset != 0
        || request->path_length < 2 || request->path_length > MICROS_VFS_SYMLINK_MAX + 1
        || request->count < 2 || request->count > MICROS_VFS_PATH_MAX
        || UINT64_MAX - request->grant_offset < (uint64_t)request->path_length + request->count) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    {
        enum micros_vfs_client_result cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset, target, request->path_length
        );

        if (cr == MICROS_VFS_CLIENT_INVARIANT) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    target_len = request->path_length - 1;
    if (target[target_len] != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    for (size_t i = 0; i < target_len; ++i) {
        if (target[i] == 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    error = copy_path_slice(
        state, request->source, request->grant,
        request->grant_offset + request->path_length, request->count,
        (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0, request->dirfd2,
        io, &result
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    struct micros_vfs_request link_req;

    vfs_copy_bytes(&link_req, request, sizeof(link_req));
    link_req.path_length = request->count;
    link_req.flags = (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0
        ? MICROS_VFS_PATH_AT_DIRFD : 0;
    link_req.dirfd = (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0
        ? request->dirfd2 : 0;
    link_req.dirfd2 = 0;
    error = vfs_ns_require_missing_mkdir_target(state, process, &link_req, io, &result, action);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_NOT_FOUND) {
        return error;
    }
    error = resolve_parent_and_name(
        state, process, &link_req, false, io, name, &name_len, &parent_resp, &result, NULL
    );
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        (void)vfs_putnode(state, io, parent_resp.node, 1);
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    uint32_t created_mode;
    uint32_t created_uid;
    uint32_t created_gid;
    vfs_cred_apply_create_attrs(
        process, parent_resp.mode, (uint32_t)(parent_resp.position >> 32), false, 0777,
        &created_mode, &created_uid, &created_gid
    );
    size_t total = name_len + 1 + target_len;
    vfs_copy_bytes(state->backend_page, name, name_len + 1);
    vfs_copy_bytes(&state->backend_page[name_len + 1], target, target_len);
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    struct micros_vfs_ramfs_request ramfs_req;
    micros_grant_t grant = MICROS_GRANT_NONE;

    vfs_zero_bytes(&ramfs_req, sizeof(ramfs_req));
    ramfs_req.operation = MICROS_VFS_RAMFS_SYMLINK;
    ramfs_req.node = parent_resp.node;
    ramfs_req.length = (uint32_t)(name_len + 1);
    ramfs_req.count = (uint32_t)target_len;
    ramfs_req.uid = created_uid;
    ramfs_req.gid = created_gid;
    if (state->mfs_root || vfs_node_is_tmpfs(parent_resp.node)) {
        ramfs_req.path = state->backend_page;
    } else {
        error = vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, state->backend_page, total,
            MICROS_GRANT_PERMISSION_READ, &grant, &result
        );
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            vfs_zero_bytes(state->backend_page, total);
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (vfs_putnode(state, io, parent_resp.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        ramfs_req.grant = grant;
    }
    bool called = vfs_backend_call(state, io, &ramfs_req, &response) == MICROS_VFS_BACKEND_OK;
    if (grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK) {
        called = false;
    }
    vfs_zero_bytes(state->backend_page, total);
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (vfs_putnode(state, io, parent_resp.node, 1) != MICROS_VFS_CORE_OK || !called) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response.result == MICROS_RAMFS_RESULT_OK) {
        if (!vfs_ramfs_response_fields_are_zero(&response)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!map_mutation_result(&response, &result)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_readlink(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&response, sizeof(response));

    if (request->descriptor != 0 || request->open_flags != 0 || request->mode != 0
        || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0 || request->seek_offset != 0
        || request->path_length < 2 || request->path_length > MICROS_VFS_PATH_MAX
        || request->count == 0 || request->count > MICROS_VFS_TRANSFER_MAX
        || UINT64_MAX - request->grant_offset < request->count) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (vfs_virtual_path_is_selected(state, process_slot, request, state->client_page, request->path_length)) {
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                MICROS_UNVEIL_READ, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        error = vfs_virtual_readlink(state, process_slot, request, io, action);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return error;
    }
    if (vfs_console_path_selected_for(state, process_slot, state->client_page, request->path_length)
        || vfs_pty_path_selected_for(state, process_slot, state->client_page, request->path_length)
        || vfs_ctty_path_selected_for(state, process_slot, state->client_page, request->path_length)) {
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                MICROS_UNVEIL_READ, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_ns_lookup_path(state, request, &state->processes[process_slot], true, io, &response, &result);
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (!vfs_mode_is_symlink(response.mode)) {
        if (vfs_putnode(state, io, response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    uint32_t cap = request->count < MICROS_VFS_SYMLINK_MAX ? request->count : MICROS_VFS_SYMLINK_MAX;
    uint32_t copied = 0;

    error = vfs_ns_readlink_backend(state, response.node, state->backend_page, cap, true, io, &copied, &result);
    if (vfs_putnode(state, io, response.node, 1) != MICROS_VFS_CORE_OK) {
        vfs_zero_bytes(state->backend_page, cap);
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        vfs_zero_bytes(state->backend_page, cap);
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (io == NULL || io->client_copy == NULL) {
        vfs_zero_bytes(state->backend_page, copied);
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    enum micros_vfs_client_result cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source, request->grant, request->grant_offset, state->backend_page, copied
    );
    vfs_zero_bytes(state->backend_page, copied);
    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = copied;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_create_socket_node(
    struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t path_len,
    const struct micros_vfs_io *io,
    uint64_t *node_out,
    enum micros_vfs_result *result
)
{
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_request req;
    struct micros_vfs_ramfs_response existing;
    struct micros_vfs_ramfs_response parent_resp;
    struct micros_vfs_ramfs_response create_resp;
    struct micros_vfs_ramfs_response child_resp;
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length = 0;
    uint32_t created_mode = 0;
    uint32_t created_uid = 0;
    uint32_t created_gid = 0;
    enum micros_vfs_core_error error;
    enum micros_vfs_result lookup_res = MICROS_VFS_RESULT_OK;

    vfs_zero_bytes(&req, sizeof(req));
    vfs_zero_bytes(&existing, sizeof(existing));
    vfs_zero_bytes(&parent_resp, sizeof(parent_resp));
    vfs_zero_bytes(&create_resp, sizeof(create_resp));
    vfs_zero_bytes(&child_resp, sizeof(child_resp));
    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    *node_out = 0;
    *result = MICROS_VFS_RESULT_OK;
    if ((state->shutdown_flags & MICROS_VFS_SHUTDOWN_QUIESCING) != 0) {
        *result = MICROS_VFS_RESULT_READ_ONLY;
        return MICROS_VFS_CORE_OK;
    }
    if (path == NULL || path_len == 0 || path_len >= MICROS_VFS_SOCKET_UNIX_PATH_MAX) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    for (uint32_t i = 0; i < path_len; ++i) {
        if (path[i] == 0) {
            *result = MICROS_VFS_RESULT_MALFORMED;
            return MICROS_VFS_CORE_OK;
        }
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        *result = MICROS_VFS_RESULT_BUSY;
        return MICROS_VFS_CORE_OK;
    }
    if (state->client_page_owner != MICROS_VFS_PAGE_FREE
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    vfs_copy_bytes(state->client_page, path, path_len);
    state->client_page[path_len] = 0;
    req.path_length = path_len + 1;
    if (vfs_console_path_selected_for(state, process_slot, state->client_page, req.path_length)
        || vfs_pty_path_selected_for(state, process_slot, state->client_page, req.path_length)
        || vfs_ctty_path_selected_for(state, process_slot, state->client_page, req.path_length)
        || vfs_virtual_path_is_selected(
            state, process_slot, &req, state->client_page, req.path_length
        )) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_ADDR_IN_USE;
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_ns_lookup_path(state, &req, process, true, io, &existing, &lookup_res);
    if (error != MICROS_VFS_CORE_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return error;
    }
    if (lookup_res == MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, existing.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_ADDR_IN_USE;
        return MICROS_VFS_CORE_OK;
    }
    if (lookup_res != MICROS_VFS_RESULT_NOT_FOUND) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = lookup_res;
        return MICROS_VFS_CORE_OK;
    }
    uint8_t sock_mid = 0U;

    error = resolve_parent_and_name(
        state, process, &req, false, io, name, &name_length, &parent_resp, result, &sock_mid
    );
    if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return error;
    }
    vfs_cred_apply_create_attrs(
        process, parent_resp.mode, (uint32_t)(parent_resp.position >> 32), false,
        UINT32_C(0777), &created_mode, &created_uid, &created_gid
    );
    error = vfs_ns_call_create(
        state, MICROS_VFS_RAMFS_MKSOCK, parent_resp.node, name, name_length,
        MICROS_RAMFS_MODE_SOCKET | created_mode, created_uid, created_gid, io,
        &create_resp, result
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK) {
        (void)vfs_putnode(state, io, parent_resp.node, 1);
        return error;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        if (vfs_putnode(state, io, parent_resp.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (*result == MICROS_VFS_RESULT_EXISTS) {
            *result = MICROS_VFS_RESULT_ADDR_IN_USE;
        }
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_ramfs_response_fields_are_zero(&create_resp)) {
        (void)vfs_putnode(state, io, parent_resp.node, 1);
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    {
        uint64_t lookup_root = (sock_mid == process->root_mount_id)
            ? state->vnodes[process->root_vnode - 1].node
            : state->mounts[sock_mid].root_node;

        error = vfs_namespace_lookup_child(
            state, parent_resp.node, lookup_root,
            name, name_length, io, &child_resp, &lookup_res
        );
    }
    if (vfs_putnode(state, io, parent_resp.node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (lookup_res != MICROS_VFS_RESULT_OK) {
        *result = lookup_res;
        return MICROS_VFS_CORE_OK;
    }
    *node_out = child_resp.node;
    if (vfs_putnode(state, io, child_resp.node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_lookup_socket_node(
    struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t path_len,
    const struct micros_vfs_io *io,
    uint64_t *node_out,
    enum micros_vfs_result *result
)
{
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_request req;
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&req, sizeof(req));
    vfs_zero_bytes(&response, sizeof(response));

    *node_out = 0;
    *result = MICROS_VFS_RESULT_OK;
    if (path == NULL || path_len == 0 || path_len >= MICROS_VFS_SOCKET_UNIX_PATH_MAX) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    for (uint32_t i = 0; i < path_len; ++i) {
        if (path[i] == 0) {
            *result = MICROS_VFS_RESULT_MALFORMED;
            return MICROS_VFS_CORE_OK;
        }
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        *result = MICROS_VFS_RESULT_BUSY;
        return MICROS_VFS_CORE_OK;
    }
    if (state->client_page_owner != MICROS_VFS_PAGE_FREE
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    vfs_copy_bytes(state->client_page, path, path_len);
    state->client_page[path_len] = 0;
    req.path_length = path_len + 1;
    if (vfs_console_path_selected_for(state, process_slot, state->client_page, req.path_length)
        || vfs_pty_path_selected_for(state, process_slot, state->client_page, req.path_length)
        || vfs_ctty_path_selected_for(state, process_slot, state->client_page, req.path_length)
        || vfs_virtual_path_is_selected(
            state, process_slot, &req, state->client_page, req.path_length
        )) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_CONN_REFUSED;
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_ns_lookup_path(state, &req, process, false, io, &response, result);
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    if (!vfs_mode_is_socket(response.mode)) {
        *result = MICROS_VFS_RESULT_CONN_REFUSED;
    } else if (
        !vfs_cred_check_permission(
            process, response.mode,
            (uint32_t)response.position, (uint32_t)(response.position >> 32),
            MICROS_VFS_W_OK, false
        )
    ) {
        *result = MICROS_VFS_RESULT_ACCESS;
    } else {
        *node_out = response.node;
    }
    if (vfs_putnode(state, io, response.node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_control_result map_core_vfs_result(enum micros_vfs_result result)
{
    switch (result) {
    case MICROS_VFS_RESULT_OK:
        return MICROS_VFS_CONTROL_RESULT_OK;
    case MICROS_VFS_RESULT_ACCESS:
        return MICROS_VFS_CONTROL_RESULT_ACCESS;
    case MICROS_VFS_RESULT_NO_SPACE:
        return MICROS_VFS_CONTROL_RESULT_NO_SPACE;
    case MICROS_VFS_RESULT_NOT_FOUND:
        return MICROS_VFS_CONTROL_RESULT_NOT_FOUND;
    case MICROS_VFS_RESULT_STATE:
    case MICROS_VFS_RESULT_BUSY:
        return MICROS_VFS_CONTROL_RESULT_STATE;
    default:
        return MICROS_VFS_CONTROL_RESULT_IO;
    }
}

enum micros_vfs_core_error vfs_namespace_write_core(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    static const uint8_t core_name[5] = {'c', 'o', 'r', 'e', 0};
    size_t process_slot = 0;
    const struct micros_vfs_process_record *process;
    const struct micros_vfs_vnode *cwd;
    struct micros_vfs_ramfs_response lookup_resp;
    struct micros_vfs_ramfs_response create_resp;
    struct micros_vfs_ramfs_response write_resp;
    struct micros_vfs_ramfs_request write_req;
    enum micros_vfs_result vfs_res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;
    bool hit_symlink = false;
    uint64_t core_node = 0;
    micros_grant_t backend_grant = MICROS_GRANT_NONE;
    enum micros_vfs_client_result copy_res;
    size_t vnode_slot = 0;

    vfs_zero_bytes(&lookup_resp, sizeof(lookup_resp));
    vfs_zero_bytes(&create_resp, sizeof(create_resp));
    vfs_zero_bytes(&write_resp, sizeof(write_resp));
    vfs_zero_bytes(&write_req, sizeof(write_req));

    if (
        request->child_endpoint == MICROS_ENDPOINT_NONE
        || request->child_endpoint == MICROS_ENDPOINT_ANY
        || request->request_grant == 0
        || request->request_grant == MICROS_GRANT_NONE
        || request->request_size == 0
        || request->request_size > MICROS_VFS_TRANSFER_MAX
    ) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        (state->shutdown_flags & MICROS_VFS_SHUTDOWN_QUIESCING) != 0
        || !vfs_find_process(state, request->child_endpoint, &process_slot)
        || state->client_page_owner != MICROS_VFS_PAGE_FREE
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE
    ) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL || io->ramfs_call == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    process = &state->processes[process_slot];
    cwd = &state->vnodes[process->working_directory_vnode - 1];
    if (
        !vfs_mode_is_directory(cwd->mode)
        || !vfs_cred_check_permission(
            process, cwd->mode, cwd->uid, cwd->gid, MICROS_VFS_W_OK | MICROS_VFS_X_OK, false
        )
    ) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_mount_is_readonly(state, process->cwd_mount_id)) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
        return MICROS_VFS_CORE_OK;
    }
    {
        const struct micros_vfs_sandbox_state *sb = &state->sandbox[process_slot];

        if ((sb->flags & (MICROS_SANDBOX_FLAG_NO_NEW_PRIVS | MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE)) != 0U) {
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
        if (vfs_sandbox_unveil_is_active(state, process_slot)) {
            enum micros_vfs_result sb_res = MICROS_VFS_RESULT_OK;
            uint8_t saved_sb = state->active_sandbox_flags;

            state->active_sandbox_flags = 0U;
            error = vfs_namespace_check_unveil_node(
                state, process_slot, process->cwd_mount_id, cwd->node, false, true,
                process->cwd_mount_id, cwd->node, "core", 4U,
                MICROS_UNVEIL_WRITE | MICROS_UNVEIL_CREATE, true, io, &sb_res
            );
            state->active_sandbox_flags = saved_sb;
            if (error != MICROS_VFS_CORE_OK) {
                return error;
            }
            if (sb_res != MICROS_VFS_RESULT_OK) {
                vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
                return MICROS_VFS_CORE_OK;
            }
        }
    }

    /* Resolve "core" in process CWD without following a final symlink. */
    vfs_copy_bytes(state->backend_page, core_name, sizeof(core_name));
    error = vfs_ns_ramfs_lookup_raw(
        state, cwd->node,
        (process->cwd_mount_id == process->root_mount_id)
            ? state->vnodes[process->root_vnode - 1].node
            : state->mounts[process->cwd_mount_id].root_node,
        state->backend_page, (uint32_t)sizeof(core_name),
        true, true, io, &lookup_resp, &vfs_res, &hit_symlink
    );
    vfs_zero_bytes(state->backend_page, sizeof(core_name));
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (hit_symlink) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_res == MICROS_VFS_RESULT_OK) {
        uint32_t existing_uid = (uint32_t)lookup_resp.position;
        micros_grant_t unlink_grant = MICROS_GRANT_NONE;
        struct micros_vfs_ramfs_request unlink_req;
        struct micros_vfs_ramfs_response unlink_resp;
        bool unlink_called;

        vfs_zero_bytes(&unlink_resp, sizeof(unlink_resp));

        if (
            !vfs_mode_is_canonical(lookup_resp.mode)
            || vfs_mode_is_directory(lookup_resp.mode)
            || vfs_mode_is_fifo(lookup_resp.mode)
            || vfs_mode_is_symlink(lookup_resp.mode)
            || vfs_mode_is_socket(lookup_resp.mode)
            || existing_uid != process->euid
        ) {
            if (vfs_putnode(state, io, lookup_resp.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
        /* Release existing regular file owned by euid, unlink to break hardlinks & enforce
         * fresh 0600 & ~umask permissions, then recreate cleanly below. */
        if (vfs_putnode(state, io, lookup_resp.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_copy_bytes(state->client_page, core_name, sizeof(core_name));
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        if (vfs_node_is_tmpfs(cwd->node)) {
            unlink_grant = MICROS_GRANT_NONE;
        } else {
            error = vfs_create_backend_grant(
                state, io, state->ramfs_endpoint, state->client_page, sizeof(core_name),
                MICROS_GRANT_PERMISSION_READ, &unlink_grant, &vfs_res
            );
            if (error != MICROS_VFS_CORE_OK || vfs_res != MICROS_VFS_RESULT_OK) {
                state->backend_page_owner = MICROS_VFS_PAGE_FREE;
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                vfs_zero_bytes(state->client_page, sizeof(core_name));
                if (error == MICROS_VFS_CORE_OK) {
                    vfs_prepare_control_result(request, map_core_vfs_result(vfs_res), action);
                }
                return error;
            }
        }
        vfs_zero_bytes(&unlink_req, sizeof(unlink_req));
        unlink_req.operation = MICROS_VFS_RAMFS_UNLINK;
        unlink_req.node = cwd->node;
        unlink_req.grant = unlink_grant;
        unlink_req.length = (uint32_t)sizeof(core_name);
        unlink_req.path = vfs_node_is_tmpfs(cwd->node) ? state->client_page : NULL;
        unlink_called = vfs_backend_call(state, io, &unlink_req, &unlink_resp)
            == MICROS_VFS_BACKEND_OK;
        if ((unlink_grant != MICROS_GRANT_NONE
                && vfs_revoke_backend_grant(io, unlink_grant) != MICROS_VFS_CORE_OK)
            || !unlink_called) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_zero_bytes(state->client_page, sizeof(core_name));
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_zero_bytes(state->client_page, sizeof(core_name));
        if (unlink_resp.result != MICROS_RAMFS_RESULT_OK) {
            if (!map_mutation_result(&unlink_resp, &vfs_res)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_control_result(request, map_core_vfs_result(vfs_res), action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_res = MICROS_VFS_RESULT_NOT_FOUND;
    }
    if (vfs_res == MICROS_VFS_RESULT_NOT_FOUND) {
        uint32_t created_mode = 0;
        uint32_t created_uid = 0;
        uint32_t created_gid = 0;

        vfs_cred_apply_create_attrs(
            process, cwd->mode, cwd->gid, false, UINT32_C(0600),
            &created_mode, &created_uid, &created_gid
        );
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        error = vfs_ns_call_create(
            state, MICROS_VFS_RAMFS_CREATE, cwd->node, core_name, 4,
            MICROS_RAMFS_MODE_REGULAR | created_mode, created_uid, created_gid,
            io, &create_resp, &vfs_res
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_zero_bytes(state->client_page, 8);
        if (error != MICROS_VFS_CORE_OK || vfs_res != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_control_result(request, map_core_vfs_result(vfs_res), action);
            }
            return error;
        }
        if (!vfs_namespace_response_node_is_valid(state, &create_resp)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        core_node = create_resp.node;
    } else {
        vfs_prepare_control_result(request, map_core_vfs_result(vfs_res), action);
        return MICROS_VFS_CORE_OK;
    }

    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    copy_res = io->client_copy(
        io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source, request->request_grant, 0,
        state->backend_page, request->request_size
    );
    if (copy_res == MICROS_VFS_CLIENT_REJECTED) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_zero_bytes(state->backend_page, request->request_size);
        if (vfs_putnode(state, io, core_node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_IO, action);
        return MICROS_VFS_CORE_OK;
    }
    if (copy_res != MICROS_VFS_CLIENT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_zero_bytes(state->backend_page, request->request_size);
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }

    if (vfs_node_is_tmpfs(core_node)) {
        backend_grant = MICROS_GRANT_NONE;
    } else {
        error = vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, state->backend_page, request->request_size,
            MICROS_GRANT_PERMISSION_READ, &backend_grant, &vfs_res
        );
        if (error != MICROS_VFS_CORE_OK || vfs_res != MICROS_VFS_RESULT_OK) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_zero_bytes(state->backend_page, request->request_size);
            if (vfs_putnode(state, io, core_node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_control_result(request, map_core_vfs_result(vfs_res), action);
            }
            return error;
        }
    }

    vfs_zero_bytes(&write_req, sizeof(write_req));
    write_req.operation = MICROS_VFS_RAMFS_WRITE;
    write_req.node = core_node;
    write_req.file_offset = 0;
    write_req.count = request->request_size;
    write_req.file_size = 0;
    write_req.grant = backend_grant;
    write_req.direct_buf = vfs_node_is_tmpfs(core_node) ? state->backend_page : NULL;
    bool called = vfs_backend_call(state, io, &write_req, &write_resp) == MICROS_VFS_BACKEND_OK;
    enum micros_vfs_core_error revoke_err = backend_grant != MICROS_GRANT_NONE
        ? vfs_revoke_backend_grant(io, backend_grant) : MICROS_VFS_CORE_OK;
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    vfs_zero_bytes(state->backend_page, request->request_size);
    if (revoke_err != MICROS_VFS_CORE_OK || !called) {
        (void)vfs_putnode(state, io, core_node, 1);
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_putnode(state, io, core_node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (write_resp.result != MICROS_RAMFS_RESULT_OK || write_resp.count != request->request_size) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_NO_SPACE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_find_vnode_by_node(state, core_node, &vnode_slot)) {
        state->vnodes[vnode_slot].size = request->request_size;
    }
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_sync(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    if ((state->shutdown_flags & MICROS_VFS_SHUTDOWN_UNMOUNTED) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->mfs_root) {
        struct micros_vfs_ramfs_request fsync_req;
        struct micros_vfs_ramfs_response fsync_resp;

        vfs_zero_bytes(&fsync_req, sizeof(fsync_req));
        fsync_req.operation = MICROS_VFS_RAMFS_FSYNC;
        vfs_zero_bytes(&fsync_resp, sizeof(fsync_resp));

        if (io == NULL || io->ramfs_call == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (io->ramfs_call(io->context, &fsync_req, &fsync_resp) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (fsync_resp.result != MICROS_RAMFS_RESULT_OK) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_IO, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_query_statvfs(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool synthetic_dev,
    uint8_t mount_id,
    struct micros_vfs_statvfs *out,
    enum micros_vfs_result *result
)
{
    struct micros_vfs_ramfs_request req;
    struct micros_vfs_ramfs_response resp;

    vfs_zero_bytes(&req, sizeof(req));
    req.operation = MICROS_VFS_RAMFS_STATVFS;
    vfs_zero_bytes(&resp, sizeof(resp));
    vfs_zero_bytes(out, sizeof(*out));
    if (synthetic_dev) {
        out->bsize = MICROS_VFS_TRANSFER_MAX;
        out->frsize = MICROS_VFS_TRANSFER_MAX;
        out->fsid = MICROS_VFS_SERVICE_ID;
        out->namemax = MICROS_VFS_NAME_MAX;
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (mount_id < MICROS_VFS_MOUNT_CAPACITY
        && vfs_node_is_tmpfs(state->mounts[mount_id].root_node)) {
        req.node = state->mounts[mount_id].root_node;
    }
    if (vfs_backend_call(state, io, &req, &resp) != MICROS_VFS_BACKEND_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (resp.result != MICROS_RAMFS_RESULT_OK) {
        *result = resp.failure != MICROS_VFS_RESULT_OK ? resp.failure : MICROS_VFS_RESULT_IO;
        return MICROS_VFS_CORE_OK;
    }
    {
        uint32_t bsize = (uint32_t)resp.node;
        uint32_t blocks = (uint32_t)(resp.node >> 32);
        uint32_t bfree = (uint32_t)resp.file_size;
        uint32_t bavail = (uint32_t)(resp.file_size >> 32);
        uint32_t files = (uint32_t)resp.position;
        uint32_t ffree = (uint32_t)(resp.position >> 32);
        uint32_t mflags = vfs_mount_flags(state, mount_id);

        if (bsize == 0 || bfree > blocks || bavail > blocks || ffree > files || resp.count == 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        out->bsize = bsize;
        out->frsize = bsize;
        out->blocks = blocks;
        out->bfree = bfree;
        out->bavail = bavail;
        out->files = files;
        out->ffree = ffree;
        out->favail = ffree;
        out->fsid = resp.mode & UINT32_C(0xffff);
        out->flag = (resp.mode >> 16) & UINT32_C(0xffff);
        if (vfs_mount_is_readonly(state, mount_id)) {
            out->flag |= MICROS_VFS_STATVFS_RDONLY;
        }
        if ((mflags & MICROS_VFS_MOUNT_NOSUID) != 0U) {
            out->flag |= MICROS_VFS_STATVFS_NOSUID;
        }
        if ((mflags & MICROS_VFS_MOUNT_NOEXEC) != 0U) {
            out->flag |= MICROS_VFS_STATVFS_NOEXEC;
        }
        if ((mflags & MICROS_VFS_MOUNT_NODEV) != 0U) {
            out->flag |= MICROS_VFS_STATVFS_NODEV;
        }
        out->namemax = resp.count;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_statvfs(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_ramfs_response response;
    struct micros_vfs_statvfs sv;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;
    bool synthetic_dev = false;
    uint8_t sv_mid = 0U;

    vfs_zero_bytes(&response, sizeof(response));

    if (
        request->descriptor != 0
        || request->open_flags != 0
        || request->mode != 0
        || request->target_descriptor != 0
        || request->command != 0
        || request->argument != 0
        || request->seek_offset != 0
        || request->path_length < 2
        || request->path_length > MICROS_VFS_PATH_MAX
        || request->grant == 0
        || request->grant == MICROS_GRANT_NONE
        || request->count != sizeof(struct micros_vfs_statvfs)
        || UINT64_MAX - request->grant_offset < request->count
        || UINT64_MAX - request->grant_offset < request->path_length
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (
        vfs_pty_path_selected_for(state, process_slot, state->client_page, request->path_length)
        || vfs_ctty_path_selected_for(state, process_slot, state->client_page, request->path_length)
    ) {
        struct micros_vfs_result_action probe_action;

        vfs_zero_bytes(&probe_action, sizeof(probe_action));
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                MICROS_UNVEIL_READ, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_pty_path_metadata(state, process_slot, request, &probe_action);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (probe_action.result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, probe_action.result, action);
            return MICROS_VFS_CORE_OK;
        }
        synthetic_dev = true;
    } else if (vfs_console_path_selected_for(state, process_slot, state->client_page, request->path_length)) {
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                MICROS_UNVEIL_READ, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        synthetic_dev = true;
    } else if (vfs_virtual_path_is_selected(
                   state, process_slot, request, state->client_page, request->path_length
               )) {
        struct micros_vfs_result_action probe_action;

        vfs_zero_bytes(&probe_action, sizeof(probe_action));
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                MICROS_UNVEIL_READ, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_virtual_path_metadata(state, process_slot, request, io, &probe_action);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (probe_action.result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, probe_action.result, action);
            return MICROS_VFS_CORE_OK;
        }
        synthetic_dev = true;
    } else {
        if (state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        error = vfs_ns_lookup_path_mount(
            state, request, &state->processes[process_slot], false, io, &response, &result,
            &sv_mid
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        if (result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        if (vfs_putnode(state, io, response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    error = vfs_namespace_query_statvfs(state, io, synthetic_dev, sv_mid, &sv, &result);
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    {
        enum micros_vfs_client_result cr = io->client_copy(
            io->context,
            MICROS_VFS_CLIENT_TO_APPLICATION,
            request->source,
            request->grant,
            request->grant_offset,
            (uint8_t *)&sv,
            sizeof(sv)
        );
        if (cr == MICROS_VFS_CLIENT_INVARIANT) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = sizeof(sv);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_quiesce(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    if (state->phase != MICROS_VFS_PHASE_MOUNTED) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    state->shutdown_flags |= MICROS_VFS_SHUTDOWN_QUIESCING;

    /* Best-effort drain of any pending console output before hardware reset.
     * MICROS_TTY_MESSAGE_DRAIN requires a nonzero request_id and returns AGAIN
     * while UART output is still draining, so poll in a bounded loop. */
    if (io != NULL && io->tty_call != NULL) {
        for (size_t attempt = 0; attempt < 64; ++attempt) {
            struct micros_vfs_tty_request drain_req;
            struct micros_vfs_tty_response drain_resp;

            vfs_zero_bytes(&drain_req, sizeof(drain_req));
            drain_req.operation = MICROS_VFS_TTY_DRAIN;
            drain_req.request_id = UINT64_MAX;
            vfs_zero_bytes(&drain_resp, sizeof(drain_resp));

            if (io->tty_call(io->context, &drain_req, &drain_resp) != MICROS_VFS_BACKEND_OK) {
                break;
            }
            if (drain_resp.result != MICROS_TTY_RESULT_AGAIN) {
                break;
            }
        }
    }

    if (state->mfs_root) {
        struct micros_vfs_ramfs_request umount_req;
        struct micros_vfs_ramfs_response umount_resp;

        vfs_zero_bytes(&umount_req, sizeof(umount_req));
        umount_req.operation = MICROS_VFS_RAMFS_UNMOUNT;
        vfs_zero_bytes(&umount_resp, sizeof(umount_resp));

        if ((state->shutdown_flags & MICROS_VFS_SHUTDOWN_UNMOUNTED) != 0) {
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        }
        if (io == NULL || io->ramfs_call == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        /* Disable active swap cleanly before unmounting MFS so the pinned swapfile releases. */
        if (state->swap_active) {
            uint32_t unused_val = 0U;
            enum micros_vfs_result sw_res = MICROS_VFS_RESULT_OK;

            if (io->vm_swap_ctl != NULL) {
                sw_res = io->vm_swap_ctl(
                    io->context, MICROS_VM_SWAP_CTL_OFF, NULL, 0U, &unused_val
                );
            }
            if (sw_res == MICROS_VFS_RESULT_OK) {
                struct micros_vfs_ramfs_request unpin_req;
                struct micros_vfs_ramfs_response unpin_resp;

                vfs_zero_bytes(&unpin_req, sizeof(unpin_req));
                unpin_req.operation = MICROS_VFS_RAMFS_SWAP_UNPIN;
                unpin_req.node = state->swap_node;
                vfs_zero_bytes(&unpin_resp, sizeof(unpin_resp));

                (void)io->ramfs_call(io->context, &unpin_req, &unpin_resp);
                (void)vfs_putnode(state, io, state->swap_node, 1U);
                state->swap_active = false;
                state->swap_priority = 0;
                state->swap_pages = 0U;
                state->swap_node = 0U;
                vfs_zero_bytes(state->swap_path, sizeof(state->swap_path));
            }
        }
        /* Release all active non-console waiters and non-root vnode references held by
         * remaining processes (init / caller / deferred-kill tasks) so MFS sees
         * open_refs[ROOT] == 1 and open_refs[2..N] == 0 and marks the volume CLEAN. */
        for (size_t p = 0; p < MICROS_VFS_PROCESS_CAPACITY; ++p) {
            struct micros_vfs_process_record *proc = &state->processes[p];
            uint16_t pipe = 0;

            if (proc->state != MICROS_VFS_PROCESS_ACTIVE) {
                continue;
            }
            if (
                vfs_flock_cancel_waiter(state, p, io, false) != MICROS_VFS_CORE_OK
                || vfs_poll_cancel_waiter(state, p, io, false) != MICROS_VFS_CORE_OK
                || vfs_socket_cancel_waiter(state, p, io, false) != MICROS_VFS_CORE_OK
                || vfs_pty_cancel(state, p, io, false) != MICROS_VFS_CORE_OK
                || vfs_pipe_cancel_wait(state, p, io, &pipe) != MICROS_VFS_CORE_OK
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            (void)pipe;
        }
        for (size_t p = 0; p < MICROS_VFS_PROCESS_CAPACITY; ++p) {
            struct micros_vfs_process_record *proc = &state->processes[p];

            if (proc->state != MICROS_VFS_PROCESS_ACTIVE) {
                continue;
            }
            for (size_t d = 0; d < MICROS_VFS_DESCRIPTOR_CAPACITY; ++d) {
                uint16_t of_ref = proc->descriptors[d];

                if (of_ref == 0) {
                    continue;
                }
                if (state->open_files[of_ref - 1].kind != MICROS_VFS_OBJECT_CONSOLE) {
                    if (vfs_close_descriptor(state, p, d, io) != MICROS_VFS_CORE_OK) {
                        return MICROS_VFS_CORE_ERROR_INVARIANT;
                    }
                }
            }
            if (vfs_release_process_map_pins(state, p, io) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (proc->working_directory_vnode != 1) {
                uint16_t old_cwd = proc->working_directory_vnode;

                ++state->vnodes[0].local_reference_count;
                if (vfs_release_vnode_reference(state, old_cwd - 1, io) != MICROS_VFS_CORE_OK) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                proc->working_directory_vnode = 1;
            }
            proc->cwd_mount_id = 0U;
            if (proc->root_vnode != 1) {
                uint16_t old_root = proc->root_vnode;

                ++state->vnodes[0].local_reference_count;
                if (vfs_release_vnode_reference(state, old_root - 1, io) != MICROS_VFS_CORE_OK) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                proc->root_vnode = 1;
            }
            proc->root_mount_id = 0U;
        }
        /* Teardown dynamic mounts leaf-first (topological order, safe across slot reuse)
         * so pinned MFS & parent-tmpfs mountpoints release cleanly before MFS UNMOUNT. */
        while (state->dynamic_mount_count > 0U) {
            bool progress = false;

            for (uint8_t mid = 1U; mid < MICROS_VFS_MOUNT_CAPACITY; ++mid) {
                struct micros_vfs_mount *m = &state->mounts[mid];
                bool has_child = false;

                if (m->kind == MICROS_VFS_MOUNT_KIND_FREE) {
                    continue;
                }
                for (uint8_t j = 1U; j < MICROS_VFS_MOUNT_CAPACITY; ++j) {
                    const struct micros_vfs_mount *other = &state->mounts[j];

                    if (j != mid && other->kind != MICROS_VFS_MOUNT_KIND_FREE
                        && (other->parent_mount_id == mid
                            || (other->kind == MICROS_VFS_MOUNT_KIND_BIND
                                && other->source_mount_id == mid))) {
                        has_child = true;
                        break;
                    }
                }
                if (!has_child && vfs_blk_mount_has_pinned(state, mid)) {
                    has_child = true;
                }
                if (has_child) {
                    continue;
                }
                uint8_t was_kind = m->kind;
                uint8_t fs_slot = m->tmpfs_slot;
                uint16_t rt_vnode = m->root_vnode;
                uint16_t mp_vnode = m->mountpoint_vnode;

                m->root_vnode = 0U;
                m->mountpoint_vnode = 0U;
                if (
                    (rt_vnode != 0U
                     && vfs_release_vnode_reference(state, (size_t)(rt_vnode - 1U), io)
                         != MICROS_VFS_CORE_OK)
                    || (mp_vnode != 0U
                        && vfs_release_vnode_reference(state, (size_t)(mp_vnode - 1U), io)
                            != MICROS_VFS_CORE_OK)
                ) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                if (was_kind == MICROS_VFS_MOUNT_KIND_TMPFS) {
                    vfs_tmpfs_destroy_instance(state, fs_slot);
                } else if (was_kind == MICROS_VFS_MOUNT_KIND_MFS_BLK) {
                    (void)vfs_mfs_blk_unmount(state, io, fs_slot);
                } else if (was_kind == MICROS_VFS_MOUNT_KIND_9P) {
                    (void)vfs_9p_unmount(state, io, fs_slot);
                } else if (was_kind == MICROS_VFS_MOUNT_KIND_VFAT) {
                    (void)vfs_vfat_unmount(state, io, fs_slot);
                } else if (was_kind == MICROS_VFS_MOUNT_KIND_EXT2) {
                    (void)vfs_ext2_unmount(state, io, fs_slot);
                }
                vfs_zero_bytes(m, sizeof(*m));
                --state->dynamic_mount_count;
                progress = true;
            }
            if (!progress) {
                if (vfs_blk_quiesce_unmounted(state, io)) {
                    continue;
                }
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        (void)vfs_blk_quiesce_all(state, io);
        state->indirect_mount_mask = 0U;
        state->mnt_ns_used_mask = UINT8_C(0x01);
        for (size_t p = 0U; p < MICROS_VFS_PROCESS_CAPACITY; ++p) {
            state->container[p].mnt_ns = 0U;
            state->container[p].net_ns = 0U;
        }
        for (uint8_t n = 1U; n < MICROS_NET_NS_CAPACITY; ++n) {
            vfs_container_release_net_ns_if_unused(state, n, io);
        }
        if (io->ramfs_call(io->context, &umount_req, &umount_resp) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (umount_resp.result == MICROS_RAMFS_RESULT_OK) {
            state->shutdown_flags |= MICROS_VFS_SHUTDOWN_UNMOUNTED;
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        }
        /* Unmount rejected (e.g. busy/IO): fall back to whole-volume fsync before reporting error. */
        {
            struct micros_vfs_ramfs_request fsync_req;
            struct micros_vfs_ramfs_response fsync_resp;

            vfs_zero_bytes(&fsync_req, sizeof(fsync_req));
            fsync_req.operation = MICROS_VFS_RAMFS_FSYNC;
            vfs_zero_bytes(&fsync_resp, sizeof(fsync_resp));
            (void)io->ramfs_call(io->context, &fsync_req, &fsync_resp);
        }
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_IO, action);
        return MICROS_VFS_CORE_OK;
    }

    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}
