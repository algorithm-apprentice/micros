#include "servers/vfs/vfs_namespace_internal.h"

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


enum micros_vfs_core_error vfs_ns_readlink_backend(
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
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response;
    micros_grant_t grant = MICROS_GRANT_NONE;
    bool called;

    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_READLINK;
    ramfs_request.node = node;
    ramfs_request.count = capacity;
    vfs_zero_bytes(&response, sizeof(response));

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

enum micros_vfs_core_error vfs_ns_ramfs_lookup_raw(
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
    struct micros_vfs_ramfs_request ramfs_request;
    micros_grant_t grant = MICROS_GRANT_NONE;
    bool called;

    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_LOOKUP;
    ramfs_request.start = start_node;
    ramfs_request.root = root_node;
    ramfs_request.length = path_length;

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
    error = vfs_ns_ramfs_lookup_raw(
        state, parent_node, root_node, state->backend_page,
        (uint32_t)(name_length + 1), true, true, io, response, result, NULL
    );
    vfs_zero_bytes(state->backend_page, name_length + 1);
    return error;
}

bool vfs_ns_dir_is_sticky_world_writable(uint32_t mode)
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
        struct micros_vfs_ramfs_response tresp;
        enum micros_vfs_result tres = MICROS_VFS_RESULT_OK;
        uint64_t root0 = state->vnodes[0].node;
        enum micros_vfs_core_error err;

        vfs_zero_bytes(&tresp, sizeof(tresp));
        err = vfs_ns_ramfs_lookup_raw(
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
            struct micros_vfs_ramfs_response up_resp;
            enum micros_vfs_result up_res = MICROS_VFS_RESULT_OK;
            uint64_t lookup_root = (cur_m == proc->root_mount_id)
                ? root->node : state->mounts[cur_m].root_node;
            enum micros_vfs_core_error err;

            vfs_zero_bytes(&up_resp, sizeof(up_resp));
            err = vfs_ns_ramfs_lookup_raw(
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
    struct micros_vfs_request vreq;

    vfs_zero_bytes(&vreq, sizeof(vreq));
    vreq.flags = has_dirfd ? MICROS_VFS_PATH_AT_DIRFD : 0U;
    vreq.dirfd = dirfd;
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
    struct micros_vfs_ramfs_response cur_resp;
    bool held = false;
    bool allow_dirfd_search = false;
    bool trailing_slash = false;
    uint32_t symlink_depth = 0;
    bool has_last_parent = false;
    bool held_last_parent = false;
    uint8_t last_parent_mid = 0U;
    uint64_t last_parent_node = 0U;
    char last_comp[MICROS_VFS_UNVEIL_NAME_CAP];
    size_t last_comp_len = 0U;
    size_t end;
    size_t pos = 0;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&cur_resp, sizeof(cur_resp));
    vfs_zero_bytes(last_comp, sizeof(last_comp));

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
            struct micros_vfs_ramfs_response chk;
            uint8_t dot[2] = {'.', 0};

            vfs_zero_bytes(&chk, sizeof(chk));

            error = vfs_ns_ramfs_lookup_raw(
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

        error = vfs_ns_ramfs_lookup_raw(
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
        struct micros_vfs_ramfs_response step_resp;

        vfs_zero_bytes(&step_resp, sizeof(step_resp));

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
        error = vfs_ns_ramfs_lookup_raw(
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
                vfs_copy_bytes(&cur_resp, &step_resp, sizeof(cur_resp));
                cur_node = step_resp.node;
                cur_mode = step_resp.mode;
                cur_uid = (uint32_t)step_resp.position;
                cur_gid = (uint32_t)(step_resp.position >> 32);
                held = true;
                break;
            }
            /* fs.protected_symlinks: deny following untrusted symlinks in sticky world-writable dirs. */
            if (vfs_ns_dir_is_sticky_world_writable(cur_mode)) {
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

            error = vfs_ns_readlink_backend(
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
                struct micros_vfs_ramfs_response crossed;
                uint8_t dot[2] = {'.', 0};

                vfs_zero_bytes(&crossed, sizeof(crossed));
                if (vfs_putnode(state, io, step_resp.node, 1) != MICROS_VFS_CORE_OK) {
                    error = MICROS_VFS_CORE_ERROR_INVARIANT;
                    goto walk_cleanup_scratch;
                }
                error = vfs_ns_ramfs_lookup_raw(
                    state, state->mounts[child_mid].root_node, state->mounts[child_mid].root_node,
                    dot, 2U, true, use_backend_page, io, &crossed, result, NULL
                );
                if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_RESULT_OK) {
                    goto walk_fail_error;
                }
                vfs_copy_bytes(&step_resp, &crossed, sizeof(step_resp));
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
        vfs_copy_bytes(&cur_resp, &step_resp, sizeof(cur_resp));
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
        error = vfs_ns_ramfs_lookup_raw(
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
    vfs_copy_bytes(response, &cur_resp, sizeof(*response));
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

enum micros_vfs_core_error vfs_ns_lookup_path_resolved(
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

enum micros_vfs_core_error vfs_ns_lookup_parent_path(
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

enum micros_vfs_core_error vfs_ns_lookup_path_mount(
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
    return vfs_ns_lookup_path_resolved(
        state, request, process, lookup_final_symlink, io, response, result, NULL, NULL,
        mount_id_out
    );
}

enum micros_vfs_core_error vfs_ns_lookup_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    bool lookup_final_symlink,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
)
{
    return vfs_ns_lookup_path_resolved(
        state, request, process, lookup_final_symlink, io, response, result, NULL, NULL, NULL
    );
}
