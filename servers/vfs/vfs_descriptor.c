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
        || request->path_length != 0 || request->open_flags != 0 || request->mode != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    for (slot = 0; slot < MICROS_VFS_PIPE_CAPACITY; ++slot) {
        if (state->pipes[slot].reader == 0 && state->pipes[slot].writer == 0) {
            break;
        }
    }
    if (slot == MICROS_VFS_PIPE_CAPACITY
        || !vfs_find_free_descriptor(process, 0, &descriptors[0])
        || !vfs_find_free_descriptor(process, descriptors[0] + 1, &descriptors[1])
        || !vfs_find_free_open_files(state, 2, files)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
        return MICROS_VFS_CORE_OK;
    }
    for (size_t end = 0; end < 2; ++end) {
        uint32_t access = end == 0 ? MICROS_VFS_ACCESS_READ : MICROS_VFS_ACCESS_WRITE;

        state->open_files[files[end]] = (struct micros_vfs_open_file){
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_PIPE,
            .access = access,
            .open_flags = access,
            .reference_count = 1,
            .pipe = (uint16_t)(slot + 1),
        };
        process->descriptors[descriptors[end]] = (uint16_t)(files[end] + 1);
        process->descriptor_flags[descriptors[end]] = (uint8_t)request->argument;
    }
    state->pipes[slot].reader = (uint16_t)(files[0] + 1);
    state->pipes[slot].writer = (uint16_t)(files[1] + 1);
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

    if ((request->argument & ~MICROS_VFS_FD_DEFINED_MASK) != 0) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (request->type == MICROS_VFS_MESSAGE_DUP) {
        if (target >= MICROS_VFS_DESCRIPTOR_CAPACITY) {
            return MICROS_VFS_RESULT_RANGE;
        }
        if (!vfs_find_free_descriptor(process, target, &target)) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
    } else if (target >= MICROS_VFS_DESCRIPTOR_CAPACITY) {
        return MICROS_VFS_RESULT_DESCRIPTOR;
    }
    if (target == request->descriptor) {
        action->descriptor = (uint32_t)target;
        return MICROS_VFS_RESULT_OK;
    }
    uint16_t prior = process->descriptors[target];
    if (prior != reference) {
        if (source->reference_count == UINT32_MAX) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        if (prior != 0) {
            if (state->open_files[prior - 1].kind != MICROS_VFS_OBJECT_PIPE
                && state->pending.state != MICROS_VFS_PENDING_NONE) {
                return MICROS_VFS_RESULT_BUSY;
            }
            *error = vfs_close_descriptor(state, process_slot, (uint32_t)target, io);
            if (*error != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_RESULT_STATE;
            }
        }
        process->descriptors[target] = reference;
        ++source->reference_count;
    }
    process->descriptor_flags[target] = (uint8_t)request->argument;
    action->descriptor = (uint32_t)target;
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result fcntl_descriptor(
    struct micros_vfs_process_record *process, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, struct micros_vfs_result_action *action
)
{
    switch ((enum micros_vfs_fcntl_command)request->command) {
    case MICROS_VFS_FCNTL_GETFD:
        if (request->argument == 0) {
            action->descriptor = process->descriptor_flags[request->descriptor];
            return MICROS_VFS_RESULT_OK;
        }
        break;
    case MICROS_VFS_FCNTL_SETFD:
        if ((request->argument & ~MICROS_VFS_FD_DEFINED_MASK) == 0) {
            process->descriptor_flags[request->descriptor] = (uint8_t)request->argument;
            return MICROS_VFS_RESULT_OK;
        }
        break;
    case MICROS_VFS_FCNTL_GETFL:
        if (request->argument == 0) {
            action->descriptor = file->access;
            return MICROS_VFS_RESULT_OK;
        }
        break;
    }
    return MICROS_VFS_RESULT_MALFORMED;
}

static enum micros_vfs_result seek_file(
    const struct micros_vfs_state *state, struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, struct micros_vfs_result_action *action
)
{
    int64_t base;
    const struct micros_vfs_vnode *node = NULL;

    if (request->command > MICROS_VFS_SEEK_END) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    switch (file->kind) {
    case MICROS_VFS_OBJECT_CONSOLE:
    case MICROS_VFS_OBJECT_PIPE:
        return MICROS_VFS_RESULT_NOT_SEEKABLE;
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
    const struct micros_vfs_state *state, const struct micros_vfs_open_file *file,
    struct micros_vfs_result_action *action
)
{
    switch (file->kind) {
    case MICROS_VFS_OBJECT_RAMFS: {
        const struct micros_vfs_vnode *node = &state->vnodes[file->vnode - 1];

        action->mode = node->mode;
        action->transferred_count = node->size;
        action->position = node->node;
        return MICROS_VFS_RESULT_OK;
    }
    case MICROS_VFS_OBJECT_CONSOLE:
        action->mode = MICROS_VFS_MODE_CHAR | 0600;
        action->position = 1;
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_OBJECT_PIPE:
        action->mode = MICROS_VFS_MODE_FIFO | 0600;
        action->position = file->pipe + 1U;
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_OBJECT_NONE:
        break;
    }
    return MICROS_VFS_RESULT_STATE;
}

enum micros_vfs_core_error vfs_descriptor_handle_request(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_open_file *file;
    size_t slot;
    enum micros_vfs_core_error error = MICROS_VFS_CORE_OK;
    enum micros_vfs_result result;

    if (request->grant != 0 || request->grant_offset != 0 || request->path_length != 0
        || request->count != 0 || request->open_flags != 0 || request->mode != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    result = vfs_resolve_descriptor(state, process_slot, request->descriptor, &slot, &file);
    vfs_prepare_result(request, result, action);
    if (result != MICROS_VFS_RESULT_OK) {
        return MICROS_VFS_CORE_OK;
    }
    switch (request->type) {
    case MICROS_VFS_MESSAGE_DUP:
    case MICROS_VFS_MESSAGE_DUP2:
        result = request->command == 0 && request->seek_offset == 0
            ? duplicate(state, process_slot, slot, request, io, action, &error)
            : MICROS_VFS_RESULT_MALFORMED;
        break;
    case MICROS_VFS_MESSAGE_FCNTL:
        result = request->target_descriptor == 0 && request->seek_offset == 0
            ? fcntl_descriptor(&state->processes[process_slot], file, request, action)
            : MICROS_VFS_RESULT_MALFORMED;
        break;
    case MICROS_VFS_MESSAGE_LSEEK:
        result = request->target_descriptor == 0 && request->argument == 0
            ? seek_file(state, file, request, action) : MICROS_VFS_RESULT_MALFORMED;
        break;
    case MICROS_VFS_MESSAGE_FSTAT:
        result = request->target_descriptor == 0 && request->command == 0
                && request->argument == 0 && request->seek_offset == 0
            ? stat_file(state, file, action) : MICROS_VFS_RESULT_MALFORMED;
        break;
    default:
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    action->result = result;
    return error;
}
