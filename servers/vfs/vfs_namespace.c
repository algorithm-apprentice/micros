#include "servers/vfs/vfs_namespace_internal.h"

/* Single-threaded VFS top-level namespace handler scratch buffers (keeps 4 KiB stack bounded). */
uint8_t vfs_ns_name_buf0[MICROS_VFS_NAME_MAX + 1];
uint8_t vfs_ns_name_buf1[MICROS_VFS_SYMLINK_MAX + 1];

enum micros_vfs_core_error vfs_namespace_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_ramfs_request request;
    struct micros_vfs_ramfs_response response;
    struct micros_vfs_vnode *root;

    vfs_zero_bytes(&request, sizeof(request));
    request.operation = MICROS_VFS_RAMFS_MOUNT;
    vfs_zero_bytes(&response, sizeof(response));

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

enum extract_component_status vfs_ns_extract_final_component(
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

bool vfs_ns_create_name_is_valid(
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

enum micros_vfs_core_error vfs_ns_call_create(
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
    struct micros_vfs_ramfs_request request;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_vfs_core_error error;
    bool called;

    vfs_zero_bytes(&request, sizeof(request));
    request.operation = operation;
    request.node = parent;
    request.mode = mode;
    request.uid = uid;
    request.gid = gid;
    request.length = (uint32_t)(name_length + 1);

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
    struct micros_vfs_request parent_request;
    struct micros_vfs_ramfs_response parent_response;
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length;
    size_t parent_length;
    uint8_t parent_mid = 0U;
    enum micros_vfs_core_error error;

    vfs_copy_bytes(&parent_request, request, sizeof(parent_request));
    vfs_zero_bytes(&parent_response, sizeof(parent_response));
    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    enum extract_component_status extracted;

    extracted = vfs_ns_extract_final_component(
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
    error = vfs_ns_lookup_parent_path(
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
    if (!vfs_ns_create_name_is_valid(name, name_length)) {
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
        error = vfs_ns_call_create(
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
            && vfs_ns_dir_is_sticky_world_writable(parent_info->mode)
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
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    size_t descriptor;
    size_t open_file_slot;
    size_t vnode_scratch;
    uint32_t access =
        request->open_flags & MICROS_VFS_ACCESS_DEFINED_MASK;
    bool created = false;

    vfs_zero_bytes(&response, sizeof(response));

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

    error = vfs_ns_lookup_path_resolved(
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
    struct micros_vfs_request create_request;

    vfs_copy_bytes(&create_request, request, sizeof(create_request));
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

enum micros_vfs_core_error vfs_ns_prepare_mkdir_request(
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

enum micros_vfs_core_error vfs_ns_require_missing_mkdir_target(
    struct micros_vfs_state *state,
    struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
)
{
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&response, sizeof(response));
    error = vfs_ns_lookup_path(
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
    struct micros_vfs_request parent_request;
    size_t parent_length;
    enum micros_vfs_core_error error;

    vfs_copy_bytes(&parent_request, request, sizeof(parent_request));

    enum extract_component_status extracted = vfs_ns_extract_final_component(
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

    error = vfs_ns_lookup_parent_path(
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
        && vfs_ns_create_name_is_valid(name, *name_length)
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
    struct micros_vfs_ramfs_response response;
    uint32_t parent_uid = (uint32_t)parent_response->position;
    uint32_t parent_gid = (uint32_t)(parent_response->position >> 32);
    uint32_t created_mode;
    uint32_t created_uid;
    uint32_t created_gid;
    enum micros_vfs_core_error error;
    uint32_t parent_want = parent_dirfd_search
        ? MICROS_VFS_W_OK : (MICROS_VFS_W_OK | MICROS_VFS_X_OK);

    vfs_zero_bytes(&response, sizeof(response));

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
    error = vfs_ns_call_create(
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
    struct micros_vfs_ramfs_response parent_response;
    uint8_t *name = vfs_ns_name_buf0;
    size_t name_length;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&parent_response, sizeof(parent_response));
    vfs_zero_bytes(name, MICROS_VFS_NAME_MAX + 1U);

    error = vfs_ns_prepare_mkdir_request(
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
    error = vfs_ns_require_missing_mkdir_target(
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
    struct micros_vfs_ramfs_response response;
    enum micros_vfs_result result;
    size_t vnode_scratch;
    size_t vnode_slot;
    size_t old_vnode_slot;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&response, sizeof(response));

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

    error = vfs_ns_lookup_path_mount(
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
    struct micros_vfs_ramfs_request ramfs_req;

    vfs_zero_bytes(&ramfs_req, sizeof(ramfs_req));
    ramfs_req.operation = MICROS_VFS_RAMFS_STAT_META;
    ramfs_req.node = node;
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
    struct micros_vfs_ramfs_response response;
    struct micros_vfs_ramfs_response meta;
    enum micros_vfs_result result;
    enum micros_vfs_core_error error;
    bool want_info = request->count != 0;
    uint8_t stat_mid = 0U;

    vfs_zero_bytes(&response, sizeof(response));
    vfs_zero_bytes(&meta, sizeof(meta));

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
        error = vfs_ns_lookup_path_mount(state, request, &state->processes[process_slot],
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
