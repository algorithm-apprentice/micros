#include "servers/vfs/vfs_internal.h"

static bool cred_path_is_console(const uint8_t *path, uint32_t path_length)
{
    static const char console_path[] = "/dev/console";

    if (path_length != sizeof(console_path)) {
        return false;
    }
    for (size_t i = 0; i < sizeof(console_path); ++i) {
        if (path[i] != (uint8_t)console_path[i]) {
            return false;
        }
    }
    return true;
}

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
    for (size_t i = 0; i < MICROS_CRED_GROUPS_MAX; ++i) {
        dst->groups[i] = src->groups[i];
    }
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
    struct micros_vfs_ramfs_request req = {
        .operation = MICROS_VFS_RAMFS_SETATTR,
        .node = node_handle,
        .attr_mask = attr_mask,
        .mode = (attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0 ? new_mode_bits : 0,
        .uid = (attr_mask & MICROS_RAMFS_SETATTR_UID) != 0 ? new_uid : 0,
        .gid = (attr_mask & MICROS_RAMFS_SETATTR_GID) != 0 ? new_gid : 0,
    };
    struct micros_vfs_ramfs_response resp = {0};
    size_t vnode_slot;

    if (attr_mask == 0) {
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->ramfs_call == NULL
        || io->ramfs_call(io->context, &req, &resp) != MICROS_VFS_BACKEND_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (resp.result != MICROS_RAMFS_RESULT_OK) {
        if (resp.failure == MICROS_VFS_RESULT_IO) {
            *result = MICROS_VFS_RESULT_IO;
            return MICROS_VFS_CORE_OK;
        }
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_find_vnode_by_node(state, node_handle, &vnode_slot)) {
        struct micros_vfs_vnode *vnode = &state->vnodes[vnode_slot];

        if ((attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0) {
            vnode->mode = (vnode->mode & MICROS_RAMFS_MODE_TYPE_MASK) | new_mode_bits;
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

static bool cred_resolve_fd_vnode(
    const struct micros_vfs_state *state,
    size_t process_slot,
    uint32_t descriptor,
    const struct micros_vfs_vnode **vnode_out,
    enum micros_vfs_result *result
)
{
    size_t open_slot;
    struct micros_vfs_open_file *open_file;

    *vnode_out = NULL;
    *result = vfs_resolve_descriptor(
        (struct micros_vfs_state *)state, process_slot, descriptor, &open_slot, &open_file
    );
    if (*result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    if (open_file->kind == MICROS_VFS_OBJECT_RAMFS) {
        *vnode_out = &state->vnodes[open_file->vnode - 1];
        return true;
    }
    if (open_file->kind == MICROS_VFS_OBJECT_PIPE) {
        const struct micros_vfs_pipe *pipe = &state->pipes[open_file->pipe - 1];

        if (pipe->vnode != 0) {
            *vnode_out = &state->vnodes[pipe->vnode - 1];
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

        if (!cred_resolve_fd_vnode(state, process_slot, request->descriptor, &vnode, &result)) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        target_node = vnode->node;
        target_uid = vnode->uid;
        target_gid = vnode->gid;
    } else {
        struct micros_vfs_ramfs_response resp = {0};

        error = vfs_copy_application_path(state, request, io, &result);
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        if (cred_path_is_console(state->client_page, request->path_length)) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
            return MICROS_VFS_CORE_OK;
        }
        error = vfs_namespace_lookup_path_checked(
            state, proc, state->client_page, request->path_length, false, false, io, &resp, &result
        );
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        target_node = resp.node;
        target_uid = (uint32_t)resp.position;
        target_gid = (uint32_t)(resp.position >> 32);
        release_node = true;
    }
    if (proc->euid != MICROS_CRED_UID_ROOT && proc->euid != target_uid) {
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
    if (release_node && vfs_putnode(io, target_node, 1) != MICROS_VFS_CORE_OK) {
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
        const struct micros_vfs_vnode *vnode = NULL;

        if (!cred_resolve_fd_vnode(state, process_slot, request->descriptor, &vnode, &result)) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        target_node = vnode->node;
        cur_mode = vnode->mode;
        cur_uid = vnode->uid;
        cur_gid = vnode->gid;
    } else {
        struct micros_vfs_ramfs_response resp = {0};

        error = vfs_copy_application_path(state, request, io, &result);
        if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
            if (error == MICROS_VFS_CORE_OK) {
                vfs_prepare_result(request, result, action);
            }
            return error;
        }
        if (cred_path_is_console(state->client_page, request->path_length)) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SUPPORTED, action);
            return MICROS_VFS_CORE_OK;
        }
        error = vfs_namespace_lookup_path_checked(
            state, proc, state->client_page, request->path_length, false, false, io, &resp, &result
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
    if (proc->euid != MICROS_CRED_UID_ROOT) {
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
    if (release_node && vfs_putnode(io, target_node, 1) != MICROS_VFS_CORE_OK) {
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
    struct micros_vfs_ramfs_response resp = {0};
    bool use_real;
    uint32_t want;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;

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
    if (state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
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
    use_real = (request->mode & MICROS_VFS_ACCESS_EACCESS) == 0;
    want = request->mode & MICROS_VFS_ACCESS_MODE_MASK;
    if (cred_path_is_console(state->client_page, request->path_length)) {
        const struct micros_vfs_vnode *root = &state->vnodes[proc->root_vnode - 1];

        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (
            !vfs_cred_check_permission(proc, root->mode, root->uid, root->gid, MICROS_VFS_X_OK, use_real)
            || !vfs_cred_check_permission(
                proc, MICROS_VFS_MODE_CHAR | UINT32_C(0666), 0, 0, want, use_real
            )
        ) {
            result = MICROS_VFS_RESULT_ACCESS;
        }
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_namespace_lookup_path_checked(
        state, proc, state->client_page, request->path_length, use_real, false, io, &resp, &result
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result == MICROS_VFS_RESULT_OK) {
        uint32_t uid = (uint32_t)resp.position;
        uint32_t gid = (uint32_t)(resp.position >> 32);

        if (vfs_putnode(io, resp.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (!vfs_cred_check_permission(proc, resp.mode, uid, gid, want, use_real)) {
            result = MICROS_VFS_RESULT_ACCESS;
        }
    }
    vfs_prepare_result(request, result, action);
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
        if (vfs_find_process(state, ep, &slot)) {
            state->processes[slot].ngroups = (uint8_t)ngroups;
            for (size_t i = 0; i < MICROS_CRED_GROUPS_MAX; ++i) {
                state->processes[slot].groups[i] = g[i];
            }
        }
    } else if (vfs_find_process(state, ep, &slot)) {
        state->processes[slot].ruid = (uint32_t)request->semantic_pid;
        state->processes[slot].euid = (uint32_t)(request->semantic_pid >> 32);
        state->processes[slot].rgid = (uint32_t)request->image_token;
        state->processes[slot].egid = (uint32_t)(request->image_token >> 32);
    }
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}
