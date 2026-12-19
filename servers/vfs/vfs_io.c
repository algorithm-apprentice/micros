#include "servers/vfs/vfs_internal.h"
#include "micros/vm_dynamic.h"

static uint32_t vfs_read_u32_le(const uint8_t *bytes)
{
    return (
        (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24
    );
}

static uint64_t vfs_read_u64_le(const uint8_t *bytes)
{
    uint64_t value = 0;
    size_t index;

    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)bytes[index] << (index * 8);
    }
    return value;
}

static void vfs_write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void vfs_write_u16_le(uint8_t *bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static void vfs_write_u64_le(uint8_t *bytes, uint64_t value)
{
    for (size_t index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static uint8_t vfs_mode_to_dtype(uint32_t mode)
{
    switch (mode & MICROS_RAMFS_MODE_TYPE_MASK) {
    case MICROS_RAMFS_MODE_REGULAR: return 8U;
    case MICROS_RAMFS_MODE_DIRECTORY: return 4U;
    case MICROS_VFS_MODE_FIFO: return 1U;
    case MICROS_VFS_MODE_CHAR: return 2U;
    case MICROS_VFS_MODE_BLOCK: return 6U;
    case MICROS_VFS_MODE_SYMLINK: return 10U;
    case MICROS_VFS_MODE_SOCK: return 12U;
    default: return 0U;
    }
}

static bool map_read_failure(const struct micros_vfs_ramfs_response *response)
{
    if (!vfs_ramfs_response_fields_are_zero(response)) {
        return false;
    }
    return response->failure != MICROS_VFS_RESULT_OK;
}

static bool map_write_result(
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
    case MICROS_RAMFS_RESULT_NO_SPACE:
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return true;
    case MICROS_RAMFS_RESULT_RANGE:
        *result = MICROS_VFS_RESULT_RANGE;
        return true;
    case MICROS_RAMFS_RESULT_BAD_TYPE:
    case MICROS_RAMFS_RESULT_BAD_VERSION:
    case MICROS_RAMFS_RESULT_MALFORMED:
    case MICROS_RAMFS_RESULT_CALLER:
    case MICROS_RAMFS_RESULT_STATE:
    case MICROS_RAMFS_RESULT_NODE:
    case MICROS_RAMFS_RESULT_NOT_FOUND:
    case MICROS_RAMFS_RESULT_EXISTS:
    case MICROS_RAMFS_RESULT_NOT_DIRECTORY:
    case MICROS_RAMFS_RESULT_IS_DIRECTORY:
    case MICROS_RAMFS_RESULT_GRANT:
    case MICROS_RAMFS_RESULT_SYMLINK:
    case MICROS_RAMFS_RESULT_NOT_EMPTY:
    case MICROS_RAMFS_RESULT_REFERENCE:
    case MICROS_RAMFS_RESULT_OK:
        return false;
    }
    return false;
}

enum micros_vfs_core_error vfs_io_handle_close(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_open_file *open_file;
    enum micros_vfs_result result;
    size_t open_file_slot;

    if (
        request->grant != 0
        || request->grant_offset != 0
        || request->count != 0
        || request->path_length != 0
        || request->open_flags != 0
        || request->mode != 0
    ) {
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_MALFORMED,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    result = vfs_resolve_descriptor(
        state,
        process_slot,
        request->descriptor,
        &open_file_slot,
        &open_file
    );
    if (result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (open_file->kind != MICROS_VFS_OBJECT_PIPE && !vfs_kind_is_pty(open_file->kind)
        && open_file->kind != MICROS_VFS_OBJECT_SOCKET
        && open_file->kind != MICROS_VFS_OBJECT_CHARDEV
        && open_file->kind != MICROS_VFS_OBJECT_VIRTUAL
        && state->pending.state != MICROS_VFS_PENDING_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_close_descriptor(state, process_slot, request->descriptor, io) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

static uint64_t io_node_file_size_limit(const struct micros_vfs_state *state, uint64_t node)
{
    return vfs_node_file_size_limit(state, node);
}

static enum micros_vfs_core_error prepare_regular_read_transfer(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_request *ramfs_request,
    micros_grant_t *grant,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    if (
        vfs_validate_application_range(
            request,
            io,
            MICROS_GRANT_PERMISSION_WRITE,
            result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (vfs_node_is_tmpfs(ramfs_request->node)) {
        *grant = MICROS_GRANT_NONE;
        ramfs_request->direct_buf = state->backend_page;
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->ramfs_endpoint,
            state->backend_page,
            request->count,
            MICROS_GRANT_PERMISSION_WRITE,
            grant,
            result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    ramfs_request->grant = *grant;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error call_regular_read_backend(
    struct micros_vfs_state *state,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *ramfs_request,
    micros_grant_t grant,
    struct micros_vfs_ramfs_response *response
)
{
    struct micros_vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];

    bool called = vfs_backend_call(state, io, ramfs_request, response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result != MICROS_RAMFS_RESULT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        return map_read_failure(response)
            ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_node_is_9p(state, vnode->node)) {
        if (
            response->node != 0
            || response->mode != 0
            || response->file_size > io_node_file_size_limit(state, vnode->node)
            || response->count > request->count
            || response->position != open_file->position + response->count
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vnode->size = response->file_size;
        return MICROS_VFS_CORE_OK;
    }
    if (
        response->node != 0
        || response->mode != 0
        || response->file_size != vnode->size
        || response->count
            != (
                request->count < vnode->size - open_file->position
                    ? request->count
                    : vnode->size - open_file->position
            )
        || response->position
            != open_file->position + response->count
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error commit_regular_read(
    struct micros_vfs_state *state,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_response *response,
    struct micros_vfs_result_action *action
)
{
    if (response->count != 0) {
        enum micros_vfs_client_result copy_result;

        if (io->client_copy == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        copy_result = io->client_copy(
            io->context,
            MICROS_VFS_CLIENT_TO_APPLICATION,
            request->source,
            request->grant,
            request->grant_offset,
            state->backend_page,
            response->count
        );
        if (copy_result == MICROS_VFS_CLIENT_REJECTED) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(
                request,
                MICROS_VFS_RESULT_GRANT,
                action
            );
            return MICROS_VFS_CORE_OK;
        }
        if (copy_result != MICROS_VFS_CLIENT_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    open_file->position = response->position;
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = response->count;
    action->position = response->position;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error sync_regular_vnode(
    const struct micros_vfs_state *state,
    const struct micros_vfs_vnode *vnode,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result_out
)
{
    struct micros_vfs_ramfs_request req;
    struct micros_vfs_ramfs_response resp;

    vfs_zero_bytes(&req, sizeof(req));
    req.operation = MICROS_VFS_RAMFS_FSYNC;
    req.node = vnode->node;
    vfs_zero_bytes(&resp, sizeof(resp));

    *result_out = MICROS_VFS_RESULT_OK;
    if (vfs_node_is_tmpfs(vnode->node)) {
        uint8_t mid = vfs_tmpfs_node_mount_id(vnode->node);

        if (mid > 0U && mid < MICROS_VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_MFS_BLK) {
                const struct micros_vfs_mfs_blk_vol *vol =
                    &state->mfs_vols[state->mounts[mid].tmpfs_slot];

                *result_out = vfs_blk_sync_dev_ex(
                    (struct micros_vfs_state *)state, io,
                    (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
                );
            } else if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_9P) {
                *result_out = vfs_9p_fsync((struct micros_vfs_state *)state, io, vnode->node);
            } else if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_VFAT) {
                *result_out = vfs_vfat_fsync((struct micros_vfs_state *)state, io, vnode->node);
            } else if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_EXT2) {
                *result_out = vfs_ext2_fsync((struct micros_vfs_state *)state, io, vnode->node);
            }
        }
        return MICROS_VFS_CORE_OK;
    }
    if (!state->mfs_root) {
        return MICROS_VFS_CORE_OK;
    }
    if (
        io == NULL
        || io->ramfs_call == NULL
        || io->ramfs_call(io->context, &req, &resp) != MICROS_VFS_BACKEND_OK
        || !vfs_ramfs_response_fields_are_zero(&resp)
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (resp.result == MICROS_RAMFS_RESULT_OK) {
        return MICROS_VFS_CORE_OK;
    }
    if (resp.failure == MICROS_VFS_RESULT_IO) {
        *result_out = MICROS_VFS_RESULT_IO;
        return MICROS_VFS_CORE_OK;
    }
    if (resp.result == MICROS_RAMFS_RESULT_NO_SPACE) {
        *result_out = MICROS_VFS_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    if (resp.result == MICROS_RAMFS_RESULT_RANGE) {
        *result_out = MICROS_VFS_RESULT_RANGE;
        return MICROS_VFS_CORE_OK;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

enum micros_vfs_core_error vfs_io_handle_regular_read(
    struct micros_vfs_state *state,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    micros_grant_t grant = MICROS_GRANT_NONE;

    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_READ;
    ramfs_request.node = vnode->node;
    ramfs_request.file_offset = open_file->position;
    ramfs_request.count = request->count;
    ramfs_request.file_size = vnode->size;
    vfs_zero_bytes(&response, sizeof(response));

    if (
        (open_file->open_flags & MICROS_VFS_OPEN_RSYNC) != 0
        && (open_file->open_flags & (MICROS_VFS_OPEN_SYNC | MICROS_VFS_OPEN_DSYNC)) != 0
    ) {
        error = sync_regular_vnode(state, vnode, io, &result);
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        if (result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    if (open_file->position >= vnode->size) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->position = open_file->position;
        return MICROS_VFS_CORE_OK;
    }
    error = prepare_regular_read_transfer(
        state,
        request,
        io,
        &ramfs_request,
        &grant,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    error = call_regular_read_backend(
        state,
        open_file,
        request,
        io,
        &ramfs_request,
        grant,
        &response
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (response.failure != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, response.failure, action);
        return MICROS_VFS_CORE_OK;
    }
    return commit_regular_read(
        state,
        open_file,
        request,
        io,
        &response,
        action
    );
}

enum micros_vfs_core_error vfs_io_handle_regular_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];
    uint64_t write_offset = (open_file->open_flags & MICROS_VFS_OPEN_APPEND) != 0
        ? vnode->size : open_file->position;
    uint64_t fsize_limit =
        state->process_rlimits[process_slot][MICROS_PM_RLIMIT_FSIZE].cur;
    uint32_t write_count = request->count;
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_result result;
    enum micros_vfs_client_result copy_result;
    micros_grant_t grant = MICROS_GRANT_NONE;
    uint64_t expected_position;
    uint64_t expected_size;

    vfs_zero_bytes(&response, sizeof(response));
    if (vfs_mount_is_readonly(state, (uint8_t)open_file->mount_id)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (write_count > 0 && fsize_limit != MICROS_PM_RLIM_INFINITY) {
        if (write_offset >= fsize_limit) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_FILE_TOO_LARGE, action);
            return MICROS_VFS_CORE_OK;
        }
        if ((uint64_t)write_count > fsize_limit - write_offset) {
            write_count = (uint32_t)(fsize_limit - write_offset);
        }
    }
    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_WRITE;
    ramfs_request.node = vnode->node;
    ramfs_request.file_offset = write_offset;
    ramfs_request.count = write_count;
    ramfs_request.file_size = vnode->size;
    if (
        io == NULL
        || io->client_copy == NULL
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE
    ) {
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
        write_count
    );
    if (copy_result == MICROS_VFS_CLIENT_REJECTED) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_GRANT,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (copy_result != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    /* Backends still check the write extent after their ordinary admission. */
    if (write_offset > vfs_node_file_size_limit(state, vnode->node)) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_node_is_tmpfs(vnode->node)) {
        ramfs_request.direct_buf = state->backend_page;
        grant = MICROS_GRANT_NONE;
    } else {
        if (
            vfs_create_backend_grant(
                state,
                io,
                state->ramfs_endpoint,
                state->backend_page,
                write_count,
                MICROS_GRANT_PERMISSION_READ,
                &grant,
                &result
            ) != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (result != MICROS_VFS_RESULT_OK) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        ramfs_request.grant = grant;
    }
    bool called = vfs_backend_call(state, io, &ramfs_request, &response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    if (response.result != MICROS_RAMFS_RESULT_OK) {
        if (!map_write_result(&response, &result)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        UINT64_MAX - write_offset < write_count
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    expected_position = write_offset + write_count;
    expected_size = vnode->size < expected_position
        ? expected_position
        : vnode->size;
    if (
        response.node != 0
        || response.mode != 0
        || response.count != write_count
        || response.position != expected_position
        || (!vfs_node_is_9p(state, vnode->node) && response.file_size != expected_size)
        || (vfs_node_is_9p(state, vnode->node) && response.file_size < expected_position)
        || response.file_size > io_node_file_size_limit(state, vnode->node)
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vnode->size = response.file_size;
    open_file->position = response.position;
    if ((open_file->open_flags & (MICROS_VFS_OPEN_SYNC | MICROS_VFS_OPEN_DSYNC)) != 0) {
        enum micros_vfs_result sync_result = MICROS_VFS_RESULT_OK;
        enum micros_vfs_core_error sync_error =
            sync_regular_vnode(state, vnode, io, &sync_result);

        if (sync_error != MICROS_VFS_CORE_OK) {
            return sync_error;
        }
        if (sync_result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, sync_result, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = response.count;
    action->position = response.position;
    return MICROS_VFS_CORE_OK;
}

static size_t backend_directory_record_size(
    const struct micros_vfs_state *state,
    bool is_tmpfs,
    bool posix_mode
)
{
    if (is_tmpfs || !state->mfs_root) {
        return MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
    }
    return posix_mode ? MICROS_MFS_DIRENT_EXT_SIZE : MICROS_MFS_DIRENT_SIZE;
}

static bool valid_ramfs_directory_record(
    bool is_tmpfs, const uint8_t *source, uint32_t mode, uint32_t name_length
)
{
    uint64_t handle = vfs_read_u64_le(&source[0]);

    return (is_tmpfs ? vfs_node_is_tmpfs(handle) : vfs_ramfs_handle_is_canonical(handle))
        && (vfs_mode_is_canonical(mode) || vfs_mode_is_symlink(mode))
        && name_length <= MICROS_RAMFS_NAME_MAX
        && vfs_bytes_are_zero(&source[16 + name_length], MICROS_RAMFS_NAME_MAX - name_length)
        && vfs_bytes_are_zero(&source[76], MICROS_RAMFS_DIRECTORY_RECORD_SIZE - 76);
}

static uint32_t mfs_directory_mode(uint32_t type)
{
    switch (type) {
    case MICROS_MFS_DTYPE_REG: return MICROS_MFS_MODE_REGULAR;
    case MICROS_MFS_DTYPE_DIR: return MICROS_MFS_MODE_DIRECTORY;
    case MICROS_MFS_DTYPE_SYMLINK: return MICROS_VFS_MODE_SYMLINK;
    case MICROS_MFS_DTYPE_FIFO: return MICROS_VFS_MODE_FIFO;
    case MICROS_MFS_DTYPE_SOCK: return MICROS_VFS_MODE_SOCK;
    default: return 0;
    }
}

static bool parse_backend_directory_record(
    const struct micros_vfs_state *state,
    bool is_tmpfs,
    bool posix_mode,
    const uint8_t *source,
    uint64_t *ino_out,
    uint32_t *mode_out,
    const uint8_t **name_out,
    uint32_t *name_length_out
)
{
    uint64_t ino;
    uint32_t mode;
    uint32_t name_length;
    const uint8_t *name;

    if (!is_tmpfs && state->mfs_root) {
        uint32_t inode = vfs_read_u32_le(source);
        uint32_t fields;

        if (posix_mode) {
            uint32_t generation = vfs_read_u32_le(source + 4);
            uint32_t reserved = vfs_read_u32_le(source + 12);

            fields = vfs_read_u32_le(source + 8);
            mode = mfs_directory_mode(fields >> 16);
            name_length = fields & UINT16_MAX;
            name = source + 16;
            if (inode == 0 || inode >= MICROS_MFS_INODE_CAPACITY || generation == 0
                || reserved != 0 || mode == 0 || name_length > MICROS_MFS_NAME_MAX
                || !vfs_bytes_are_zero(name + name_length, MICROS_MFS_NAME_MAX - name_length)) {
                return false;
            }
            ino = ((uint64_t)generation << 32) | (uint64_t)(inode - 1U);
        } else {
            fields = vfs_read_u32_le(source + 4);
            mode = mfs_directory_mode(fields >> 16);
            name_length = fields & UINT16_MAX;
            name = source + 8;
            if (inode == 0 || inode >= MICROS_MFS_INODE_CAPACITY || mode == 0
                || name_length > MICROS_MFS_NAME_MAX
                || !vfs_bytes_are_zero(name + name_length, MICROS_MFS_NAME_MAX - name_length)) {
                return false;
            }
            ino = 0;
        }
    } else {
        ino = vfs_read_u64_le(source);
        mode = vfs_read_u32_le(source + 8);
        name_length = vfs_read_u32_le(source + 12);
        name = source + 16;
        if (!valid_ramfs_directory_record(is_tmpfs, source, mode, name_length)) {
            return false;
        }
    }
    if (name_length == 0 || name_length > MICROS_VFS_NAME_MAX) {
        return false;
    }
    for (size_t i = 0; i < name_length; ++i) {
        if (name[i] == 0 || name[i] == '/') {
            return false;
        }
    }
    *ino_out = ino;
    *mode_out = mode;
    *name_out = name;
    *name_length_out = name_length;
    return true;
}

static bool translate_directory_record(
    const struct micros_vfs_state *state, bool is_tmpfs, const uint8_t *source, uint8_t *destination
)
{
    uint64_t ino = 0;
    uint32_t mode = 0;
    const uint8_t *name = NULL;
    uint32_t name_length = 0;

    if (!parse_backend_directory_record(state, is_tmpfs, false, source, &ino, &mode, &name, &name_length)) {
        return false;
    }
    vfs_zero_bytes(destination, MICROS_VFS_DIRECTORY_RECORD_SIZE);
    vfs_write_u32_le(destination, MICROS_VFS_DIRECTORY_RECORD_SIZE);
    vfs_write_u32_le(destination + 4, mode);
    vfs_write_u32_le(destination + 8, name_length);
    vfs_copy_bytes(destination + 16, name, name_length);
    return true;
}

static enum micros_vfs_core_error translate_directory_records(
    struct micros_vfs_state *state,
    bool is_tmpfs,
    size_t backend_count,
    size_t *application_count
)
{
    size_t backend_offset;
    size_t application_offset = 0;
    size_t record_size = backend_directory_record_size(state, is_tmpfs, false);

    if (
        backend_count > MICROS_VFS_TRANSFER_MAX
        || backend_count % record_size != 0
        || backend_count / record_size > MICROS_VFS_TRANSFER_MAX / MICROS_VFS_DIRECTORY_RECORD_SIZE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    for (
        backend_offset = 0;
        backend_offset < backend_count;
        backend_offset += record_size
    ) {
        const uint8_t *source =
            &state->backend_page[backend_offset];
        uint8_t *destination =
            &state->client_page[application_offset];
        if (!translate_directory_record(state, is_tmpfs, source, destination)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        application_offset += MICROS_VFS_DIRECTORY_RECORD_SIZE;
    }
    *application_count = application_offset;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error translate_posix_directory_records(
    struct micros_vfs_state *state,
    bool is_tmpfs,
    size_t backend_count,
    size_t max_bytes,
    size_t *application_count,
    bool *too_small
)
{
    size_t backend_offset;
    size_t application_offset = 0;
    size_t record_size = backend_directory_record_size(state, is_tmpfs, true);

    *too_small = false;
    *application_count = 0;
    if (backend_count > MICROS_VFS_TRANSFER_MAX || backend_count % record_size != 0) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    for (
        backend_offset = 0;
        backend_offset < backend_count;
        backend_offset += record_size
    ) {
        const uint8_t *source = &state->backend_page[backend_offset];
        uint64_t ino = 0;
        uint32_t mode = 0;
        const uint8_t *name = NULL;
        uint32_t name_length = 0;
        size_t reclen;

        if (!parse_backend_directory_record(
                state, is_tmpfs, true, source, &ino, &mode, &name, &name_length
            )) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        reclen = (MICROS_VFS_POSIX_DENT_HEADER_SIZE + (size_t)name_length + 1U
                  + (MICROS_VFS_POSIX_DENT_ALIGN - 1U))
            & ~(size_t)(MICROS_VFS_POSIX_DENT_ALIGN - 1U);
        if (reclen > max_bytes - application_offset) {
            if (application_offset == 0) {
                *too_small = true;
                return MICROS_VFS_CORE_OK;
            }
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        uint8_t *dst = &state->client_page[application_offset];

        vfs_zero_bytes(dst, reclen);
        vfs_write_u64_le(dst, ino);
        vfs_write_u16_le(dst + 8, (uint16_t)reclen);
        dst[10] = vfs_mode_to_dtype(mode);
        vfs_copy_bytes(dst + 11, name, name_length);
        dst[11 + name_length] = 0;
        application_offset += reclen;
    }
    *application_count = application_offset;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error prepare_getdents_transfer(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_request *ramfs_request,
    size_t *backend_count,
    micros_grant_t *grant,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    bool posix_mode = (request->flags & MICROS_VFS_GETDENTS_POSIX) != 0;
    bool is_tmpfs = vfs_node_is_tmpfs(ramfs_request->node);
    size_t rec_size = backend_directory_record_size(state, is_tmpfs, posix_mode);
    size_t record_capacity;
    size_t maximum = MICROS_VFS_TRANSFER_MAX / rec_size;

    if (posix_mode) {
        record_capacity = request->count >= MICROS_VFS_POSIX_DENT_MAX_SIZE
            ? (request->count / MICROS_VFS_POSIX_DENT_MAX_SIZE)
            : 1U;
    } else {
        record_capacity = request->count / MICROS_VFS_DIRECTORY_RECORD_SIZE;
    }
    if (record_capacity > maximum) {
        record_capacity = maximum;
    }
    *backend_count = record_capacity * rec_size;
    if (request->count != 0) {
        if (
            vfs_validate_application_range(
                request,
                io,
                MICROS_GRANT_PERMISSION_WRITE,
                result
            ) != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (*result != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, *result, action);
            return MICROS_VFS_CORE_OK;
        }
    } else {
        *result = MICROS_VFS_RESULT_OK;
    }
    state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    if (is_tmpfs) {
        *grant = MICROS_GRANT_NONE;
        ramfs_request->direct_buf = state->backend_page;
        ramfs_request->count = (uint32_t)*backend_count;
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->ramfs_endpoint,
            state->backend_page,
            *backend_count,
            MICROS_GRANT_PERMISSION_WRITE,
            grant,
            result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    ramfs_request->grant = *grant;
    ramfs_request->count = (uint32_t)*backend_count;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error call_getdents_backend(
    struct micros_vfs_state *state,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *ramfs_request,
    size_t backend_count,
    micros_grant_t grant,
    struct micros_vfs_ramfs_response *response
)
{
    bool posix_mode = (ramfs_request->attr_mask & MICROS_MFS_GETDENTS_FLAG_EXT) != 0;
    bool is_tmpfs = vfs_node_is_tmpfs(ramfs_request->node);
    bool called = vfs_backend_call(state, io, ramfs_request, response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result != MICROS_RAMFS_RESULT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        return map_read_failure(response)
            ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        response->node != 0
        || response->file_size != 0
        || response->mode != 0
        || response->count > backend_count
        || (
            response->count
                % backend_directory_record_size(state, is_tmpfs, posix_mode)
        ) != 0
        || response->position <= open_file->position
        || response->position > vfs_node_directory_end(state, ramfs_request->node)
        || (
            response->count == 0
            && response->position
                != vfs_node_directory_end(state, ramfs_request->node)
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error copy_getdents_records(
    struct micros_vfs_state *state,
    bool is_tmpfs,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    size_t backend_count,
    size_t *application_count,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    bool posix_mode = (request->flags & MICROS_VFS_GETDENTS_POSIX) != 0;
    enum micros_vfs_client_result copy_result;

    if (posix_mode) {
        bool too_small = false;

        if (translate_posix_directory_records(
                state, is_tmpfs, backend_count, request->count, application_count, &too_small
            ) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (too_small) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            *result = MICROS_VFS_RESULT_RANGE;
            vfs_prepare_result(request, *result, action);
            return MICROS_VFS_CORE_OK;
        }
    } else if (
        translate_directory_records(
            state,
            is_tmpfs,
            backend_count,
            application_count
        ) != MICROS_VFS_CORE_OK
        || *application_count > request->count
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (*application_count == 0) {
        return MICROS_VFS_CORE_OK;
    }
    if (io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    copy_result = io->client_copy(
        io->context,
        MICROS_VFS_CLIENT_TO_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        state->client_page,
        *application_count
    );
    if (copy_result == MICROS_VFS_CLIENT_REJECTED) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_GRANT;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (copy_result != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_io_handle_getdents(
    struct micros_vfs_state *state,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    bool posix_mode = (request->flags & MICROS_VFS_GETDENTS_POSIX) != 0;
    struct micros_vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];
    struct micros_vfs_ramfs_request ramfs_request;
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    micros_grant_t grant = MICROS_GRANT_NONE;
    size_t backend_count;
    size_t application_count;

    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = MICROS_VFS_RAMFS_GETDENTS;
    ramfs_request.node = vnode->node;
    ramfs_request.cursor = open_file->position;
    ramfs_request.attr_mask = (state->mfs_root && posix_mode) ? MICROS_MFS_GETDENTS_FLAG_EXT : 0U;
    vfs_zero_bytes(&response, sizeof(response));

    if (open_file->position == vfs_node_directory_end(state, vnode->node)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        if (posix_mode) {
            action->mode = MICROS_VFS_GETDENTS_POSIX;
        }
        action->position = open_file->position;
        return MICROS_VFS_CORE_OK;
    }
    error = prepare_getdents_transfer(
        state,
        request,
        io,
        &ramfs_request,
        &backend_count,
        &grant,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    error = call_getdents_backend(
        state,
        open_file,
        io,
        &ramfs_request,
        backend_count,
        grant,
        &response
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (response.failure != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, response.failure, action);
        return MICROS_VFS_CORE_OK;
    }
    error = copy_getdents_records(
        state,
        vfs_node_is_tmpfs(vnode->node),
        request,
        io,
        response.count,
        &application_count,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    state->client_page_owner = MICROS_VFS_PAGE_FREE;
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    open_file->position = response.position;
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    if (posix_mode) {
        action->mode = MICROS_VFS_GETDENTS_POSIX;
    }
    action->transferred_count = application_count;
    action->position = response.position;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_transfer_request(
    const struct micros_vfs_request *request,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    *result = MICROS_VFS_RESULT_OK;
    if (
        request->path_length != 0
        || request->open_flags != 0
        || request->mode != 0
    ) {
        *result = MICROS_VFS_RESULT_MALFORMED;
    } else if (request->count > MICROS_VFS_TRANSFER_MAX) {
        *result = MICROS_VFS_RESULT_RANGE;
    } else if (
        request->count == 0
        && (
            request->grant != 0
            || request->grant_offset != 0
        )
    ) {
        *result = MICROS_VFS_RESULT_MALFORMED;
    } else if (
        request->type == MICROS_VFS_MESSAGE_GETDENTS
        && (request->flags & MICROS_VFS_GETDENTS_POSIX) == 0
        && request->count != 0
        && (
            request->count < MICROS_VFS_DIRECTORY_RECORD_SIZE
            || (
                request->count
                    % MICROS_VFS_DIRECTORY_RECORD_SIZE
            ) != 0
        )
    ) {
        *result = MICROS_VFS_RESULT_RANGE;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error resolve_transfer_target(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    size_t *open_file_slot,
    struct micros_vfs_open_file **open_file,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    uint32_t required_access =
        request->type == MICROS_VFS_MESSAGE_WRITE
            ? MICROS_VFS_ACCESS_WRITE
            : MICROS_VFS_ACCESS_READ;

    *result = vfs_resolve_descriptor(
        state,
        process_slot,
        request->descriptor,
        open_file_slot,
        open_file
    );
    if (*result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (((*open_file)->access & required_access) == 0) {
        *result = MICROS_VFS_RESULT_ACCESS;
    } else if (request->read_deadline != 0
               && (*open_file)->kind != MICROS_VFS_OBJECT_CONSOLE
               && (*open_file)->kind != MICROS_VFS_OBJECT_PTY_SLAVE) {
        *result = MICROS_VFS_RESULT_NOT_TTY;
    } else if (request->type == MICROS_VFS_MESSAGE_GETDENTS) {
        bool valid_dir =
            ((*open_file)->kind == MICROS_VFS_OBJECT_RAMFS
             && vfs_mode_is_directory(state->vnodes[(*open_file)->vnode - 1].mode))
            || ((*open_file)->kind == MICROS_VFS_OBJECT_VIRTUAL
                && vfs_virtual_open_file_is_dir(*open_file));

        if (!valid_dir) {
            *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
        }
    } else if ((*open_file)->kind == MICROS_VFS_OBJECT_RAMFS) {
        const struct micros_vfs_vnode *vnode =
            &state->vnodes[(*open_file)->vnode - 1];

        if (vfs_mode_is_directory(vnode->mode)) {
            *result = MICROS_VFS_RESULT_IS_DIRECTORY;
        }
    } else if (
        (*open_file)->kind == MICROS_VFS_OBJECT_VIRTUAL
        && vfs_virtual_open_file_is_dir(*open_file)
    ) {
        *result = MICROS_VFS_RESULT_IS_DIRECTORY;
    }
    if (
        *result == MICROS_VFS_RESULT_OK
        && state->pending.state != MICROS_VFS_PENDING_NONE
        && (
            state->pending.endpoint == request->source
            || (
                (*open_file)->kind != MICROS_VFS_OBJECT_PIPE
                && !vfs_kind_is_pty((*open_file)->kind)
                && (*open_file)->kind != MICROS_VFS_OBJECT_SOCKET
                && (*open_file)->kind != MICROS_VFS_OBJECT_CHARDEV
                && (*open_file)->kind != MICROS_VFS_OBJECT_VIRTUAL
                && !(
                    (*open_file)->kind == MICROS_VFS_OBJECT_CONSOLE
                    && (request->type == MICROS_VFS_MESSAGE_READ
                        || (request->type == MICROS_VFS_MESSAGE_WRITE && state->console_tostop))
                    && vfs_is_background_tty(state, process_slot, *open_file)
                )
            )
        )
    ) {
        *result = MICROS_VFS_RESULT_BUSY;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error route_console_transfer(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_core_error error;

    if (request->type == MICROS_VFS_MESSAGE_READ) {
        error = vfs_console_handle_read(
            state,
            process_slot,
            open_file_slot,
            request,
            io,
            result,
            action
        );
    } else if (request->type == MICROS_VFS_MESSAGE_WRITE) {
        error = vfs_console_handle_write(
            state,
            process_slot,
            open_file_slot,
            request,
            io,
            false,
            result
        );
    } else {
        *result = MICROS_VFS_RESULT_STATE;
        vfs_prepare_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (error != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error route_regular_transfer(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    if (request->type == MICROS_VFS_MESSAGE_READ) {
        return vfs_io_handle_regular_read(
            state,
            open_file,
            request,
            io,
            action
        );
    }
    if (request->type == MICROS_VFS_MESSAGE_WRITE) {
        return vfs_io_handle_regular_write(
            state,
            process_slot,
            open_file,
            request,
            io,
            action
        );
    }
    if (request->type == MICROS_VFS_MESSAGE_GETDENTS) {
        return vfs_io_handle_getdents(
            state,
            open_file,
            request,
            io,
            action
        );
    }
    vfs_prepare_result(
        request,
        MICROS_VFS_RESULT_STATE,
        action
    );
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_io_handle_transfer(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_open_file *open_file;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    size_t open_file_slot;

    error = validate_transfer_request(request, &result, action);
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    error = resolve_transfer_target(
        state,
        process_slot,
        request,
        &open_file_slot,
        &open_file,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        return error;
    }
    if (request->count == 0
        && !(request->type == MICROS_VFS_MESSAGE_GETDENTS
             && (request->flags & MICROS_VFS_GETDENTS_POSIX) != 0)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->position = open_file->position;
        return MICROS_VFS_CORE_OK;
    }
    switch ((enum micros_vfs_object_kind)open_file->kind) {
    case MICROS_VFS_OBJECT_CONSOLE:
        return route_console_transfer(
            state,
            process_slot,
            open_file_slot,
            request,
            io,
            &result,
            action
        );
    case MICROS_VFS_OBJECT_RAMFS:
        if (
            request->type == MICROS_VFS_MESSAGE_WRITE
            && (state->shutdown_flags & MICROS_VFS_SHUTDOWN_QUIESCING) != 0
        ) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return MICROS_VFS_CORE_OK;
        }
        return route_regular_transfer(state, process_slot, open_file, request, io, action);
    case MICROS_VFS_OBJECT_PIPE:
        return vfs_pipe_handle_transfer(state, process_slot, open_file, request, io, action);
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
        return vfs_pty_transfer(state, process_slot, open_file, request, io, false, action);
    case MICROS_VFS_OBJECT_SOCKET:
        return vfs_socket_handle_rw(state, process_slot, open_file, request, io, action);
    case MICROS_VFS_OBJECT_CHARDEV:
    case MICROS_VFS_OBJECT_VIRTUAL:
        return vfs_virtual_transfer(state, process_slot, open_file, request, io, action);
    case MICROS_VFS_OBJECT_NONE:
        break;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

enum micros_vfs_core_error vfs_release_process_map_pins(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];

    for (size_t pin = 0; pin < MICROS_VFS_MAP_PIN_CAPACITY; ++pin) {
        uint16_t raw = process->map_pins[pin];

        if (raw == 0) {
            continue;
        }
        process->map_pins[pin] = 0;
        if (vfs_release_vnode_reference(
                state, (size_t)(raw & MICROS_VFS_MAP_PIN_VNODE_MASK) - 1, io
            ) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error map_io_pread(
    struct micros_vfs_state *state,
    const struct micros_vfs_vnode *vnode,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    uint64_t offset = (uint64_t)request->seek_offset;
    struct micros_vfs_ramfs_request ramfs_req;
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
    enum micros_vfs_core_error error;
    micros_grant_t grant = MICROS_GRANT_NONE;

    vfs_zero_bytes(&ramfs_req, sizeof(ramfs_req));
    ramfs_req.operation = MICROS_VFS_RAMFS_READ;
    ramfs_req.node = vnode->node;
    ramfs_req.file_offset = offset;
    ramfs_req.count = request->count;
    ramfs_req.file_size = vnode->size;
    vfs_zero_bytes(&response, sizeof(response));

    if (request->count == 0 || offset >= vnode->size) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->backend_page_owner != MICROS_VFS_PAGE_FREE || io == NULL || io->client_copy == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    error = prepare_regular_read_transfer(state, request, io, &ramfs_req, &grant, &result, action);
    if (error != MICROS_VFS_CORE_OK || result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    bool called = vfs_backend_call(state, io, &ramfs_req, &response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response.result != MICROS_RAMFS_RESULT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        if (!map_read_failure(&response)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, response.failure, action);
        return MICROS_VFS_CORE_OK;
    }
    uint64_t expected_count = request->count < vnode->size - offset
        ? request->count : vnode->size - offset;
    if (vfs_node_is_9p(state, vnode->node)) {
        if (
            response.node != 0 || response.mode != 0
            || response.file_size > io_node_file_size_limit(state, vnode->node)
            || response.count > request->count || response.position != offset + response.count
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        ((struct micros_vfs_vnode *)vnode)->size = response.file_size;
    } else if (
        response.node != 0 || response.mode != 0 || response.file_size != vnode->size
        || response.count != expected_count || response.position != offset + response.count
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response.count != 0) {
        enum micros_vfs_client_result copy_res = io->client_copy(
            io->context, MICROS_VFS_CLIENT_TO_APPLICATION, request->source,
            request->grant, request->grant_offset, state->backend_page, response.count
        );
        if (copy_res == MICROS_VFS_CLIENT_REJECTED) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        if (copy_res != MICROS_VFS_CLIENT_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = response.count;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error map_io_pwrite(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_vnode *vnode,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    bool force_sync,
    struct micros_vfs_result_action *action
)
{
    uint64_t write_offset = (uint64_t)request->seek_offset;
    uint32_t write_count = request->count;
    enum micros_vfs_result result = MICROS_VFS_RESULT_OK;

    if ((request->argument & MICROS_VFS_MAP_IO_CLAMP_EOF) != 0) {
        if (write_offset >= vnode->size) {
            write_count = 0;
        } else if (write_count > vnode->size - write_offset) {
            write_count = (uint32_t)(vnode->size - write_offset);
        }
    }
    if ((request->argument & MICROS_VFS_MAP_IO_USER_FD) != 0 && write_count != 0) {
        uint64_t fsize_limit =
            state->process_rlimits[process_slot][MICROS_PM_RLIMIT_FSIZE].cur;

        if (fsize_limit != MICROS_PM_RLIM_INFINITY) {
            if (write_offset >= fsize_limit) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_FILE_TOO_LARGE, action);
                return MICROS_VFS_CORE_OK;
            }
            if ((uint64_t)write_count > fsize_limit - write_offset) {
                write_count = (uint32_t)(fsize_limit - write_offset);
            }
        }
    }
    if (write_count != 0) {
        struct micros_vfs_ramfs_request ramfs_req;
        struct micros_vfs_ramfs_response response;
        micros_grant_t grant = MICROS_GRANT_NONE;

        vfs_zero_bytes(&ramfs_req, sizeof(ramfs_req));
        ramfs_req.operation = MICROS_VFS_RAMFS_WRITE;
        ramfs_req.node = vnode->node;
        ramfs_req.file_offset = write_offset;
        ramfs_req.count = write_count;
        ramfs_req.file_size = vnode->size;
        vfs_zero_bytes(&response, sizeof(response));

        if (io == NULL || io->client_copy == NULL || state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        enum micros_vfs_client_result copy_res = io->client_copy(
            io->context, MICROS_VFS_CLIENT_FROM_APPLICATION, request->source,
            request->grant, request->grant_offset, state->backend_page, write_count
        );
        if (copy_res == MICROS_VFS_CLIENT_REJECTED) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_GRANT, action);
            return MICROS_VFS_CORE_OK;
        }
        if (copy_res != MICROS_VFS_CLIENT_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (write_offset > io_node_file_size_limit(state, vnode->node)) {
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
            return MICROS_VFS_CORE_OK;
        }
        if (vfs_node_is_tmpfs(vnode->node)) {
            ramfs_req.direct_buf = state->backend_page;
            grant = MICROS_GRANT_NONE;
        } else {
            if (vfs_create_backend_grant(
                    state, io, state->ramfs_endpoint, state->backend_page, write_count,
                    MICROS_GRANT_PERMISSION_READ, &grant, &result
                ) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (result != MICROS_VFS_RESULT_OK) {
                state->backend_page_owner = MICROS_VFS_PAGE_FREE;
                vfs_prepare_result(request, result, action);
                return MICROS_VFS_CORE_OK;
            }
            ramfs_req.grant = grant;
        }
        bool called = vfs_backend_call(state, io, &ramfs_req, &response) == MICROS_VFS_BACKEND_OK;
        if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
            || !called) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        if (response.result != MICROS_RAMFS_RESULT_OK) {
            if (!map_write_result(&response, &result)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        uint64_t expected_pos = write_offset + write_count;
        uint64_t expected_size = vnode->size < expected_pos ? expected_pos : vnode->size;
        if (
            response.node != 0 || response.mode != 0 || response.count != write_count
            || response.position != expected_pos
            || (!vfs_node_is_9p(state, vnode->node) && response.file_size != expected_size)
            || (vfs_node_is_9p(state, vnode->node) && response.file_size < expected_pos)
            || response.file_size > io_node_file_size_limit(state, vnode->node)
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vnode->size = response.file_size;
    }
    if (force_sync && state->mfs_root) {
        enum micros_vfs_result sres = MICROS_VFS_RESULT_OK;
        enum micros_vfs_core_error serr = sync_regular_vnode(state, vnode, io, &sres);

        if (serr != MICROS_VFS_CORE_OK) {
            return serr;
        }
        if (sres != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, sres, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = write_count;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_io_handle_map_io(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_open_file *open_file = NULL;
    size_t open_slot = 0;
    enum micros_vfs_result res;

    if (request->path_length != 0 || request->open_flags != 0 || request->mode != 0
        || request->target_descriptor != 0 || request->flags != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->command == MICROS_VFS_MAP_IO_AUTH_PIN) {
        uint32_t pin_id = MICROS_VFS_MAP_PIN_CAPACITY;

        if (request->grant != 0 || request->grant_offset != 0 || request->seek_offset != 0
            || request->count != 0
            || (request->argument & ~MICROS_VFS_MAP_IO_AUTH_DEFINED_MASK) != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (state->pending.state != MICROS_VFS_PENDING_NONE) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        res = vfs_resolve_descriptor(state, process_slot, request->descriptor, &open_slot, &open_file);
        if (res != MICROS_VFS_RESULT_OK) {
            vfs_prepare_result(request, res, action);
            return MICROS_VFS_CORE_OK;
        }
        if (open_file->kind != MICROS_VFS_OBJECT_RAMFS) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_DEVICE, action);
            return MICROS_VFS_CORE_OK;
        }
        struct micros_vfs_vnode *vnode = &state->vnodes[open_file->vnode - 1];
        uint8_t file_mid = (uint8_t)open_file->mount_id;
        bool noexec_mount = vfs_mount_is_noexec(state, file_mid);
        if (vfs_mode_is_directory(vnode->mode) || vfs_mode_is_fifo(vnode->mode)
            || vfs_mode_is_symlink(vnode->mode) || vfs_mode_is_socket(vnode->mode)
            || (open_file->access & MICROS_VFS_ACCESS_READ) == 0
            || ((request->argument & MICROS_VFS_MAP_IO_AUTH_EXEC) != 0 && noexec_mount)
            || ((request->argument & (MICROS_VFS_MAP_IO_AUTH_SHARED | MICROS_VFS_MAP_IO_AUTH_WRITE))
                    == (MICROS_VFS_MAP_IO_AUTH_SHARED | MICROS_VFS_MAP_IO_AUTH_WRITE)
                && (open_file->access & MICROS_VFS_ACCESS_WRITE) == 0)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
        for (uint32_t i = 0; i < MICROS_VFS_MAP_PIN_CAPACITY; ++i) {
            if (process->map_pins[i] == 0) {
                pin_id = i;
                break;
            }
        }
        if (pin_id >= MICROS_VFS_MAP_PIN_CAPACITY || vnode->local_reference_count == UINT32_MAX) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_NO_SPACE, action);
            return MICROS_VFS_CORE_OK;
        }
        if ((request->argument & MICROS_VFS_MAP_IO_AUTH_SHARED) != 0) {
            uint32_t max_prot = MICROS_VM_PROT_READ
                | (noexec_mount ? 0U : MICROS_VM_PROT_EXEC)
                | ((open_file->access & MICROS_VFS_ACCESS_WRITE) != 0 ? MICROS_VM_PROT_WRITE : 0);
            if (io == NULL || io->vm_authorize_shared == NULL
                || !io->vm_authorize_shared(io->context, request->source, vnode->node, max_prot)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_STATE, action);
                return MICROS_VFS_CORE_OK;
            }
        }
        process->map_pins[pin_id] = (uint16_t)(open_file->vnode
            | ((uint16_t)(file_mid & 0xfU) << MICROS_VFS_MAP_PIN_MOUNT_SHIFT)
            | ((open_file->access & MICROS_VFS_ACCESS_WRITE) != 0 ? MICROS_VFS_MAP_PIN_WRITABLE : 0));
        ++vnode->local_reference_count;
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->descriptor = pin_id;
        action->mode = open_file->access;
        action->transferred_count = vnode->size;
        action->position = vnode->node;
        return MICROS_VFS_CORE_OK;
    }
    if (request->command == MICROS_VFS_MAP_IO_UNPIN) {
        if (request->argument != 0 || request->grant != 0 || request->grant_offset != 0
            || request->seek_offset != 0 || request->count != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (state->pending.state != MICROS_VFS_PENDING_NONE) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (request->descriptor >= MICROS_VFS_MAP_PIN_CAPACITY
            || process->map_pins[request->descriptor] == 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR, action);
            return MICROS_VFS_CORE_OK;
        }
        uint16_t vref = (uint16_t)(process->map_pins[request->descriptor] & MICROS_VFS_MAP_PIN_VNODE_MASK);
        process->map_pins[request->descriptor] = 0;
        if (vfs_release_vnode_reference(state, (size_t)vref - 1, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->command == MICROS_VFS_MAP_IO_PREAD || request->command == MICROS_VFS_MAP_IO_PWRITE) {
        bool is_write = request->command == MICROS_VFS_MAP_IO_PWRITE;
        uint32_t allowed = is_write
            ? (MICROS_VFS_MAP_IO_USER_FD | MICROS_VFS_MAP_IO_CLAMP_EOF | MICROS_VFS_MAP_IO_FSYNC)
            : MICROS_VFS_MAP_IO_USER_FD;
        struct micros_vfs_vnode *vnode = NULL;

        if ((request->argument & ~allowed) != 0
            || (request->count == 0 ? (request->grant != 0 || request->grant_offset != 0)
                                    : (request->grant == 0 || request->grant == MICROS_GRANT_NONE))) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (request->seek_offset < 0 || request->count > MICROS_VFS_TRANSFER_MAX) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
            return MICROS_VFS_CORE_OK;
        }
        if (is_write && (state->shutdown_flags & MICROS_VFS_SHUTDOWN_QUIESCING) != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (state->pending.state != MICROS_VFS_PENDING_NONE) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        if ((request->argument & MICROS_VFS_MAP_IO_USER_FD) != 0) {
            res = vfs_resolve_descriptor(state, process_slot, request->descriptor, &open_slot, &open_file);
            if (res != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(request, res, action);
                return MICROS_VFS_CORE_OK;
            }
            if (vfs_blk_open_file_is_blkdev(open_file)) {
                if ((open_file->access & (is_write ? MICROS_VFS_ACCESS_WRITE : MICROS_VFS_ACCESS_READ)) == 0) {
                    vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                    return MICROS_VFS_CORE_OK;
                }
                enum micros_vfs_core_error berr = vfs_blk_handle_rw(
                    state, open_file, is_write, true,
                    (uint64_t)request->seek_offset, request, io, action
                );
                if (berr == MICROS_VFS_CORE_OK && is_write
                    && action->result == MICROS_VFS_RESULT_OK
                    && (request->argument & MICROS_VFS_MAP_IO_FSYNC) != 0U) {
                    enum micros_vfs_blk_dev_kind bkind =
                        open_file->virt_subkind == MICROS_VFS_VIRT_SUB_CRYPT
                            ? MICROS_VFS_BLK_DEV_CRYPT
                            : (open_file->virt_subkind == MICROS_VFS_VIRT_SUB_VDISK
                                   ? MICROS_VFS_BLK_DEV_VDISK
                                   : (open_file->virt_subkind == MICROS_VFS_VIRT_SUB_PART
                                          ? MICROS_VFS_BLK_DEV_PART
                                          : MICROS_VFS_BLK_DEV_LOOP));
                    enum micros_vfs_result sres = vfs_blk_sync_dev_ex(
                        state, io, bkind, (uint8_t)open_file->special
                    );
                    if (sres != MICROS_VFS_RESULT_OK) {
                        vfs_prepare_result(request, sres, action);
                    }
                }
                return berr;
            }
            if (open_file->kind != MICROS_VFS_OBJECT_RAMFS) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_SEEKABLE, action);
                return MICROS_VFS_CORE_OK;
            }
            vnode = &state->vnodes[open_file->vnode - 1];
            if ((open_file->access & (is_write ? MICROS_VFS_ACCESS_WRITE : MICROS_VFS_ACCESS_READ)) == 0) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                return MICROS_VFS_CORE_OK;
            }
            if (vfs_mode_is_directory(vnode->mode)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_IS_DIRECTORY, action);
                return MICROS_VFS_CORE_OK;
            }
            if (is_write && vfs_mount_is_readonly(state, (uint8_t)open_file->mount_id)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
                return MICROS_VFS_CORE_OK;
            }
        } else {
            if (request->descriptor >= MICROS_VFS_MAP_PIN_CAPACITY
                || process->map_pins[request->descriptor] == 0) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR, action);
                return MICROS_VFS_CORE_OK;
            }
            uint16_t raw = process->map_pins[request->descriptor];
            uint8_t pin_mid = (uint8_t)((raw & MICROS_VFS_MAP_PIN_MOUNT_MASK)
                                        >> MICROS_VFS_MAP_PIN_MOUNT_SHIFT);
            if (is_write && (raw & MICROS_VFS_MAP_PIN_WRITABLE) == 0) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
                return MICROS_VFS_CORE_OK;
            }
            if (is_write && vfs_mount_is_readonly(state, pin_mid)) {
                vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
                return MICROS_VFS_CORE_OK;
            }
            vnode = &state->vnodes[(raw & MICROS_VFS_MAP_PIN_VNODE_MASK) - 1];
        }
        if (
            !is_write
            && open_file != NULL
            && (open_file->open_flags & MICROS_VFS_OPEN_RSYNC) != 0
            && (open_file->open_flags & (MICROS_VFS_OPEN_SYNC | MICROS_VFS_OPEN_DSYNC)) != 0
        ) {
            enum micros_vfs_result sres = MICROS_VFS_RESULT_OK;
            enum micros_vfs_core_error serr = sync_regular_vnode(state, vnode, io, &sres);

            if (serr != MICROS_VFS_CORE_OK) {
                return serr;
            }
            if (sres != MICROS_VFS_RESULT_OK) {
                vfs_prepare_result(request, sres, action);
                return MICROS_VFS_CORE_OK;
            }
        }
        return is_write
            ? map_io_pwrite(
                state, process_slot, vnode, request, io,
                (request->argument & MICROS_VFS_MAP_IO_FSYNC) != 0
                    || (open_file != NULL
                        && (open_file->open_flags
                            & (MICROS_VFS_OPEN_SYNC | MICROS_VFS_OPEN_DSYNC)) != 0),
                action
            )
            : map_io_pread(state, vnode, request, io, action);
    }
    if (request->command == MICROS_VFS_MAP_IO_POPULATE) {
        enum micros_vfs_result result = MICROS_VFS_RESULT_OK;
        micros_grant_t vm_grant = MICROS_GRANT_NONE;
        int32_t vm_res = MICROS_VM_USER_RESULT_STATE;

        if ((request->argument & ~MICROS_VFS_MAP_IO_POPULATE_OVERWRITE) != 0
            || request->grant != 0 || request->count != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
            return MICROS_VFS_CORE_OK;
        }
        if (request->seek_offset < 0 || ((uint64_t)request->seek_offset & (MICROS_VFS_TRANSFER_MAX - 1U)) != 0
            || !micros_vm_dynamic_address_is_valid(request->grant_offset)
            || (request->grant_offset & (MICROS_VFS_TRANSFER_MAX - 1U)) != 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
            return MICROS_VFS_CORE_OK;
        }
        if (state->pending.state != MICROS_VFS_PENDING_NONE) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (request->descriptor >= MICROS_VFS_MAP_PIN_CAPACITY
            || process->map_pins[request->descriptor] == 0) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR, action);
            return MICROS_VFS_CORE_OK;
        }
        if (io == NULL || io->vm_populate_shared == NULL
            || state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_STATE, action);
            return MICROS_VFS_CORE_OK;
        }
        struct micros_vfs_vnode *vnode = &state->vnodes[
            (process->map_pins[request->descriptor] & MICROS_VFS_MAP_PIN_VNODE_MASK) - 1
        ];
        uint64_t offset = (uint64_t)request->seek_offset;

        vfs_zero_bytes(state->backend_page, MICROS_VFS_TRANSFER_MAX);
        state->backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
        if (offset < vnode->size) {
            uint32_t to_read = vnode->size - offset < MICROS_VFS_TRANSFER_MAX
                ? (uint32_t)(vnode->size - offset) : MICROS_VFS_TRANSFER_MAX;
            struct micros_vfs_ramfs_request rreq;
            struct micros_vfs_ramfs_response rresp;
            micros_grant_t fs_grant = MICROS_GRANT_NONE;

            vfs_zero_bytes(&rreq, sizeof(rreq));
            rreq.operation = MICROS_VFS_RAMFS_READ;
            rreq.node = vnode->node;
            rreq.file_offset = offset;
            rreq.count = to_read;
            rreq.file_size = vnode->size;
            vfs_zero_bytes(&rresp, sizeof(rresp));

            if (vfs_node_is_tmpfs(vnode->node)) {
                rreq.direct_buf = state->backend_page;
                fs_grant = MICROS_GRANT_NONE;
            } else {
                if (vfs_create_backend_grant(
                        state, io, state->ramfs_endpoint, state->backend_page, to_read,
                        MICROS_GRANT_PERMISSION_WRITE, &fs_grant, &result
                    ) != MICROS_VFS_CORE_OK) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                if (result != MICROS_VFS_RESULT_OK) {
                    state->backend_page_owner = MICROS_VFS_PAGE_FREE;
                    vfs_prepare_result(request, result, action);
                    return MICROS_VFS_CORE_OK;
                }
                rreq.grant = fs_grant;
            }
            bool called = vfs_backend_call(state, io, &rreq, &rresp) == MICROS_VFS_BACKEND_OK;
            if ((fs_grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, fs_grant) != MICROS_VFS_CORE_OK)
                || !called) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (rresp.result != MICROS_RAMFS_RESULT_OK) {
                vfs_zero_bytes(state->backend_page, MICROS_VFS_TRANSFER_MAX);
                state->backend_page_owner = MICROS_VFS_PAGE_FREE;
                if (!map_read_failure(&rresp)) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                vfs_prepare_result(request, rresp.failure, action);
                return MICROS_VFS_CORE_OK;
            }
            if (vfs_node_is_9p(state, vnode->node)) {
                if (rresp.node != 0 || rresp.mode != 0
                    || rresp.file_size > io_node_file_size_limit(state, vnode->node)
                    || rresp.count > to_read || rresp.position != offset + rresp.count) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                vnode->size = rresp.file_size;
            } else if (rresp.node != 0 || rresp.mode != 0 || rresp.file_size != vnode->size
                || rresp.count != to_read || rresp.position != offset + to_read) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (vfs_create_backend_grant(
                state, io, state->vm_endpoint, state->backend_page, MICROS_VFS_TRANSFER_MAX,
                MICROS_GRANT_PERMISSION_READ, &vm_grant, &result
            ) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (result != MICROS_VFS_RESULT_OK) {
            vfs_zero_bytes(state->backend_page, MICROS_VFS_TRANSFER_MAX);
            state->backend_page_owner = MICROS_VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        bool vm_ok = io->vm_populate_shared(
            io->context, request->source, request->grant_offset, vm_grant,
            request->argument, vnode->node, offset / MICROS_VFS_TRANSFER_MAX, &vm_res
        );
        if (vfs_revoke_backend_grant(io, vm_grant) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_zero_bytes(state->backend_page, MICROS_VFS_TRANSFER_MAX);
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        if (!vm_ok) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_STATE, action);
            return MICROS_VFS_CORE_OK;
        }
        if (vm_res == MICROS_VM_USER_RESULT_OK) {
            result = MICROS_VFS_RESULT_OK;
        } else if (vm_res == MICROS_VM_USER_RESULT_NO_SPACE) {
            result = MICROS_VFS_RESULT_NO_SPACE;
        } else if (vm_res == MICROS_VM_USER_RESULT_ACCESS) {
            result = MICROS_VFS_RESULT_ACCESS;
        } else if (vm_res == MICROS_VM_USER_RESULT_RANGE) {
            result = MICROS_VFS_RESULT_RANGE;
        } else {
            result = MICROS_VFS_RESULT_STATE;
        }
        vfs_prepare_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
    return MICROS_VFS_CORE_OK;
}
