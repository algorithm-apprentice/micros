#include "servers/vfs/vfs_internal.h"

enum micros_vfs_core_error vfs_descriptor_handle_pipe(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    size_t descriptors[2];
    size_t files[2];
    size_t slot;

    if ((request->argument & ~MICROS_VFS_FD_DEFINED_MASK) != 0 || request->descriptor != 0
        || request->target_descriptor != 0 || request->command != 0 || request->grant != 0
        || request->grant_offset != 0 || request->seek_offset != 0 || request->count != 0
        || request->path_length != 0
        || (request->open_flags & ~MICROS_VFS_OPEN_NONBLOCK) != 0 || request->mode != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    for (slot = 0; slot < MICROS_VFS_PIPE_CAPACITY; ++slot) {
        if (state->pipes[slot].reader_count == 0
            && state->pipes[slot].writer_count == 0
            && state->pipes[slot].open_waiter_first == 0) {
            break;
        }
    }
    if (slot == MICROS_VFS_PIPE_CAPACITY) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_descriptor(state, process_slot, 0, &descriptors[0])
        || !vfs_find_free_descriptor(state, process_slot, descriptors[0] + 1, &descriptors[1])) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR_LIMIT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_free_open_files(state, 2, files)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OPEN_FILE_LIMIT, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pipes[slot].vnode != 0 || state->pipes[slot].head != 0
        || state->pipes[slot].count != 0 || state->pipes[slot].first_waiter != 0
        || state->pipes[slot].last_waiter != 0 || state->pipes[slot].open_waiter_last != 0) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    for (size_t end = 0; end < 2; ++end) {
        uint32_t access = end == 0 ? MICROS_VFS_ACCESS_READ : MICROS_VFS_ACCESS_WRITE;

        state->open_files[files[end]] = (struct micros_vfs_open_file){
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_PIPE,
            .access = access,
            .open_flags = access | request->open_flags,
            .reference_count = 1,
            .pipe = (uint16_t)(slot + 1),
        };
        process->descriptors[descriptors[end]] = (uint16_t)(files[end] + 1);
        process->descriptor_flags[descriptors[end]] = (uint8_t)request->argument;
    }
    state->pipes[slot].reader_count = 1;
    state->pipes[slot].writer_count = 1;
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptors[0];
    action->mode = (uint32_t)descriptors[1];
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_result duplicate(
    struct micros_vfs_state *state, size_t process_slot, size_t source_slot,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action, enum micros_vfs_core_error *error
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_open_file *source = &state->open_files[source_slot];
    uint16_t reference = (uint16_t)(source_slot + 1);
    size_t target = request->target_descriptor;

    {
        uint64_t nofile_cur = state->process_rlimits[process_slot][MICROS_PM_RLIMIT_NOFILE].cur;

        if (request->type == MICROS_VFS_MESSAGE_DUP) {
            if (target >= nofile_cur) {
                return MICROS_VFS_RESULT_RANGE;
            }
            if (!vfs_find_free_descriptor(state, process_slot, target, &target)) {
                return MICROS_VFS_RESULT_DESCRIPTOR_LIMIT;
            }
        } else if (target >= nofile_cur) {
            return MICROS_VFS_RESULT_DESCRIPTOR;
        }
    }
    if (target == request->descriptor) {
        if (request->type == MICROS_VFS_MESSAGE_DUP2
            && (request->flags & MICROS_VFS_DUP2_REJECT_SAME) != 0) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        action->descriptor = (uint32_t)target;
        return MICROS_VFS_RESULT_OK;
    }
    uint16_t prior = process->descriptors[target];
    if (prior != reference) {
        if (source->reference_count == UINT32_MAX) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        if (prior != 0) {
            if (state->pending.endpoint == request->source && state->pending.descriptor == target) {
                return MICROS_VFS_RESULT_BUSY;
            }
            *error = vfs_close_descriptor(state, process_slot, (uint32_t)target, io);
            if (*error != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_RESULT_STATE;
            }
        }
        process->descriptors[target] = reference;
        ++source->reference_count;
    } else if (source->kind == MICROS_VFS_OBJECT_RAMFS && source->vnode != 0) {
        *error = vfs_flock_release_process_vnode(state, process_slot, source->vnode, io);
        if (*error != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_RESULT_STATE;
        }
    }
    process->descriptor_flags[target] = (uint8_t)request->argument;
    action->descriptor = (uint32_t)target;
    return MICROS_VFS_RESULT_OK;
}

static bool fcntl_argument_is_valid(uint32_t command, uint32_t argument)
{
    switch ((enum micros_vfs_fcntl_command)command) {
    case MICROS_VFS_FCNTL_GETFD:
    case MICROS_VFS_FCNTL_GETFL:
        return argument == 0;
    case MICROS_VFS_FCNTL_SETFD:
        return (argument & ~MICROS_VFS_FD_DEFINED_MASK) == 0;
    case MICROS_VFS_FCNTL_SETFL:
        return (argument & ~(MICROS_VFS_ACCESS_DEFINED_MASK | MICROS_VFS_STATUS_FLAGS_MASK)) == 0;
    }
    return false;
}

static enum micros_vfs_result validate_descriptor_request(const struct micros_vfs_request *request)
{
    if (request->type == MICROS_VFS_MESSAGE_FSTAT) {
        if (request->path_length != 0 || request->open_flags != 0 || request->mode != 0
            || request->target_descriptor != 0 || request->command != 0
            || request->argument != 0 || request->seek_offset != 0) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (request->count == 0) {
            return (request->grant == 0 && request->grant_offset == 0)
                ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_MALFORMED;
        }
        if (request->count != sizeof(struct micros_vfs_stat_info)
            || request->grant == 0 || request->grant == MICROS_GRANT_NONE
            || UINT64_MAX - request->grant_offset < request->count) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        return MICROS_VFS_RESULT_OK;
    }
    if (request->type == MICROS_VFS_MESSAGE_FSTATVFS) {
        if (
            request->path_length != 0
            || request->open_flags != 0
            || request->mode != 0
            || request->target_descriptor != 0
            || request->command != 0
            || request->argument != 0
            || request->seek_offset != 0
            || request->grant == 0
            || request->grant == MICROS_GRANT_NONE
            || request->count != sizeof(struct micros_vfs_statvfs)
            || UINT64_MAX - request->grant_offset < request->count
        ) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        return MICROS_VFS_RESULT_OK;
    }
    if (request->grant != 0 || request->grant_offset != 0 || request->path_length != 0
        || request->count != 0 || request->open_flags != 0 || request->mode != 0) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    switch (request->type) {
    case MICROS_VFS_MESSAGE_DUP:
    case MICROS_VFS_MESSAGE_DUP2:
        if (request->command != 0 || request->seek_offset != 0
            || (request->argument & ~MICROS_VFS_FD_DEFINED_MASK) != 0) {
            break;
        }
        if (request->target_descriptor >= MICROS_VFS_DESCRIPTOR_CAPACITY) {
            return request->type == MICROS_VFS_MESSAGE_DUP ? MICROS_VFS_RESULT_RANGE : MICROS_VFS_RESULT_DESCRIPTOR;
        }
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_MESSAGE_FCNTL:
        if (request->target_descriptor == 0 && request->seek_offset == 0
            && fcntl_argument_is_valid(request->command, request->argument)) {
            return MICROS_VFS_RESULT_OK;
        }
        break;
    case MICROS_VFS_MESSAGE_LSEEK:
        if (request->target_descriptor == 0 && request->argument == 0
            && request->command <= MICROS_VFS_SEEK_END) {
            return MICROS_VFS_RESULT_OK;
        }
        break;
    case MICROS_VFS_MESSAGE_FSYNC:
    case MICROS_VFS_MESSAGE_FCHDIR:
        if (request->target_descriptor == 0 && request->command == 0
            && request->argument == 0 && request->seek_offset == 0) {
            return MICROS_VFS_RESULT_OK;
        }
        break;
    case MICROS_VFS_MESSAGE_FTRUNCATE:
        if (request->target_descriptor == 0 && request->command == 0 && request->argument == 0) {
            return MICROS_VFS_RESULT_OK;
        }
        break;
    }
    return MICROS_VFS_RESULT_MALFORMED;
}

static enum micros_vfs_result fcntl_descriptor(
    struct micros_vfs_process_record *process, struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, struct micros_vfs_result_action *action
)
{
    switch ((enum micros_vfs_fcntl_command)request->command) {
    case MICROS_VFS_FCNTL_GETFD:
        action->descriptor = process->descriptor_flags[request->descriptor];
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_FCNTL_SETFD:
        process->descriptor_flags[request->descriptor] = (uint8_t)request->argument;
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_FCNTL_GETFL:
        action->descriptor = file->access | (file->open_flags & MICROS_VFS_STATUS_FLAGS_MASK);
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_FCNTL_SETFL:
        file->open_flags = (file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK)
            | (request->argument & MICROS_VFS_STATUS_SETTABLE_MASK);
        return MICROS_VFS_RESULT_OK;
    }
    return MICROS_VFS_RESULT_MALFORMED;
}

static enum micros_vfs_result seek_file(
    const struct micros_vfs_state *state, size_t process_slot,
    struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    int64_t base;
    const struct micros_vfs_vnode *node = NULL;

    switch ((enum micros_vfs_object_kind)file->kind) {
    case MICROS_VFS_OBJECT_CONSOLE:
    case MICROS_VFS_OBJECT_PIPE:
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
    case MICROS_VFS_OBJECT_SOCKET:
        return MICROS_VFS_RESULT_NOT_SEEKABLE;
    case MICROS_VFS_OBJECT_CHARDEV:
    case MICROS_VFS_OBJECT_VIRTUAL:
        return vfs_virtual_seek(state, process_slot, file, request, io, action);
    case MICROS_VFS_OBJECT_RAMFS:
        node = &state->vnodes[file->vnode - 1];
        break;
    case MICROS_VFS_OBJECT_NONE:
        break;
    }
    if (node == NULL) {
        return MICROS_VFS_RESULT_STATE;
    }
    if (vfs_mode_is_directory(node->mode)) {
        if (
            (enum micros_vfs_seek_whence)request->command == MICROS_VFS_SEEK_SET
            && request->seek_offset == 0
        ) {
            file->position = 0;
            action->position = 0;
            return MICROS_VFS_RESULT_OK;
        }
        return MICROS_VFS_RESULT_IS_DIRECTORY;
    }
    switch ((enum micros_vfs_seek_whence)request->command) {
    case MICROS_VFS_SEEK_SET:
        base = 0;
        break;
    case MICROS_VFS_SEEK_CUR:
        base = (int64_t)file->position;
        break;
    case MICROS_VFS_SEEK_END:
        base = (int64_t)node->size;
        break;
    default:
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (request->seek_offset < -base || request->seek_offset > INT64_MAX - base) {
        return MICROS_VFS_RESULT_RANGE;
    }
    file->position = (uint64_t)(base + request->seek_offset);
    action->position = file->position;
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result stat_file(
    struct micros_vfs_state *state, size_t process_slot,
    const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action, enum micros_vfs_core_error *error
)
{
    uint64_t backend_node = 0;

    switch ((enum micros_vfs_object_kind)file->kind) {
    case MICROS_VFS_OBJECT_RAMFS: {
        const struct micros_vfs_vnode *node = &state->vnodes[file->vnode - 1];

        action->mode = node->mode;
        action->transferred_count = node->size;
        action->position = node->node;
        action->uid = node->uid;
        action->gid = node->gid;
        backend_node = node->node;
        break;
    }
    case MICROS_VFS_OBJECT_CONSOLE:
        action->mode = MICROS_VFS_MODE_CHAR | 0600;
        action->position = 1;
        break;
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
        vfs_pty_fstat(state, file, action);
        break;
    case MICROS_VFS_OBJECT_PIPE: {
        const struct micros_vfs_pipe *pipe = &state->pipes[file->pipe - 1];

        if (pipe->vnode != 0) {
            const struct micros_vfs_vnode *node = &state->vnodes[pipe->vnode - 1];

            action->mode = node->mode;
            action->position = node->node;
            action->uid = node->uid;
            action->gid = node->gid;
            backend_node = node->node;
        } else {
            action->mode = MICROS_VFS_MODE_FIFO | 0600;
            action->position = file->pipe + 1U;
        }
        break;
    }
    case MICROS_VFS_OBJECT_SOCKET: {
        const struct micros_vfs_socket *sock = &state->sockets[file->socket - 1];

        action->mode = MICROS_VFS_MODE_SOCK | 0777;
        action->position = sock->bound_node != 0
            ? sock->bound_node : (uint64_t)file->socket + 1024U;
        break;
    }
    case MICROS_VFS_OBJECT_CHARDEV:
    case MICROS_VFS_OBJECT_VIRTUAL:
        vfs_virtual_fstat(state, process_slot, file, io, action);
        break;
    case MICROS_VFS_OBJECT_NONE:
    default:
        return MICROS_VFS_RESULT_STATE;
    }
    if (request->count != 0) {
        struct micros_vfs_ramfs_response meta;
        uint32_t nlink = 1U;

        vfs_zero_bytes(&meta, sizeof(meta));

        if (backend_node != 0) {
            enum micros_vfs_result meta_res = MICROS_VFS_RESULT_OK;

            if (state->pending.state != MICROS_VFS_PENDING_NONE) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
                return MICROS_VFS_RESULT_BUSY;
            }
            *error = vfs_namespace_query_stat_meta(state, backend_node, io, &meta, &meta_res);
            if (*error != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_RESULT_STATE;
            }
            if (meta_res != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(request, meta_res, action);
                return meta_res;
            }
            nlink = meta.count;
            if (file->kind == MICROS_VFS_OBJECT_RAMFS && vfs_node_is_9p(state, backend_node)) {
                const struct micros_vfs_vnode *refreshed = &state->vnodes[file->vnode - 1];

                action->mode = refreshed->mode;
                action->transferred_count = refreshed->size;
                action->uid = refreshed->uid;
                action->gid = refreshed->gid;
            }
        }
        uint32_t stat_dev = 0U;

        if (file->kind == MICROS_VFS_OBJECT_RAMFS) {
            stat_dev = (uint32_t)file->mount_id;
        } else if (file->kind == MICROS_VFS_OBJECT_PIPE
                   && state->pipes[file->pipe - 1].vnode != 0) {
            stat_dev = (uint32_t)file->pipe_mount_id;
        }
        *error = vfs_namespace_write_stat_info(
            request, io, action, nlink, meta.node, meta.file_size, meta.position, stat_dev
        );
        if (*error != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_RESULT_STATE;
        }
        return action->result;
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result fchdir_file(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file,
    const struct micros_vfs_io *io, enum micros_vfs_core_error *error
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_vnode *vnode;

    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        return MICROS_VFS_RESULT_BUSY;
    }
    if (file->kind != MICROS_VFS_OBJECT_RAMFS || file->vnode == 0) {
        return MICROS_VFS_RESULT_NOT_DIRECTORY;
    }
    vnode = &state->vnodes[file->vnode - 1];
    if (!vfs_mode_is_directory(vnode->mode)) {
        return MICROS_VFS_RESULT_NOT_DIRECTORY;
    }
    if ((file->access & MICROS_VFS_ACCESS_EXEC) == 0
        && !vfs_cred_check_permission(process, vnode->mode, vnode->uid, vnode->gid, MICROS_VFS_X_OK, false)) {
        return MICROS_VFS_RESULT_ACCESS;
    }
    if (process->working_directory_vnode != file->vnode) {
        size_t old_slot = process->working_directory_vnode - 1;

        if (vnode->local_reference_count == UINT32_MAX) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        ++vnode->local_reference_count;
        *error = vfs_release_vnode_reference(state, old_slot, io);
        if (*error != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_RESULT_STATE;
        }
        process->working_directory_vnode = file->vnode;
    }
    process->cwd_mount_id = (uint8_t)file->mount_id;
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result ftruncate_file(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    enum micros_vfs_core_error *error
)
{
    const struct micros_vfs_vnode *node;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;

    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        return MICROS_VFS_RESULT_BUSY;
    }
    if ((file->access & MICROS_VFS_ACCESS_WRITE) == 0) {
        return MICROS_VFS_RESULT_ACCESS;
    }
    switch ((enum micros_vfs_object_kind)file->kind) {
    case MICROS_VFS_OBJECT_CONSOLE:
    case MICROS_VFS_OBJECT_PIPE:
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
    case MICROS_VFS_OBJECT_SOCKET:
    case MICROS_VFS_OBJECT_CHARDEV:
    case MICROS_VFS_OBJECT_VIRTUAL:
        return MICROS_VFS_RESULT_NOT_SEEKABLE;
    case MICROS_VFS_OBJECT_RAMFS:
        if (vfs_mount_is_readonly(state, (uint8_t)file->mount_id)) {
            return MICROS_VFS_RESULT_READ_ONLY;
        }
        node = &state->vnodes[file->vnode - 1];
        break;
    case MICROS_VFS_OBJECT_NONE:
    default:
        return MICROS_VFS_RESULT_STATE;
    }
    if (vfs_mode_is_directory(node->mode)) {
        return MICROS_VFS_RESULT_IS_DIRECTORY;
    }
    if (request->seek_offset < 0) {
        return MICROS_VFS_RESULT_RANGE;
    }
    if ((uint64_t)request->seek_offset
        > state->process_rlimits[process_slot][MICROS_PM_RLIMIT_FSIZE].cur) {
        return MICROS_VFS_RESULT_FILE_TOO_LARGE;
    }
    if ((uint64_t)request->seek_offset > vfs_node_file_size_limit(state, node->node)) {
        return MICROS_VFS_RESULT_RANGE;
    }
    *error = vfs_namespace_truncate_node(
        state, node->node, (uint64_t)request->seek_offset, io, &result
    );
    return result;
}

static enum micros_vfs_result fsync_file(
    const struct micros_vfs_state *state, const struct micros_vfs_open_file *file,
    const struct micros_vfs_io *io, enum micros_vfs_core_error *error
)
{
    struct micros_vfs_ramfs_request req;
    struct micros_vfs_ramfs_response resp;

    vfs_zero_bytes(&resp, sizeof(resp));

    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        return MICROS_VFS_RESULT_BUSY;
    }
    switch ((enum micros_vfs_object_kind)file->kind) {
    case MICROS_VFS_OBJECT_CONSOLE:
    case MICROS_VFS_OBJECT_PIPE:
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
    case MICROS_VFS_OBJECT_SOCKET:
    case MICROS_VFS_OBJECT_CHARDEV:
        return MICROS_VFS_RESULT_NOT_SEEKABLE;
    case MICROS_VFS_OBJECT_VIRTUAL:
        if (vfs_blk_open_file_is_blkdev(file)) {
            enum micros_vfs_blk_dev_kind dk =
                file->virt_subkind == MICROS_VFS_VIRT_SUB_CRYPT ? MICROS_VFS_BLK_DEV_CRYPT
                : file->virt_subkind == MICROS_VFS_VIRT_SUB_VDISK ? MICROS_VFS_BLK_DEV_VDISK
                : file->virt_subkind == MICROS_VFS_VIRT_SUB_PART ? MICROS_VFS_BLK_DEV_PART
                : MICROS_VFS_BLK_DEV_LOOP;
            return vfs_blk_sync_dev_ex((struct micros_vfs_state *)state, io, dk, (uint8_t)file->special);
        }
        return MICROS_VFS_RESULT_NOT_SEEKABLE;
    case MICROS_VFS_OBJECT_RAMFS:
        break;
    case MICROS_VFS_OBJECT_NONE:
    default:
        return MICROS_VFS_RESULT_STATE;
    }
    if (vfs_node_is_tmpfs(state->vnodes[file->vnode - 1].node)) {
        uint8_t mid = vfs_tmpfs_node_mount_id(state->vnodes[file->vnode - 1].node);

        if (mid > 0U && mid < MICROS_VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_MFS_BLK) {
                const struct micros_vfs_mfs_blk_vol *vol =
                    &state->mfs_vols[state->mounts[mid].tmpfs_slot];

                return vfs_blk_sync_dev_ex(
                    (struct micros_vfs_state *)state, io,
                    (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
                );
            }
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_9P) {
                return vfs_9p_fsync(
                    (struct micros_vfs_state *)state, io, state->vnodes[file->vnode - 1].node
                );
            }
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_VFAT) {
                return vfs_vfat_fsync(
                    (struct micros_vfs_state *)state, io, state->vnodes[file->vnode - 1].node
                );
            }
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_EXT2) {
                return vfs_ext2_fsync(
                    (struct micros_vfs_state *)state, io, state->vnodes[file->vnode - 1].node
                );
            }
        }
        return MICROS_VFS_RESULT_OK;
    }
    if (!state->mfs_root) {
        return MICROS_VFS_RESULT_OK;
    }
    vfs_zero_bytes(&req, sizeof(req));
    req.operation = MICROS_VFS_RAMFS_FSYNC;
    req.node = state->vnodes[file->vnode - 1].node;
    if (io == NULL || io->ramfs_call == NULL
        || io->ramfs_call(io->context, &req, &resp) != MICROS_VFS_BACKEND_OK) {
        *error = MICROS_VFS_CORE_ERROR_INVARIANT;
        return MICROS_VFS_RESULT_STATE;
    }
    if (!vfs_ramfs_response_fields_are_zero(&resp)) {
        *error = MICROS_VFS_CORE_ERROR_INVARIANT;
        return MICROS_VFS_RESULT_STATE;
    }
    if (resp.result == MICROS_RAMFS_RESULT_OK) {
        return MICROS_VFS_RESULT_OK;
    }
    if (resp.failure == MICROS_VFS_RESULT_IO) {
        return MICROS_VFS_RESULT_IO;
    }
    if (resp.result == MICROS_RAMFS_RESULT_NO_SPACE) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    if (resp.result == MICROS_RAMFS_RESULT_RANGE) {
        return MICROS_VFS_RESULT_RANGE;
    }
    *error = MICROS_VFS_CORE_ERROR_INVARIANT;
    return MICROS_VFS_RESULT_STATE;
}

static enum micros_vfs_result fstatvfs_file(
    struct micros_vfs_state *state, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action, enum micros_vfs_core_error *error
)
{
    struct micros_vfs_statvfs sv;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    bool synthetic_dev = true;
    uint8_t mount_id = 0U;

    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
        return MICROS_VFS_RESULT_BUSY;
    }
    switch ((enum micros_vfs_object_kind)file->kind) {
    case MICROS_VFS_OBJECT_RAMFS:
        synthetic_dev = false;
        mount_id = (uint8_t)file->mount_id;
        break;
    case MICROS_VFS_OBJECT_PIPE:
        synthetic_dev = (state->pipes[file->pipe - 1].vnode == 0);
        if (!synthetic_dev) {
            mount_id = file->pipe_mount_id;
        }
        break;
    case MICROS_VFS_OBJECT_SOCKET:
        synthetic_dev = (state->sockets[file->socket - 1].bound_node == 0);
        if (!synthetic_dev && vfs_node_is_tmpfs(state->sockets[file->socket - 1].bound_node)) {
            mount_id = vfs_tmpfs_node_mount_id(state->sockets[file->socket - 1].bound_node);
        }
        break;
    case MICROS_VFS_OBJECT_CONSOLE:
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
    case MICROS_VFS_OBJECT_CHARDEV:
    case MICROS_VFS_OBJECT_VIRTUAL:
        synthetic_dev = true;
        break;
    case MICROS_VFS_OBJECT_NONE:
    default:
        return MICROS_VFS_RESULT_STATE;
    }
    *error = vfs_namespace_query_statvfs(state, io, synthetic_dev, mount_id, &sv, &result);
    if (*error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        return result;
    }
    if (io == NULL || io->client_copy == NULL) {
        *error = MICROS_VFS_CORE_ERROR_INVARIANT;
        return MICROS_VFS_RESULT_STATE;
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
            *error = MICROS_VFS_CORE_ERROR_INVARIANT;
            return MICROS_VFS_RESULT_STATE;
        }
        if (cr == MICROS_VFS_CLIENT_REJECTED) {
            return MICROS_VFS_RESULT_GRANT;
        }
    }
    action->transferred_count = sizeof(sv);
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_core_error vfs_descriptor_handle_request(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_open_file *file;
    size_t slot;
    enum micros_vfs_core_error error = MICROS_VFS_CORE_OK;
    enum micros_vfs_result result = validate_descriptor_request(request);

    if (result == MICROS_VFS_RESULT_OK) {
        result = vfs_resolve_descriptor(state, process_slot, request->descriptor, &slot, &file);
    }
    vfs_prepare_result(request, result, action);
    if (result != MICROS_VFS_RESULT_OK) {
        return MICROS_VFS_CORE_OK;
    }
    switch (request->type) {
    case MICROS_VFS_MESSAGE_DUP:
    case MICROS_VFS_MESSAGE_DUP2:
        result = duplicate(state, process_slot, slot, request, io, action, &error);
        break;
    case MICROS_VFS_MESSAGE_FCNTL:
        result = fcntl_descriptor(&state->processes[process_slot], file, request, action);
        break;
    case MICROS_VFS_MESSAGE_LSEEK:
        result = seek_file(state, process_slot, file, request, io, action);
        break;
    case MICROS_VFS_MESSAGE_FSTAT:
        result = stat_file(state, process_slot, file, request, io, action, &error);
        break;
    case MICROS_VFS_MESSAGE_FTRUNCATE:
        result = ftruncate_file(state, process_slot, file, request, io, &error);
        break;
    case MICROS_VFS_MESSAGE_FSYNC:
        result = fsync_file(state, file, io, &error);
        break;
    case MICROS_VFS_MESSAGE_FSTATVFS:
        result = fstatvfs_file(state, file, request, io, action, &error);
        break;
    case MICROS_VFS_MESSAGE_FCHDIR:
        result = fchdir_file(state, process_slot, file, io, &error);
        break;
    default:
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    action->result = result;
    return error;
}
