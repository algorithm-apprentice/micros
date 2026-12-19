#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_elf_interp.h"

#include "lib/spawn/spawn_request.h"

static uint8_t vfs_interp_request_scratch[MICROS_SPAWN_REQUEST_SIZE_MAX];

static bool spawn_path_components_fit(
    const uint8_t *path,
    size_t path_size
)
{
    size_t offset = 0;

    while (offset + 1 < path_size) {
        size_t start;
        size_t length;

        while (
            offset + 1 < path_size
            && path[offset] == '/'
        ) {
            ++offset;
        }
        start = offset;
        while (
            offset + 1 < path_size
            && path[offset] != '/'
        ) {
            ++offset;
        }
        length = offset - start;
        if (
            length > MICROS_VFS_NAME_MAX
            && !(
                length == 1
                && path[start] == '.'
            )
            && !(
                length == 2
                && path[start] == '.'
                && path[start + 1] == '.'
            )
        ) {
            return false;
        }
    }
    return true;
}

static enum micros_vfs_core_error create_spawn_grant(
    const struct micros_vfs_io *io,
    micros_endpoint_t endpoint,
    uint8_t *address,
    size_t length,
    uint32_t permissions,
    micros_grant_t *grant,
    enum micros_vfs_control_result *result
)
{
    enum micros_vfs_backend_grant_result backend_result;

    if (
        io == NULL
        || io->backend_grant_create == NULL
        || !vfs_endpoint_is_canonical(endpoint)
        || address == NULL
        || length == 0
        || grant == NULL
        || result == NULL
        || (
            permissions != MICROS_GRANT_PERMISSION_READ
            && permissions != MICROS_GRANT_PERMISSION_WRITE
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    backend_result = io->backend_grant_create(
        io->context,
        endpoint,
        address,
        length,
        permissions,
        grant
    );
    if (backend_result == MICROS_VFS_BACKEND_GRANT_CAPACITY) {
        *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    if (
        backend_result != MICROS_VFS_BACKEND_GRANT_OK
        || *grant == 0
        || *grant == MICROS_GRANT_NONE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = MICROS_VFS_CONTROL_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error discard_spawn_preparation(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node,
    micros_grant_t executable_grant,
    micros_grant_t request_grant,
    size_t request_bytes_used,
    size_t executable_bytes_used
)
{
    if (
        request_grant != MICROS_GRANT_NONE
        && vfs_revoke_backend_grant(io, request_grant)
            != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        executable_grant != MICROS_GRANT_NONE
        && vfs_revoke_backend_grant(io, executable_grant)
            != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        node != 0
        && vfs_putnode(state, io, node, 1) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (request_bytes_used != 0) {
        vfs_zero_bytes(state->spawn_request_bytes, request_bytes_used);
    }
    if (executable_bytes_used != 0) {
        vfs_zero_bytes(state->spawn_executable_bytes, executable_bytes_used);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error call_spawn_lookup(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *caller_proc,
    const struct micros_spawn_request *decoded,
    uint16_t start_vnode,
    uint16_t root_vnode,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_control_result *result,
    uint8_t *mount_id_out
)
{
    const uint8_t *path =
        &state->spawn_request_bytes[decoded->path.offset];
    struct micros_vfs_ramfs_request request;
    micros_grant_t grant = MICROS_GRANT_NONE;
    bool called;

    vfs_zero_bytes(&request, sizeof(request));
    request.operation = MICROS_VFS_RAMFS_LOOKUP;
    request.start = state->vnodes[start_vnode - 1].node;
    request.root = state->vnodes[root_vnode - 1].node;
    request.length = decoded->path.size;

    if (mount_id_out != NULL) {
        *mount_id_out = 0U;
    }
    if (caller_proc != NULL) {
        enum micros_vfs_result vfs_res = MICROS_VFS_RESULT_OK;
        enum micros_vfs_core_error err = vfs_namespace_lookup_path_ex(
            state, caller_proc, path, decoded->path.size, false, 0U, false, false,
            state->spawn_executable_bytes, io, response, &vfs_res, mount_id_out
        );

        if (err != MICROS_VFS_CORE_OK) {
            return err;
        }
        if (vfs_res == MICROS_VFS_RESULT_OK) {
            *result = MICROS_VFS_CONTROL_RESULT_OK;
        } else if (vfs_res == MICROS_VFS_RESULT_NOT_FOUND) {
            *result = MICROS_VFS_CONTROL_RESULT_NOT_FOUND;
        } else if (vfs_res == MICROS_VFS_RESULT_NO_SPACE) {
            *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
        } else if (vfs_res == MICROS_VFS_RESULT_IO) {
            *result = MICROS_VFS_CONTROL_RESULT_IO;
        } else {
            *result = MICROS_VFS_CONTROL_RESULT_ACCESS;
        }
        return MICROS_VFS_CORE_OK;
    }
    if (state->mfs_root) {
        request.path = path;
    } else {
        enum micros_vfs_core_error error = create_spawn_grant(
            io,
            state->ramfs_endpoint,
            (uint8_t *)path,
            decoded->path.size,
            MICROS_GRANT_PERMISSION_READ,
            &grant,
            result
        );
        if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_CONTROL_RESULT_OK) {
            return error;
        }
        request.grant = grant;
    }
    vfs_zero_bytes(response, sizeof(*response));
    called = io->ramfs_call != NULL
        && io->ramfs_call(io->context, &request, response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result == MICROS_RAMFS_RESULT_OK) {
        if (
            !vfs_namespace_response_node_is_valid(state, response)
            || response->count != 0
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_CONTROL_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (
        response->node != 0
        || response->file_size != 0
        || response->position != 0
        || response->count != 0
        || response->mode != 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result == MICROS_RAMFS_RESULT_NOT_FOUND) {
        *result = MICROS_VFS_CONTROL_RESULT_NOT_FOUND;
        return MICROS_VFS_CORE_OK;
    }
    if (response->result == MICROS_RAMFS_RESULT_NO_SPACE) {
        *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    if (response->failure == MICROS_VFS_RESULT_IO) {
        *result = MICROS_VFS_CONTROL_RESULT_IO;
        return MICROS_VFS_CORE_OK;
    }
    if (
        response->failure == MICROS_VFS_RESULT_ACCESS
        || response->result == MICROS_RAMFS_RESULT_NOT_DIRECTORY
        || (state->mfs_root && response->result == MICROS_RAMFS_RESULT_RANGE)
    ) {
        *result = MICROS_VFS_CONTROL_RESULT_ACCESS;
        return MICROS_VFS_CORE_OK;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

static enum micros_vfs_core_error read_spawn_executable(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_response *lookup,
    uint64_t read_limit,
    const struct micros_vfs_io *io,
    size_t *written_bytes,
    enum micros_vfs_control_result *result
)
{
    uint64_t offset = 0;
    uint64_t target_size = lookup->file_size < read_limit ? lookup->file_size : read_limit;

    *written_bytes = 0;
    while (offset < target_size) {
        struct micros_vfs_ramfs_request request;
        struct micros_vfs_ramfs_response response;
        micros_grant_t grant = MICROS_GRANT_NONE;
        enum micros_vfs_core_error error;
        uint64_t remaining = target_size - offset;

        vfs_zero_bytes(&request, sizeof(request));
        request.operation = MICROS_VFS_RAMFS_READ;
        request.node = lookup->node;
        request.file_offset = offset;
        request.file_size = lookup->file_size;
        vfs_zero_bytes(&response, sizeof(response));

        request.count = remaining > MICROS_VFS_TRANSFER_MAX
            ? MICROS_VFS_TRANSFER_MAX
            : (uint32_t)remaining;
        if (vfs_node_is_tmpfs(lookup->node)) {
            request.direct_buf = &state->spawn_executable_bytes[offset];
            grant = MICROS_GRANT_NONE;
        } else {
            error = create_spawn_grant(
                io,
                state->ramfs_endpoint,
                &state->spawn_executable_bytes[offset],
                request.count,
                MICROS_GRANT_PERMISSION_WRITE,
                &grant,
                result
            );
            if (
                error != MICROS_VFS_CORE_OK
                || *result != MICROS_VFS_CONTROL_RESULT_OK
            ) {
                return error;
            }
            request.grant = grant;
        }
        *written_bytes = (size_t)(offset + request.count);
        bool called = vfs_backend_call(state, io, &request, &response) == MICROS_VFS_BACKEND_OK;
        if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
            || !called) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (response.result != MICROS_RAMFS_RESULT_OK) {
            if (
                response.node != 0
                || response.file_size != 0
                || response.position != 0
                || response.count != 0
                || response.mode != 0
                || response.result
                    == MICROS_RAMFS_RESULT_GRANT
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            *result = response.failure == MICROS_VFS_RESULT_NO_SPACE
                ? MICROS_VFS_CONTROL_RESULT_NO_SPACE : MICROS_VFS_CONTROL_RESULT_IO;
            return MICROS_VFS_CORE_OK;
        }
        if (
            response.node != 0
            || response.mode != 0
            || response.file_size != lookup->file_size
            || response.count != request.count
            || response.position != offset + request.count
        ) {
            *result = MICROS_VFS_CONTROL_RESULT_IO;
            return MICROS_VFS_CORE_OK;
        }
        offset += request.count;
    }
    *result = MICROS_VFS_CONTROL_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

static bool spawn_image_request_is_valid(
    const struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request
)
{
    return (
        request->version == MICROS_VFS_PROTOCOL_VERSION
        && request->source == state->pm_endpoint
        && request->reply_token != 0
        && request->lifecycle_token != 0
        && request->semantic_pid != 0
        && request->request_grant != 0
        && request->request_grant != MICROS_GRANT_NONE
        && request->request_size >= MICROS_SPAWN_REQUEST_SIZE_MIN
        && request->request_size <= MICROS_SPAWN_REQUEST_SIZE_MAX
        && request->image_token == 0
        && request->descriptor_token == 0
        && request->child_endpoint == 0
        && (
            !request->trusted_init
            || request->parent_endpoint == 0
        )
        && (
            request->trusted_init
            || vfs_endpoint_is_canonical(
                request->parent_endpoint
            )
        )
        && (
            request->extra == 0
            || (
                !request->trusted_init
                && (request->extra & MICROS_VFS_PREPARE_IMAGE_BY_FD) != 0
                && (request->extra & ~MICROS_VFS_PREPARE_IMAGE_BY_FD) <= UINT32_MAX
            )
        )
        && state->phase == MICROS_VFS_PHASE_MOUNTED
        && state->spawn.phase == MICROS_VFS_SPAWN_IDLE
    );
}

static enum micros_vfs_core_error load_spawn_request(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_spawn_request *decoded,
    uint16_t *root_vnode,
    uint16_t *start_vnode,
    enum micros_vfs_control_result *result,
    struct micros_vfs_control_result_action *action
)
{
    struct micros_spawn_stack_layout stack_layout;
    enum micros_vfs_client_result client_result;

    if (
        state->last_image_token == UINT64_MAX
        || io == NULL
        || io->client_validate == NULL
        || io->client_copy == NULL
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (!request->trusted_init) {
        size_t parent_slot;
        const struct micros_vfs_process_record *parent;

        if (
            !vfs_find_process(
                state,
                request->parent_endpoint,
                &parent_slot
            )
        ) {
            *result = MICROS_VFS_CONTROL_RESULT_STATE;
            vfs_prepare_control_result(request, *result, action);
            return MICROS_VFS_CORE_OK;
        }
        parent = &state->processes[parent_slot];
        *root_vnode = parent->root_vnode;
        *start_vnode = parent->working_directory_vnode;
    }
    client_result = io->client_validate(
        io->context,
        state->pm_endpoint,
        request->request_grant,
        0,
        request->request_size,
        MICROS_GRANT_PERMISSION_READ
    );
    if (client_result != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    client_result = io->client_copy(
        io->context,
        MICROS_VFS_CLIENT_FROM_APPLICATION,
        state->pm_endpoint,
        request->request_grant,
        0,
        state->spawn_request_bytes,
        request->request_size
    );
    if (
        client_result != MICROS_VFS_CLIENT_OK
        || micros_spawn_request_decode(
            state->spawn_request_bytes,
            request->request_size,
            decoded
        ) != MICROS_SPAWN_REQUEST_OK
        || micros_spawn_stack_layout_plan(
            decoded,
            &stack_layout
        ) != MICROS_SPAWN_STACK_LAYOUT_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        (
            request->trusted_init
            && (
                state->spawn_request_bytes[
                    decoded->path.offset
                ] != '/'
                || decoded->descriptor_action_count != 0
            )
        )
        || !spawn_path_components_fit(
            &state->spawn_request_bytes[decoded->path.offset],
            decoded->path.size
        )
    ) {
        *result = request->trusted_init
                && (
                    state->spawn_request_bytes[
                        decoded->path.offset
                    ] != '/'
                    || decoded->descriptor_action_count != 0
                )
            ? MICROS_VFS_CONTROL_RESULT_STATE
            : MICROS_VFS_CONTROL_RESULT_TOO_BIG;
        vfs_zero_bytes(
            state->spawn_request_bytes,
            request->request_size
        );
        vfs_prepare_control_result(request, *result, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        state->spawn_request_bytes[decoded->path.offset] == '/'
    ) {
        *start_vnode = *root_vnode;
    }
    return MICROS_VFS_CORE_OK;
}

static void classify_spawn_executable(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_response *lookup,
    bool opened_exec,
    size_t *reserved_vnode_slot,
    size_t *executable_vnode_slot,
    enum micros_vfs_control_result *result
)
{
    bool existing_vnode;

    if (
        (
            lookup->mode & MICROS_RAMFS_MODE_TYPE_MASK
        ) != MICROS_RAMFS_MODE_REGULAR
        || (!opened_exec && (lookup->mode & UINT32_C(0111)) == 0)
    ) {
        *result = MICROS_VFS_CONTROL_RESULT_ACCESS;
    } else if (lookup->file_size == 0) {
        *result = MICROS_VFS_CONTROL_RESULT_EXECUTABLE;
    }
    existing_vnode = vfs_find_vnode_by_node(
        state,
        lookup->node,
        executable_vnode_slot
    );
    if (
        *result == MICROS_VFS_CONTROL_RESULT_OK
        && !existing_vnode
        && !vfs_find_free_vnode(state, reserved_vnode_slot)
    ) {
        *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
    }
}

static enum micros_vfs_core_error lookup_interp_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *caller_proc,
    uint16_t root_vnode,
    const char *interp_path,
    uint32_t interp_path_size,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_control_result *result,
    uint8_t *mount_id_out
)
{
    *mount_id_out = 0U;
    vfs_zero_bytes(response, sizeof(*response));
    if (caller_proc != NULL) {
        enum micros_vfs_result vfs_res = MICROS_VFS_RESULT_OK;
        enum micros_vfs_core_error err = vfs_namespace_lookup_path_ex(
            state, caller_proc, (const uint8_t *)interp_path, interp_path_size,
            false, 0U, false, false,
            state->spawn_executable_bytes, io, response, &vfs_res, mount_id_out
        );

        vfs_zero_bytes(state->spawn_executable_bytes, MICROS_VFS_PATH_MAX);
        if (err != MICROS_VFS_CORE_OK) {
            return err;
        }
        if (vfs_res == MICROS_VFS_RESULT_OK) {
            *result = MICROS_VFS_CONTROL_RESULT_OK;
        } else if (vfs_res == MICROS_VFS_RESULT_NOT_FOUND) {
            *result = MICROS_VFS_CONTROL_RESULT_NOT_FOUND;
        } else if (vfs_res == MICROS_VFS_RESULT_NO_SPACE) {
            *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
        } else if (vfs_res == MICROS_VFS_RESULT_IO) {
            *result = MICROS_VFS_CONTROL_RESULT_IO;
        } else {
            *result = MICROS_VFS_CONTROL_RESULT_ACCESS;
        }
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_ramfs_request req;
    micros_grant_t grant = MICROS_GRANT_NONE;

    vfs_zero_bytes(&req, sizeof(req));
    req.operation = MICROS_VFS_RAMFS_LOOKUP;
    req.start = state->vnodes[root_vnode - 1U].node;
    req.root = state->vnodes[root_vnode - 1U].node;
    req.length = interp_path_size;

    if (state->mfs_root) {
        req.path = (const uint8_t *)interp_path;
    } else {
        enum micros_vfs_core_error err = create_spawn_grant(
            io, state->ramfs_endpoint, (uint8_t *)interp_path, interp_path_size,
            MICROS_GRANT_PERMISSION_READ, &grant, result
        );
        if (err != MICROS_VFS_CORE_OK || *result != MICROS_VFS_CONTROL_RESULT_OK) {
            return err;
        }
        req.grant = grant;
    }
    bool called = io->ramfs_call != NULL
        && io->ramfs_call(io->context, &req, response) == MICROS_VFS_BACKEND_OK;
    if ((grant != MICROS_GRANT_NONE && vfs_revoke_backend_grant(io, grant) != MICROS_VFS_CORE_OK)
        || !called) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result == MICROS_RAMFS_RESULT_OK) {
        if (!vfs_namespace_response_node_is_valid(state, response) || response->count != 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *result = MICROS_VFS_CONTROL_RESULT_OK;
        return MICROS_VFS_CORE_OK;
    }
    if (response->result == MICROS_RAMFS_RESULT_NOT_FOUND) {
        *result = MICROS_VFS_CONTROL_RESULT_NOT_FOUND;
    } else if (response->result == MICROS_RAMFS_RESULT_NO_SPACE) {
        *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
    } else if (response->failure == MICROS_VFS_RESULT_IO) {
        *result = MICROS_VFS_CONTROL_RESULT_IO;
    } else {
        *result = MICROS_VFS_CONTROL_RESULT_ACCESS;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error maybe_resolve_elf_interp(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_spawn_request *decoded,
    const struct micros_vfs_process_record *caller_proc,
    uint16_t root_vnode,
    const struct micros_vfs_ramfs_response *target_lookup,
    uint8_t exec_mount_id,
    bool by_fd,
    uint32_t exec_fd,
    bool fd_can_interp,
    const struct micros_vfs_io *io,
    size_t *written_bytes,
    uint32_t *effective_exec_size,
    uint32_t *effective_req_size,
    uint64_t *rewritten_stack_out,
    bool *resolved_interp_out,
    enum micros_vfs_control_result *result
)
{
    char interp_path[MICROS_VFS_ELF_INTERP_PATH_MAX];
    enum vfs_elf_interp_status status;
    struct micros_vfs_ramfs_response interp_lookup;
    uint8_t interp_mount_id = 0U;
    uint32_t interp_path_len = 0U;
    uint32_t new_req_size = 0U;
    uint64_t new_stack = 0U;
    bool secure_mode = false;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&interp_lookup, sizeof(interp_lookup));

    *rewritten_stack_out = 0U;
    *resolved_interp_out = false;
    status = vfs_elf_parse_interp(
        state->spawn_executable_bytes,
        *effective_exec_size,
        interp_path,
        sizeof(interp_path)
    );
    if (status == VFS_ELF_INTERP_NONE) {
        return MICROS_VFS_CORE_OK;
    }
    if (status != VFS_ELF_INTERP_OK) {
        *result = MICROS_VFS_CONTROL_RESULT_EXECUTABLE;
        return MICROS_VFS_CORE_OK;
    }
    if (by_fd && !fd_can_interp) {
        *result = MICROS_VFS_CONTROL_RESULT_EXECUTABLE;
        return MICROS_VFS_CORE_OK;
    }

    while (interp_path[interp_path_len] != '\0') {
        ++interp_path_len;
    }
    if (!spawn_path_components_fit((const uint8_t *)interp_path, interp_path_len + 1U)) {
        *result = MICROS_VFS_CONTROL_RESULT_TOO_BIG;
        return MICROS_VFS_CORE_OK;
    }

    if (!vfs_mount_is_nosuid(state, exec_mount_id)
        && (target_lookup->mode & (MICROS_VFS_MODE_ISUID | MICROS_VFS_MODE_ISGID)) != 0U) {
        secure_mode = true;
    }
    if (caller_proc != NULL
        && (caller_proc->ruid != caller_proc->euid || caller_proc->rgid != caller_proc->egid)) {
        secure_mode = true;
    }

    /* Rewrite request first into scratch so we fail fast on E2BIG before I/O. */
    vfs_zero_bytes(vfs_interp_request_scratch, sizeof(vfs_interp_request_scratch));
    *result = vfs_elf_rewrite_interp_request(
        state->spawn_request_bytes,
        decoded,
        interp_path,
        by_fd,
        exec_fd,
        secure_mode,
        vfs_interp_request_scratch,
        sizeof(vfs_interp_request_scratch),
        &new_req_size,
        &new_stack
    );
    if (*result != MICROS_VFS_CONTROL_RESULT_OK) {
        vfs_zero_bytes(vfs_interp_request_scratch, sizeof(vfs_interp_request_scratch));
        return MICROS_VFS_CORE_OK;
    }

    /* Clear target bytes before looking up & loading the interpreter ELF. */
    if (*written_bytes != 0U) {
        vfs_zero_bytes(state->spawn_executable_bytes, *written_bytes);
        *written_bytes = 0U;
    }

    {
        uint8_t saved_req = state->active_unveil_req;
        uint8_t saved_sb = state->active_sandbox_flags;
        bool is_default_ldso =
            interp_path_len == 10U
            && interp_path[0] == '/' && interp_path[1] == 'l' && interp_path[2] == 'i'
            && interp_path[3] == 'b' && interp_path[4] == '/' && interp_path[5] == 'l'
            && interp_path[6] == 'd' && interp_path[7] == '.' && interp_path[8] == 's'
            && interp_path[9] == 'o';

        state->active_unveil_req = MICROS_UNVEIL_EXEC;
        if (is_default_ldso) {
            state->active_sandbox_flags |= MICROS_VFS_ACTIVE_SB_SKIP_UNVEIL;
        }
        error = lookup_interp_path(
            state, caller_proc, root_vnode, interp_path, interp_path_len + 1U,
            io, &interp_lookup, result, &interp_mount_id
        );
        state->active_unveil_req = saved_req;
        state->active_sandbox_flags = saved_sb;
    }
    if (error != MICROS_VFS_CORE_OK || *result != MICROS_VFS_CONTROL_RESULT_OK) {
        vfs_zero_bytes(vfs_interp_request_scratch, new_req_size);
        return error;
    }

    if (
        (interp_lookup.mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_RAMFS_MODE_REGULAR
        || vfs_mount_is_noexec(state, interp_mount_id)
        || (interp_lookup.mode & UINT32_C(0111)) == 0U
        || (caller_proc != NULL
            && !vfs_cred_check_permission(
                caller_proc, interp_lookup.mode,
                (uint32_t)interp_lookup.position, (uint32_t)(interp_lookup.position >> 32),
                MICROS_VFS_X_OK, false
            ))
    ) {
        *result = MICROS_VFS_CONTROL_RESULT_ACCESS;
    } else if (interp_lookup.file_size == 0U) {
        *result = MICROS_VFS_CONTROL_RESULT_EXECUTABLE;
    } else if (interp_lookup.file_size > MICROS_APPLICATION_EXECUTABLE_SIZE_MAX) {
        *result = MICROS_VFS_CONTROL_RESULT_TOO_BIG;
    } else {
        error = read_spawn_executable(
            state, &interp_lookup, interp_lookup.file_size, io, written_bytes, result
        );
        if (error != MICROS_VFS_CORE_OK) {
            (void)vfs_putnode(state, io, interp_lookup.node, 1);
            vfs_zero_bytes(vfs_interp_request_scratch, new_req_size);
            return error;
        }
    }

    if (vfs_putnode(state, io, interp_lookup.node, 1) != MICROS_VFS_CORE_OK) {
        vfs_zero_bytes(vfs_interp_request_scratch, new_req_size);
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != MICROS_VFS_CONTROL_RESULT_OK) {
        vfs_zero_bytes(vfs_interp_request_scratch, new_req_size);
        return MICROS_VFS_CORE_OK;
    }

    /* Disallow recursive PT_INTERP interpreters. */
    if (vfs_elf_parse_interp(
            state->spawn_executable_bytes,
            (size_t)interp_lookup.file_size,
            interp_path,
            sizeof(interp_path)
        ) != VFS_ELF_INTERP_NONE) {
        *result = MICROS_VFS_CONTROL_RESULT_EXECUTABLE;
        vfs_zero_bytes(vfs_interp_request_scratch, new_req_size);
        return MICROS_VFS_CORE_OK;
    }

    /* Commit rewritten spawn request with zeroed tail invariant preserved. */
    vfs_zero_bytes(state->spawn_request_bytes, request->request_size);
    vfs_copy_bytes(state->spawn_request_bytes, vfs_interp_request_scratch, new_req_size);
    vfs_zero_bytes(vfs_interp_request_scratch, new_req_size);

    *effective_exec_size = (uint32_t)interp_lookup.file_size;
    *effective_req_size = new_req_size;
    *rewritten_stack_out = new_stack;
    *resolved_interp_out = true;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error transfer_spawn_executable(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_spawn_request *decoded,
    const struct micros_vfs_process_record *caller_proc,
    uint16_t root_vnode,
    const struct micros_vfs_ramfs_response *lookup,
    uint8_t exec_mount_id,
    bool by_fd,
    uint32_t exec_fd,
    bool fd_can_interp,
    const struct micros_vfs_io *io,
    size_t *written_bytes,
    uint32_t *effective_exec_size,
    uint32_t *effective_req_size,
    uint64_t *rewritten_stack_out,
    micros_grant_t *executable_grant,
    micros_grant_t *request_grant,
    enum micros_vfs_control_result *result
)
{
    enum micros_vfs_core_error error;
    bool oversized = lookup->file_size > MICROS_APPLICATION_EXECUTABLE_SIZE_MAX;

    *written_bytes = 0;
    *effective_exec_size = oversized
        ? MICROS_VFS_TRANSFER_MAX
        : (uint32_t)lookup->file_size;
    *effective_req_size = request->request_size;
    *rewritten_stack_out = 0U;
    if (*result == MICROS_VFS_CONTROL_RESULT_OK) {
        /*
         * Static ELF images transferred directly to VM are bounded by
         * MICROS_APPLICATION_EXECUTABLE_SIZE_MAX. For larger files, read only
         * the leading page to probe for a PT_INTERP dynamic PIE (loaded by
         * /lib/ld.so up to MICROS_DL_MAX_IMAGE_SIZE) before returning TOO_BIG.
         */
        error = read_spawn_executable(
            state,
            lookup,
            oversized ? (uint64_t)MICROS_VFS_TRANSFER_MAX : lookup->file_size,
            io,
            written_bytes,
            result
        );
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
    }
    if (*result == MICROS_VFS_CONTROL_RESULT_OK) {
        bool resolved_interp = false;

        error = maybe_resolve_elf_interp(
            state, request, decoded, caller_proc, root_vnode, lookup, exec_mount_id,
            by_fd, exec_fd, fd_can_interp, io,
            written_bytes, effective_exec_size, effective_req_size, rewritten_stack_out,
            &resolved_interp, result
        );
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        if (*result == MICROS_VFS_CONTROL_RESULT_OK && oversized && !resolved_interp) {
            *result = MICROS_VFS_CONTROL_RESULT_TOO_BIG;
        }
    }
    if (*result == MICROS_VFS_CONTROL_RESULT_OK) {
        error = create_spawn_grant(
            io,
            state->vm_endpoint,
            state->spawn_executable_bytes,
            *effective_exec_size,
            MICROS_GRANT_PERMISSION_READ,
            executable_grant,
            result
        );
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
    }
    if (*result == MICROS_VFS_CONTROL_RESULT_OK) {
        return create_spawn_grant(
            io,
            state->vm_endpoint,
            state->spawn_request_bytes,
            *effective_req_size,
            MICROS_GRANT_PERMISSION_READ,
            request_grant,
            result
        );
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error commit_spawn_image(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_spawn_request *decoded,
    const struct micros_vfs_ramfs_response *lookup,
    const struct micros_vfs_io *io,
    bool by_fd,
    uint8_t exec_mount_id,
    size_t reserved_vnode_slot,
    size_t executable_vnode_slot,
    uint32_t effective_exec_size,
    uint32_t effective_req_size,
    uint64_t rewritten_stack,
    micros_grant_t executable_grant,
    micros_grant_t request_grant,
    struct micros_vfs_control_result_action *action
)
{
    enum micros_vfs_core_error error;

    if (by_fd) {
        if (state->vnodes[executable_vnode_slot].state != MICROS_VFS_VNODE_ACTIVE
            || state->vnodes[executable_vnode_slot].local_reference_count == UINT32_MAX) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        ++state->vnodes[executable_vnode_slot].local_reference_count;
    } else {
        error = vfs_namespace_integrate_vnode(
            state,
            lookup,
            reserved_vnode_slot,
            io,
            &executable_vnode_slot
        );
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
    }
    ++state->last_image_token;
    vfs_zero_bytes(&state->spawn, sizeof(state->spawn));
    state->spawn.phase = MICROS_VFS_SPAWN_IMAGE_PREPARED;
    state->spawn.trusted_init = request->trusted_init;
    state->spawn.descriptor_action_count = (uint8_t)decoded->descriptor_action_count;
    state->spawn.parent_endpoint = request->parent_endpoint;
    state->spawn.pm_spawn_token = request->lifecycle_token;
    state->spawn.image_token = state->last_image_token;
    state->spawn.semantic_pid = request->semantic_pid;
    state->spawn.request_size = effective_req_size;
    state->spawn.executable_vnode = (uint16_t)(executable_vnode_slot + 1);
    state->spawn.exec_mount_id = exec_mount_id;
    state->spawn.executable_size = effective_exec_size;
    state->spawn.executable_grant = executable_grant;
    state->spawn.request_grant = request_grant;
    if (decoded->descriptor_action_count != 0) {
        vfs_copy_bytes(
            state->spawn.descriptor_actions,
            decoded->descriptor_actions,
            decoded->descriptor_action_count
                * sizeof(state->spawn.descriptor_actions[0])
        );
    }
    vfs_prepare_control_result(
        request,
        MICROS_VFS_CONTROL_RESULT_OK,
        action
    );
    action->image_token = state->spawn.image_token;
    action->executable_grant = executable_grant;
    action->request_grant = request_grant;
    action->request_size = effective_req_size;
    action->executable_size = effective_exec_size;
    action->rewritten_stack = rewritten_stack;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_spawn_prepare_image(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    struct micros_spawn_request decoded;
    struct micros_vfs_ramfs_response lookup;
    micros_grant_t executable_grant = MICROS_GRANT_NONE;
    micros_grant_t request_grant = MICROS_GRANT_NONE;
    uint16_t root_vnode = 1;
    uint16_t start_vnode = 1;
    size_t reserved_vnode_slot = 0;
    size_t executable_vnode_slot = 0;
    size_t executable_written = 0;
    uint32_t effective_exec_size = 0U;
    uint32_t effective_req_size = request->request_size;
    uint64_t rewritten_stack = 0U;
    bool by_fd = (request->extra & MICROS_VFS_PREPARE_IMAGE_BY_FD) != 0;
    uint32_t exec_fd = 0U;
    bool fd_can_interp = false;
    bool opened_exec = false;
    const struct micros_vfs_process_record *caller_proc = NULL;
    uint8_t exec_mount_id = 0U;
    enum micros_vfs_control_result result =
        MICROS_VFS_CONTROL_RESULT_OK;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&lookup, sizeof(lookup));
    if (!spawn_image_request_is_valid(state, request)) {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    error = load_spawn_request(
        state,
        request,
        io,
        &decoded,
        &root_vnode,
        &start_vnode,
        &result,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || result != MICROS_VFS_CONTROL_RESULT_OK
    ) {
        return error;
    }
    if (by_fd) {
        size_t caller_slot = 0;
        size_t open_slot = 0;
        struct micros_vfs_open_file *open_file = NULL;

        exec_fd = (uint32_t)(request->extra & UINT32_C(0xffffffff));
        if (!vfs_find_process(state, request->parent_endpoint, &caller_slot)) {
            vfs_zero_bytes(state->spawn_request_bytes, request->request_size);
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
            return MICROS_VFS_CORE_OK;
        }
        if (vfs_resolve_descriptor(state, caller_slot, exec_fd, &open_slot, &open_file)
            != MICROS_VFS_RESULT_OK) {
            vfs_zero_bytes(state->spawn_request_bytes, request->request_size);
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_DESCRIPTOR, action);
            return MICROS_VFS_CORE_OK;
        }
        if ((open_file->access & (MICROS_VFS_ACCESS_EXEC | MICROS_VFS_ACCESS_READ)) == 0) {
            vfs_zero_bytes(state->spawn_request_bytes, request->request_size);
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_DESCRIPTOR, action);
            return MICROS_VFS_CORE_OK;
        }
        if (open_file->kind != MICROS_VFS_OBJECT_RAMFS || open_file->vnode == 0) {
            vfs_zero_bytes(state->spawn_request_bytes, request->request_size);
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
        if (vfs_sandbox_unveil_is_active(state, caller_slot)
            && (open_file->virt_flags & MICROS_VFS_OPEN_FLAG_UNVEIL_EXEC) == 0U) {
            vfs_zero_bytes(state->spawn_request_bytes, request->request_size);
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
        caller_proc = &state->processes[caller_slot];
        const struct micros_vfs_vnode *vnode = &state->vnodes[open_file->vnode - 1];

        opened_exec = (open_file->access & MICROS_VFS_ACCESS_EXEC) != 0;
        fd_can_interp = (caller_proc->descriptor_flags[exec_fd] & MICROS_VFS_FD_CLOEXEC) == 0U
            && (open_file->access & MICROS_VFS_ACCESS_READ) != 0U;
        exec_mount_id = (uint8_t)open_file->mount_id;
        if ((vnode->mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_RAMFS_MODE_REGULAR
            || vfs_mount_is_noexec(state, exec_mount_id)
            || (!opened_exec
                && ((vnode->mode & UINT32_C(0111)) == 0
                    || !vfs_cred_check_permission(
                        caller_proc, vnode->mode, vnode->uid, vnode->gid, MICROS_VFS_X_OK, false
                    )))) {
            vfs_zero_bytes(state->spawn_request_bytes, request->request_size);
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
        if (vnode->local_reference_count == UINT32_MAX) {
            vfs_zero_bytes(state->spawn_request_bytes, request->request_size);
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_NO_SPACE, action);
            return MICROS_VFS_CORE_OK;
        }
        lookup.result = MICROS_RAMFS_RESULT_OK;
        lookup.node = vnode->node;
        lookup.file_size = vnode->size;
        lookup.mode = vnode->mode;
        executable_vnode_slot = (size_t)(open_file->vnode - 1U);
    } else {
        size_t caller_slot;

        if (!request->trusted_init && vfs_find_process(state, request->parent_endpoint, &caller_slot)) {
            caller_proc = &state->processes[caller_slot];
        }
        state->active_unveil_req = MICROS_UNVEIL_EXEC;
        state->active_sandbox_flags = 0U;
        error = call_spawn_lookup(
            state,
            caller_proc,
            &decoded,
            start_vnode,
            root_vnode,
            io,
            &lookup,
            &result,
            &exec_mount_id
        );
        state->active_unveil_req = 0U;
        state->active_sandbox_flags = 0U;
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        if (result != MICROS_VFS_CONTROL_RESULT_OK) {
            vfs_zero_bytes(
                state->spawn_request_bytes,
                request->request_size
            );
            vfs_prepare_control_result(request, result, action);
            return MICROS_VFS_CORE_OK;
        }
        if (
            caller_proc != NULL
            && ((lookup.mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_RAMFS_MODE_REGULAR
                || vfs_mount_is_noexec(state, exec_mount_id)
                || !vfs_cred_check_permission(
                    caller_proc, lookup.mode,
                    (uint32_t)lookup.position, (uint32_t)(lookup.position >> 32),
                    MICROS_VFS_X_OK, false
                ))
        ) {
            error = discard_spawn_preparation(
                state, io, lookup.node, MICROS_GRANT_NONE, MICROS_GRANT_NONE,
                request->request_size, 0
            );
            if (error != MICROS_VFS_CORE_OK) {
                return error;
            }
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_ACCESS, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    classify_spawn_executable(
        state,
        &lookup,
        opened_exec,
        &reserved_vnode_slot,
        &executable_vnode_slot,
        &result
    );
    error = transfer_spawn_executable(
        state,
        request,
        &decoded,
        caller_proc,
        root_vnode,
        &lookup,
        exec_mount_id,
        by_fd,
        exec_fd,
        fd_can_interp,
        io,
        &executable_written,
        &effective_exec_size,
        &effective_req_size,
        &rewritten_stack,
        &executable_grant,
        &request_grant,
        &result
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result != MICROS_VFS_CONTROL_RESULT_OK) {
        error = discard_spawn_preparation(
            state,
            io,
            by_fd ? 0 : lookup.node,
            executable_grant,
            request_grant,
            effective_req_size > request->request_size ? effective_req_size : request->request_size,
            executable_written
        );
        if (error != MICROS_VFS_CORE_OK) {
            return error;
        }
        vfs_prepare_control_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    return commit_spawn_image(
        state,
        request,
        &decoded,
        &lookup,
        io,
        by_fd,
        exec_mount_id,
        reserved_vnode_slot,
        executable_vnode_slot,
        effective_exec_size,
        effective_req_size,
        rewritten_stack,
        executable_grant,
        request_grant,
        action
    );
}

struct spawn_descriptor_preparation {
    uint16_t child_descriptors[MICROS_VFS_DESCRIPTOR_CAPACITY];
    size_t open_file_slots[3];
    uint16_t root_vnode;
    uint16_t working_directory_vnode;
    uint8_t root_mount_id;
    uint8_t cwd_mount_id;
};

static bool spawn_descriptor_request_is_valid(
    const struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request
)
{
    return (
        request->version == MICROS_VFS_PROTOCOL_VERSION
        && request->source == state->pm_endpoint
        && request->reply_token != 0
        && request->lifecycle_token != 0
        && request->image_token != 0
        && request->semantic_pid != 0
        && !request->trusted_init
        && request->parent_endpoint == 0
        && request->request_grant == 0
        && request->request_size == 0
        && request->descriptor_token == 0
        && request->child_endpoint == 0
        && state->phase == MICROS_VFS_PHASE_MOUNTED
        && state->spawn.phase
            == MICROS_VFS_SPAWN_IMAGE_PREPARED
        && request->lifecycle_token
            == state->spawn.pm_spawn_token
        && request->image_token == state->spawn.image_token
        && request->semantic_pid == state->spawn.semantic_pid
    );
}

static enum micros_vfs_core_error
reserve_trusted_spawn_descriptors(
    struct micros_vfs_state *state,
    struct spawn_descriptor_preparation *preparation,
    enum micros_vfs_control_result *result
)
{
    preparation->root_vnode = 1;
    preparation->working_directory_vnode = 1;
    if (state->spawn.descriptor_action_count != 0) {
        *result = MICROS_VFS_CONTROL_RESULT_STATE;
        return MICROS_VFS_CORE_OK;
    }
    if (
        !vfs_find_free_open_files(
            state,
            3,
            preparation->open_file_slots
        )
        || state->vnodes[0].local_reference_count
            > UINT32_MAX - 2
    ) {
        *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    preparation->child_descriptors[0] =
        (uint16_t)(preparation->open_file_slots[0] + 1);
    preparation->child_descriptors[1] =
        (uint16_t)(preparation->open_file_slots[1] + 1);
    preparation->child_descriptors[2] =
        (uint16_t)(preparation->open_file_slots[2] + 1);
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error
reserve_public_spawn_descriptors(
    struct micros_vfs_state *state,
    struct spawn_descriptor_preparation *preparation,
    enum micros_vfs_control_result *result
)
{
    const struct micros_vfs_process_record *parent;
    size_t parent_slot;
    size_t descriptor;
    uint16_t incremented[MICROS_SPAWN_DESCRIPTOR_ACTION_CAPACITY];
    size_t incremented_count = 0;

    if (
        !vfs_find_process(
            state,
            state->spawn.parent_endpoint,
            &parent_slot
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    parent = &state->processes[parent_slot];
    preparation->root_vnode = parent->root_vnode;
    preparation->working_directory_vnode =
        parent->working_directory_vnode;
    preparation->root_mount_id = parent->root_mount_id;
    preparation->cwd_mount_id = parent->cwd_mount_id;
    for (
        descriptor = 0;
        descriptor < state->spawn.descriptor_action_count;
        ++descriptor
    ) {
        const struct micros_spawn_descriptor_action *item =
            &state->spawn.descriptor_actions[descriptor];
        uint16_t reference;

        if (
            item->source >= MICROS_VFS_DESCRIPTOR_CAPACITY
            || item->destination >= MICROS_VFS_DESCRIPTOR_CAPACITY
            || preparation->child_descriptors[item->destination] != 0
        ) {
            *result = MICROS_VFS_CONTROL_RESULT_STATE;
            goto rollback;
        }
        reference = parent->descriptors[item->source];
        if (reference == 0) {
            *result = MICROS_VFS_CONTROL_RESULT_DESCRIPTOR;
            goto rollback;
        }
        if (state->open_files[reference - 1].reference_count == UINT32_MAX) {
            *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
            goto rollback;
        }
        ++state->open_files[reference - 1].reference_count;
        incremented[incremented_count++] = reference;
        preparation->child_descriptors[item->destination] =
            reference;
    }
    if (
        preparation->root_vnode
            == preparation->working_directory_vnode
        && state->vnodes[preparation->root_vnode - 1]
            .local_reference_count > UINT32_MAX - 2
    ) {
        *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
        goto rollback;
    }
    if (
        preparation->root_vnode
            != preparation->working_directory_vnode
        && (
            state->vnodes[preparation->root_vnode - 1]
                .local_reference_count == UINT32_MAX
            || state->vnodes[
                preparation->working_directory_vnode - 1
            ].local_reference_count == UINT32_MAX
        )
    ) {
        *result = MICROS_VFS_CONTROL_RESULT_NO_SPACE;
        goto rollback;
    }
    return MICROS_VFS_CORE_OK;

rollback:
    while (incremented_count != 0) {
        --incremented_count;
        --state->open_files[incremented[incremented_count] - 1]
            .reference_count;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error reserve_spawn_descriptor_state(
    struct micros_vfs_state *state,
    struct spawn_descriptor_preparation *preparation,
    enum micros_vfs_control_result *result
)
{
    return state->spawn.trusted_init
        ? reserve_trusted_spawn_descriptors(
            state,
            preparation,
            result
        )
        : reserve_public_spawn_descriptors(
            state,
            preparation,
            result
        );
}

static void commit_spawn_descriptors(
    struct micros_vfs_state *state,
    const struct spawn_descriptor_preparation *preparation
)
{
    if (state->spawn.trusted_init) {
        state->open_files[preparation->open_file_slots[0]] =
            (struct micros_vfs_open_file){
                .state = MICROS_VFS_OPEN_FILE_ACTIVE,
                .kind = MICROS_VFS_OBJECT_CONSOLE,
                .access = MICROS_VFS_ACCESS_READ,
                .open_flags = MICROS_VFS_OPEN_READ,
                .reference_count = 1,
            };
        state->open_files[preparation->open_file_slots[1]] =
            (struct micros_vfs_open_file){
                .state = MICROS_VFS_OPEN_FILE_ACTIVE,
                .kind = MICROS_VFS_OBJECT_CONSOLE,
                .access = MICROS_VFS_ACCESS_WRITE,
                .open_flags = MICROS_VFS_OPEN_WRITE,
                .reference_count = 1,
            };
        state->open_files[preparation->open_file_slots[2]] =
            state->open_files[preparation->open_file_slots[1]];
    }
    ++state->vnodes[preparation->root_vnode - 1]
        .local_reference_count;
    ++state->vnodes[
        preparation->working_directory_vnode - 1
    ].local_reference_count;
    ++state->last_descriptor_token;
    state->spawn.phase =
        MICROS_VFS_SPAWN_DESCRIPTORS_PREPARED;
    state->spawn.reserved1 = 0;
    state->spawn.descriptor_token =
        state->last_descriptor_token;
    state->spawn.child_root_vnode = preparation->root_vnode;
    state->spawn.child_working_directory_vnode =
        preparation->working_directory_vnode;
    state->spawn.child_root_mount_id = preparation->root_mount_id;
    state->spawn.child_cwd_mount_id = preparation->cwd_mount_id;
    vfs_copy_bytes(
        state->spawn.child_descriptors,
        preparation->child_descriptors,
        sizeof(state->spawn.child_descriptors)
    );
}

enum micros_vfs_core_error vfs_spawn_prepare_descriptors(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    struct spawn_descriptor_preparation preparation;
    enum micros_vfs_control_result result =
        MICROS_VFS_CONTROL_RESULT_OK;
    enum micros_vfs_core_error error;

    vfs_zero_bytes(&preparation, sizeof(preparation));

    if (!spawn_descriptor_request_is_valid(state, request)) {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (state->last_descriptor_token == UINT64_MAX) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    error = reserve_spawn_descriptor_state(
        state,
        &preparation,
        &result
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (result != MICROS_VFS_CONTROL_RESULT_OK) {
        vfs_prepare_control_result(request, result, action);
        return MICROS_VFS_CORE_OK;
    }
    commit_spawn_descriptors(state, &preparation);
    vfs_prepare_control_result(
        request,
        MICROS_VFS_CONTROL_RESULT_OK,
        action
    );
    action->descriptor_token = state->spawn.descriptor_token;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_spawn_abort_descriptors(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    size_t descriptor;

    if (
        request->version != MICROS_VFS_PROTOCOL_VERSION
        || request->source != state->pm_endpoint
        || request->reply_token == 0
        || request->lifecycle_token == 0
        || request->image_token == 0
        || request->descriptor_token == 0
        || request->semantic_pid != 0
        || request->trusted_init
        || request->parent_endpoint != 0
        || request->request_grant != 0
        || request->request_size != 0
        || request->child_endpoint != 0
        || state->phase != MICROS_VFS_PHASE_MOUNTED
        || state->spawn.phase
            != MICROS_VFS_SPAWN_DESCRIPTORS_PREPARED
        || request->lifecycle_token
            != state->spawn.pm_spawn_token
        || request->image_token != state->spawn.image_token
        || request->descriptor_token
            != state->spawn.descriptor_token
    ) {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->ramfs_call == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    descriptor = state->spawn.trusted_init
        ? 3
        : state->spawn.descriptor_action_count;
    while (descriptor != 0) {
        uint16_t reference;

        --descriptor;
        if (state->spawn.trusted_init) {
            reference =
                state->spawn.child_descriptors[descriptor];
        } else {
            uint16_t destination =
                state->spawn.descriptor_actions[descriptor].destination;

            if (destination >= MICROS_VFS_DESCRIPTOR_CAPACITY) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            reference = state->spawn.child_descriptors[destination];
        }
        if (
            !vfs_reference_is_valid(
                reference,
                MICROS_VFS_OPEN_FILE_CAPACITY
            )
            || vfs_release_open_file_reference(
                state,
                reference - 1,
                io
            ) != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (
        vfs_release_vnode_reference(
            state,
            state->spawn.child_working_directory_vnode - 1,
            io
        ) != MICROS_VFS_CORE_OK
        || vfs_release_vnode_reference(
            state,
            state->spawn.child_root_vnode - 1,
            io
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->spawn.phase = MICROS_VFS_SPAWN_IMAGE_PREPARED;
    state->spawn.reserved1 = 0;
    state->spawn.descriptor_token = 0;
    state->spawn.child_root_vnode = 0;
    state->spawn.child_working_directory_vnode = 0;
    state->spawn.child_root_mount_id = 0;
    state->spawn.child_cwd_mount_id = 0;
    state->spawn.child_endpoint = 0;
    vfs_zero_bytes(
        state->spawn.child_descriptors,
        sizeof(state->spawn.child_descriptors)
    );
    vfs_prepare_control_result(
        request,
        MICROS_VFS_CONTROL_RESULT_OK,
        action
    );
    return MICROS_VFS_CORE_OK;
}

static bool hidden_control_request_is_canonical(
    const struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request
)
{
    return (
        request->version == MICROS_VFS_PROTOCOL_VERSION
        && request->source == state->pm_endpoint
        && request->reply_token != 0
        && request->lifecycle_token != 0
        && request->image_token != 0
        && request->descriptor_token != 0
        && request->semantic_pid == 0
        && !request->trusted_init
        && request->parent_endpoint == 0
        && request->request_grant == 0
        && request->request_size == 0
        && vfs_endpoint_is_canonical(request->child_endpoint)
        && request->child_endpoint != state->self_endpoint
        && request->child_endpoint != state->vm_endpoint
        && request->child_endpoint != state->pm_endpoint
        && request->child_endpoint != state->ramfs_endpoint
        && request->child_endpoint != state->tty_endpoint
    );
}

enum micros_vfs_core_error vfs_spawn_commit_hidden(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    struct micros_vfs_process_record *child;
    size_t child_slot;

    if (
        !hidden_control_request_is_canonical(state, request)
        || state->phase != MICROS_VFS_PHASE_MOUNTED
        || state->spawn.phase
            != MICROS_VFS_SPAWN_DESCRIPTORS_PREPARED
        || request->lifecycle_token
            != state->spawn.pm_spawn_token
        || request->image_token != state->spawn.image_token
        || request->descriptor_token
            != state->spawn.descriptor_token
    ) {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    child_slot = vfs_endpoint_slot(request->child_endpoint);
    if (state->processes[child_slot].state != MICROS_VFS_PROCESS_FREE) {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    child = &state->processes[child_slot];
    child->state = MICROS_VFS_PROCESS_ACTIVE;
    child->endpoint = request->child_endpoint;
    child->semantic_pid = state->spawn.semantic_pid;
    child->root_vnode = state->spawn.child_root_vnode;
    child->working_directory_vnode =
        state->spawn.child_working_directory_vnode;
    child->root_mount_id = state->spawn.child_root_mount_id;
    child->cwd_mount_id = state->spawn.child_cwd_mount_id;
    if (state->spawn.trusted_init) {
        child->pgid = 1;
        child->sid = 1;
        child->has_ctty = true;
        child->umask = MICROS_VFS_DEFAULT_UMASK;
        vfs_rlimit_init_defaults(state, child_slot);
        vfs_sandbox_init_process(state, child_slot);
        vfs_container_init_process(state, child_slot, child->semantic_pid);
        state->ctty_sid = 1;
        state->ctty_fg_pgid = 1;
    } else {
        size_t parent_slot;

        if (vfs_find_process(state, state->spawn.parent_endpoint, &parent_slot)) {
            if (!vfs_sandbox_copy_for_spawn(state, child_slot, parent_slot)) {
                vfs_zero_bytes(child, sizeof(*child));
                vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_NO_SPACE, action);
                return MICROS_VFS_CORE_OK;
            }
            child->pgid = state->processes[parent_slot].pgid;
            child->sid = state->processes[parent_slot].sid;
            child->has_ctty = state->processes[parent_slot].has_ctty;
            vfs_cred_copy_process(child, &state->processes[parent_slot]);
            vfs_rlimit_copy_process(state, child_slot, parent_slot);
            vfs_container_copy_process(state, child_slot, parent_slot, child->semantic_pid);
        } else {
            vfs_rlimit_init_defaults(state, child_slot);
            vfs_sandbox_init_process(state, child_slot);
            vfs_container_init_process(state, child_slot, child->semantic_pid);
        }
    }
    vfs_copy_bytes(
        child->descriptors,
        state->spawn.child_descriptors,
        sizeof(child->descriptors)
    );
    state->spawn.phase = MICROS_VFS_SPAWN_HIDDEN_COMMITTED;
    state->spawn.child_endpoint = request->child_endpoint;
    vfs_prepare_control_result(
        request,
        MICROS_VFS_CONTROL_RESULT_OK,
        action
    );
    if (!state->spawn.trusted_init && state->spawn.executable_vnode != 0) {
        const struct micros_vfs_vnode *exec_node =
            &state->vnodes[state->spawn.executable_vnode - 1];
        uint32_t setid = (vfs_mount_is_nosuid(state, state->spawn.exec_mount_id)
                          || vfs_sandbox_blocks_setid(state, child_slot))
            ? 0U
            : (exec_node->mode & (MICROS_VFS_MODE_ISUID | MICROS_VFS_MODE_ISGID));

        if (setid != 0) {
            action->image_token = setid;
            action->descriptor_token =
                (uint64_t)exec_node->uid | ((uint64_t)exec_node->gid << 32);
        }
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_spawn_revert_hidden(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    struct micros_vfs_process_record *child;

    if (
        !hidden_control_request_is_canonical(state, request)
        || state->phase != MICROS_VFS_PHASE_MOUNTED
        || state->spawn.phase
            != MICROS_VFS_SPAWN_HIDDEN_COMMITTED
        || request->lifecycle_token
            != state->spawn.pm_spawn_token
        || request->image_token != state->spawn.image_token
        || request->descriptor_token
            != state->spawn.descriptor_token
        || request->child_endpoint
            != state->spawn.child_endpoint
    ) {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    {
        size_t revert_slot = vfs_endpoint_slot(state->spawn.child_endpoint);

        child = &state->processes[revert_slot];
        vfs_zero_bytes(child, sizeof(*child));
        vfs_zero_bytes(
            state->process_rlimits[revert_slot],
            sizeof(state->process_rlimits[revert_slot])
        );
        vfs_sandbox_clear_process(state, revert_slot);
        vfs_zero_bytes(&state->container[revert_slot], sizeof(state->container[revert_slot]));
    }
    state->spawn.phase =
        MICROS_VFS_SPAWN_DESCRIPTORS_PREPARED;
    state->spawn.child_endpoint = 0;
    vfs_prepare_control_result(
        request,
        MICROS_VFS_CONTROL_RESULT_OK,
        action
    );
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_spawn_release_image(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    size_t vnode_slot;

    if (
        request->version != MICROS_VFS_PROTOCOL_VERSION
        || request->source != state->pm_endpoint
        || request->reply_token == 0
        || request->lifecycle_token == 0
        || request->image_token == 0
        || request->trusted_init
        || request->parent_endpoint != 0
        || request->semantic_pid != 0
        || request->request_grant != 0
        || request->request_size != 0
        || request->descriptor_token != 0
        || request->child_endpoint != 0
        || state->phase != MICROS_VFS_PHASE_MOUNTED
        || (
            state->spawn.phase
                != MICROS_VFS_SPAWN_IMAGE_PREPARED
            && state->spawn.phase
                != MICROS_VFS_SPAWN_HIDDEN_COMMITTED
        )
        || request->lifecycle_token
            != state->spawn.pm_spawn_token
        || request->image_token != state->spawn.image_token
    ) {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    vnode_slot = state->spawn.executable_vnode - 1;
    if (
        vfs_revoke_backend_grant(
            io,
            state->spawn.request_grant
        ) != MICROS_VFS_CORE_OK
        || vfs_revoke_backend_grant(
            io,
            state->spawn.executable_grant
        ) != MICROS_VFS_CORE_OK
        || vfs_release_vnode_reference(
            state,
            vnode_slot,
            io
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_zero_bytes(
        state->spawn_request_bytes,
        state->spawn.request_size
    );
    vfs_zero_bytes(
        state->spawn_executable_bytes,
        state->spawn.executable_size
    );
    vfs_zero_bytes(&state->spawn, sizeof(state->spawn));
    vfs_prepare_control_result(
        request,
        MICROS_VFS_CONTROL_RESULT_OK,
        action
    );
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_spawn_exec_commit(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    size_t process_slot;
    size_t vnode_slot;
    uint32_t descriptor;

    if (
        request->version != MICROS_VFS_PROTOCOL_VERSION
        || request->source != state->pm_endpoint
        || request->reply_token == 0
        || request->lifecycle_token == 0
        || request->image_token == 0
        || request->semantic_pid == 0
        || request->trusted_init
        || request->parent_endpoint != 0
        || request->request_grant != 0
        || request->request_size != 0
        || request->descriptor_token != 0
        || !vfs_endpoint_is_canonical(request->child_endpoint)
        || state->phase != MICROS_VFS_PHASE_MOUNTED
        || state->spawn.phase != MICROS_VFS_SPAWN_IMAGE_PREPARED
        || state->spawn.trusted_init
        || request->lifecycle_token != state->spawn.pm_spawn_token
        || request->image_token != state->spawn.image_token
        || request->semantic_pid != state->spawn.semantic_pid
        || request->child_endpoint != state->spawn.parent_endpoint
        || !vfs_find_process(state, request->child_endpoint, &process_slot)
        || state->pending.endpoint == request->child_endpoint
        || state->processes[process_slot].waiter_kind != MICROS_VFS_WAITER_NONE
    ) {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->ramfs_call == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    {
        const struct micros_vfs_vnode *exec_node = &state->vnodes[state->spawn.executable_vnode - 1];
        uint32_t exec_setid = (vfs_mount_is_nosuid(state, state->spawn.exec_mount_id)
                               || vfs_sandbox_blocks_setid(state, process_slot))
            ? 0U : (exec_node->mode & (MICROS_VFS_MODE_ISUID | MICROS_VFS_MODE_ISGID));
        uint32_t exec_uid = exec_node->uid;
        uint32_t exec_gid = exec_node->gid;

        vfs_sandbox_on_exec(state, process_slot);

        vnode_slot = state->spawn.executable_vnode - 1;
        if (
            vfs_revoke_backend_grant(io, state->spawn.request_grant) != MICROS_VFS_CORE_OK
            || vfs_revoke_backend_grant(io, state->spawn.executable_grant) != MICROS_VFS_CORE_OK
            || vfs_release_vnode_reference(state, vnode_slot, io) != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_zero_bytes(state->spawn_request_bytes, state->spawn.request_size);
        vfs_zero_bytes(state->spawn_executable_bytes, state->spawn.executable_size);
        vfs_zero_bytes(&state->spawn, sizeof(state->spawn));

        if (io->file_exit != NULL && !io->file_exit(io->context, request->child_endpoint)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (vfs_release_process_map_pins(state, process_slot, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        for (descriptor = 0; descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY; ++descriptor) {
            if (state->processes[process_slot].descriptors[descriptor] != 0) {
                if ((state->processes[process_slot].descriptor_flags[descriptor]
                     & MICROS_VFS_FD_CLOEXEC) != 0) {
                    if (vfs_close_descriptor(state, process_slot, descriptor, io) != MICROS_VFS_CORE_OK) {
                        return MICROS_VFS_CORE_ERROR_INVARIANT;
                    }
                } else {
                    state->processes[process_slot].descriptor_flags[descriptor] &=
                        (uint8_t)~MICROS_VFS_FD_CLOFORK;
                }
            }
        }
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_OK,
            action
        );
        if (exec_setid != 0) {
            action->image_token = exec_setid;
            action->descriptor_token = (uint64_t)exec_uid | ((uint64_t)exec_gid << 32);
        }
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_spawn_fork_process(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    size_t parent_slot;
    size_t child_slot;
    const struct micros_vfs_process_record *parent;
    struct micros_vfs_process_record *child;
    struct micros_vfs_vnode *root_node;
    struct micros_vfs_vnode *cwd_node;
    uint16_t inc_files[MICROS_VFS_DESCRIPTOR_CAPACITY];
    size_t inc_file_count = 0;
    uint16_t inc_vnodes[MICROS_VFS_MAP_PIN_CAPACITY];
    size_t inc_vnode_count = 0;
    uint32_t descriptor;

    if (
        request->version != MICROS_VFS_PROTOCOL_VERSION
        || request->source != state->pm_endpoint
        || request->reply_token == 0
        || request->lifecycle_token == 0
        || request->semantic_pid == 0
        || request->trusted_init
        || request->image_token != 0
        || request->request_grant != 0
        || request->request_size != 0
        || request->descriptor_token != 0
        || !vfs_endpoint_is_canonical(request->parent_endpoint)
        || !vfs_endpoint_is_canonical(request->child_endpoint)
        || request->parent_endpoint == request->child_endpoint
        || request->child_endpoint == state->self_endpoint
        || request->child_endpoint == state->vm_endpoint
        || request->child_endpoint == state->pm_endpoint
        || request->child_endpoint == state->ramfs_endpoint
        || request->child_endpoint == state->tty_endpoint
        || state->phase != MICROS_VFS_PHASE_MOUNTED
        || state->spawn.phase != MICROS_VFS_SPAWN_IDLE
        || !vfs_find_process(state, request->parent_endpoint, &parent_slot)
        || state->pending.endpoint == request->parent_endpoint
        || state->processes[parent_slot].waiter_kind != MICROS_VFS_WAITER_NONE
    ) {
        vfs_prepare_control_result(
            request, MICROS_VFS_CONTROL_RESULT_STATE, action
        );
        return MICROS_VFS_CORE_OK;
    }
    child_slot = vfs_endpoint_slot(request->child_endpoint);
    if (state->processes[child_slot].state != MICROS_VFS_PROCESS_FREE) {
        vfs_prepare_control_result(
            request, MICROS_VFS_CONTROL_RESULT_STATE, action
        );
        return MICROS_VFS_CORE_OK;
    }

    parent = &state->processes[parent_slot];
    root_node = &state->vnodes[parent->root_vnode - 1];
    cwd_node = &state->vnodes[parent->working_directory_vnode - 1];
    if (
        parent->root_vnode == parent->working_directory_vnode
            ? root_node->local_reference_count > UINT32_MAX - 2
            : (root_node->local_reference_count == UINT32_MAX
                || cwd_node->local_reference_count == UINT32_MAX)
    ) {
        vfs_prepare_control_result(
            request, MICROS_VFS_CONTROL_RESULT_NO_SPACE, action
        );
        return MICROS_VFS_CORE_OK;
    }
    ++root_node->local_reference_count;
    ++cwd_node->local_reference_count;
    for (descriptor = 0; descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY; ++descriptor) {
        uint16_t file_ref = parent->descriptors[descriptor];

        if (file_ref == 0 || (parent->descriptor_flags[descriptor] & MICROS_VFS_FD_CLOFORK) != 0) {
            continue;
        }
        if (state->open_files[file_ref - 1].reference_count == UINT32_MAX) {
            goto fork_rollback;
        }
        ++state->open_files[file_ref - 1].reference_count;
        inc_files[inc_file_count++] = file_ref;
    }
    for (size_t pin = 0; pin < MICROS_VFS_MAP_PIN_CAPACITY; ++pin) {
        uint16_t vref = (uint16_t)(parent->map_pins[pin] & MICROS_VFS_MAP_PIN_VNODE_MASK);

        if (vref == 0) {
            continue;
        }
        if (state->vnodes[vref - 1].local_reference_count == UINT32_MAX) {
            goto fork_rollback;
        }
        ++state->vnodes[vref - 1].local_reference_count;
        inc_vnodes[inc_vnode_count++] = vref;
    }

    if (!vfs_sandbox_can_fork(state, parent_slot)) {
        goto fork_rollback;
    }

    child = &state->processes[child_slot];
    vfs_zero_bytes(child, sizeof(*child));
    child->state = MICROS_VFS_PROCESS_ACTIVE;
    child->endpoint = request->child_endpoint;
    child->semantic_pid = request->semantic_pid;
    child->root_vnode = parent->root_vnode;
    child->working_directory_vnode = parent->working_directory_vnode;
    child->root_mount_id = parent->root_mount_id;
    child->cwd_mount_id = parent->cwd_mount_id;
    child->pgid = parent->pgid;
    child->sid = parent->sid;
    child->has_ctty = parent->has_ctty;
    vfs_cred_copy_process(child, parent);
    vfs_rlimit_copy_process(state, child_slot, parent_slot);
    vfs_sandbox_fork_process(state, child_slot, parent_slot);
    vfs_container_copy_process(state, child_slot, parent_slot, child->semantic_pid);
    for (descriptor = 0; descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY; ++descriptor) {
        uint16_t file_ref = parent->descriptors[descriptor];

        if (file_ref == 0 || (parent->descriptor_flags[descriptor] & MICROS_VFS_FD_CLOFORK) != 0) {
            continue;
        }
        child->descriptors[descriptor] = file_ref;
        child->descriptor_flags[descriptor] = parent->descriptor_flags[descriptor];
    }
    vfs_copy_bytes(child->map_pins, parent->map_pins, sizeof(child->map_pins));
    vfs_prepare_control_result(
        request, MICROS_VFS_CONTROL_RESULT_OK, action
    );
    return MICROS_VFS_CORE_OK;

fork_rollback:
    while (inc_vnode_count != 0) {
        --inc_vnode_count;
        --state->vnodes[inc_vnodes[inc_vnode_count] - 1].local_reference_count;
    }
    while (inc_file_count != 0) {
        --inc_file_count;
        --state->open_files[inc_files[inc_file_count] - 1].reference_count;
    }
    --cwd_node->local_reference_count;
    --root_node->local_reference_count;
    vfs_prepare_control_result(
        request, MICROS_VFS_CONTROL_RESULT_NO_SPACE, action
    );
    return MICROS_VFS_CORE_OK;
}
