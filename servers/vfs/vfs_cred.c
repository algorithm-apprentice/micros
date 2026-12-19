#include "servers/vfs/vfs_internal.h"

#include "micros/user_address_space.h"
#include "micros/vm_dynamic.h"

bool vfs_cred_in_group(
    const struct micros_vfs_process_record *proc,
    uint32_t gid,
    bool use_real_ids
)
{
    uint32_t primary = use_real_ids ? proc->rgid : proc->egid;

    if (gid == primary) {
        return true;
    }
    for (uint8_t i = 0; i < proc->ngroups && i < MICROS_CRED_GROUPS_MAX; ++i) {
        if (proc->groups[i] == gid) {
            return true;
        }
    }
    return false;
}

bool vfs_cred_check_permission(
    const struct micros_vfs_process_record *proc,
    uint32_t node_mode,
    uint32_t node_uid,
    uint32_t node_gid,
    uint32_t want_rwx,
    bool use_real_ids
)
{
    uint32_t uid = use_real_ids ? proc->ruid : proc->euid;
    uint32_t want = want_rwx & MICROS_VFS_ACCESS_MODE_MASK;
    uint32_t bits;

    if (want == 0) {
        return true;
    }
    if (uid == MICROS_CRED_UID_ROOT) {
        if (vfs_mode_is_directory(node_mode)) {
            return true;
        }
        if ((want & MICROS_VFS_X_OK) != 0 && (node_mode & UINT32_C(0111)) == 0) {
            return false;
        }
        return true;
    }
    if (uid == node_uid) {
        bits = (node_mode >> 6) & UINT32_C(7);
    } else if (vfs_cred_in_group(proc, node_gid, use_real_ids)) {
        bits = (node_mode >> 3) & UINT32_C(7);
    } else {
        bits = node_mode & UINT32_C(7);
    }
    return (bits & want) == want;
}

bool vfs_cred_sticky_allows_delete(
    const struct micros_vfs_process_record *proc,
    uint32_t dir_mode,
    uint32_t dir_uid,
    uint32_t target_uid
)
{
    return (dir_mode & MICROS_VFS_MODE_ISVTX) == 0
        || proc->euid == MICROS_CRED_UID_ROOT
        || proc->euid == dir_uid
        || proc->euid == target_uid;
}

void vfs_cred_apply_create_attrs(
    const struct micros_vfs_process_record *proc,
    uint32_t parent_mode,
    uint32_t parent_gid,
    bool is_dir,
    uint32_t req_mode,
    uint32_t *out_mode,
    uint32_t *out_uid,
    uint32_t *out_gid
)
{
    uint32_t mode = (req_mode & ~proc->umask) & UINT32_C(0777);

    if (is_dir && (parent_mode & MICROS_VFS_MODE_ISGID) != 0) {
        mode |= MICROS_VFS_MODE_ISGID;
    }
    *out_mode = mode;
    *out_uid = proc->euid;
    *out_gid = (parent_mode & MICROS_VFS_MODE_ISGID) != 0 ? parent_gid : proc->egid;
}

void vfs_cred_copy_process(
    struct micros_vfs_process_record *dst,
    const struct micros_vfs_process_record *src
)
{
    dst->ruid = src->ruid;
    dst->euid = src->euid;
    dst->rgid = src->rgid;
    dst->egid = src->egid;
    dst->umask = src->umask;
    dst->ngroups = src->ngroups;
    dst->cred_reserved = 0;
    vfs_copy_bytes(dst->groups, src->groups, sizeof(dst->groups));
}

static enum micros_vfs_core_error cred_apply_backend_setattr_ex(
    struct micros_vfs_state *state,
    uint64_t node_handle,
    uint32_t attr_mask,
    uint32_t new_mode_bits,
    uint32_t new_uid,
    uint32_t new_gid,
    uint64_t new_atime_ns,
    uint64_t new_mtime_ns,
    uint64_t new_ctime_ns,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
)
{
    struct micros_vfs_ramfs_request req = {
        .operation = MICROS_VFS_RAMFS_SETATTR,
        .node = node_handle,
        .attr_mask = attr_mask,
        .mode = (attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0 ? new_mode_bits : 0,
        .uid = (attr_mask & MICROS_RAMFS_SETATTR_UID) != 0 ? new_uid : 0,
        .gid = (attr_mask & MICROS_RAMFS_SETATTR_GID) != 0 ? new_gid : 0,
        .atime_ns = (attr_mask & MICROS_RAMFS_SETATTR_ATIME) != 0 ? new_atime_ns : 0,
        .mtime_ns = (attr_mask & MICROS_RAMFS_SETATTR_MTIME) != 0 ? new_mtime_ns : 0,
        .ctime_ns = (attr_mask & MICROS_RAMFS_SETATTR_CTIME) != 0 ? new_ctime_ns : 0,
    };
    struct micros_vfs_ramfs_response resp;
    size_t vnode_slot;

    vfs_zero_bytes(&resp, sizeof(resp));

    if (attr_mask == 0) {
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_backend_call(state, io, &req, &resp) != MICROS_VFS_BACKEND_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (resp.result != MICROS_RAMFS_RESULT_OK) {
        if (resp.failure != MICROS_VFS_RESULT_OK) {
            *result = resp.failure;
            return MICROS_VFS_CORE_OK;
        }
        if (resp.result == MICROS_RAMFS_RESULT_NO_SPACE) {
            *result = MICROS_VFS_RESULT_NO_SPACE;
            return MICROS_VFS_CORE_OK;
        }
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_find_vnode_by_node(state, node_handle, &vnode_slot)) {
        struct micros_vfs_vnode *vnode = &state->vnodes[vnode_slot];

        if ((attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0) {
            if (vfs_node_is_vfat(state, node_handle) && resp.mode != 0U) {
                vnode->mode = resp.mode;
            } else {
                vnode->mode = (vnode->mode & MICROS_RAMFS_MODE_TYPE_MASK) | new_mode_bits;
            }
        }
        if ((attr_mask & MICROS_RAMFS_SETATTR_UID) != 0) {
            vnode->uid = new_uid;
        }
        if ((attr_mask & MICROS_RAMFS_SETATTR_GID) != 0) {
            vnode->gid = new_gid;
        }
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error cred_apply_backend_setattr(
    struct micros_vfs_state *state,
    uint64_t node_handle,
    uint32_t attr_mask,
    uint32_t new_mode_bits,
    uint32_t new_uid,
    uint32_t new_gid,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
)
{
    return cred_apply_backend_setattr_ex(
        state, node_handle, attr_mask, new_mode_bits, new_uid, new_gid, 0, 0, 0, io, result
    );
}

static bool cred_resolve_fd_vnode(
    const struct micros_vfs_state *state,
    size_t process_slot,
    uint32_t descriptor,
    const struct micros_vfs_vnode **vnode_out,
    uint8_t *mount_id_out,
    enum micros_vfs_result *result
)
{
    size_t open_slot;
    struct micros_vfs_open_file *open_file;

    *vnode_out = NULL;
    if (mount_id_out != NULL) {
        *mount_id_out = 0U;
    }
    *result = vfs_resolve_descriptor(
        (struct micros_vfs_state *)state, process_slot, descriptor, &open_slot, &open_file
    );
    if (*result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    if (open_file->kind == MICROS_VFS_OBJECT_RAMFS) {
        *vnode_out = &state->vnodes[open_file->vnode - 1];
        if (mount_id_out != NULL) {
            *mount_id_out = (uint8_t)open_file->mount_id;
        }
        return true;
    }
    if (open_file->kind == MICROS_VFS_OBJECT_PIPE) {
        const struct micros_vfs_pipe *pipe = &state->pipes[open_file->pipe - 1];

        if (pipe->vnode != 0) {
            *vnode_out = &state->vnodes[pipe->vnode - 1];
            if (mount_id_out != NULL) {
                *mount_id_out = open_file->pipe_mount_id;
            }
            return true;
        }
    }
    *result = MICROS_VFS_RESULT_NOT_SUPPORTED;
    return false;
}

enum micros_vfs_core_error vfs_cred_handle_umask(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint32_t old_mask;

    if (
        request->descriptor != 0 || request->count != 0 || request->path_length != 0
        || request->open_flags != 0 || request->target_descriptor != 0
        || request->command != 0 || request->argument != 0 || request->seek_offset != 0
        || (request->mode & ~MICROS_VFS_MODE_PERMISSIONS) != 0
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    old_mask = proc->umask;
    proc->umask = request->mode & UINT32_C(0777);
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->mode = old_mask;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_cred_handle_chmod(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    bool by_fd = request->type == MICROS_VFS_MESSAGE_FCHMOD;
    uint64_t target_node = 0;
    uint32_t target_uid = 0;
    uint32_t target_gid = 0;
    uint32_t new_mode;
    bool release_node = false;
    uint8_t target_mid = 0U;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error = MICROS_VFS_CORE_OK;

    if (
        (request->mode & ~MICROS_VFS_MODE_PERMISSIONS) != 0
        || request->count != 0 || request->open_flags != 0
        || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0 || request->seek_offset != 0
        || (by_fd
            ? (request->path_length != 0 || request->grant != 0 || request->grant_offset != 0)
            : (request->descriptor != 0 || request->path_length < 2
               || request->path_length > MICROS_VFS_PATH_MAX))
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (by_fd) {
        const struct micros_vfs_vnode *vnode = NULL;

        if (!cred_resolve_fd_vnode(state, process_slot, request->descriptor, &vnode, &target_mid, &result)) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        target_node = vnode->node;
        target_uid = vnode->uid;
        target_gid = vnode->gid;
    } else {
        struct micros_vfs_ramfs_response resp;

        vfs_zero_bytes(&resp, sizeof(resp));
        error = vfs_copy_application_path(state, request, io, &result);
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        error = vfs_namespace_lookup_path_ex(
            state, proc, state->client_page, request->path_length,
            (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0, request->dirfd,
            false, (request->flags & MICROS_VFS_PATH_NOFOLLOW) != 0, NULL, io, &resp,
            &result, &target_mid
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        if ((request->flags & MICROS_VFS_PATH_NOFOLLOW) != 0 && vfs_mode_is_symlink(resp.mode)) {
            if (vfs_putnode(state, io, resp.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
            return MICROS_VFS_CORE_OK;
        }
        target_node = resp.node;
        target_uid = (uint32_t)resp.position;
        target_gid = (uint32_t)(resp.position >> 32);
        release_node = true;
    }
    if (vfs_mount_is_readonly(state, target_mid)) {
        result = MICROS_VFS_RESULT_READ_ONLY;
    } else if (proc->euid != MICROS_CRED_UID_ROOT && proc->euid != target_uid) {
        result = MICROS_VFS_RESULT_ACCESS;
    } else {
        new_mode = request->mode & MICROS_VFS_MODE_PERMISSIONS;
        if (
            proc->euid != MICROS_CRED_UID_ROOT
            && (new_mode & MICROS_VFS_MODE_ISGID) != 0
            && !vfs_cred_in_group(proc, target_gid, false)
        ) {
            new_mode &= ~MICROS_VFS_MODE_ISGID;
        }
        error = cred_apply_backend_setattr(
            state, target_node, MICROS_RAMFS_SETATTR_MODE, new_mode, 0, 0, io, &result
        );
    }
    if (release_node && vfs_putnode(state, io, target_node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_cred_handle_chown(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    bool by_fd = request->type == MICROS_VFS_MESSAGE_FCHOWN;
    uint32_t req_uid = request->command;
    uint32_t req_gid = request->argument;
    uint64_t target_node = 0;
    uint32_t cur_mode = 0;
    uint32_t cur_uid = 0;
    uint32_t cur_gid = 0;
    uint32_t new_uid;
    uint32_t new_gid;
    uint32_t mask = 0;
    uint32_t new_mode_bits = 0;
    bool release_node = false;
    uint8_t target_mid = 0U;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error = MICROS_VFS_CORE_OK;

    if (
        request->mode != 0 || request->count != 0 || request->open_flags != 0
        || request->target_descriptor != 0 || request->seek_offset != 0
        || (by_fd
            ? (request->path_length != 0 || request->grant != 0 || request->grant_offset != 0)
            : (request->descriptor != 0 || request->path_length < 2
               || request->path_length > MICROS_VFS_PATH_MAX))
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (by_fd) {
        size_t open_slot;
        struct micros_vfs_open_file *open_file = NULL;
        const struct micros_vfs_vnode *vnode = NULL;

        result = vfs_resolve_descriptor(
            state, process_slot, request->descriptor, &open_slot, &open_file
        );
        if (result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        if (open_file->kind == MICROS_VFS_OBJECT_PTY_SLAVE) {
            struct micros_vfs_pty *pty = &state->ptys[open_file->pty - 1];
            uint32_t pnew_uid = req_uid == MICROS_CRED_NO_CHANGE ? pty->uid : req_uid;
            uint32_t pnew_gid = req_gid == MICROS_CRED_NO_CHANGE ? pty->gid : req_gid;

            if (
                proc->euid != MICROS_CRED_UID_ROOT
                && (proc->euid != pty->uid
                    || pnew_uid != pty->uid
                    || (pnew_gid != pty->gid && !vfs_cred_in_group(proc, pnew_gid, false)))
            ) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                return MICROS_VFS_CORE_OK;
            }
            pty->uid = pnew_uid;
            pty->gid = pnew_gid;
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        }
        if (!cred_resolve_fd_vnode(state, process_slot, request->descriptor, &vnode, &target_mid, &result)) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        target_node = vnode->node;
        cur_mode = vnode->mode;
        cur_uid = vnode->uid;
        cur_gid = vnode->gid;
    } else {
        struct micros_vfs_ramfs_response resp;

        vfs_zero_bytes(&resp, sizeof(resp));
        error = vfs_copy_application_path(state, request, io, &result);
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        error = vfs_namespace_lookup_path_ex(
            state, proc, state->client_page, request->path_length,
            (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0, request->dirfd,
            false, (request->flags & MICROS_VFS_PATH_NOFOLLOW) != 0, NULL, io, &resp,
            &result, &target_mid
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        target_node = resp.node;
        cur_mode = resp.mode;
        cur_uid = (uint32_t)resp.position;
        cur_gid = (uint32_t)(resp.position >> 32);
        release_node = true;
    }
    new_uid = req_uid == MICROS_CRED_NO_CHANGE ? cur_uid : req_uid;
    new_gid = req_gid == MICROS_CRED_NO_CHANGE ? cur_gid : req_gid;
    if (vfs_mount_is_readonly(state, target_mid)) {
        result = MICROS_VFS_RESULT_READ_ONLY;
    } else if (proc->euid != MICROS_CRED_UID_ROOT) {
        if (
            proc->euid != cur_uid
            || new_uid != cur_uid
            || (new_gid != cur_gid && !vfs_cred_in_group(proc, new_gid, false))
        ) {
            result = MICROS_VFS_RESULT_ACCESS;
        }
    }
    if (result == MICROS_VFS_RESULT_OK) {
        if (new_uid != cur_uid) {
            mask |= MICROS_RAMFS_SETATTR_UID;
        }
        if (new_gid != cur_gid) {
            mask |= MICROS_RAMFS_SETATTR_GID;
        }
        if (
            (cur_mode & (MICROS_VFS_MODE_ISUID | MICROS_VFS_MODE_ISGID)) != 0
            && (cur_mode & MICROS_RAMFS_MODE_TYPE_MASK) == MICROS_RAMFS_MODE_REGULAR
            && (mask != 0 || proc->euid != MICROS_CRED_UID_ROOT)
        ) {
            mask |= MICROS_RAMFS_SETATTR_MODE;
            new_mode_bits = (cur_mode & MICROS_VFS_MODE_PERMISSIONS)
                & ~(MICROS_VFS_MODE_ISUID | MICROS_VFS_MODE_ISGID);
        }
        error = cred_apply_backend_setattr(
            state, target_node, mask, new_mode_bits, new_uid, new_gid, io, &result
        );
    }
    if (release_node && vfs_putnode(state, io, target_node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_cred_handle_access(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    struct micros_vfs_ramfs_response resp;
    bool use_real;
    uint32_t want;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&resp, sizeof(resp));

    if (
        (request->mode & ~MICROS_VFS_ACCESS_FLAGS_MASK) != 0
        || request->descriptor != 0 || request->count != 0 || request->open_flags != 0
        || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0 || request->seek_offset != 0
        || request->path_length < 2 || request->path_length > MICROS_VFS_PATH_MAX
    ) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    use_real = (request->mode & MICROS_VFS_ACCESS_EACCESS) == 0;
    want = request->mode & MICROS_VFS_ACCESS_MODE_MASK;
    if (vfs_pty_path_selected_for(state, process_slot, state->client_page, request->path_length)
        || vfs_ctty_path_selected_for(state, process_slot, state->client_page, request->path_length)) {
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                MICROS_UNVEIL_READ, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_pty_path_metadata(state, process_slot, request, action);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_OK;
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
        vfs_virtual_path_metadata(state, process_slot, request, io, action);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_OK;
    }
    if (state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_console_path_selected_for(state, process_slot, state->client_page, request->path_length)) {
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                MICROS_UNVEIL_READ, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        result = vfs_cred_check_permission(proc, MICROS_VFS_MODE_CHAR | 0600, 0, 0, want, use_real)
            ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_ACCESS;
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    uint8_t access_mid = 0U;
    error = vfs_namespace_lookup_path_ex(
        state, proc, state->client_page, request->path_length,
        (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0, request->dirfd,
        use_real, false, NULL, io, &resp,
        &result, &access_mid
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result == MICROS_VFS_RESULT_OK) {
        uint32_t uid = (uint32_t)resp.position;
        uint32_t gid = (uint32_t)(resp.position >> 32);

        if (vfs_putnode(state, io, resp.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if ((want & MICROS_VFS_W_OK) != 0U && vfs_mount_is_readonly(state, access_mid)) {
            result = MICROS_VFS_RESULT_READ_ONLY;
        } else if ((want & MICROS_VFS_X_OK) != 0U && !vfs_mode_is_directory(resp.mode)
                   && vfs_mount_is_noexec(state, access_mid)) {
            result = MICROS_VFS_RESULT_ACCESS;
        } else if (!vfs_cred_check_permission(proc, resp.mode, uid, gid, want, use_real)) {
            result = MICROS_VFS_RESULT_ACCESS;
        }
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

static uint64_t cred_realtime_from_mono(uint64_t monotonic_ns, int64_t offset_ns)
{
    if (offset_ns >= 0) {
        uint64_t off = (uint64_t)offset_ns;

        return UINT64_MAX - monotonic_ns < off ? UINT64_MAX : monotonic_ns + off;
    }
    {
        uint64_t neg = (uint64_t)(-(offset_ns + 1)) + 1U;

        return monotonic_ns >= neg ? monotonic_ns - neg : 0;
    }
}

static bool cred_read_realtime_ns(
    const struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t *now_ns_out
)
{
    struct micros_vfs_tty_request req;
    struct micros_vfs_tty_response resp;
    uint64_t ticks;
    uint64_t mono_ns;

    vfs_zero_bytes(&req, sizeof(req));
    req.operation = MICROS_VFS_TTY_CLOCK;
    req.request_id = UINT64_MAX;
    vfs_zero_bytes(&resp, sizeof(resp));

    if (vfs_console_call(io, &req, &resp) != MICROS_VFS_CORE_OK
        || resp.request_id != UINT64_MAX || resp.result != MICROS_TTY_RESULT_OK) {
        return false;
    }
    ticks = resp.transferred_count;
    mono_ns = ticks <= UINT64_MAX / MICROS_CLOCK_NS_PER_TICK
        ? ticks * MICROS_CLOCK_NS_PER_TICK : UINT64_MAX;
    *now_ns_out = cred_realtime_from_mono(mono_ns, state->realtime_offset_ns);
    return true;
}

static bool utimens_fields_are_valid(
    uint32_t tf, uint64_t atime_ns, uint64_t mtime_ns
)
{
    if ((tf & ~MICROS_VFS_UTIME_DEFINED_MASK) != 0) {
        return false;
    }
    if ((tf & (MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_ATIME_NOW))
        == (MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_ATIME_NOW)) {
        return false;
    }
    if ((tf & (MICROS_VFS_UTIME_MTIME_SET | MICROS_VFS_UTIME_MTIME_NOW))
        == (MICROS_VFS_UTIME_MTIME_SET | MICROS_VFS_UTIME_MTIME_NOW)) {
        return false;
    }
    if ((tf & MICROS_VFS_UTIME_ATIME_SET) == 0 && atime_ns != 0) {
        return false;
    }
    if ((tf & MICROS_VFS_UTIME_MTIME_SET) == 0 && mtime_ns != 0) {
        return false;
    }
    return true;
}

static enum micros_vfs_result utimens_check_permission(
    const struct micros_vfs_process_record *proc,
    uint32_t mode,
    uint32_t uid,
    uint32_t gid,
    uint32_t tf
)
{
    if (tf == 0) {
        return MICROS_VFS_RESULT_OK;
    }
    if (proc->euid == MICROS_CRED_UID_ROOT || proc->euid == uid) {
        return MICROS_VFS_RESULT_OK;
    }
    if (tf == (MICROS_VFS_UTIME_ATIME_NOW | MICROS_VFS_UTIME_MTIME_NOW)) {
        return vfs_cred_check_permission(proc, mode, uid, gid, MICROS_VFS_W_OK, false)
            ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_ACCESS;
    }
    return MICROS_VFS_RESULT_PERM;
}

static uint32_t utimens_attr_mask(uint32_t tf)
{
    uint32_t mask = 0;

    if ((tf & (MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_ATIME_NOW)) != 0) {
        mask |= MICROS_RAMFS_SETATTR_ATIME;
    }
    if ((tf & (MICROS_VFS_UTIME_MTIME_SET | MICROS_VFS_UTIME_MTIME_NOW)) != 0) {
        mask |= MICROS_RAMFS_SETATTR_MTIME;
    }
    if (mask != 0) {
        mask |= MICROS_RAMFS_SETATTR_CTIME;
    }
    return mask;
}

enum micros_vfs_core_error vfs_cred_handle_utimens(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    bool by_fd = request->type == MICROS_VFS_MESSAGE_FUTIMENS;
    uint32_t tf = 0;
    uint64_t atime_ns = 0;
    uint64_t mtime_ns = 0;
    uint64_t target_node = 0;
    uint32_t target_mode = 0;
    uint32_t target_uid = 0;
    uint32_t target_gid = 0;
    bool has_backend_node = false;
    bool release_node = false;
    uint8_t target_mid = 0U;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error = MICROS_VFS_CORE_OK;

    if (by_fd) {
        if (request->count != 0 || request->mode != 0 || request->target_descriptor != 0
            || request->command != 0 || request->argument != 0 || request->seek_offset != 0
            || request->path_length != 0 || request->grant != 0 || request->grant_offset != 0
            || !utimens_fields_are_valid(
                request->open_flags, request->atime_ns, request->mtime_ns
            )) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        tf = request->open_flags;
        atime_ns = request->atime_ns;
        mtime_ns = request->mtime_ns;
    } else {
        if (request->descriptor != 0 || request->count != 0 || request->open_flags != 0
            || request->mode != 0 || request->target_descriptor != 0 || request->command != 0
            || request->argument != 0 || request->seek_offset != 0
            || request->atime_ns != 0 || request->mtime_ns != 0
            || request->grant == 0 || request->grant == MICROS_GRANT_NONE
            || request->path_length < 2
            || request->path_length > MICROS_VFS_PATH_MAX - sizeof(struct micros_vfs_utimens)
            || UINT64_MAX - request->grant_offset
                < sizeof(struct micros_vfs_utimens) + request->path_length) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (by_fd) {
        size_t open_slot;
        struct micros_vfs_open_file *open_file;

        result = vfs_resolve_descriptor(state, process_slot, request->descriptor, &open_slot, &open_file);
        if (result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        switch ((enum micros_vfs_object_kind)open_file->kind) {
        case MICROS_VFS_OBJECT_RAMFS: {
            const struct micros_vfs_vnode *vnode = &state->vnodes[open_file->vnode - 1];

            target_node = vnode->node;
            target_mode = vnode->mode;
            target_uid = vnode->uid;
            target_gid = vnode->gid;
            target_mid = (uint8_t)open_file->mount_id;
            has_backend_node = true;
            break;
        }
        case MICROS_VFS_OBJECT_PIPE: {
            const struct micros_vfs_pipe *pipe = &state->pipes[open_file->pipe - 1];

            if (pipe->vnode != 0) {
                const struct micros_vfs_vnode *vnode = &state->vnodes[pipe->vnode - 1];

                target_node = vnode->node;
                target_mode = vnode->mode;
                target_uid = vnode->uid;
                target_gid = vnode->gid;
                target_mid = open_file->pipe_mount_id;
                has_backend_node = true;
            } else {
                target_mode = MICROS_VFS_MODE_FIFO | 0600;
                target_uid = proc->euid;
                target_gid = proc->egid;
            }
            break;
        }
        case MICROS_VFS_OBJECT_CONSOLE:
            target_mode = MICROS_VFS_MODE_CHAR | 0600;
            target_uid = 0;
            target_gid = 0;
            break;
        case MICROS_VFS_OBJECT_PTY_MASTER:
        case MICROS_VFS_OBJECT_PTY_SLAVE: {
            struct micros_vfs_result_action meta;

            vfs_zero_bytes(&meta, sizeof(meta));
            vfs_pty_fstat(state, open_file, &meta);
            target_mode = meta.mode;
            target_uid = meta.uid;
            target_gid = meta.gid;
            break;
        }
        case MICROS_VFS_OBJECT_SOCKET:
            target_mode = MICROS_VFS_MODE_SOCK | 0777;
            target_uid = proc->euid;
            target_gid = proc->egid;
            break;
        case MICROS_VFS_OBJECT_CHARDEV: {
            struct micros_vfs_result_action meta;

            vfs_zero_bytes(&meta, sizeof(meta));
            vfs_virtual_fstat(state, process_slot, open_file, io, &meta);
            target_mode = meta.mode;
            target_uid = meta.uid;
            target_gid = meta.gid;
            break;
        }
        case MICROS_VFS_OBJECT_VIRTUAL:
            if (tf != 0) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
                return MICROS_VFS_CORE_OK;
            }
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        case MICROS_VFS_OBJECT_NONE:
        default:
            vfs_prepare_result(request, MICROS_VFS_RESULT_STATE, action);
            return MICROS_VFS_CORE_OK;
        }
    } else {
        struct micros_vfs_utimens ut;
        struct micros_vfs_ramfs_response resp;
        enum micros_vfs_client_result cr;
        size_t total = sizeof(ut) + request->path_length;

        vfs_zero_bytes(&resp, sizeof(resp));

        if (io == NULL || io->client_copy == NULL || state->client_page_owner != MICROS_VFS_PAGE_FREE) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        cr = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION,
            request->source, request->grant, request->grant_offset, state->client_page, total
        );
        if (cr == MICROS_VFS_CLIENT_INVARIANT) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_copy_bytes(&ut, state->client_page, sizeof(ut));
        for (size_t i = 0; i < request->path_length; ++i) {
            state->client_page[i] = state->client_page[sizeof(ut) + i];
        }
        if (ut.reserved != 0
            || !utimens_fields_are_valid(ut.flags, ut.atime_ns, ut.mtime_ns)
            || state->client_page[request->path_length - 1] != 0) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        for (size_t i = 0; i + 1 < request->path_length; ++i) {
            if (state->client_page[i] == 0) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
                return MICROS_VFS_CORE_OK;
            }
        }
        tf = ut.flags;
        atime_ns = ut.atime_ns;
        mtime_ns = ut.mtime_ns;
        if (vfs_pty_path_selected_for(state, process_slot, state->client_page, request->path_length)
            || vfs_ctty_path_selected_for(state, process_slot, state->client_page, request->path_length)) {
            struct micros_vfs_request stat_probe;
            struct micros_vfs_result_action probe;

            vfs_copy_bytes(&stat_probe, request, sizeof(stat_probe));
            vfs_zero_bytes(&probe, sizeof(probe));

            if (!vfs_sandbox_check_virtual_path(
                    state, process_slot, request, state->client_page, request->path_length,
                    MICROS_UNVEIL_WRITE, io, &result
                )) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                vfs_prepare_result(request, result, action);
                return MICROS_VFS_CORE_OK;
            }
            stat_probe.type = MICROS_VFS_MESSAGE_STAT;
            vfs_pty_path_metadata(state, process_slot, &stat_probe, &probe);
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (probe.result != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(request, probe.result, action);
                return MICROS_VFS_CORE_OK;
            }
            target_mode = probe.mode;
            target_uid = probe.uid;
            target_gid = probe.gid;
        } else if (vfs_console_path_selected_for(state, process_slot, state->client_page, request->path_length)) {
            if (!vfs_sandbox_check_virtual_path(
                    state, process_slot, request, state->client_page, request->path_length,
                    MICROS_UNVEIL_WRITE, io, &result
                )) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                vfs_prepare_result(request, result, action);
                return MICROS_VFS_CORE_OK;
            }
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            target_mode = MICROS_VFS_MODE_CHAR | 0600;
            target_uid = 0;
            target_gid = 0;
        } else if (vfs_virtual_path_is_selected(
                       state, process_slot, request, state->client_page, request->path_length
                   )) {
            struct micros_vfs_result_action probe;

            vfs_zero_bytes(&probe, sizeof(probe));

            if (!vfs_sandbox_check_virtual_path(
                    state, process_slot, request, state->client_page, request->path_length,
                    MICROS_UNVEIL_WRITE, io, &result
                )) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                vfs_prepare_result(request, result, action);
                return MICROS_VFS_CORE_OK;
            }
            vfs_virtual_path_metadata(state, process_slot, request, io, &probe);
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (probe.result != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(request, probe.result, action);
                return MICROS_VFS_CORE_OK;
            }
            if ((probe.mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_VFS_MODE_CHAR) {
                vfs_prepare_result(
                    request,
                    tf != 0 ? MICROS_VFS_RESULT_READ_ONLY : MICROS_VFS_RESULT_OK,
                    action
                );
                return MICROS_VFS_CORE_OK;
            }
            target_mode = probe.mode;
            target_uid = probe.uid;
            target_gid = probe.gid;
        } else {
            error = vfs_namespace_lookup_path_ex(
                state, proc, state->client_page, request->path_length,
                (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0, request->dirfd,
                false, (request->flags & MICROS_VFS_PATH_NOFOLLOW) != 0, NULL, io, &resp,
                &result, &target_mid
            );
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
                if (error == MICROS_VFS_CORE_OK) {
                    vfs_prepare_result(request, result, action);
                }
                return error;
            }
            target_node = resp.node;
            target_mode = resp.mode;
            target_uid = (uint32_t)resp.position;
            target_gid = (uint32_t)(resp.position >> 32);
            has_backend_node = true;
            release_node = true;
        }
    }
    if (has_backend_node && tf != 0 && vfs_mount_is_readonly(state, target_mid)) {
        result = MICROS_VFS_RESULT_READ_ONLY;
    } else {
        result = utimens_check_permission(proc, target_mode, target_uid, target_gid, tf);
    }
    if (result == MICROS_VFS_RESULT_OK && has_backend_node) {
        uint32_t mask = utimens_attr_mask(tf);

        if (mask != 0) {
            uint64_t now_ns = 0;

            if (!cred_read_realtime_ns(state, io, &now_ns)) {
                error = MICROS_VFS_CORE_ERROR_INVARIANT;
            } else {
                if ((tf & MICROS_VFS_UTIME_ATIME_NOW) != 0) {
                    atime_ns = now_ns;
                }
                if ((tf & MICROS_VFS_UTIME_MTIME_NOW) != 0) {
                    mtime_ns = now_ns;
                }
                error = cred_apply_backend_setattr_ex(
                    state, target_node, mask, 0, 0, 0, atime_ns, mtime_ns, now_ns, io, &result
                );
            }
        }
    }
    if (release_node && vfs_putnode(state, io, target_node, 1) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_cred_handle_sync_clock(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    uint64_t raw = request->lifecycle_token;

    if (state->phase != MICROS_VFS_PHASE_MOUNTED
        || request->semantic_pid != 0 || request->image_token != 0
        || request->descriptor_token != 0 || request->extra != 0) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    state->realtime_offset_ns = raw <= INT64_MAX
        ? (int64_t)raw : -1 - (int64_t)(UINT64_MAX - raw);
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_cred_handle_sync(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    uint32_t sub_op = (uint32_t)(request->lifecycle_token & UINT64_C(0xff));
    uint32_t ngroups = (uint32_t)((request->lifecycle_token >> 8) & UINT64_C(0xff));
    uint32_t reserved = (uint32_t)((request->lifecycle_token >> 16) & UINT64_C(0xffff));
    micros_endpoint_t ep = (micros_endpoint_t)(request->lifecycle_token >> 32);
    size_t slot;

    if (
        state->phase != MICROS_VFS_PHASE_MOUNTED
        || reserved != 0
        || !vfs_endpoint_is_canonical(ep)
        || (sub_op != MICROS_VFS_SYNC_CRED_IDS && sub_op != MICROS_VFS_SYNC_CRED_GROUPS)
        || (sub_op == MICROS_VFS_SYNC_CRED_IDS
            && (ngroups != 0 || request->descriptor_token != 0 || request->extra != 0))
        || (sub_op == MICROS_VFS_SYNC_CRED_GROUPS && ngroups > MICROS_CRED_GROUPS_MAX)
    ) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_process(state, ep, &slot)) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (sub_op == MICROS_VFS_SYNC_CRED_GROUPS) {
        uint32_t g[MICROS_CRED_GROUPS_MAX] = {
            (uint32_t)request->semantic_pid,
            (uint32_t)(request->semantic_pid >> 32),
            (uint32_t)request->image_token,
            (uint32_t)(request->image_token >> 32),
            (uint32_t)request->descriptor_token,
            (uint32_t)(request->descriptor_token >> 32),
            (uint32_t)request->extra,
            (uint32_t)(request->extra >> 32),
        };

        for (size_t i = ngroups; i < MICROS_CRED_GROUPS_MAX; ++i) {
            if (g[i] != 0) {
                vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
                return MICROS_VFS_CORE_OK;
            }
        }
        state->processes[slot].ngroups = (uint8_t)ngroups;
        vfs_copy_bytes(state->processes[slot].groups, g, sizeof(state->processes[slot].groups));
    } else {
        state->processes[slot].ruid = (uint32_t)request->semantic_pid;
        state->processes[slot].euid = (uint32_t)(request->semantic_pid >> 32);
        state->processes[slot].rgid = (uint32_t)request->image_token;
        state->processes[slot].egid = (uint32_t)(request->image_token >> 32);
    }
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

void vfs_rlimit_init_defaults(
    struct micros_vfs_state *state,
    size_t process_slot
)
{
    struct micros_vfs_rlimit_pair *lim = state->process_rlimits[process_slot];
    uint64_t stack_max = MICROS_APPLICATION_STACK_TOP - MICROS_APPLICATION_STACK_BASE;
    uint64_t as_max = MICROS_VM_DYNAMIC_LIMIT - MICROS_USER_VIRTUAL_BASE;

    lim[MICROS_PM_RLIMIT_CORE] = (struct micros_vfs_rlimit_pair){
        .cur = 0,
        .max = MICROS_PM_CORE_LIMIT_DEFAULT,
    };
    lim[MICROS_PM_RLIMIT_NOFILE] = (struct micros_vfs_rlimit_pair){
        .cur = MICROS_VFS_DESCRIPTOR_CAPACITY,
        .max = MICROS_VFS_DESCRIPTOR_CAPACITY,
    };
    lim[MICROS_PM_RLIMIT_STACK] = (struct micros_vfs_rlimit_pair){
        .cur = stack_max,
        .max = stack_max,
    };
    lim[MICROS_PM_RLIMIT_AS] = (struct micros_vfs_rlimit_pair){
        .cur = as_max,
        .max = as_max,
    };
    lim[MICROS_PM_RLIMIT_FSIZE] = (struct micros_vfs_rlimit_pair){
        .cur = MICROS_PM_RLIM_INFINITY,
        .max = MICROS_PM_RLIM_INFINITY,
    };
    lim[MICROS_PM_RLIMIT_DATA] = (struct micros_vfs_rlimit_pair){
        .cur = MICROS_PM_RLIM_INFINITY,
        .max = MICROS_PM_RLIM_INFINITY,
    };
    lim[MICROS_PM_RLIMIT_CPU] = (struct micros_vfs_rlimit_pair){
        .cur = MICROS_PM_RLIM_INFINITY,
        .max = MICROS_PM_RLIM_INFINITY,
    };
}

void vfs_rlimit_copy_process(
    struct micros_vfs_state *state,
    size_t dst_slot,
    size_t src_slot
)
{
    vfs_copy_bytes(
        state->process_rlimits[dst_slot],
        state->process_rlimits[src_slot],
        sizeof(state->process_rlimits[dst_slot])
    );
}

enum micros_vfs_core_error vfs_cred_handle_sync_rlimit(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    uint32_t resource = (uint32_t)(request->lifecycle_token & UINT64_C(0xffffffff));
    micros_endpoint_t ep = (micros_endpoint_t)(request->lifecycle_token >> 32);
    uint64_t cur = request->semantic_pid;
    uint64_t max = request->image_token;
    size_t slot;

    if (
        state->phase != MICROS_VFS_PHASE_MOUNTED
        || resource > MICROS_PM_RLIMIT_MAX
        || !vfs_endpoint_is_canonical(ep)
        || cur > max
        || (resource == MICROS_PM_RLIMIT_NOFILE && max > MICROS_VFS_DESCRIPTOR_CAPACITY)
        || request->descriptor_token != 0
        || request->extra != 0
    ) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_process(state, ep, &slot)) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    state->process_rlimits[slot][resource].cur = cur;
    state->process_rlimits[slot][resource].max = max;
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}
