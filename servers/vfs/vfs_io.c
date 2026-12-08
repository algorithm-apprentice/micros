#include "servers/vfs/vfs_internal.h"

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

static bool map_read_failure(const struct micros_vfs_ramfs_response *response)
{
    if (!vfs_ramfs_response_fields_are_zero(response)) {
        return false;
    }
    return response->failure == MICROS_VFS_RESULT_IO
        || response->failure == MICROS_VFS_RESULT_NO_SPACE;
}

static bool map_write_result(
    const struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
)
{
    if (!vfs_ramfs_response_fields_are_zero(response)) {
        return false;
    }
    if (response->failure == MICROS_VFS_RESULT_IO) {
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
    const struct micros_vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];

    bool called = io->ramfs_call != NULL
        && io->ramfs_call(io->context, ramfs_request, response) == MICROS_VFS_BACKEND_OK;
    if (vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK || !called) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result != MICROS_RAMFS_RESULT_OK) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        return map_read_failure(response)
            ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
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
    struct micros_vfs_ramfs_request ramfs_request = {
        .operation = MICROS_VFS_RAMFS_READ,
        .node = vnode->node,
        .file_offset = open_file->position,
        .count = request->count,
        .file_size = vnode->size,
    };
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    micros_grant_t grant = MICROS_GRANT_NONE;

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
    struct micros_vfs_ramfs_request ramfs_request = {
        .operation = MICROS_VFS_RAMFS_WRITE,
        .node = vnode->node,
        .file_offset = write_offset,
        .count = request->count,
        .file_size = vnode->size,
    };
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_result result;
    enum micros_vfs_client_result copy_result;
    micros_grant_t grant = MICROS_GRANT_NONE;
    uint64_t expected_position;
    uint64_t expected_size;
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
        request->count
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
    if (write_offset > vfs_file_size_limit(state)) {
        state->backend_page_owner = MICROS_VFS_PAGE_FREE;
        vfs_prepare_result(request, MICROS_VFS_RESULT_RANGE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->ramfs_endpoint,
            state->backend_page,
            request->count,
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
    bool called = io->ramfs_call != NULL
        && io->ramfs_call(io->context, &ramfs_request, &response) == MICROS_VFS_BACKEND_OK;
    if (vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK || !called) {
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
        UINT64_MAX - write_offset < request->count
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    expected_position = write_offset + request->count;
    expected_size = vnode->size < expected_position
        ? expected_position
        : vnode->size;
    if (
        response.node != 0
        || response.mode != 0
        || response.count != request->count
        || response.position != expected_position
        || response.file_size != expected_size
        || response.file_size > vfs_file_size_limit(state)
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vnode->size = response.file_size;
    open_file->position = response.position;
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->transferred_count = response.count;
    action->position = response.position;
    return MICROS_VFS_CORE_OK;
}

static size_t backend_directory_record_size(const struct micros_vfs_state *state)
{
    return state->mfs_root ? MICROS_MFS_DIRENT_SIZE : MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
}

static bool valid_ramfs_directory_record(const uint8_t *source, uint32_t mode, uint32_t name_length)
{
    return vfs_ramfs_handle_is_canonical(vfs_read_u64_le(&source[0]))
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
    default: return 0;
    }
}

static bool translate_directory_record(bool mfs, const uint8_t *source, uint8_t *destination)
{
    uint32_t mode;
    uint32_t name_length;
    const uint8_t *name;

    if (mfs) {
        uint32_t inode = vfs_read_u32_le(source);
        uint32_t fields = vfs_read_u32_le(source + 4);

        mode = mfs_directory_mode(fields >> 16);
        name_length = fields & UINT16_MAX;
        name = source + 8;
        if (inode == 0 || inode >= MICROS_MFS_INODE_CAPACITY || mode == 0
            || name_length > MICROS_MFS_NAME_MAX
            || !vfs_bytes_are_zero(name + name_length, MICROS_MFS_NAME_MAX - name_length)) {
            return false;
        }
    } else {
        mode = vfs_read_u32_le(source + 8);
        name_length = vfs_read_u32_le(source + 12);
        name = source + 16;
        if (!valid_ramfs_directory_record(source, mode, name_length)) {
            return false;
        }
    }
    if (name_length == 0) {
        return false;
    }
    for (size_t i = 0; i < name_length; ++i) {
        if (name[i] == 0 || name[i] == '/') {
            return false;
        }
    }
    vfs_zero_bytes(destination, MICROS_VFS_DIRECTORY_RECORD_SIZE);
    vfs_write_u32_le(destination, MICROS_VFS_DIRECTORY_RECORD_SIZE);
    vfs_write_u32_le(destination + 4, mode);
    vfs_write_u32_le(destination + 8, name_length);
    for (size_t i = 0; i < name_length; ++i) {
        destination[16 + i] = name[i];
    }
    return true;
}

static enum micros_vfs_core_error translate_directory_records(
    struct micros_vfs_state *state,
    size_t backend_count,
    size_t *application_count
)
{
    size_t backend_offset;
    size_t application_offset = 0;
    size_t record_size = backend_directory_record_size(state);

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
        if (!translate_directory_record(state->mfs_root, source, destination)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        application_offset += MICROS_VFS_DIRECTORY_RECORD_SIZE;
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
    size_t record_capacity =
        request->count / MICROS_VFS_DIRECTORY_RECORD_SIZE;

    size_t maximum = MICROS_VFS_TRANSFER_MAX / backend_directory_record_size(state);

    if (record_capacity > maximum) {
        record_capacity = maximum;
    }
    *backend_count =
        record_capacity * backend_directory_record_size(state);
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
    bool called = io->ramfs_call != NULL
        && io->ramfs_call(io->context, ramfs_request, response) == MICROS_VFS_BACKEND_OK;
    if (vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK || !called) {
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
                % backend_directory_record_size(state)
        ) != 0
        || response->position <= open_file->position
        || response->position > vfs_directory_end(state)
        || (
            response->count == 0
            && response->position
                != vfs_directory_end(state)
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error copy_getdents_records(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    size_t backend_count,
    size_t *application_count,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_client_result copy_result;

    if (
        translate_directory_records(
            state,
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
    struct micros_vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];
    struct micros_vfs_ramfs_request ramfs_request = {
        .operation = MICROS_VFS_RAMFS_GETDENTS,
        .node = vnode->node,
        .cursor = open_file->position,
    };
    struct micros_vfs_ramfs_response response = {0};
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    micros_grant_t grant = MICROS_GRANT_NONE;
    size_t backend_count;
    size_t application_count;

    if (open_file->position == vfs_directory_end(state)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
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
        if (
            (*open_file)->kind != MICROS_VFS_OBJECT_RAMFS
            || !vfs_mode_is_directory(
                state->vnodes[(*open_file)->vnode - 1].mode
            )
        ) {
            *result = MICROS_VFS_RESULT_NOT_DIRECTORY;
        }
    } else if ((*open_file)->kind == MICROS_VFS_OBJECT_RAMFS) {
        const struct micros_vfs_vnode *vnode =
            &state->vnodes[(*open_file)->vnode - 1];

        if (vfs_mode_is_directory(vnode->mode)) {
            *result = MICROS_VFS_RESULT_IS_DIRECTORY;
        }
    }
    if (
        *result == MICROS_VFS_RESULT_OK
        && state->pending.state != MICROS_VFS_PENDING_NONE
        && (
            state->pending.endpoint == request->source
            || (
                (*open_file)->kind != MICROS_VFS_OBJECT_PIPE
                && !vfs_kind_is_pty((*open_file)->kind)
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
    if (request->count == 0) {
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
        return route_regular_transfer(state, open_file, request, io, action);
    case MICROS_VFS_OBJECT_PIPE:
        return vfs_pipe_handle_transfer(state, process_slot, open_file, request, io, action);
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
        return vfs_pty_transfer(state, process_slot, open_file, request, io, false, action);
    case MICROS_VFS_OBJECT_NONE:
        break;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}
