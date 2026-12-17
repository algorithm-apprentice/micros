#include "servers/vfs/vfs_internal.h"

/* Single-threaded VFS top-level namespace handler scratch buffers (keeps 4 KiB stack bounded). */
static uint8_t vfs_ns_name_buf0[MICROS_VFS_NAME_MAX + 1];
static uint8_t vfs_ns_name_buf1[MICROS_VFS_SYMLINK_MAX + 1];

enum micros_vfs_core_error vfs_namespace_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_ramfs_request request = {
        .operation = MICROS_VFS_RAMFS_MOUNT,
    };
    struct micros_vfs_ramfs_response response = {0};
    struct micros_vfs_vnode *root;

    if (
        io->ramfs_call(
            io->context,
            &request,
            &response
        ) != MICROS_VFS_BACKEND_OK
        || response.result != MICROS_RAMFS_RESULT_OK
        || !vfs_filesystem_node_is_valid(state, response.node)
        || (state->mfs_root ? (uint32_t)response.node != 0 : response.node != MICROS_VFS_RAMFS_ROOT_NODE)
        || !vfs_mode_is_directory(response.mode)
        || !vfs_mode_is_canonical(response.mode)
        || response.file_size != 0
        || response.count != 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    root = &state->vnodes[0];
    root->state = MICROS_VFS_VNODE_ACTIVE;
    root->mount_root = true;
    root->node = response.node;
    root->mode = response.mode;
    root->uid = (uint32_t)response.position;
    root->gid = (uint32_t)(response.position >> 32);
    root->local_reference_count = 1;
    root->backend_reference_count = 1;
    vfs_vnode_hash_insert(state, 0);
    vfs_mount_init_root(state, response.node);
    vfs_blk_probe_virtio_disks(state, io);
    state->phase = MICROS_VFS_PHASE_MOUNTED;
    return MICROS_VFS_CORE_OK;
}

bool vfs_namespace_response_node_is_valid(
    const struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_response *response
)
{
    uint64_t size_limit = vfs_node_file_size_limit(state, response->node);

    return (
        vfs_filesystem_node_is_valid(state, response->node)
        && (vfs_mode_is_canonical(response->mode)
            || (vfs_mode_is_symlink(response->mode)
                && (response->mode & ~(MICROS_RAMFS_MODE_TYPE_MASK | MICROS_RAMFS_MODE_PERMISSIONS)) == 0
                && response->file_size != 0 && response->file_size <= MICROS_VFS_SYMLINK_MAX))
        && response->file_size <= size_limit
        && (
            !(vfs_mode_is_directory(response->mode) || vfs_mode_is_fifo(response->mode)
                || vfs_mode_is_socket(response->mode))
            || response->file_size == 0
        )
    );
}

static bool map_lookup_result(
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
    case MICROS_RAMFS_RESULT_MALFORMED:
        *result = MICROS_VFS_RESULT_MALFORMED;
        return true;
    case MICROS_RAMFS_RESULT_NOT_FOUND:
        *result = MICROS_VFS_RESULT_NOT_FOUND;
        return true;
    case MICROS_RAMFS_RESULT_NOT_DIRECTORY:
        *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
        return true;
    case MICROS_RAMFS_RESULT_NO_SPACE:
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return true;
    case MICROS_RAMFS_RESULT_RANGE:
        *result = MICROS_VFS_RESULT_RANGE;
        return true;
    case MICROS_RAMFS_RESULT_SYMLINK:
    case MICROS_RAMFS_RESULT_BAD_TYPE:
    case MICROS_RAMFS_RESULT_BAD_VERSION:
    case MICROS_RAMFS_RESULT_CALLER:
    case MICROS_RAMFS_RESULT_STATE:
    case MICROS_RAMFS_RESULT_NODE:
    case MICROS_RAMFS_RESULT_GRANT:
    case MICROS_RAMFS_RESULT_NOT_EMPTY:
    case MICROS_RAMFS_RESULT_REFERENCE:
    case MICROS_RAMFS_RESULT_EXISTS:
    case MICROS_RAMFS_RESULT_IS_DIRECTORY:
    case MICROS_RAMFS_RESULT_OK:
        return false;
    }
    return false;
}

static bool map_create_result(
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
    case MICROS_RAMFS_RESULT_EXISTS:
        *result = MICROS_VFS_RESULT_EXISTS;
        return true;
    case MICROS_RAMFS_RESULT_NO_SPACE:
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return true;
    case MICROS_RAMFS_RESULT_NOT_FOUND:
        *result = MICROS_VFS_RESULT_NOT_FOUND;
        return true;
    case MICROS_RAMFS_RESULT_RANGE:
        *result = MICROS_VFS_RESULT_RANGE;
        return true;
    case MICROS_RAMFS_RESULT_SYMLINK:
    case MICROS_RAMFS_RESULT_BAD_TYPE:
    case MICROS_RAMFS_RESULT_BAD_VERSION:
    case MICROS_RAMFS_RESULT_MALFORMED:
    case MICROS_RAMFS_RESULT_CALLER:
    case MICROS_RAMFS_RESULT_STATE:
    case MICROS_RAMFS_RESULT_NODE:
    case MICROS_RAMFS_RESULT_NOT_DIRECTORY:
    case MICROS_RAMFS_RESULT_IS_DIRECTORY:
    case MICROS_RAMFS_RESULT_GRANT:
    case MICROS_RAMFS_RESULT_NOT_EMPTY:
    case MICROS_RAMFS_RESULT_REFERENCE:
    case MICROS_RAMFS_RESULT_OK:
        return false;
    }
    return false;
}

static bool open_is_exclusive_create(uint32_t flags)
{
    const uint32_t exclusive_create = MICROS_VFS_OPEN_EXCLUSIVE | MICROS_VFS_OPEN_CREATE;

    return (flags & exclusive_create) == exclusive_create;
}

static enum micros_vfs_core_error readlink_backend(
    struct micros_vfs_state *state,
    uint64_t node,
    uint8_t *buffer,
    uint32_t capacity,
    bool use_backend_page,
    const struct micros_vfs_io *io,
    uint32_t *copied_out,
    enum micros_vfs_result *result
)
{
    struct micros_vfs_ramfs_request ramfs_request = {
        .operation = MICROS_VFS_RAMFS_READLINK,
        .node = node,
        .count = capacity,
    };
    struct micros_vfs_ramfs_response response = {0};
    micros_grant_t grant = MICROS_GRANT_NONE;
    bool called;

    if (vfs_node_is_tmpfs(node)) {
        ramfs_request.direct_buf = buffer;
        grant = MICROS_GRANT_NONE;
    } else if (use_backend_page) {
        if (state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_core_error error = vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, buffer, capacity,
            MICROS_GRANT_PERMISSION_WRITE, &grant, result
        );
        if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            return error;
        }
    } else {
        enum micros_vfs_backend_grant_result gr;

        if (io == NULL || io->backend_grant_create == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        gr = io->backend_grant_create(
            io->context, state->ramfs_endpoint, buffer, capacity,
            MICROS_GRANT_PERMISSION_WRITE, &grant
        );
        if (gr == MICROS_VFS_BACKEND_GRANT_CAPACITY) {
            *result = MICROS_VFS_RESULT_NO_SPACE;
            return MICROS_VFS_CORE_OK;
        }
        if (gr != MICROS_VFS_BACKEND_GRANT_OK || grant == 0 || grant == MICROS_GRANT_NONE) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    ramfs_request.grant = grant;
    called = vfs_backend_call(state, io, &ramfs_request, &response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        if (use_backend_page && !vfs_node_is_tmpfs(node)) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        }
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (use_backend_page && !vfs_node_is_tmpfs(node)) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    }
    if (response.result == MICROS_RAMFS_RESULT_OK) {
        if (response.count == 0 || response.count > capacity || response.count > MICROS_VFS_SYMLINK_MAX) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *copied_out = response.count;
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (response.failure != MICROS_VFS_RESULT_OK) {
        *result = response.failure;
        return MICROS_VFS_CORE_OK;
    }
    if (response.result == MICROS_RAMFS_RESULT_MALFORMED) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (response.result == MICROS_RAMFS_RESULT_NO_SPACE) {
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

static void splice_path_bytes(
    uint8_t *work_path, size_t prefix_len, size_t tail_start, size_t tail_len,
    const uint8_t *insert, size_t insert_len
)
{
    size_t dst_tail = prefix_len + insert_len;

    if (dst_tail > tail_start) {
        for (size_t i = tail_len; i > 0; --i) {
            work_path[dst_tail + i - 1] = work_path[tail_start + i - 1];
        }
    } else if (dst_tail < tail_start) {
        for (size_t i = 0; i < tail_len; ++i) {
            work_path[dst_tail + i] = work_path[tail_start + i];
        }
    }
    vfs_copy_bytes(&work_path[prefix_len], insert, insert_len);
    work_path[dst_tail + tail_len] = 0;
}

static enum micros_vfs_core_error ramfs_lookup_raw(
    struct micros_vfs_state *state,
    uint64_t start_node,
    uint64_t root_node,
    uint8_t *path,
    uint32_t path_length,
    bool lookup_final_symlink,
    bool use_backend_page,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    bool *hit_symlink
)
{
    struct micros_vfs_ramfs_request ramfs_request = {
        .operation = MICROS_VFS_RAMFS_LOOKUP,
        .start = start_node,
        .root = root_node,
        .length = path_length,
    };
    micros_grant_t grant = MICROS_GRANT_NONE;
    bool called;

    if (hit_symlink != NULL) {
        *hit_symlink = false;
    }
    if (use_backend_page) {
        if (state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    }
    if (state->mfs_root || vfs_node_is_tmpfs(start_node)) {
        ramfs_request.path = path;
        ramfs_request.lookup_final_symlink = lookup_final_symlink;
    } else if (use_backend_page) {
        enum micros_vfs_core_error error = vfs_create_backend_grant(
            state,
            io,
            state->ramfs_endpoint,
            path,
            path_length,
            MICROS_GRANT_PERMISSION_READ,
            &grant,
            result
        );
        if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            return error;
        }
        ramfs_request.grant = grant;
    } else {
        enum micros_vfs_backend_grant_result grant_result;

        if (io == NULL || io->backend_grant_create == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        grant_result = io->backend_grant_create(
            io->context,
            state->ramfs_endpoint,
            path,
            path_length,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        );
        if (grant_result == MICROS_VFS_BACKEND_GRANT_CAPACITY) {
            *result = MICROS_VFS_RESULT_NO_SPACE;
            return MICROS_VFS_CORE_OK;
        }
        if (
            grant_result != MICROS_VFS_BACKEND_GRANT_OK
            || grant == 0
            || grant == MICROS_GRANT_NONE
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        ramfs_request.grant = grant;
    }
    vfs_zero_bytes(response, sizeof(*response));
    called = vfs_backend_call(state, io, &ramfs_request, response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        if (use_backend_page) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        }
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (use_backend_page) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    }
    if (response->result == MICROS_RAMFS_RESULT_SYMLINK) {
        if (hit_symlink != NULL) {
            *hit_symlink = true;
            *result = MICROS_VFS_RESULT_OK;
            return MICROS_VFS_CORE_OK;
        }
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result == MICROS_RAMFS_RESULT_OK) {
        if (
            !vfs_namespace_response_node_is_valid(state, response)
            || response->count != 0
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (!map_lookup_result(response, result)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_lookup_child(
    struct micros_vfs_state *state,
    uint64_t parent_node,
    uint64_t root_node,
    const uint8_t *name,
    size_t name_length,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
)
{
    enum micros_vfs_core_error error;

    if (
        name == NULL || name_length == 0 || name_length > MICROS_VFS_NAME_MAX
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_copy_bytes(state->backend_page, name, name_length);
    state->backend_page[name_length] = 0;
    error = ramfs_lookup_raw(
        state, parent_node, root_node, state->backend_page,
        (uint32_t)(name_length + 1), true, true, io, response, result, NULL
    );
    vfs_zero_bytes(state->backend_page, name_length + 1);
    return error;
}

struct vfs_lookup_parent {
    bool valid;
    uint32_t mode;
    uint32_t uid;
};

static bool dir_is_sticky_world_writable(uint32_t mode)
{
    return (mode & (MICROS_VFS_MODE_ISVTX | UINT32_C(0002)))
        == (MICROS_VFS_MODE_ISVTX | UINT32_C(0002));
}

enum micros_vfs_core_error vfs_namespace_check_unveil_node(
    struct micros_vfs_state *state,
    size_t process_slot,
    uint8_t mount_id,
    uint64_t node,
    bool is_dir,
    bool has_parent,
    uint8_t parent_mount_id,
    uint64_t parent_node,
    const char *final_name,
    size_t final_len,
    uint8_t required_perms,
    bool use_backend_page,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result_out
)
{
    const struct micros_vfs_process_record *proc;
    const struct micros_vfs_vnode *root;
    bool need_unveil;
    bool need_tmp;

    *result_out = MICROS_VFS_RESULT_OK;
    if ((state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL) != 0U) {
        return MICROS_VFS_CORE_OK;
    }
    need_unveil = vfs_sandbox_unveil_is_active(state, process_slot);
    need_tmp = (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_REQUIRE_TMPPATH) != 0U;
    if (!need_unveil && !need_tmp) {
        return MICROS_VFS_CORE_OK;
    }

    proc = &state->processes[process_slot];
    root = &state->vnodes[proc->root_vnode - 1U];

    if (need_tmp && state->tmp_dir_node_cached == 0U) {
        uint8_t tmp_name[5] = {'/', 't', 'm', 'p', 0};
        struct micros_vfs_ramfs_response tresp = {0};
        enum micros_vfs_result tres = MICROS_VFS_RESULT_OK;
        uint64_t root0 = state->vnodes[0].node;
        enum micros_vfs_core_error err = ramfs_lookup_raw(
            state, root0, root0, tmp_name, 5U, false, use_backend_page, io, &tresp, &tres, NULL
        );
        if (err != MICROS_VFS_CORE_OK) {
            return err;
        }
        if (tres == MICROS_VFS_RESULT_OK) {
            if (vfs_mode_is_directory(tresp.mode)) {
                state->tmp_dir_node_cached = tresp.node;
            }
            if (vfs_putnode(state, io, tresp.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
    }

    bool unveil_matched = false;
    uint8_t unveil_perms = 0U;
    bool under_tmp = false;

    if (need_unveil && !is_dir && has_parent && final_name != NULL && final_len > 0U) {
        if (vfs_sandbox_lookup_parent_name_entry(
                state, process_slot, parent_mount_id, parent_node, final_name, final_len, &unveil_perms
            )) {
            unveil_matched = true;
        }
    }

    if ((need_unveil && !unveil_matched) || need_tmp) {
        uint8_t cur_m = is_dir ? mount_id : (has_parent ? parent_mount_id : mount_id);
        uint64_t cur_n = is_dir ? node : (has_parent ? parent_node : node);
        bool walk_held = false;

        for (unsigned int hops = 0U; hops < 32U; ++hops) {
            if (need_tmp && cur_m == 0U && state->tmp_dir_node_cached != 0U
                && cur_n == state->tmp_dir_node_cached) {
                under_tmp = true;
            }
            if (need_unveil && !unveil_matched
                && vfs_sandbox_lookup_dir_entry(state, process_slot, cur_m, cur_n, &unveil_perms)) {
                unveil_matched = true;
            }
            if ((!need_unveil || unveil_matched) && (!need_tmp || under_tmp)) {
                break;
            }
            if (cur_m == proc->root_mount_id && cur_n == root->node) {
                break;
            }
            while (cur_m != 0U && cur_n == state->mounts[cur_m].root_node) {
                const struct micros_vfs_mount *m = &state->mounts[cur_m];
                const struct micros_vfs_vnode *mp_vn = &state->vnodes[m->mountpoint_vnode - 1U];

                if (walk_held) {
                    if (vfs_putnode(state, io, cur_n, 1) != MICROS_VFS_CORE_OK) {
                        return MICROS_VFS_CORE_ERROR_INVARIANT;
                    }
                    walk_held = false;
                }
                cur_n = mp_vn->node;
                cur_m = m->parent_mount_id;
                if (need_tmp && cur_m == 0U && state->tmp_dir_node_cached != 0U
                    && cur_n == state->tmp_dir_node_cached) {
                    under_tmp = true;
                }
                if (need_unveil && !unveil_matched
                    && vfs_sandbox_lookup_dir_entry(state, process_slot, cur_m, cur_n, &unveil_perms)) {
                    unveil_matched = true;
                }
                if (cur_m == proc->root_mount_id && cur_n == root->node) {
                    break;
                }
            }
            if (cur_m == proc->root_mount_id && cur_n == root->node) {
                break;
            }
            uint8_t dotdot[3] = {'.', '.', 0};
            struct micros_vfs_ramfs_response up_resp = {0};
            enum micros_vfs_result up_res = MICROS_VFS_RESULT_OK;
            uint64_t lookup_root = (cur_m == proc->root_mount_id)
                ? root->node : state->mounts[cur_m].root_node;
            enum micros_vfs_core_error err = ramfs_lookup_raw(
                state, cur_n, lookup_root, dotdot, 3U, true, use_backend_page, io,
                &up_resp, &up_res, NULL
            );
            if (err != MICROS_VFS_CORE_OK) {
                if (walk_held) {
                    (void)vfs_putnode(state, io, cur_n, 1);
                }
                return err;
            }
            if (up_res != MICROS_VFS_RESULT_OK) {
                break;
            }
            uint64_t prev_n = cur_n;
            uint64_t next_n = up_resp.node;
            if (walk_held) {
                if (vfs_putnode(state, io, prev_n, 1) != MICROS_VFS_CORE_OK) {
                    (void)vfs_putnode(state, io, next_n, 1);
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
            }
            cur_n = next_n;
            walk_held = true;
            if (next_n == prev_n) {
                break;
            }
        }
        if (walk_held && vfs_putnode(state, io, cur_n, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }

    if (need_tmp && !under_tmp) {
        *result_out = vfs_sandbox_trigger_pledge_violation(state, process_slot, io);
        return MICROS_VFS_CORE_OK;
    }
    if (need_unveil) {
        if (!unveil_matched) {
            *result_out = MICROS_VFS_RESULT_NOT_FOUND;
            return MICROS_VFS_CORE_OK;
        }
        if ((unveil_perms & required_perms) != required_perms) {
            *result_out = MICROS_VFS_RESULT_ACCESS;
            return MICROS_VFS_CORE_OK;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static bool path_is_virtual_selected(
    const struct micros_vfs_state *state,
    size_t pslot,
    bool has_dirfd,
    uint32_t dirfd,
    const uint8_t *path,
    uint32_t path_length
)
{
    struct micros_vfs_request vreq = {
        .flags = has_dirfd ? MICROS_VFS_PATH_AT_DIRFD : 0U,
        .dirfd = dirfd,
    };

    return vfs_virtual_path_is_selected(state, pslot, &vreq, path, path_length);
}

static enum micros_vfs_core_error lookup_path_walk(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool has_dirfd,
    uint32_t dirfd,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint32_t *resolved_path_length,
    bool *used_dirfd_search_out,
    struct vfs_lookup_parent *parent_out,
    uint8_t *mount_id_out,
    bool *crossed_symlink_out,
    struct vfs_unveil_lookup_target *unveil_target_out
)
{
    const struct micros_vfs_vnode *root;
    const struct micros_vfs_vnode *start;
    uint32_t uid = use_real_ids ? process->ruid : process->euid;
    bool use_backend_page = (scratch == NULL);
    uint8_t *comp_buf = state->path_walk_comp_buf;
    uint8_t *work_path;
    uint64_t cur_node;
    uint32_t cur_mode;
    uint32_t cur_uid;
    uint32_t cur_gid;
    uint8_t cur_mount_id = 0U;
    struct micros_vfs_ramfs_response cur_resp = {0};
    bool held = false;
    bool allow_dirfd_search = false;
    bool trailing_slash = false;
    uint32_t symlink_depth = 0;
    bool has_last_parent = false;
    bool held_last_parent = false;
    uint8_t last_parent_mid = 0U;
    uint64_t last_parent_node = 0U;
    char last_comp[MICROS_VFS_UNVEIL_NAME_CAP] = {0};
    size_t last_comp_len = 0U;
    size_t end;
    size_t pos = 0;
    enum micros_vfs_core_error error;

    size_t pslot = (size_t)(process - state->processes);

    if (mount_id_out != NULL) {
        *mount_id_out = 0U;
    }
    if (crossed_symlink_out != NULL) {
        *crossed_symlink_out = false;
    }
    if (resolved_path_length != NULL) {
        *resolved_path_length = path_length;
    }
    if (used_dirfd_search_out != NULL) {
        *used_dirfd_search_out = false;
    }
    if (parent_out != NULL) {
        *parent_out = (struct vfs_lookup_parent){0};
    }
    if (unveil_target_out != NULL) {
        vfs_zero_bytes(unveil_target_out, sizeof(*unveil_target_out));
    }
    if (path == NULL || path_length < 2 || path_length > MICROS_VFS_PATH_MAX) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_console_path_selected_for(state, pslot, path, path_length)
        || vfs_pty_path_selected_for(state, pslot, path, path_length)
        || vfs_ctty_path_selected_for(state, pslot, path, path_length)
        || path_is_virtual_selected(state, pslot, has_dirfd, dirfd, path, path_length)) {
        if ((state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL) == 0U
            && (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_REQUIRE_TMPPATH) != 0U) {
            *result = vfs_sandbox_trigger_pledge_violation(state, pslot, io);
            return MICROS_VFS_CORE_OK;
        }
        /* Backend-only resolution must never return an inode hidden by the device. */
        *result = MICROS_VFS_RESULT_ACCESS;
        return MICROS_VFS_CORE_OK;
    }
    if (use_backend_page && state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    root = &state->vnodes[process->root_vnode - 1];
    if (path[0] == '/') {
        start = root;
        cur_mount_id = process->root_mount_id;
    } else if (has_dirfd) {
        if (dirfd >= MICROS_VFS_DESCRIPTOR_CAPACITY) {
            *result = MICROS_VFS_RESULT_DESCRIPTOR;
            return MICROS_VFS_CORE_OK;
        }
        uint16_t file_ref = process->descriptors[dirfd];
        if (file_ref == 0) {
            *result = MICROS_VFS_RESULT_DESCRIPTOR;
            return MICROS_VFS_CORE_OK;
        }
        const struct micros_vfs_open_file *dir_file = &state->open_files[file_ref - 1];
        if (dir_file->kind != MICROS_VFS_OBJECT_RAMFS || dir_file->vnode == 0) {
            *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_CORE_OK;
        }
        start = &state->vnodes[dir_file->vnode - 1];
        if (!vfs_mode_is_directory(start->mode)) {
            *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_CORE_OK;
        }
        allow_dirfd_search = (dir_file->access & MICROS_VFS_ACCESS_EXEC) != 0;
        cur_mount_id = (uint8_t)dir_file->mount_id;
    } else {
        start = &state->vnodes[process->working_directory_vnode - 1];
        cur_mount_id = process->cwd_mount_id;
    }
    if (path[0] != '/' && vfs_process_is_chrooted(state, pslot)
        && cur_mount_id != process->root_mount_id) {
        uint8_t child_m = cur_mount_id;
        bool reached_root_mount = false;

        for (uint8_t hops = 0U; hops < MICROS_VFS_MOUNT_CAPACITY; ++hops) {
            if (child_m == 0U || child_m >= MICROS_VFS_MOUNT_CAPACITY
                || state->mounts[child_m].kind == MICROS_VFS_MOUNT_KIND_FREE) {
                break;
            }
            if (state->mounts[child_m].parent_mount_id == process->root_mount_id) {
                reached_root_mount = true;
                break;
            }
            child_m = state->mounts[child_m].parent_mount_id;
        }
        if (!reached_root_mount) {
            *result = MICROS_VFS_RESULT_RANGE;
            return MICROS_VFS_CORE_OK;
        }
        uint64_t mp_on_root = state->mounts[child_m].mountpoint_node;

        if (mp_on_root != root->node) {
            struct micros_vfs_ramfs_response chk = {0};
            uint8_t dot[2] = {'.', 0};

            error = ramfs_lookup_raw(
                state, mp_on_root, root->node, dot, 2U, true, use_backend_page,
                io, &chk, result, NULL
            );
            if (error != MICROS_VFS_CORE_OK) {
                return error;
            }
            if (*result != MICROS_VFS_RESULT_OK) {
                return MICROS_VFS_CORE_OK;
            }
            if (vfs_putnode(state, io, chk.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    bool sandbox_needs_walk =
        (state->active_sandbox_flags & (MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL | MICROS_VFS_ACTIVE_SB_SKIP_FOR_PARENT)) == 0U
        && (vfs_sandbox_unveil_is_active(state, pslot)
            || (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_REQUIRE_TMPPATH) != 0U);
    if (!sandbox_needs_walk && unveil_target_out == NULL && uid == MICROS_CRED_UID_ROOT && parent_out == NULL && cur_mount_id == 0U
        && (state->dynamic_mount_count == 0U
            || (root->mount_root && start == root
                && !vfs_mount_path_may_cross_dynamic(state, path, path_length)))) {
        bool hit_symlink = false;

        error = ramfs_lookup_raw(
            state, start->node, root->node, (uint8_t *)path, path_length,
            lookup_final_symlink, use_backend_page, io, response, result, &hit_symlink
        );
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        if (!hit_symlink) {
            if (*result != MICROS_VFS_RESULT_OK) {
                return MICROS_VFS_CORE_OK;
            }
            if (!vfs_mode_is_symlink(response->mode)
                || (lookup_final_symlink && path[path_length - 2] != '/')) {
                if (mount_id_out != NULL) {
                    *mount_id_out = 0U;
                }
                return MICROS_VFS_CORE_OK;
            }
            if (vfs_putnode(state, io, response->node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_zero_bytes(response, sizeof(*response));
        }
    }
    end = path_length - 1;
    if (path[end] != 0) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    for (size_t i = 0; i < end; ++i) {
        if (path[i] == 0) {
            *result = MICROS_VFS_RESULT_MALFORMED;
            return MICROS_VFS_CORE_OK;
        }
    }
    work_path = use_backend_page ? state->backend_page : scratch;
    vfs_copy_bytes(work_path, path, end + 1);
    cur_node = start->node;
    cur_mode = start->mode;
    cur_uid = start->uid;
    cur_gid = start->gid;
    trailing_slash = (end > 0 && work_path[end - 1] == '/');
    while (pos < end) {
        size_t comp_start;
        size_t comp_len;
        size_t peek;
        bool is_last;
        struct micros_vfs_ramfs_response step_resp = {0};

        while (pos < end && work_path[pos] == '/') {
            ++pos;
        }
        if (pos == end) {
            break;
        }
        comp_start = pos;
        while (pos < end && work_path[pos] != '/') {
            ++pos;
        }
        comp_len = pos - comp_start;
        if (comp_len > MICROS_VFS_NAME_MAX) {
            *result = MICROS_VFS_RESULT_RANGE;
            goto walk_fail;
        }
        trailing_slash = (pos < end && work_path[pos] == '/');
        peek = pos;
        while (peek < end && work_path[peek] == '/') {
            ++peek;
        }
        is_last = (peek == end);
        if (!vfs_mode_is_directory(cur_mode)) {
            *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
            goto walk_fail;
        }
        if (!allow_dirfd_search
            && !vfs_cred_check_permission(process, cur_mode, cur_uid, cur_gid, MICROS_VFS_X_OK, use_real_ids)) {
            *result = MICROS_VFS_RESULT_ACCESS;
            goto walk_fail;
        }
        if (comp_len == 2U && work_path[comp_start] == '.' && work_path[comp_start + 1U] == '.') {
            if (cur_node == root->node && cur_mount_id == process->root_mount_id) {
                if (is_last && parent_out != NULL) {
                    parent_out->valid = true;
                    parent_out->mode = cur_mode;
                    parent_out->uid = cur_uid;
                }
                continue;
            }
            while (cur_mount_id != 0U && cur_node == state->mounts[cur_mount_id].root_node) {
                const struct micros_vfs_mount *m = &state->mounts[cur_mount_id];
                const struct micros_vfs_vnode *mp_vn = &state->vnodes[m->mountpoint_vnode - 1U];

                if (held && vfs_putnode(state, io, cur_node, 1) != MICROS_VFS_CORE_OK) {
                    error = MICROS_VFS_CORE_ERROR_INVARIANT;
                    goto walk_cleanup_scratch;
                }
                held = false;
                cur_node = mp_vn->node;
                cur_mode = mp_vn->mode;
                cur_uid = mp_vn->uid;
                cur_gid = mp_vn->gid;
                cur_mount_id = m->parent_mount_id;
                allow_dirfd_search = false;
                if (cur_node == root->node && cur_mount_id == process->root_mount_id) {
                    break;
                }
            }
            if (cur_node == root->node && cur_mount_id == process->root_mount_id) {
                if (is_last && parent_out != NULL) {
                    parent_out->valid = true;
                    parent_out->mode = cur_mode;
                    parent_out->uid = cur_uid;
                }
                continue;
            }
        }
        uint64_t lookup_root = (cur_mount_id == process->root_mount_id)
            ? root->node : state->mounts[cur_mount_id].root_node;

        vfs_copy_bytes(comp_buf, &work_path[comp_start], comp_len);
        comp_buf[comp_len] = 0;
        error = ramfs_lookup_raw(
            state, cur_node, lookup_root, comp_buf, (uint32_t)(comp_len + 1),
            true, use_backend_page, io, &step_resp, result, NULL
        );
        vfs_zero_bytes(comp_buf, comp_len + 1);
        if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
            goto walk_fail_error;
        }
        if (vfs_mode_is_symlink(step_resp.mode)) {
            if (is_last && !trailing_slash && lookup_final_symlink) {
                has_last_parent = true;
                last_parent_mid = cur_mount_id;
                last_parent_node = cur_node;
                if (comp_len < MICROS_VFS_UNVEIL_NAME_CAP) {
                    last_comp_len = comp_len;
                    vfs_copy_bytes(last_comp, &work_path[comp_start], comp_len);
                    last_comp[comp_len] = '\0';
                } else {
                    last_comp_len = 0U;
                    last_comp[0] = '\0';
                }
                if (parent_out != NULL) {
                    parent_out->valid = true;
                    parent_out->mode = cur_mode;
                    parent_out->uid = cur_uid;
                }
                if (held) {
                    if (sandbox_needs_walk) {
                        held_last_parent = true;
                    } else if (vfs_putnode(state, io, cur_node, 1) != MICROS_VFS_CORE_OK) {
                        (void)vfs_putnode(state, io, step_resp.node, 1);
                        error = MICROS_VFS_CORE_ERROR_INVARIANT;
                        goto walk_cleanup_scratch;
                    }
                }
                cur_resp = step_resp;
                cur_node = step_resp.node;
                cur_mode = step_resp.mode;
                cur_uid = (uint32_t)step_resp.position;
                cur_gid = (uint32_t)(step_resp.position >> 32);
                held = true;
                break;
            }
            /* fs.protected_symlinks: deny following untrusted symlinks in sticky world-writable dirs. */
            if (dir_is_sticky_world_writable(cur_mode)) {
                uint32_t link_uid = (uint32_t)step_resp.position;

                if (link_uid != uid && link_uid != cur_uid) {
                    if (vfs_putnode(state, io, step_resp.node, 1) != MICROS_VFS_CORE_OK) {
                        error = MICROS_VFS_CORE_ERROR_INVARIANT;
                        goto walk_cleanup_scratch;
                    }
                    *result = MICROS_VFS_RESULT_ACCESS;
                    goto walk_fail;
                }
            }
            if (++symlink_depth > MICROS_VFS_SYMLOOP_MAX) {
                if (vfs_putnode(state, io, step_resp.node, 1) != MICROS_VFS_CORE_OK) {
                    error = MICROS_VFS_CORE_ERROR_INVARIANT;
                    goto walk_cleanup_scratch;
                }
                *result = MICROS_VFS_RESULT_LOOP;
                goto walk_fail;
            }
            uint32_t target_len = 0;

            error = readlink_backend(
                state, step_resp.node, comp_buf, MICROS_VFS_SYMLINK_MAX,
                use_backend_page, io, &target_len, result
            );
            if (vfs_putnode(state, io, step_resp.node, 1) != MICROS_VFS_CORE_OK) {
                vfs_zero_bytes(comp_buf, MICROS_VFS_SYMLINK_MAX);
                error = MICROS_VFS_CORE_ERROR_INVARIANT;
                goto walk_cleanup_scratch;
            }
            if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
                vfs_zero_bytes(comp_buf, MICROS_VFS_SYMLINK_MAX);
                goto walk_fail_error;
            }
            size_t tail_len = end - pos;

            if (comp_buf[0] == '/') {
                if (held && vfs_putnode(state, io, cur_node, 1) != MICROS_VFS_CORE_OK) {
                    vfs_zero_bytes(comp_buf, target_len);
                    error = MICROS_VFS_CORE_ERROR_INVARIANT;
                    goto walk_cleanup_scratch;
                }
                held = false;
                allow_dirfd_search = false;
                cur_node = root->node;
                cur_mode = root->mode;
                cur_uid = root->uid;
                cur_gid = root->gid;
                cur_mount_id = process->root_mount_id;
                if (target_len + tail_len >= MICROS_VFS_PATH_MAX) {
                    vfs_zero_bytes(comp_buf, target_len);
                    *result = MICROS_VFS_RESULT_RANGE;
                    goto walk_fail;
                }
                splice_path_bytes(work_path, 0, pos, tail_len, comp_buf, target_len);
                end = target_len + tail_len;
                pos = 0;
            } else {
                if (comp_start + target_len + tail_len >= MICROS_VFS_PATH_MAX) {
                    vfs_zero_bytes(comp_buf, target_len);
                    *result = MICROS_VFS_RESULT_RANGE;
                    goto walk_fail;
                }
                splice_path_bytes(work_path, comp_start, pos, tail_len, comp_buf, target_len);
                end = comp_start + target_len + tail_len;
                pos = comp_start;
            }
            vfs_zero_bytes(comp_buf, target_len);
            trailing_slash = (end > 0 && work_path[end - 1] == '/');
            if (vfs_console_path_selected_for(state, pslot, work_path, (uint32_t)(end + 1))
                || vfs_pty_path_selected_for(state, pslot, work_path, (uint32_t)(end + 1))
                || vfs_ctty_path_selected_for(state, pslot, work_path, (uint32_t)(end + 1))
                || path_is_virtual_selected(
                    state, pslot, has_dirfd, dirfd, work_path, (uint32_t)(end + 1)
                )) {
                *result = MICROS_VFS_RESULT_ACCESS;
                goto walk_fail;
            }
            continue;
        }
        if (is_last) {
            has_last_parent = true;
            last_parent_mid = cur_mount_id;
            last_parent_node = cur_node;
            if (comp_len < MICROS_VFS_UNVEIL_NAME_CAP) {
                last_comp_len = comp_len;
                vfs_copy_bytes(last_comp, &work_path[comp_start], comp_len);
                last_comp[comp_len] = '\0';
            } else {
                last_comp_len = 0U;
                last_comp[0] = '\0';
            }
        }
        if (is_last && parent_out != NULL) {
            parent_out->valid = true;
            parent_out->mode = cur_mode;
            parent_out->uid = cur_uid;
        }
        {
            uint8_t child_mid = 0U;

            if (vfs_mode_is_directory(step_resp.mode)
                && vfs_mount_find_by_mountpoint(
                    state, state->container[pslot].mnt_ns, cur_mount_id, step_resp.node, &child_mid
                )) {
                struct micros_vfs_ramfs_response crossed = {0};
                uint8_t dot[2] = {'.', 0};

                if (vfs_putnode(state, io, step_resp.node, 1) != MICROS_VFS_CORE_OK) {
                    error = MICROS_VFS_CORE_ERROR_INVARIANT;
                    goto walk_cleanup_scratch;
                }
                error = ramfs_lookup_raw(
                    state, state->mounts[child_mid].root_node, state->mounts[child_mid].root_node,
                    dot, 2U, true, use_backend_page, io, &crossed, result, NULL
                );
                if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
                    goto walk_fail_error;
                }
                step_resp = crossed;
                cur_mount_id = child_mid;
            }
        }
        if (held) {
            if (is_last && sandbox_needs_walk && !vfs_mode_is_directory(step_resp.mode)) {
                held_last_parent = true;
            } else if (vfs_putnode(state, io, cur_node, 1) != MICROS_VFS_CORE_OK) {
                (void)vfs_putnode(state, io, step_resp.node, 1);
                error = MICROS_VFS_CORE_ERROR_INVARIANT;
                goto walk_cleanup_scratch;
            }
        }
        cur_resp = step_resp;
        cur_node = step_resp.node;
        cur_mode = step_resp.mode;
        cur_uid = (uint32_t)step_resp.position;
        cur_gid = (uint32_t)(step_resp.position >> 32);
        held = true;
        if (cur_node != start->node) {
            allow_dirfd_search = false;
        }
    }
    if (!held) {
        uint64_t dot_root = (cur_mount_id == process->root_mount_id)
            ? root->node : state->mounts[cur_mount_id].root_node;

        comp_buf[0] = '.';
        comp_buf[1] = 0;
        error = ramfs_lookup_raw(
            state, cur_node, dot_root, comp_buf, 2, false, use_backend_page, io, &cur_resp,
            result, NULL
        );
        vfs_zero_bytes(comp_buf, 2);
        if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
            goto walk_cleanup_scratch;
        }
    }
    if (trailing_slash) {
        if (!vfs_mode_is_directory(cur_resp.mode)) {
            if (vfs_putnode(state, io, cur_resp.node, 1) != MICROS_VFS_CORE_OK) {
                error = MICROS_VFS_CORE_ERROR_INVARIANT;
                goto walk_cleanup_scratch;
            }
            *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
            error = MICROS_VFS_CORE_OK;
            goto walk_cleanup_scratch;
        }
        if (
            !allow_dirfd_search
            && !vfs_cred_check_permission(
                process, cur_mode, cur_uid, cur_gid, MICROS_VFS_X_OK, use_real_ids
            )
        ) {
            if (vfs_putnode(state, io, cur_resp.node, 1) != MICROS_VFS_CORE_OK) {
                error = MICROS_VFS_CORE_ERROR_INVARIANT;
                goto walk_cleanup_scratch;
            }
            *result = MICROS_VFS_RESULT_ACCESS;
            error = MICROS_VFS_CORE_OK;
            goto walk_cleanup_scratch;
        }
    }
    vfs_zero_bytes(comp_buf, MICROS_VFS_SYMLINK_MAX);
    vfs_zero_bytes(work_path, MICROS_VFS_PATH_MAX);
    if ((state->active_sandbox_flags & (MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL | MICROS_VFS_ACTIVE_SB_SKIP_FOR_PARENT)) == 0U) {
        enum micros_vfs_result sb_res = MICROS_VFS_RESULT_OK;

        error = vfs_namespace_check_unveil_node(
            state, pslot, cur_mount_id, cur_resp.node, vfs_mode_is_directory(cur_resp.mode),
            has_last_parent, last_parent_mid, last_parent_node, last_comp, last_comp_len,
            state->active_unveil_req, use_backend_page, io, &sb_res
        );
        if (held_last_parent) {
            held_last_parent = false;
            if (vfs_putnode(state, io, last_parent_node, 1) != MICROS_VFS_CORE_OK) {
                (void)vfs_putnode(state, io, cur_resp.node, 1);
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (error != MICROS_VFS_CORE_OK) {
            (void)vfs_putnode(state, io, cur_resp.node, 1);
            return error;
        }
        if (sb_res != MICROS_VFS_RESULT_OK) {
            if (vfs_putnode(state, io, cur_resp.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            *result = sb_res;
            return MICROS_VFS_CORE_OK;
        }
    }
    if (held_last_parent && vfs_putnode(state, io, last_parent_node, 1) != MICROS_VFS_CORE_OK) {
        (void)vfs_putnode(state, io, cur_resp.node, 1);
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (used_dirfd_search_out != NULL) {
        *used_dirfd_search_out = allow_dirfd_search;
    }
    if (mount_id_out != NULL) {
        *mount_id_out = cur_mount_id;
    }
    if (crossed_symlink_out != NULL) {
        *crossed_symlink_out = (symlink_depth != 0U);
    }
    if (unveil_target_out != NULL && has_last_parent) {
        unveil_target_out->has_parent = true;
        unveil_target_out->parent_mount_id = last_parent_mid;
        unveil_target_out->parent_node = last_parent_node;
        unveil_target_out->leaf_len = last_comp_len;
        if (last_comp_len > 0U && last_comp_len < MICROS_VFS_UNVEIL_NAME_CAP) {
            vfs_copy_bytes(unveil_target_out->leaf, last_comp, last_comp_len);
            unveil_target_out->leaf[last_comp_len] = '\0';
        }
    }
    *response = cur_resp;
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;

walk_fail:
    error = MICROS_VFS_CORE_OK;
walk_fail_error:
    if (
        error == MICROS_VFS_CORE_OK
        && *result != MICROS_VFS_RESULT_OK
        && *result != MICROS_VFS_RESULT_MALFORMED
        && (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL) == 0U
        && (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_REQUIRE_TMPPATH) != 0U
    ) {
        enum micros_vfs_result sb_res = MICROS_VFS_RESULT_OK;
        enum micros_vfs_core_error sb_err = vfs_namespace_check_unveil_node(
            state, pslot, cur_mount_id, cur_node, true, false, 0U, 0U, NULL, 0U,
            0U, use_backend_page, io, &sb_res
        );

        if (sb_err != MICROS_VFS_CORE_OK) {
            error = sb_err;
        } else if (sb_res == MICROS_VFS_RESULT_SANDBOX || sb_res == MICROS_VFS_RESULT_PERM) {
            *result = sb_res;
        }
    }
    if (
        error == MICROS_VFS_CORE_OK
        && resolved_path_length != NULL
        && symlink_depth != 0
        && *result == MICROS_VFS_RESULT_NOT_FOUND
    ) {
        vfs_copy_bytes((uint8_t *)path, work_path, end + 1);
        *resolved_path_length = (uint32_t)(end + 1);
    }
    if (held && vfs_putnode(state, io, cur_node, 1) != MICROS_VFS_CORE_OK) {
        error = MICROS_VFS_CORE_ERROR_INVARIANT;
    }
walk_cleanup_scratch:
    if (held_last_parent && vfs_putnode(state, io, last_parent_node, 1) != MICROS_VFS_CORE_OK) {
        error = MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_zero_bytes(comp_buf, MICROS_VFS_SYMLINK_MAX);
    vfs_zero_bytes(work_path, MICROS_VFS_PATH_MAX);
    return error;
}

enum micros_vfs_core_error vfs_namespace_lookup_path_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool has_dirfd,
    uint32_t dirfd,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out
)
{
    return lookup_path_walk(
        state, process, path, path_length, has_dirfd, dirfd, use_real_ids, lookup_final_symlink,
        scratch, io, response, result, NULL, NULL, NULL, mount_id_out, NULL, NULL
    );
}

enum micros_vfs_core_error vfs_namespace_lookup_for_unveil(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out,
    struct vfs_unveil_lookup_target *target_out
)
{
    return lookup_path_walk(
        state, process, path, path_length, false, 0U, false, false,
        NULL, io, response, result, NULL, NULL, NULL, mount_id_out, NULL, target_out
    );
}

enum micros_vfs_core_error vfs_namespace_lookup_mount_target(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out,
    bool *crossed_symlink_out
)
{
    return lookup_path_walk(
        state, process, path, path_length, false, 0U, false, false,
        NULL, io, response, result, NULL, NULL, NULL, mount_id_out, crossed_symlink_out, NULL
    );
}

enum micros_vfs_core_error vfs_namespace_lookup_path_at(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool has_dirfd,
    uint32_t dirfd,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
)
{
    return lookup_path_walk(
        state, process, path, path_length, has_dirfd, dirfd, use_real_ids, lookup_final_symlink,
        scratch, io, response, result, NULL, NULL, NULL, NULL, NULL, NULL
    );
}

enum micros_vfs_core_error vfs_namespace_lookup_path_checked(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
)
{
    return lookup_path_walk(
        state, process, path, path_length, false, 0, use_real_ids, lookup_final_symlink,
        scratch, io, response, result, NULL, NULL, NULL, NULL, NULL, NULL
    );
}

static enum micros_vfs_core_error lookup_path_resolved(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    bool lookup_final_symlink,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint32_t *resolved_path_length,
    struct vfs_lookup_parent *parent_out,
    uint8_t *mount_id_out
)
{
    if (
        state->client_page_owner != MICROS_VFS_PAGE_SYNCHRONOUS
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return lookup_path_walk(
        state, process, state->client_page, request->path_length,
        (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0, request->dirfd,
        false, lookup_final_symlink, NULL, io, response, result, resolved_path_length, NULL,
        parent_out, mount_id_out, NULL, NULL
    );
}

static enum micros_vfs_core_error lookup_parent_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    bool *used_dirfd_search_out,
    uint8_t *mount_id_out
)
{
    if (
        state->client_page_owner != MICROS_VFS_PAGE_SYNCHRONOUS
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    uint8_t saved_sb = state->active_sandbox_flags;
    enum micros_vfs_core_error err;

    state->active_sandbox_flags |= MICROS_VFS_ACTIVE_SB_SKIP_FOR_PARENT;
    err = lookup_path_walk(
        state, process, state->client_page, request->path_length,
        (request->flags & MICROS_VFS_PATH_AT_DIRFD) != 0, request->dirfd,
        false, false, NULL, io, response, result, NULL, used_dirfd_search_out, NULL, mount_id_out,
        NULL, NULL
    );
    state->active_sandbox_flags = saved_sb;
    return err;
}

static enum micros_vfs_core_error lookup_path_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    bool lookup_final_symlink,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out
)
{
    return lookup_path_resolved(
        state, request, process, lookup_final_symlink, io, response, result, NULL, NULL,
        mount_id_out
    );
}

static enum micros_vfs_core_error lookup_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    bool lookup_final_symlink,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
)
{
    return lookup_path_resolved(
        state, request, process, lookup_final_symlink, io, response, result, NULL, NULL, NULL
    );
}

enum micros_vfs_core_error vfs_namespace_integrate_vnode(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_response *response,
    size_t reserved_vnode_slot,
    const struct micros_vfs_io *io,
    size_t *vnode_slot
)
{
    struct micros_vfs_vnode *vnode;

    if (vfs_find_vnode_by_node(state, response->node, vnode_slot)) {
        vnode = &state->vnodes[*vnode_slot];
        if (vfs_node_is_9p(state, vnode->node) || vfs_node_is_vfat(state, vnode->node)) {
            if (
                (vnode->mode & MICROS_RAMFS_MODE_TYPE_MASK)
                    != (response->mode & MICROS_RAMFS_MODE_TYPE_MASK)
                || vnode->local_reference_count == UINT32_MAX
                || vnode->backend_reference_count == UINT32_MAX
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vnode->mode = response->mode;
            vnode->uid = (uint32_t)response->position;
            vnode->gid = (uint32_t)(response->position >> 32);
            vnode->size = response->file_size;
        } else if (
            vnode->mode != response->mode
            || vnode->uid != (uint32_t)response->position
            || vnode->gid != (uint32_t)(response->position >> 32)
            || vnode->size != response->file_size
            || vnode->local_reference_count == UINT32_MAX
            || vnode->backend_reference_count == UINT32_MAX
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        /* MFS & tmpfs PUTNODE drop one reference per call. Keep only the vnode pin. */
        if (state->mfs_root || vfs_node_is_tmpfs(vnode->node)) {
            if (vfs_putnode(state, io, vnode->node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            ++vnode->local_reference_count;
            return MICROS_VFS_CORE_OK;
        }
        ++vnode->local_reference_count;
        ++vnode->backend_reference_count;
        return MICROS_VFS_CORE_OK;
    }
    if (
        reserved_vnode_slot >= MICROS_VFS_VNODE_CAPACITY
        || state->vnodes[reserved_vnode_slot].state
            != MICROS_VFS_VNODE_FREE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *vnode_slot = reserved_vnode_slot;
    state->vnodes[reserved_vnode_slot] =
        (struct micros_vfs_vnode){
            .state = MICROS_VFS_VNODE_ACTIVE,
            .node = response->node,
            .mode = response->mode,
            .uid = (uint32_t)response->position,
            .gid = (uint32_t)(response->position >> 32),
            .local_reference_count = 1,
            .backend_reference_count = 1,
            .size = response->file_size,
        };
    vfs_vnode_hash_insert(state, reserved_vnode_slot);
    return MICROS_VFS_CORE_OK;
}

enum extract_component_status {
    EXTRACT_COMPONENT_OK = 0,
    EXTRACT_COMPONENT_ROOT_ONLY,
    EXTRACT_COMPONENT_TRAILING_SLASH,
    EXTRACT_COMPONENT_TOO_LONG,
};

static enum extract_component_status extract_final_component(
    struct micros_vfs_state *state,
    size_t path_length,
    bool strip_trailing_separators,
    uint8_t *name,
    size_t *name_length,
    size_t *parent_length
)
{
    size_t end = path_length - 1;
    size_t start;

    if (strip_trailing_separators) {
        while (end != 0 && state->client_page[end - 1] == '/') {
            --end;
        }
    } else if (
        end != 0
        && state->client_page[end - 1] == '/'
    ) {
        while (end != 0 && state->client_page[end - 1] == '/') {
            --end;
        }
        return end == 0 ? EXTRACT_COMPONENT_ROOT_ONLY : EXTRACT_COMPONENT_TRAILING_SLASH;
    }
    if (end == 0) {
        return EXTRACT_COMPONENT_ROOT_ONLY;
    }
    start = end;
    while (
        start != 0
        && state->client_page[start - 1] != '/'
    ) {
        --start;
    }
    *name_length = end - start;
    if (*name_length == 0) {
        return EXTRACT_COMPONENT_ROOT_ONLY;
    }
    if (*name_length > MICROS_VFS_NAME_MAX) {
        return EXTRACT_COMPONENT_TOO_LONG;
    }
    vfs_copy_bytes(name, &state->client_page[start], *name_length);
    name[*name_length] = 0;
    if (start == 0) {
        state->client_page[0] = '.';
        state->client_page[1] = 0;
        *parent_length = 2;
    } else {
        state->client_page[start] = 0;
        *parent_length = start + 1;
    }
    return EXTRACT_COMPONENT_OK;
}

static bool create_name_is_valid(
    const uint8_t *name,
    size_t name_length
)
{
    if (
        (
            name_length == 1
            && name[0] == '.'
        )
        || (
            name_length == 2
            && name[0] == '.'
            && name[1] == '.'
        )
    ) {
        return false;
    }
    return true;
}

static enum micros_vfs_core_error call_create(
    struct micros_vfs_state *state,
    enum micros_vfs_ramfs_operation operation,
    uint64_t parent,
    const uint8_t *name,
    size_t name_length,
    uint32_t mode,
    uint32_t uid,
    uint32_t gid,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
)
{
    struct micros_vfs_ramfs_request request = {
        .operation = operation,
        .node = parent,
        .mode = mode,
        .uid = uid,
        .gid = gid,
        .length = (uint32_t)(name_length + 1),
    };
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_core_error error;
    bool called;

    if (
        state->client_page_owner
            != MICROS_VFS_PAGE_SYNCHRONOUS
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE
        || name_length == 0
        || name_length > MICROS_VFS_NAME_MAX
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_copy_bytes(state->client_page, name, name_length);
    state->client_page[name_length] = 0;
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (vfs_node_is_tmpfs(parent)) {
        request.path = state->client_page;
        grant = MICROS_GRANT_NONE;
    } else {
        error = vfs_create_backend_grant(
            state,
            io,
            state->ramfs_endpoint,
            state->client_page,
            request.length,
            MICROS_GRANT_PERMISSION_READ,
            &grant,
            result
        );
        if (
            error != MICROS_VFS_CORE_OK
            || *result != MICROS_VFS_RESULT_OK
        ) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            return error;
        }
        request.grant = grant;
    }
    called = vfs_backend_call(state, io, &request, response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    if (response->result == MICROS_RAMFS_RESULT_OK) {
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (!map_create_result(response, result)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error create_regular_file(
    struct micros_vfs_state *state,
    struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out
)
{
    struct micros_vfs_request parent_request = *request;
    struct micros_vfs_ramfs_response parent_response = {0};
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length;
    size_t parent_length;
    uint8_t parent_mid = 0U;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    enum extract_component_status extracted;

    extracted = extract_final_component(
        state,
        request->path_length,
        false,
        name,
        &name_length,
        &parent_length
    );
    if (extracted != EXTRACT_COMPONENT_OK) {
        *result = extracted == EXTRACT_COMPONENT_TOO_LONG
            ? MICROS_VFS_RESULT_RANGE
            : MICROS_VFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_CORE_OK;
    }
    bool parent_dirfd_search = false;
    parent_request.path_length = (uint32_t)parent_length;
    error = lookup_parent_path(
        state,
        &parent_request,
        process,
        io,
        &parent_response,
        result,
        &parent_dirfd_search,
        &parent_mid
    );
    if (
        error != MICROS_VFS_CORE_OK
        || *result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    if (!vfs_mode_is_directory(parent_response.mode)) {
        if (
            vfs_putnode(state, io, parent_response.node, 1)
                != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_CORE_OK;
    }
    {
        size_t pslot = (size_t)(process - state->processes);
        enum micros_vfs_result sb_res = MICROS_VFS_RESULT_OK;

        error = vfs_namespace_check_unveil_node(
            state, pslot, parent_mid, parent_response.node, false, true,
            parent_mid, parent_response.node, (const char *)name, name_length,
            state->active_unveil_req, true, io, &sb_res
        );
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
    if (!create_name_is_valid(name, name_length)) {
        if (
            vfs_putnode(state, io, parent_response.node, 1)
                != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    {
        uint32_t parent_uid = (uint32_t)parent_response.position;
        uint32_t parent_gid = (uint32_t)(parent_response.position >> 32);
        uint32_t created_mode;
        uint32_t created_uid;
        uint32_t created_gid;
        uint32_t parent_want = parent_dirfd_search
            ? MICROS_VFS_W_OK : (MICROS_VFS_W_OK | MICROS_VFS_X_OK);

        if (
            !vfs_cred_check_permission(
                process, parent_response.mode, parent_uid, parent_gid,
                parent_want, false
            )
        ) {
            if (vfs_putnode(state, io, parent_response.node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            *result = MICROS_VFS_RESULT_ACCESS;
            return MICROS_VFS_CORE_OK;
        }
        vfs_cred_apply_create_attrs(
            process, parent_response.mode, parent_gid, false, request->mode,
            &created_mode, &created_uid, &created_gid
        );
        error = call_create(
            state,
            MICROS_VFS_RAMFS_CREATE,
            parent_response.node,
            name,
            name_length,
            MICROS_RAMFS_MODE_REGULAR | created_mode,
            created_uid,
            created_gid,
            io,
            response,
            result
        );
        if (
            vfs_putnode(state, io, parent_response.node, 1)
                != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (mount_id_out != NULL) {
            *mount_id_out = parent_mid;
        }
        if (
            error != MICROS_VFS_CORE_OK
            || *result != MICROS_VFS_RESULT_OK
        ) {
            return error;
        }
        if (vfs_node_is_9p(state, response->node) || vfs_node_is_vfat(state, response->node)) {
            if (
                !vfs_namespace_response_node_is_valid(state, response)
                || (response->mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_RAMFS_MODE_REGULAR
                || response->file_size != 0
                || response->count != 0
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else if (
            !vfs_namespace_response_node_is_valid(state, response)
            || response->mode != (MICROS_RAMFS_MODE_REGULAR | created_mode)
            || response->file_size != 0
            || response->position
                != ((uint64_t)created_uid | ((uint64_t)created_gid << 32))
            || response->count != 0
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static bool open_request_is_malformed(
    const struct micros_vfs_request *request,
    uint32_t access
)
{
    return (
        request->descriptor != 0
        || request->count != 0
        || request->path_length < 2
        || request->path_length > MICROS_VFS_PATH_MAX
        || access == 0
        || (
            request->open_flags
                & ~MICROS_VFS_OPEN_DEFINED_MASK
        ) != 0
        || (
            (request->open_flags & MICROS_VFS_OPEN_EXCLUSIVE)
            != 0
            && (
                request->open_flags & MICROS_VFS_OPEN_CREATE
            ) == 0
        )
        || (
            (request->open_flags & MICROS_VFS_OPEN_EXEC) != 0
            && (request->open_flags
                & (MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
                   | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_TRUNC)) != 0
        )
        || (
            request->open_flags
                & (
                    MICROS_VFS_OPEN_CREATE
                    | MICROS_VFS_OPEN_DIRECTORY
                )
        ) == (
            MICROS_VFS_OPEN_CREATE
            | MICROS_VFS_OPEN_DIRECTORY
        )
        || (
            request->mode & ~MICROS_RAMFS_MODE_PERMISSIONS
        ) != 0
        || (
            (
                request->open_flags & MICROS_VFS_OPEN_CREATE
            ) == 0
            && request->mode != 0
        )
    );
}

static enum micros_vfs_core_error prepare_open_request(
    struct micros_vfs_state *state,
    struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    uint32_t access,
    size_t *descriptor,
    size_t *open_file_slot,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    if (open_request_is_malformed(request, access)) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_copy_application_path(
            state,
            request,
            io,
            result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_descriptor(state, (size_t)(process - state->processes), 0, descriptor)) {
        *result = MICROS_VFS_RESULT_DESCRIPTOR_LIMIT;
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_open_files(state, 1, open_file_slot)) {
        *result = MICROS_VFS_RESULT_OPEN_FILE_LIMIT;
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, *result, action);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error create_missing_open_target(
    struct micros_vfs_state *state,
    struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    bool *created,
    uint8_t *mount_id_inout,
    struct micros_vfs_result_action *action
)
{
    if (*result == MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_OK;
    }
    if (
        *result != MICROS_VFS_RESULT_NOT_FOUND
        || (
            request->open_flags & MICROS_VFS_OPEN_CREATE
        ) == 0
    ) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        request->path_length > 1
        && state->client_page[request->path_length - 2] == '/'
    ) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        (request->open_flags & MICROS_VFS_OPEN_TRUNC) != 0
        && (request->open_flags & MICROS_VFS_OPEN_WRITE) == 0
    ) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_ACCESS;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_free_vnode_count(state) < 2) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_NO_SPACE;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        create_regular_file(
            state,
            process,
            request,
            io,
            response,
            result,
            mount_id_inout
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (*result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    *created = true;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_open_target(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_response *response,
    bool created,
    uint8_t target_mid,
    const struct vfs_lookup_parent *parent_info,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    if (open_is_exclusive_create(request->open_flags) && !created) {
        *result = MICROS_VFS_RESULT_EXISTS;
    } else if (vfs_mode_is_symlink(response->mode)) {
        *result = MICROS_VFS_RESULT_LOOP;
    } else if (vfs_mode_is_socket(response->mode)) {
        *result = MICROS_VFS_RESULT_NO_DEVICE;
    } else if (vfs_mode_is_directory(response->mode)) {
        if (
            (request->open_flags & MICROS_VFS_OPEN_WRITE) != 0
            || (request->open_flags & MICROS_VFS_OPEN_CREATE) != 0
            || (request->open_flags & MICROS_VFS_OPEN_TRUNC) != 0
        ) {
            *result = MICROS_VFS_RESULT_IS_DIRECTORY;
        }
    } else if (
        (
            request->open_flags & MICROS_VFS_OPEN_DIRECTORY
        ) != 0
    ) {
        *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
    } else if (
        !vfs_mode_is_fifo(response->mode)
        && (request->open_flags & (MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC)) != 0
        && vfs_mount_is_readonly(state, target_mid)
    ) {
        *result = MICROS_VFS_RESULT_READ_ONLY;
    } else if (
        vfs_mode_is_fifo(response->mode)
        && (request->open_flags & MICROS_VFS_OPEN_EXEC) != 0
    ) {
        *result = MICROS_VFS_RESULT_ACCESS;
    } else if (
        !vfs_mode_is_directory(response->mode)
        && (request->open_flags & MICROS_VFS_OPEN_EXEC) != 0
        && vfs_mount_is_noexec(state, target_mid)
    ) {
        *result = MICROS_VFS_RESULT_ACCESS;
    } else if (
        (response->mode & MICROS_RAMFS_MODE_TYPE_MASK) == MICROS_VFS_MODE_CHAR
        && vfs_mount_is_nodev(state, target_mid)
    ) {
        *result = MICROS_VFS_RESULT_ACCESS;
    } else if (
        !vfs_mode_is_fifo(response->mode)
        && (request->open_flags & MICROS_VFS_OPEN_TRUNC) != 0
        && (request->open_flags & MICROS_VFS_OPEN_WRITE) == 0
    ) {
        *result = MICROS_VFS_RESULT_ACCESS;
    }
    if (*result == MICROS_VFS_RESULT_OK && !created) {
        uint32_t want = 0;
        uint32_t target_uid = (uint32_t)response->position;
        uint32_t target_gid = (uint32_t)(response->position >> 32);

        /* fs.protected_regular & fs.protected_fifos: deny O_CREAT opening another user's
         * existing regular file or FIFO in a sticky world-writable directory. */
        if (
            parent_info != NULL
            && parent_info->valid
            && (request->open_flags & MICROS_VFS_OPEN_CREATE) != 0
            && (request->open_flags & MICROS_VFS_OPEN_EXCLUSIVE) == 0
            && !vfs_mode_is_directory(response->mode)
            && !vfs_mode_is_symlink(response->mode)
            && !vfs_mode_is_socket(response->mode)
            && dir_is_sticky_world_writable(parent_info->mode)
            && target_uid != parent_info->uid
            && target_uid != process->euid
        ) {
            *result = MICROS_VFS_RESULT_ACCESS;
        }
        if ((request->open_flags & MICROS_VFS_OPEN_READ) != 0) {
            want |= MICROS_VFS_R_OK;
        }
        if (
            (request->open_flags & MICROS_VFS_OPEN_WRITE) != 0
            || (request->open_flags & MICROS_VFS_OPEN_TRUNC) != 0
        ) {
            want |= MICROS_VFS_W_OK;
        }
        if ((request->open_flags & MICROS_VFS_OPEN_EXEC) != 0) {
            want |= MICROS_VFS_X_OK;
        }
        if (
            *result == MICROS_VFS_RESULT_OK
            && !vfs_cred_check_permission(
                process, response->mode, target_uid, target_gid, want, false
            )
        ) {
            *result = MICROS_VFS_RESULT_ACCESS;
        }
    }
    if (*result == MICROS_VFS_RESULT_OK) {
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_putnode(state, io, response->node, 1)
            != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, *result, action);
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error publish_open_target(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_response *response,
    size_t descriptor,
    size_t open_file_slot,
    size_t vnode_scratch,
    uint32_t access,
    bool created,
    uint8_t target_mid,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    size_t vnode_slot;

    if (
        vfs_namespace_integrate_vnode(
            state,
            response,
            vnode_scratch,
            io,
            &vnode_slot
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_mode_is_fifo(response->mode)) {
        return vfs_pipe_handle_fifo_open(
            state, process_slot, vnode_slot, target_mid, request, io, action
        );
    }
    if (
        !created
        && (request->open_flags & MICROS_VFS_OPEN_TRUNC) != 0
        && state->vnodes[vnode_slot].size != 0
    ) {
        enum micros_vfs_result trunc_result = MICROS_VFS_RESULT_OK;
        enum micros_vfs_core_error trunc_error = vfs_namespace_truncate_node(
            state, state->vnodes[vnode_slot].node, 0, io, &trunc_result
        );

        if (trunc_error != MICROS_VFS_CORE_OK || trunc_result != MICROS_VFS_RESULT_OK) {
            if (vfs_release_vnode_reference(state, vnode_slot, io) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (trunc_error != MICROS_VFS_CORE_OK) {
                return trunc_error;
            }
            vfs_prepare_result(request, trunc_result, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    state->open_files[open_file_slot] =
        (struct micros_vfs_open_file){
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_RAMFS,
            .access = access,
            .open_flags = request->open_flags
                & ~(MICROS_VFS_OPEN_CLOEXEC | MICROS_VFS_OPEN_CLOFORK | MICROS_VFS_OPEN_TRUNC
                    | MICROS_VFS_OPEN_NOCTTY | MICROS_VFS_OPEN_NOFOLLOW),
            .reference_count = 1,
            .vnode = (uint16_t)(vnode_slot + 1),
            .mount_id = target_mid,
            .virt_flags = ((access & MICROS_VFS_ACCESS_EXEC) != 0U
                           && vfs_sandbox_unveil_is_active(
                               state, (size_t)(process - state->processes)
                           ))
                ? MICROS_VFS_OPEN_FLAG_UNVEIL_EXEC : 0U,
        };
    process->descriptors[descriptor] =
        (uint16_t)(open_file_slot + 1);
    process->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(request->open_flags);
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptor;
    action->mode = response->mode;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_open(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process =
        &state->processes[process_slot];
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    size_t descriptor;
    size_t open_file_slot;
    size_t vnode_scratch;
    uint32_t access =
        request->open_flags & MICROS_VFS_ACCESS_DEFINED_MASK;
    bool created = false;

    error = prepare_open_request(
        state,
        process,
        request,
        io,
        access,
        &descriptor,
        &open_file_slot,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    bool controlling = vfs_ctty_path_selected_for(state, process_slot, state->client_page, request->path_length);
    if (vfs_console_path_selected_for(state, process_slot, state->client_page, request->path_length)
        || (controlling && vfs_has_console(state, process))) {
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                state->active_unveil_req, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_console_open(state, process_slot, descriptor, open_file_slot, request, action);
        return MICROS_VFS_CORE_OK;
    }
    if (controlling || vfs_pty_path_selected_for(state, process_slot, state->client_page, request->path_length)) {
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                state->active_unveil_req, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_pty_open(state, process_slot, descriptor, open_file_slot, request, action);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_virtual_path_is_selected(state, process_slot, request, state->client_page, request->path_length)) {
        if (!vfs_sandbox_check_virtual_path(
                state, process_slot, request, state->client_page, request->path_length,
                state->active_unveil_req, io, &result
            )) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_virtual_open(state, process_slot, descriptor, open_file_slot, request, action);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        return MICROS_VFS_CORE_OK;
    }
    if ((state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL) == 0U
        && (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_REQUIRE_VMINFO) != 0U
        && (state->active_sandbox_flags & MICROS_VFS_ACTIVE_SB_REQUIRE_TMPPATH) == 0U) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        result = vfs_sandbox_trigger_pledge_violation(state, process_slot, io);
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE || !vfs_find_free_vnode(state, &vnode_scratch)) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, state->pending.state != MICROS_VFS_PENDING_NONE
                           ? MICROS_VFS_RESULT_BUSY : MICROS_VFS_RESULT_NO_SPACE, action);
        return MICROS_VFS_CORE_OK;
    }
    uint32_t resolved_length = request->path_length;
    uint8_t target_mid = 0U;
    bool open_nofollow = open_is_exclusive_create(request->open_flags)
        || (request->open_flags & MICROS_VFS_OPEN_NOFOLLOW) != 0;
    bool need_parent = (request->open_flags & MICROS_VFS_OPEN_CREATE) != 0
        && (request->open_flags & MICROS_VFS_OPEN_EXCLUSIVE) == 0;
    struct vfs_lookup_parent parent_info = {0};

    error = lookup_path_resolved(
        state,
        request,
        process,
        open_nofollow,
        io,
        &response,
        &result,
        &resolved_length,
        need_parent ? &parent_info : NULL,
        &target_mid
    );
    if (error != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    struct micros_vfs_request create_request = *request;
    create_request.path_length = resolved_length;
    error = create_missing_open_target(
        state,
        process,
        &create_request,
        io,
        &response,
        &result,
        &created,
        &target_mid,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    error = validate_open_target(
        state,
        process,
        request,
        io,
        &response,
        created,
        target_mid,
        need_parent ? &parent_info : NULL,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    return publish_open_target(
        state,
        process_slot,
        request,
        io,
        &response,
        descriptor,
        open_file_slot,
        vnode_scratch,
        access,
        created,
        target_mid,
        action
    );
}

static bool mkdir_request_is_malformed(
    const struct micros_vfs_request *request
)
{
    return (
        request->descriptor != 0
        || request->count != 0
        || request->open_flags != 0
        || request->path_length < 2
        || request->path_length > MICROS_VFS_PATH_MAX
        || (
            request->mode & ~MICROS_RAMFS_MODE_PERMISSIONS
        ) != 0
    );
}

static enum micros_vfs_core_error prepare_mkdir_request(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    size_t vnode_scratch;
    enum micros_vfs_core_error error;

    if (mkdir_request_is_malformed(request)) {
        *result = MICROS_VFS_RESULT_MALFORMED;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        *result = MICROS_VFS_RESULT_BUSY;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, result);
    if (
        error != MICROS_VFS_CORE_OK
        || *result != MICROS_VFS_RESULT_OK
    ) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, *result, action);
        }
        return error;
    }
    if (!vfs_find_free_vnode(state, &vnode_scratch)) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_NO_SPACE;
        vfs_prepare_result(request, *result, action);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error require_missing_mkdir_target(
    struct micros_vfs_state *state,
    struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_core_error error;

    error = lookup_path(
        state,
        request,
        process,
        true,
        io,
        &response,
        result
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (*result == MICROS_VFS_RESULT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (
            vfs_putnode(state, io, response.node, 1)
                != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_EXISTS;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (*result != MICROS_VFS_RESULT_NOT_FOUND) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, *result, action);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error lookup_mkdir_parent(
    struct micros_vfs_state *state,
    struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    uint8_t *name,
    size_t *name_length,
    struct micros_vfs_ramfs_response *parent_response,
    bool *parent_dirfd_search,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_request parent_request = *request;
    size_t parent_length;
    enum micros_vfs_core_error error;

    enum extract_component_status extracted = extract_final_component(
        state,
        request->path_length,
        true,
        name,
        name_length,
        &parent_length
    );
    if (extracted != EXTRACT_COMPONENT_OK) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = extracted == EXTRACT_COMPONENT_TOO_LONG
            ? MICROS_VFS_RESULT_RANGE
            : MICROS_VFS_RESULT_MALFORMED;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    parent_request.path_length = (uint32_t)parent_length;
    uint8_t parent_mid = 0U;

    error = lookup_parent_path(
        state,
        &parent_request,
        process,
        io,
        parent_response,
        result,
        parent_dirfd_search,
        &parent_mid
    );
    if (
        error != MICROS_VFS_CORE_OK
        || *result != MICROS_VFS_RESULT_OK
    ) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, *result, action);
        }
        return error;
    }
    if (vfs_mount_is_readonly(state, parent_mid)) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, parent_response->node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_READ_ONLY;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_mode_is_directory(parent_response->mode)
        && create_name_is_valid(name, *name_length)
    ) {
        size_t pslot = (size_t)(process - state->processes);
        enum micros_vfs_result sb_res = MICROS_VFS_RESULT_OK;

        error = vfs_namespace_check_unveil_node(
            state, pslot, parent_mid, parent_response->node, false, true,
            parent_mid, parent_response->node, (const char *)name, *name_length,
            MICROS_UNVEIL_CREATE, true, io, &sb_res
        );
        if (error != MICROS_VFS_CORE_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            (void)vfs_putnode(state, io, parent_response->node, 1);
            return error;
        }
        if (sb_res != MICROS_VFS_RESULT_OK) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (vfs_putnode(state, io, parent_response->node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            *result = sb_res;
            vfs_prepare_result(request, *result, action);
            return MICROS_VFS_CORE_OK;
        }
        return MICROS_VFS_CORE_OK;
    }
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (
        vfs_putnode(state, io, parent_response->node, 1)
            != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = vfs_mode_is_directory(parent_response->mode)
        ? MICROS_VFS_RESULT_MALFORMED
        : MICROS_VFS_RESULT_NOT_DIRECTORY;
    vfs_prepare_result(request, *result, action);
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error create_mkdir_target(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    const uint8_t *name,
    size_t name_length,
    const struct micros_vfs_ramfs_response *parent_response,
    bool parent_dirfd_search,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_ramfs_response response = {0};
    uint32_t parent_uid = (uint32_t)parent_response->position;
    uint32_t parent_gid = (uint32_t)(parent_response->position >> 32);
    uint32_t created_mode;
    uint32_t created_uid;
    uint32_t created_gid;
    enum micros_vfs_core_error error;
    uint32_t parent_want = parent_dirfd_search
        ? MICROS_VFS_W_OK : (MICROS_VFS_W_OK | MICROS_VFS_X_OK);

    if (
        !vfs_cred_check_permission(
            process, parent_response->mode, parent_uid, parent_gid,
            parent_want, false
        )
    ) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        if (vfs_putnode(state, io, parent_response->node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_RESULT_ACCESS;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_cred_apply_create_attrs(
        process, parent_response->mode, parent_gid, true, request->mode,
        &created_mode, &created_uid, &created_gid
    );
    error = call_create(
        state,
        MICROS_VFS_RAMFS_MKDIR,
        parent_response->node,
        name,
        name_length,
        MICROS_RAMFS_MODE_DIRECTORY | created_mode,
        created_uid,
        created_gid,
        io,
        &response,
        result
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (
        vfs_putnode(state, io, parent_response->node, 1)
            != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        response.node != 0
        || response.file_size != 0
        || response.position != 0
        || response.count != 0
        || response.mode != 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_mkdir(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process =
        &state->processes[process_slot];
    struct micros_vfs_ramfs_response parent_response = {0};
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    error = prepare_mkdir_request(
        state,
        request,
        io,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    error = require_missing_mkdir_target(
        state,
        process,
        request,
        io,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_NOT_FOUND
    ) {
        return error;
    }
    bool parent_dirfd_search = false;

    error = lookup_mkdir_parent(
        state,
        process,
        request,
        io,
        name,
        &name_length,
        &parent_response,
        &parent_dirfd_search,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    return create_mkdir_target(
        state,
        process,
        request,
        io,
        name,
        name_length,
        &parent_response,
        parent_dirfd_search,
        &result,
        action
    );
}

static enum micros_vfs_core_error change_process_dir_vnode(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action,
    bool is_chroot
)
{
    struct micros_vfs_process_record *process =
        &state->processes[process_slot];
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_result result;
    size_t vnode_scratch;
    size_t vnode_slot;
    size_t old_vnode_slot;
    enum micros_vfs_core_error error;

    if (
        request->descriptor != 0
        || request->count != 0
        || request->open_flags != 0
        || request->mode != 0
        || (is_chroot && (request->flags != 0 || request->dirfd != 0))
        || request->path_length < 2
        || request->path_length > MICROS_VFS_PATH_MAX
    ) {
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_MALFORMED,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (is_chroot && process->euid != MICROS_CRED_UID_ROOT) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_PERM, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        if (error == MICROS_VFS_CORE_OK) {
            vfs_prepare_result(request, result, action);
        }
        return error;
    }
    if (!vfs_find_free_vnode(state, &vnode_scratch)) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_NO_SPACE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    uint8_t target_mid = 0U;

    error = lookup_path_mount(
        state,
        request,
        process,
        false,
        io,
        &response,
        &result,
        &target_mid
    );
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_mode_is_directory(response.mode)) {
        if (
            vfs_putnode(state, io, response.node, 1)
                != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_NOT_DIRECTORY,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (
        !vfs_cred_check_permission(
            process, response.mode,
            (uint32_t)response.position, (uint32_t)(response.position >> 32),
            MICROS_VFS_X_OK, false
        )
    ) {
        if (vfs_putnode(state, io, response.node, 1) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
        return MICROS_VFS_CORE_OK;
    }
    old_vnode_slot = (is_chroot ? process->root_vnode : process->working_directory_vnode) - 1;
    if (state->vnodes[old_vnode_slot].node == response.node) {
        struct micros_vfs_vnode *current = &state->vnodes[old_vnode_slot];

        if (vfs_node_is_9p(state, current->node)) {
            if (
                (current->mode & MICROS_RAMFS_MODE_TYPE_MASK)
                    != (response.mode & MICROS_RAMFS_MODE_TYPE_MASK)
                || current->backend_reference_count == UINT32_MAX
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            current->mode = response.mode;
            current->uid = (uint32_t)response.position;
            current->gid = (uint32_t)(response.position >> 32);
            current->size = response.file_size;
        } else if (
            current->mode != response.mode
            || current->uid != (uint32_t)response.position
            || current->gid != (uint32_t)(response.position >> 32)
            || current->size != response.file_size
            || current->backend_reference_count == UINT32_MAX
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (state->mfs_root || vfs_node_is_tmpfs(current->node)) {
            if (vfs_putnode(state, io, current->node, 1) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            ++current->backend_reference_count;
            if (current->backend_reference_count > MICROS_VFS_BACKEND_REFERENCE_THRESHOLD) {
                if (
                    vfs_putnode(state, io, current->node, current->backend_reference_count - 1)
                        != MICROS_VFS_CORE_OK
                ) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                current->backend_reference_count = 1;
            }
        }
        if (is_chroot) {
            process->root_mount_id = target_mid;
        } else {
            process->cwd_mount_id = target_mid;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_namespace_integrate_vnode(
            state,
            &response,
            vnode_scratch,
            io,
            &vnode_slot
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        vfs_release_vnode_reference(
            state,
            old_vnode_slot,
            io
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (is_chroot) {
        process->root_vnode = (uint16_t)(vnode_slot + 1);
        process->root_mount_id = target_mid;
    } else {
        process->working_directory_vnode = (uint16_t)(vnode_slot + 1);
        process->cwd_mount_id = target_mid;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_chdir(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    return change_process_dir_vnode(state, process_slot, request, io, action, false);
}

enum micros_vfs_core_error vfs_namespace_handle_chroot(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    return change_process_dir_vnode(state, process_slot, request, io, action, true);
}

enum micros_vfs_core_error vfs_namespace_query_stat_meta(
    struct micros_vfs_state *state,
    uint64_t node,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *meta_out,
    enum micros_vfs_result *result
)
{
    struct micros_vfs_ramfs_request ramfs_req = {
        .operation = MICROS_VFS_RAMFS_STAT_META,
        .node = node,
    };

    vfs_zero_bytes(meta_out, sizeof(*meta_out));
    if (vfs_backend_call(state, io, &ramfs_req, meta_out) != MICROS_VFS_BACKEND_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (meta_out->result == MICROS_RAMFS_RESULT_OK) {
        *result = MICROS_VFS_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (meta_out->failure != MICROS_VFS_RESULT_OK) {
        *result = meta_out->failure;
        return MICROS_VFS_CORE_OK;
    }
    if (meta_out->result == MICROS_RAMFS_RESULT_NO_SPACE) {
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

enum micros_vfs_core_error vfs_namespace_write_stat_info(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action,
    uint32_t nlink,
    uint64_t atime_ns,
    uint64_t mtime_ns,
    uint64_t ctime_ns,
    uint32_t dev
)
{
    struct micros_vfs_stat_info info = {
        .ino = action->position,
        .size = action->transferred_count,
        .blocks = (action->transferred_count + UINT64_C(511)) / UINT64_C(512),
        .atime_ns = atime_ns,
        .mtime_ns = mtime_ns,
        .ctime_ns = ctime_ns,
        .mode = action->mode,
        .nlink = nlink,
        .uid = action->uid,
        .gid = action->gid,
        .blksize = 4096U,
        .dev = dev,
    };
    enum micros_vfs_client_result cr;

    if (io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    cr = io->client_copy(
        io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source, request->grant, request->grant_offset,
        (uint8_t *)&info, sizeof(info)
    );
    if (cr == MICROS_VFS_CLIENT_INVARIANT) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (cr == MICROS_VFS_CLIENT_REJECTED) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_namespace_handle_stat(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_ramfs_response response = {0};
    struct micros_vfs_ramfs_response meta = {0};
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    bool want_info = request->count != 0;
    uint8_t stat_mid = 0U;

    if (request->path_length < 2 || request->path_length > MICROS_VFS_PATH_MAX
        || request->descriptor != 0
        || (request->count != 0 && request->count != sizeof(struct micros_vfs_stat_info))
        || (want_info && (request->grant == 0 || request->grant == MICROS_GRANT_NONE
                          || UINT64_MAX - request->grant_offset < request->count
                          || UINT64_MAX - request->grant_offset < request->path_length))
        || request->open_flags != 0
        || request->mode != 0 || request->target_descriptor != 0 || request->command != 0
        || request->argument != 0 || request->seek_offset != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    error = vfs_copy_application_path(state, request, io, &result);
    if (error == MICROS_VFS_CORE_OK && result == MICROS_VFS_RESULT_OK) {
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
            if (want_info && action->result == MICROS_VFS_RESULT_OK) {
                return vfs_namespace_write_stat_info(request, io, action, 1U, 0, 0, 0, 0U);
            }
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
            if (want_info && action->result == MICROS_VFS_RESULT_OK) {
                return vfs_namespace_write_stat_info(request, io, action, 1U, 0, 0, 0, 0U);
            }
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
            vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
            action->mode = MICROS_VFS_MODE_CHAR | 0600;
            action->position = 1;
            if (want_info) {
                return vfs_namespace_write_stat_info(request, io, action, 1U, 0, 0, 0, 0U);
            }
            return MICROS_VFS_CORE_OK;
        }
        error = lookup_path_mount(state, request, &state->processes[process_slot],
                                  (request->flags & MICROS_VFS_STAT_NOFOLLOW) != 0,
                                  io, &response, &result, &stat_mid);
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result == MICROS_VFS_RESULT_OK) {
        enum micros_vfs_result meta_res = MICROS_VFS_RESULT_OK;
        enum micros_vfs_core_error meta_err = MICROS_VFS_CORE_OK;

        if (want_info) {
            meta_err = vfs_namespace_query_stat_meta(state, response.node, io, &meta, &meta_res);
        }
        error = vfs_putnode(state, io, response.node, 1);
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        if (meta_err != MICROS_VFS_CORE_OK) {
            return meta_err;
        }
        if (meta_res != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, meta_res, action);
            return MICROS_VFS_CORE_OK;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->mode = response.mode;
        action->transferred_count = response.file_size;
        action->position = response.node;
        action->uid = (uint32_t)response.position;
        action->gid = (uint32_t)(response.position >> 32);
        if (want_info) {
            return vfs_namespace_write_stat_info(
                request, io, action, meta.count, meta.node, meta.file_size, meta.position,
                (uint32_t)stat_mid
            );
        }
        return MICROS_VFS_CORE_OK;
    }
    vfs_prepare_result(request, result, action);
    return MICROS_VFS_CORE_OK;
}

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
    struct micros_vfs_ramfs_request ramfs_request = {
        .operation = MICROS_VFS_RAMFS_TRUNCATE,
        .node = node,
        .file_offset = new_size,
    };
    struct micros_vfs_ramfs_response response = {0};
    size_t vnode_slot;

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
    struct micros_vfs_request slice = {
        .source = source,
        .grant = grant,
        .grant_offset = offset,
        .path_length = length,
        .flags = has_dirfd ? MICROS_VFS_PATH_AT_DIRFD : 0U,
        .dirfd = has_dirfd ? dirfd : 0U,
    };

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
    struct micros_vfs_ramfs_response child = {0};
    enum micros_vfs_result lookup_res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;
    bool need_sticky = (parent->mode & MICROS_VFS_MODE_ISVTX) != 0
        && process->euid != MICROS_CRED_UID_ROOT
        && process->euid != parent_uid;
    bool need_mount_check = state->dynamic_mount_count > 0U;
    bool need_pin_check = false;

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
    struct micros_vfs_request parent_request = *request;
    struct micros_vfs_ramfs_response parent_response = {0};
    size_t parent_length;
    uint8_t parent_mid = 0U;
    enum micros_vfs_core_error error;

    size_t pslot = (size_t)(process - state->processes);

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
    enum extract_component_status extracted = extract_final_component(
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
    error = lookup_parent_path(
        state, &parent_request, process, io, &parent_response, result, &parent_dirfd_search,
        &parent_mid
    );
    if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    if (!vfs_mode_is_directory(parent_response.mode) || !create_name_is_valid(name, *name_length)) {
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
            struct micros_vfs_ramfs_response child_resp = {0};
            enum micros_vfs_result child_res = MICROS_VFS_RESULT_OK;
            uint64_t lookup_root = (parent_mid == process->root_mount_id)
                ? state->vnodes[process->root_vnode - 1U].node
                : state->mounts[parent_mid].root_node;

            error = ramfs_lookup_raw(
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
    *parent_out = parent_response;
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
    struct micros_vfs_ramfs_response parent_resp = {0};
    struct micros_vfs_ramfs_response response = {0};
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length = 0;
    uint32_t created_mode;
    uint32_t created_uid;
    uint32_t created_gid;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    error = prepare_mkdir_request(state, request, io, &result, action);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    error = require_missing_mkdir_target(state, process, request, io, &result, action);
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
    error = call_create(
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
    struct micros_vfs_ramfs_response parent_resp = {0};
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response = {0};
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    bool called;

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
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = is_rmdir ? MICROS_VFS_RAMFS_RMDIR : MICROS_VFS_RAMFS_UNLINK,
        .node = parent_resp.node,
        .grant = grant,
        .length = (uint32_t)(name_length + 1),
        .path = vfs_node_is_tmpfs(parent_resp.node) ? state->client_page : NULL,
    };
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
    struct micros_vfs_ramfs_response old_parent_resp = {0};
    struct micros_vfs_ramfs_response new_parent_resp = {0};
    uint64_t old_parent = 0;
    uint64_t new_parent = 0;
    struct micros_vfs_request slice;
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response = {0};
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    size_t total_names;
    bool old_has_trailing_slash;
    bool new_has_trailing_slash;
    bool called;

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

    slice = *request;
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
        struct micros_vfs_ramfs_response old_target = {0};
        uint64_t lookup_root = (old_mid == process->root_mount_id)
            ? state->vnodes[process->root_vnode - 1].node
            : state->mounts[old_mid].root_node;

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
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_RENAME,
        .start = old_parent,
        .root = new_parent,
        .grant = grant,
        .length = (uint32_t)(old_name_len + 1),
        .count = (uint32_t)(new_name_len + 1),
        .path = (state->mfs_root || vfs_node_is_tmpfs(old_parent)) ? state->client_page : NULL,
    };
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
    struct micros_vfs_ramfs_response new_parent_resp = {0};
    uint64_t new_parent = 0;
    struct micros_vfs_request slice;
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response target_response = {0};
    struct micros_vfs_ramfs_response response = {0};
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    bool called;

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

    slice = *request;
    slice.flags &= MICROS_VFS_PATH_AT_DIRFD;
    slice.dirfd2 = 0;
    error = lookup_path_mount(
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
    ramfs_request = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_LINK,
        .node = new_parent,
        .start = target_response.node,
        .grant = grant,
        .length = (uint32_t)(new_name_len + 1),
        .path = vfs_node_is_tmpfs(new_parent) ? state->client_page : NULL,
    };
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
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;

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

    error = lookup_path_mount(state, request, process, false, io, &response, &result, &trunc_mid);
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
    struct micros_vfs_ramfs_response parent_resp = {0};
    struct micros_vfs_ramfs_response response = {0};
    uint8_t *target = vfs_ns_name_buf1;
    uint8_t *name = vfs_ns_name_buf0;
    size_t target_len;
    size_t name_len = 0;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;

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
    struct micros_vfs_request link_req = *request;
    link_req.path_length = request->count;
    link_req.flags = (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0
        ? MICROS_VFS_PATH_AT_DIRFD : 0;
    link_req.dirfd = (request->flags & MICROS_VFS_PATH_AT_DIRFD2) != 0
        ? request->dirfd2 : 0;
    link_req.dirfd2 = 0;
    error = require_missing_mkdir_target(state, process, &link_req, io, &result, action);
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
    struct micros_vfs_ramfs_request ramfs_req = {
        .operation = MICROS_VFS_RAMFS_SYMLINK,
        .node = parent_resp.node,
        .length = (uint32_t)(name_len + 1),
        .count = (uint32_t)target_len,
        .uid = created_uid,
        .gid = created_gid,
    };
    micros_grant_t grant = MICROS_GRANT_NONE;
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
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;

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
    error = lookup_path(state, request, &state->processes[process_slot], true, io, &response, &result);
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

    error = readlink_backend(state, response.node, state->backend_page, cap, true, io, &copied, &result);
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
    struct micros_vfs_request req = {0};
    struct micros_vfs_ramfs_response existing = {0};
    struct micros_vfs_ramfs_response parent_resp = {0};
    struct micros_vfs_ramfs_response create_resp = {0};
    struct micros_vfs_ramfs_response child_resp = {0};
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length = 0;
    uint32_t created_mode = 0;
    uint32_t created_uid = 0;
    uint32_t created_gid = 0;
    enum micros_vfs_core_error error;
    enum micros_vfs_result lookup_res = MICROS_VFS_RESULT_OK;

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
    error = lookup_path(state, &req, process, true, io, &existing, &lookup_res);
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
    error = call_create(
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
    struct micros_vfs_request req = {0};
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_core_error error;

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
    error = lookup_path(state, &req, process, false, io, &response, result);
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
    struct micros_vfs_ramfs_response lookup_resp = {0};
    struct micros_vfs_ramfs_response create_resp = {0};
    struct micros_vfs_ramfs_response write_resp = {0};
    struct micros_vfs_ramfs_request write_req = {0};
    enum micros_vfs_result vfs_res = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;
    bool hit_symlink = false;
    uint64_t core_node = 0;
    micros_grant_t backend_grant = MICROS_GRANT_NONE;
    enum micros_vfs_client_result copy_res;
    size_t vnode_slot = 0;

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
    error = ramfs_lookup_raw(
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
        struct micros_vfs_ramfs_response unlink_resp = {0};
        bool unlink_called;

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
        unlink_req = (struct micros_vfs_ramfs_request){
            .operation = MICROS_VFS_RAMFS_UNLINK,
            .node = cwd->node,
            .grant = unlink_grant,
            .length = (uint32_t)sizeof(core_name),
            .path = vfs_node_is_tmpfs(cwd->node) ? state->client_page : NULL,
        };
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
        error = call_create(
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

    write_req = (struct micros_vfs_ramfs_request){
        .operation = MICROS_VFS_RAMFS_WRITE,
        .node = core_node,
        .file_offset = 0,
        .count = request->request_size,
        .file_size = 0,
        .grant = backend_grant,
        .direct_buf = vfs_node_is_tmpfs(core_node) ? state->backend_page : NULL,
    };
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
        struct micros_vfs_ramfs_request fsync_req = {
            .operation = MICROS_VFS_RAMFS_FSYNC,
            .node = 0,
        };
        struct micros_vfs_ramfs_response fsync_resp = {0};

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
    struct micros_vfs_ramfs_request req = {
        .operation = MICROS_VFS_RAMFS_STATVFS,
    };
    struct micros_vfs_ramfs_response resp = {0};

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
    struct micros_vfs_ramfs_response response = {0};
    struct micros_vfs_statvfs sv;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;
    bool synthetic_dev = false;
    uint8_t sv_mid = 0U;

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
        struct micros_vfs_result_action probe_action = {0};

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
        struct micros_vfs_result_action probe_action = {0};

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
        error = lookup_path_mount(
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
            struct micros_vfs_tty_request drain_req = {
                .operation = MICROS_VFS_TTY_DRAIN,
                .request_id = UINT64_MAX,
            };
            struct micros_vfs_tty_response drain_resp = {0};

            if (io->tty_call(io->context, &drain_req, &drain_resp) != MICROS_VFS_BACKEND_OK) {
                break;
            }
            if (drain_resp.result != MICROS_TTY_RESULT_AGAIN) {
                break;
            }
        }
    }

    if (state->mfs_root) {
        struct micros_vfs_ramfs_request umount_req = {
            .operation = MICROS_VFS_RAMFS_UNMOUNT,
        };
        struct micros_vfs_ramfs_response umount_resp = {0};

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
                struct micros_vfs_ramfs_request unpin_req = {
                    .operation = MICROS_VFS_RAMFS_SWAP_UNPIN,
                    .node = state->swap_node,
                };
                struct micros_vfs_ramfs_response unpin_resp = {0};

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
            struct micros_vfs_ramfs_request fsync_req = {
                .operation = MICROS_VFS_RAMFS_FSYNC,
                .node = 0,
            };
            struct micros_vfs_ramfs_response fsync_resp = {0};

            (void)io->ramfs_call(io->context, &fsync_req, &fsync_resp);
        }
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_IO, action);
        return MICROS_VFS_CORE_OK;
    }

    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}
