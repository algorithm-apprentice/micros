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
    switch (mode & RAMFS_MODE_TYPE_MASK) {
    case RAMFS_MODE_REGULAR: return 8U;
    case RAMFS_MODE_DIRECTORY: return 4U;
    case VFS_MODE_FIFO: return 1U;
    case VFS_MODE_CHAR: return 2U;
    case VFS_MODE_BLOCK: return 6U;
    case VFS_MODE_SYMLINK: return 10U;
    case VFS_MODE_SOCK: return 12U;
    default: return 0U;
    }
}

static bool map_read_failure(const struct vfs_ramfs_response *response)
{
    if (!vfs_ramfs_response_fields_are_zero(response)) {
        return false;
    }
    return response->failure != VFS_RESULT_OK;
}

static bool map_write_result(
    const struct vfs_ramfs_response *response,
    enum vfs_result *result
)
{
    if (!vfs_ramfs_response_fields_are_zero(response)) {
        return false;
    }
    if (response->failure != VFS_RESULT_OK) {
        *result = response->failure;
        return true;
    }
    switch (response->result) {
    case RAMFS_RESULT_NO_SPACE:
        *result = VFS_RESULT_NO_SPACE;
        return true;
    case RAMFS_RESULT_RANGE:
        *result = VFS_RESULT_RANGE;
        return true;
    case RAMFS_RESULT_BAD_TYPE:
    case RAMFS_RESULT_BAD_VERSION:
    case RAMFS_RESULT_MALFORMED:
    case RAMFS_RESULT_CALLER:
    case RAMFS_RESULT_STATE:
    case RAMFS_RESULT_NODE:
    case RAMFS_RESULT_NOT_FOUND:
    case RAMFS_RESULT_EXISTS:
    case RAMFS_RESULT_NOT_DIRECTORY:
    case RAMFS_RESULT_IS_DIRECTORY:
    case RAMFS_RESULT_GRANT:
    case RAMFS_RESULT_SYMLINK:
    case RAMFS_RESULT_NOT_EMPTY:
    case RAMFS_RESULT_REFERENCE:
    case RAMFS_RESULT_OK:
        return false;
    }
    return false;
}

enum vfs_core_error vfs_io_handle_close(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_open_file *open_file;
    enum vfs_result result;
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
            VFS_RESULT_MALFORMED,
            action
        );
        return VFS_CORE_OK;
    }
    result = vfs_resolve_descriptor(
        state,
        process_slot,
        request->descriptor,
        &open_file_slot,
        &open_file
    );
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    if (vfs_descriptor_has_pending(state, request->source, request->descriptor)) {
        if (vfs_io_drain_mfs_if_needed(state, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (vfs_descriptor_has_pending(state, request->source, request->descriptor)) {
            vfs_prepare_result(request, VFS_RESULT_BUSY, action);
            return VFS_CORE_OK;
        }
    }
    if (open_file->kind == VFS_OBJECT_RAMFS && vfs_vnode_has_pending_mfs(state, open_file->vnode)) {
        if (vfs_io_drain_mfs_if_needed(state, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (open_file->kind != VFS_OBJECT_PIPE && !vfs_kind_is_pty(open_file->kind)
        && open_file->kind != VFS_OBJECT_SOCKET
        && open_file->kind != VFS_OBJECT_CHARDEV
        && open_file->kind != VFS_OBJECT_VIRTUAL
        && vfs_endpoint_has_tty_pending(state, request->source)) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    if (
        vfs_close_descriptor(state, process_slot, request->descriptor, io) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    return VFS_CORE_OK;
}

static uint64_t io_node_file_size_limit(const struct vfs_state *state, uint64_t node)
{
    return vfs_node_file_size_limit(state, node);
}

static enum vfs_core_error prepare_regular_read_transfer(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_ramfs_request *ramfs_request,
    grant_t *grant,
    enum vfs_result *result,
    struct vfs_result_action *action
)
{
    if (
        vfs_validate_application_range(
            request,
            io,
            GRANT_PERMISSION_WRITE,
            result
        ) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
        return VFS_CORE_OK;
    }
    state->backend_page_owner = VFS_PAGE_SYNCHRONOUS;
    if (vfs_node_is_tmpfs(ramfs_request->node)) {
        *grant = GRANT_NONE;
        ramfs_request->direct_buf = state->backend_page;
        return VFS_CORE_OK;
    }
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->ramfs_endpoint,
            state->backend_page,
            request->count,
            GRANT_PERMISSION_WRITE,
            grant,
            result
        ) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != VFS_RESULT_OK) {
        state->backend_page_owner = VFS_PAGE_FREE;
        vfs_prepare_result(request, *result, action);
        return VFS_CORE_OK;
    }
    ramfs_request->grant = *grant;
    return VFS_CORE_OK;
}

static enum vfs_core_error call_regular_read_backend(
    struct vfs_state *state,
    const struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    const struct vfs_ramfs_request *ramfs_request,
    grant_t grant,
    struct vfs_ramfs_response *response
)
{
    struct vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];

    bool called = vfs_backend_call(state, io, ramfs_request, response) == VFS_BACKEND_OK;
    if ((grant != GRANT_NONE && vfs_revoke_backend_grant(io, grant) != VFS_CORE_OK)
        || !called) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result != RAMFS_RESULT_OK) {
        state->backend_page_owner = VFS_PAGE_FREE;
        return map_read_failure(response)
            ? VFS_CORE_OK : VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_node_is_9p(state, vnode->node)) {
        if (
            response->node != 0
            || response->mode != 0
            || response->file_size > io_node_file_size_limit(state, vnode->node)
            || response->count > request->count
            || response->position != open_file->position + response->count
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vnode->size = response->file_size;
        return VFS_CORE_OK;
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
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error vfs_pcache_insert_page(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t page_index,
    uint8_t *page_buf,
    uint32_t valid_bytes
);

static enum vfs_core_error commit_regular_read(
    struct vfs_state *state,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    const struct vfs_ramfs_response *response,
    struct vfs_result_action *action
)
{
    if (response->count != 0) {
        enum vfs_client_result copy_result;

        if (io->client_copy == NULL) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        copy_result = io->client_copy(
            io->context,
            VFS_CLIENT_TO_APPLICATION,
            request->source,
            request->grant,
            request->grant_offset,
            state->backend_page,
            response->count
        );
        if (copy_result == VFS_CLIENT_REJECTED) {
            state->backend_page_owner = VFS_PAGE_FREE;
            vfs_prepare_result(
                request,
                VFS_RESULT_GRANT,
                action
            );
            return VFS_CORE_OK;
        }
        if (copy_result != VFS_CLIENT_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if ((open_file->position & (VFS_TRANSFER_MAX - 1U)) == 0U
            && (response->count == VFS_TRANSFER_MAX
                || open_file->position + response->count
                    >= state->vnodes[open_file->vnode - 1].size)) {
            if (vfs_pcache_insert_page(
                    state, io, state->vnodes[open_file->vnode - 1].node,
                    open_file->position / VFS_TRANSFER_MAX,
                    state->backend_page, response->count
                ) != VFS_CORE_OK) {
                state->backend_page_owner = VFS_PAGE_FREE;
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    state->backend_page_owner = VFS_PAGE_FREE;
    open_file->position = response->position;
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->transferred_count = response->count;
    action->position = response->position;
    return VFS_CORE_OK;
}

bool vfs_node_is_pcacheable(const struct vfs_state *state, uint64_t node)
{
    return state != NULL
        && state->mfs_root
        && node != 0U
        && !vfs_node_is_tmpfs(node);
}

static enum vfs_core_error vfs_pcache_read_one_page_locked(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t page_index,
    bool *hit_out
)
{
    grant_t vm_grant = GRANT_NONE;
    enum vfs_result gres = VFS_RESULT_OK;
    int32_t vm_res = VM_USER_RESULT_STATE;
    bool ok;

    *hit_out = false;
    if (vfs_create_backend_grant(
            state, io, state->vm_endpoint, state->backend_page, VFS_TRANSFER_MAX,
            GRANT_PERMISSION_WRITE, &vm_grant, &gres
        ) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (gres != VFS_RESULT_OK) {
        return VFS_CORE_OK;
    }
    ok = io->vm_pcache(
        io->context, VM_PCACHE_OP_READ, vm_grant, 0U, node, page_index, &vm_res
    );
    if (vfs_revoke_backend_grant(io, vm_grant) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (ok && vm_res == VM_USER_RESULT_OK) {
        *hit_out = true;
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error vfs_pcache_fetch_missing_page_locked(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t page_index,
    uint64_t file_size,
    enum vfs_result *io_res_out
)
{
    struct vfs_ramfs_request rreq;
    struct vfs_ramfs_response rresp;
    grant_t mfs_grant = GRANT_NONE;
    enum vfs_result gres = VFS_RESULT_OK;
    uint64_t page_off = page_index * VFS_TRANSFER_MAX;
    uint32_t want = file_size - page_off < VFS_TRANSFER_MAX
        ? (uint32_t)(file_size - page_off)
        : VFS_TRANSFER_MAX;
    bool called;

    *io_res_out = VFS_RESULT_OK;
    vfs_zero_bytes(&rreq, sizeof(rreq));
    rreq.operation = VFS_RAMFS_READ;
    rreq.node = node;
    rreq.file_offset = page_off;
    rreq.count = want;
    rreq.file_size = file_size;
    vfs_zero_bytes(&rresp, sizeof(rresp));
    vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
    if (vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, state->backend_page, want,
            GRANT_PERMISSION_WRITE, &mfs_grant, &gres
        ) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (gres != VFS_RESULT_OK) {
        *io_res_out = gres;
        return VFS_CORE_OK;
    }
    rreq.grant = mfs_grant;
    called = vfs_backend_call(state, io, &rreq, &rresp) == VFS_BACKEND_OK;
    if (vfs_revoke_backend_grant(io, mfs_grant) != VFS_CORE_OK || !called) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (rresp.result != RAMFS_RESULT_OK) {
        if (!map_read_failure(&rresp)) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        *io_res_out = VFS_RESULT_IO;
        return VFS_CORE_OK;
    }
    if (rresp.count != want) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return vfs_pcache_insert_page(state, io, node, page_index, state->backend_page, rresp.count);
}

static enum vfs_core_error vfs_pcache_try_read_to_app(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t file_offset,
    uint64_t file_size,
    uint32_t *hit_count_out,
    bool *handled_out,
    enum vfs_result *result_out
)
{
    uint32_t to_read;
    uint64_t p0;
    uint32_t off0;
    uint32_t c0;
    uint32_t c1;
    enum vfs_result val_res = VFS_RESULT_OK;
    bool hit0 = false;
    bool hit1 = false;
    enum vfs_core_error err;

    *hit_count_out = 0U;
    *handled_out = false;
    *result_out = VFS_RESULT_OK;
    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (
        io->vm_pcache == NULL
        || !vfs_node_is_pcacheable(state, node)
        || state->backend_page_owner != VFS_PAGE_FREE
        || request->count == 0U
        || file_offset >= file_size
    ) {
        return VFS_CORE_OK;
    }
    if (vfs_validate_application_range(request, io, GRANT_PERMISSION_WRITE, &val_res)
        != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (val_res != VFS_RESULT_OK) {
        *handled_out = true;
        *result_out = val_res;
        return VFS_CORE_OK;
    }
    to_read = file_size - file_offset < (uint64_t)request->count
        ? (uint32_t)(file_size - file_offset)
        : request->count;
    if (to_read == 0U) {
        return VFS_CORE_OK;
    }
    p0 = file_offset / VFS_TRANSFER_MAX;
    off0 = (uint32_t)(file_offset & (VFS_TRANSFER_MAX - 1U));
    c0 = VFS_TRANSFER_MAX - off0;
    if (c0 > to_read) {
        c0 = to_read;
    }
    c1 = to_read - c0;

    state->backend_page_owner = VFS_PAGE_SYNCHRONOUS;
    err = vfs_pcache_read_one_page_locked(state, io, node, p0, &hit0);
    if (err != VFS_CORE_OK) {
        vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
        state->backend_page_owner = VFS_PAGE_FREE;
        return err;
    }
    if (hit0) {
        enum vfs_client_result cr = io->client_copy(
            io->context, VFS_CLIENT_TO_APPLICATION,
            request->source, request->grant, request->grant_offset,
            state->backend_page + off0, c0
        );
        if (cr == VFS_CLIENT_REJECTED) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            *handled_out = true;
            *result_out = VFS_RESULT_GRANT;
            return VFS_CORE_OK;
        }
        if (cr != VFS_CLIENT_OK) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (c1 == 0U) {
        vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
        state->backend_page_owner = VFS_PAGE_FREE;
        if (hit0) {
            *hit_count_out = c0;
            *handled_out = true;
        }
        return VFS_CORE_OK;
    }

    /* Cross-page read: check p0 + 1 as well so dirty MAP_SHARED pages on either side
     * are always served coherently without short reads or stale disk bytes. */
    err = vfs_pcache_read_one_page_locked(state, io, node, p0 + 1U, &hit1);
    if (err != VFS_CORE_OK) {
        vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
        state->backend_page_owner = VFS_PAGE_FREE;
        return err;
    }
    if (!hit0 && !hit1) {
        vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
        state->backend_page_owner = VFS_PAGE_FREE;
        return VFS_CORE_OK;
    }
    if (hit1) {
        enum vfs_client_result cr = io->client_copy(
            io->context, VFS_CLIENT_TO_APPLICATION,
            request->source, request->grant, request->grant_offset + c0,
            state->backend_page, c1
        );
        if (cr == VFS_CLIENT_REJECTED) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            *handled_out = true;
            *result_out = VFS_RESULT_GRANT;
            return VFS_CORE_OK;
        }
        if (cr != VFS_CLIENT_OK) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (!hit0 || !hit1) {
        uint64_t miss_page = hit0 ? (p0 + 1U) : p0;
        uint32_t src_off = hit0 ? 0U : off0;
        uint32_t dst_off = hit0 ? c0 : 0U;
        uint32_t slice = hit0 ? c1 : c0;
        enum vfs_result io_res = VFS_RESULT_OK;

        /* Drain any in-flight async MFS ops with backend_page_owner FREE before synchronous fetch. */
        vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
        state->backend_page_owner = VFS_PAGE_FREE;
        err = vfs_io_drain_mfs_if_needed(state, io);
        if (err != VFS_CORE_OK) {
            return err;
        }
        if (state->backend_page_owner != VFS_PAGE_FREE) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = VFS_PAGE_SYNCHRONOUS;
        err = vfs_pcache_fetch_missing_page_locked(
            state, io, node, miss_page, file_size, &io_res
        );
        if (err != VFS_CORE_OK) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            return err;
        }
        if (io_res != VFS_RESULT_OK) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            *handled_out = true;
            *result_out = io_res;
            return VFS_CORE_OK;
        }
        enum vfs_client_result cr = io->client_copy(
            io->context, VFS_CLIENT_TO_APPLICATION,
            request->source, request->grant, request->grant_offset + dst_off,
            state->backend_page + src_off, slice
        );
        if (cr == VFS_CLIENT_REJECTED) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            *handled_out = true;
            *result_out = VFS_RESULT_GRANT;
            return VFS_CORE_OK;
        }
        if (cr != VFS_CLIENT_OK) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
    state->backend_page_owner = VFS_PAGE_FREE;
    *hit_count_out = to_read;
    *handled_out = true;
    return VFS_CORE_OK;
}

static enum vfs_core_error vfs_pcache_insert_page(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t page_index,
    uint8_t *page_buf,
    uint32_t valid_bytes
)
{
    grant_t vm_grant = GRANT_NONE;
    enum vfs_result gres = VFS_RESULT_OK;
    int32_t vm_res = VM_USER_RESULT_STATE;

    if (io == NULL || io->vm_pcache == NULL || !vfs_node_is_pcacheable(state, node)
        || valid_bytes > VFS_TRANSFER_MAX) {
        return VFS_CORE_OK;
    }
    if (valid_bytes < VFS_TRANSFER_MAX) {
        vfs_zero_bytes(page_buf + valid_bytes, VFS_TRANSFER_MAX - valid_bytes);
    }
    if (vfs_create_backend_grant(
            state, io, state->vm_endpoint, page_buf, VFS_TRANSFER_MAX,
            GRANT_PERMISSION_READ, &vm_grant, &gres
        ) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (gres != VFS_RESULT_OK) {
        return VFS_CORE_OK;
    }
    (void)io->vm_pcache(
        io->context, VM_PCACHE_OP_INSERT, vm_grant, 0U, node, page_index, &vm_res
    );
    return vfs_revoke_backend_grant(io, vm_grant);
}

static enum vfs_core_error vfs_pcache_update_bytes(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t file_offset,
    uint8_t *buf,
    uint32_t count
)
{
    uint32_t done = 0U;

    if (io == NULL || io->vm_pcache == NULL || !vfs_node_is_pcacheable(state, node)
        || count == 0U || count > VFS_TRANSFER_MAX) {
        return VFS_CORE_OK;
    }
    while (done < count) {
        uint64_t pos = file_offset + (uint64_t)done;
        uint32_t off_in_page = (uint32_t)(pos & (VFS_TRANSFER_MAX - 1U));
        uint32_t chunk = VFS_TRANSFER_MAX - off_in_page;
        grant_t vm_grant = GRANT_NONE;
        enum vfs_result gres = VFS_RESULT_OK;
        int32_t vm_res = VM_USER_RESULT_STATE;

        if (chunk > count - done) {
            chunk = count - done;
        }
        if (vfs_create_backend_grant(
                state, io, state->vm_endpoint, buf + done, chunk,
                GRANT_PERMISSION_READ, &vm_grant, &gres
            ) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (gres != VFS_RESULT_OK) {
            /* Fallback: invalidate the page so stale bytes can never persist if grant table full. */
            (void)io->vm_pcache(
                io->context, VM_PCACHE_OP_INVALIDATE, 0U, 0U,
                node, pos / VFS_TRANSFER_MAX, &vm_res
            );
            done += chunk;
            continue;
        }
        (void)io->vm_pcache(
            io->context, VM_PCACHE_OP_UPDATE_SLICE, vm_grant,
            (off_in_page << 16) | chunk, node, pos / VFS_TRANSFER_MAX, &vm_res
        );
        if (vfs_revoke_backend_grant(io, vm_grant) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        done += chunk;
    }
    return VFS_CORE_OK;
}

void vfs_pcache_invalidate(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t start_page_index
)
{
    int32_t vm_res = VM_USER_RESULT_STATE;

    if (io == NULL || io->vm_pcache == NULL || !vfs_node_is_pcacheable(state, node)) {
        return;
    }
    (void)io->vm_pcache(
        io->context, VM_PCACHE_OP_INVALIDATE, 0U, 0U, node, start_page_index, &vm_res
    );
}

void vfs_pcache_on_truncate(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t new_size
)
{
    uint64_t drop_from;
    int32_t vm_res = VM_USER_RESULT_STATE;

    if (io == NULL || io->vm_pcache == NULL || !vfs_node_is_pcacheable(state, node)) {
        return;
    }
    drop_from = (new_size + (VFS_TRANSFER_MAX - 1U)) / VFS_TRANSFER_MAX;
    (void)io->vm_pcache(
        io->context, VM_PCACHE_OP_INVALIDATE, 0U, 0U, node, drop_from, &vm_res
    );
    if ((new_size & (VFS_TRANSFER_MAX - 1U)) != 0U) {
        uint32_t off = (uint32_t)(new_size & (VFS_TRANSFER_MAX - 1U));
        uint32_t len = VFS_TRANSFER_MAX - off;

        (void)io->vm_pcache(
            io->context, VM_PCACHE_OP_UPDATE_SLICE, 0U, (off << 16) | len,
            node, new_size / VFS_TRANSFER_MAX, &vm_res
        );
    }
}

void vfs_pcache_drop_clean(
    struct vfs_state *state,
    const struct vfs_io *io
)
{
    int32_t vm_res = VM_USER_RESULT_STATE;

    (void)state;
    if (io == NULL || io->vm_pcache == NULL) {
        return;
    }
    (void)io->vm_pcache(io->context, VM_PCACHE_OP_DROP_CLEAN, 0U, 0U, 0U, 0U, &vm_res);
}

static enum vfs_core_error sync_regular_vnode(
    const struct vfs_state *state,
    const struct vfs_vnode *vnode,
    const struct vfs_io *io,
    enum vfs_result *result_out
)
{
    struct vfs_ramfs_request req;
    struct vfs_ramfs_response resp;

    vfs_zero_bytes(&req, sizeof(req));
    req.operation = VFS_RAMFS_FSYNC;
    req.node = vnode->node;
    vfs_zero_bytes(&resp, sizeof(resp));

    *result_out = VFS_RESULT_OK;
    if (vfs_node_is_tmpfs(vnode->node)) {
        uint8_t mid = vfs_tmpfs_node_mount_id(vnode->node);

        if (mid > 0U && mid < VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_MFS_BLK) {
                const struct vfs_mfs_blk_vol *vol =
                    &state->mfs_vols[state->mounts[mid].tmpfs_slot];

                *result_out = vfs_blk_sync_dev_ex(
                    (struct vfs_state *)state, io,
                    (enum vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
                );
#if MICROS_VFS_BUILTIN_SECONDARY_FS
            } else if (state->mounts[mid].kind == VFS_MOUNT_KIND_9P) {
                *result_out = vfs_9p_fsync((struct vfs_state *)state, io, vnode->node);
            } else if (state->mounts[mid].kind == VFS_MOUNT_KIND_VFAT) {
                *result_out = vfs_vfat_fsync((struct vfs_state *)state, io, vnode->node);
            } else if (state->mounts[mid].kind == VFS_MOUNT_KIND_EXT2) {
                *result_out = vfs_ext2_fsync((struct vfs_state *)state, io, vnode->node);
#endif
            }
        }
        return VFS_CORE_OK;
    }
    if (!state->mfs_root) {
        return VFS_CORE_OK;
    }
    if (
        io == NULL
        || io->ramfs_call == NULL
        || io->ramfs_call(io->context, &req, &resp) != VFS_BACKEND_OK
        || !vfs_ramfs_response_fields_are_zero(&resp)
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (resp.result == RAMFS_RESULT_OK) {
        return VFS_CORE_OK;
    }
    if (resp.failure == VFS_RESULT_IO) {
        *result_out = VFS_RESULT_IO;
        return VFS_CORE_OK;
    }
    if (resp.result == RAMFS_RESULT_NO_SPACE) {
        *result_out = VFS_RESULT_NO_SPACE;
        return VFS_CORE_OK;
    }
    if (resp.result == RAMFS_RESULT_RANGE) {
        *result_out = VFS_RESULT_RANGE;
        return VFS_CORE_OK;
    }
    return VFS_CORE_ERROR_INVARIANT;
}

static bool can_use_mfs_async(
    const struct vfs_state *state,
    const struct vfs_open_file *open_file,
    const struct vfs_vnode *vnode,
    const struct vfs_io *io
)
{
    return (
        state->mfs_root
        && io != NULL
        && io->mfs_send_async != NULL
        && !vfs_node_is_tmpfs(vnode->node)
        && (open_file->open_flags & (VFS_OPEN_SYNC | VFS_OPEN_DSYNC)) == 0
    );
}

static bool mfs_vnode_has_active_async(
    const struct vfs_state *state,
    uint16_t vnode_ref
)
{
    if (vnode_ref == 0U || vnode_ref > VFS_VNODE_CAPACITY) {
        return false;
    }
    const struct vfs_vnode *v = &state->vnodes[vnode_ref - 1];

    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        const struct vfs_pending_operation *p = &state->pending_ops[i];

        if (p->vnode != vnode_ref) {
            continue;
        }
        if (
            p->state == VFS_PENDING_MFS_READ_ASYNC
            || p->state == VFS_PENDING_MFS_WRITE_ASYNC
        ) {
            return true;
        }
        if (
            p->state == VFS_PENDING_MFS_CANCELLED
            && v->state == VFS_VNODE_ACTIVE
            && v->node == p->enqueue_seq
        ) {
            return true;
        }
    }
    return false;
}

static bool mfs_alloc_async_buf(struct vfs_state *state, uint8_t *slot_out)
{
    for (uint8_t i = 0U; i < VFS_ASYNC_MFS_SLOTS; ++i) {
        if ((state->async_buf_in_use_mask & (uint8_t)(1U << i)) == 0U) {
            state->async_buf_in_use_mask |= (uint8_t)(1U << i);
            ++state->async_mfs_inflight;
            *slot_out = i;
            return true;
        }
    }
    return false;
}

static void mfs_release_async_buf(struct vfs_state *state, uint8_t slot)
{
    state->async_buf_in_use_mask &= (uint8_t)~(1U << slot);
    if (state->async_mfs_inflight > 0U) {
        --state->async_mfs_inflight;
    }
}

static uint32_t mfs_next_async_id(struct vfs_state *state)
{
    for (;;) {
        uint32_t candidate = state->next_mfs_async_id++;
        bool in_use = false;

        if (candidate == 0U) {
            candidate = state->next_mfs_async_id++;
        }
        for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
            const struct vfs_pending_operation *p = &state->pending_ops[i];

            if (vfs_pending_is_mfs_active_state(p->state) && p->request_id == candidate) {
                in_use = true;
                break;
            }
        }
        if (!in_use) {
            return candidate;
        }
    }
}

enum vfs_core_error vfs_io_drain_mfs_if_needed(
    struct vfs_state *state,
    const struct vfs_io *io
)
{
    while (vfs_has_any_pending_mfs(state)) {
        if (io == NULL || io->mfs_drain_async == NULL) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (io->mfs_drain_async(io->context) != VFS_BACKEND_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error submit_mfs_async_read(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action,
    bool *handled_out
)
{
    struct vfs_vnode *vnode = &state->vnodes[open_file->vnode - 1];
    size_t open_file_slot = (size_t)(open_file - state->open_files);
    size_t slot = vfs_find_free_pending_slot(state);
    enum vfs_result result = VFS_RESULT_OK;

    *handled_out = false;
    if (slot >= VFS_PENDING_OPERATION_CAPACITY) {
        if (vfs_io_drain_mfs_if_needed(state, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        return VFS_CORE_OK;
    }
    if (vfs_validate_application_range(request, io, GRANT_PERMISSION_WRITE, &result) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        vfs_prepare_result(request, result, action);
        *handled_out = true;
        return VFS_CORE_OK;
    }
    if (
        state->async_mfs_inflight >= VFS_ASYNC_MFS_SLOTS
        || mfs_vnode_has_active_async(state, open_file->vnode)
    ) {
        if (state->next_pending_seq == 0U) {
            vfs_prepare_result(request, VFS_RESULT_NO_SPACE, action);
            *handled_out = true;
            return VFS_CORE_OK;
        }
        state->pending_ops[slot] = (struct vfs_pending_operation){
            .state = VFS_PENDING_MFS_READ_QUEUED,
            .process_slot = (uint16_t)process_slot,
            .descriptor = (uint16_t)request->descriptor,
            .open_file = (uint16_t)open_file_slot,
            .vnode = open_file->vnode,
            .endpoint = request->source,
            .reply_token = request->reply_token,
            .application_grant = request->grant,
            .tty_grant = GRANT_NONE,
            .application_offset = request->grant_offset,
            .count = request->count,
            .enqueue_seq = state->next_pending_seq++,
        };
        *handled_out = true;
        return VFS_CORE_OK;
    }

    uint8_t buf_slot = 0U;
    grant_t grant = GRANT_NONE;
    struct vfs_ramfs_request ramfs_req;
    uint32_t async_id;

    if (!mfs_alloc_async_buf(state, &buf_slot)) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (
        vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, state->async_pages[buf_slot],
            request->count, GRANT_PERMISSION_WRITE, &grant, &result
        ) != VFS_CORE_OK
    ) {
        mfs_release_async_buf(state, buf_slot);
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        mfs_release_async_buf(state, buf_slot);
        vfs_prepare_result(request, result, action);
        *handled_out = true;
        return VFS_CORE_OK;
    }
    async_id = mfs_next_async_id(state);
    vfs_zero_bytes(&ramfs_req, sizeof(ramfs_req));
    ramfs_req.operation = VFS_RAMFS_READ;
    ramfs_req.node = vnode->node;
    ramfs_req.file_offset = open_file->position;
    ramfs_req.count = request->count;
    ramfs_req.file_size = vnode->size;
    ramfs_req.grant = grant;
    if (io->mfs_send_async(io->context, &ramfs_req, async_id) != VFS_BACKEND_OK) {
        (void)vfs_revoke_backend_grant(io, grant);
        mfs_release_async_buf(state, buf_slot);
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->pending_ops[slot] = (struct vfs_pending_operation){
        .state = VFS_PENDING_MFS_READ_ASYNC,
        .process_slot = (uint16_t)process_slot,
        .descriptor = (uint16_t)request->descriptor,
        .open_file = (uint16_t)open_file_slot,
        .vnode = open_file->vnode,
        .endpoint = request->source,
        .reply_token = request->reply_token,
        .application_grant = request->grant,
        .tty_grant = grant,
        .application_offset = request->grant_offset,
        .count = request->count,
        .request_id = async_id,
        .file_offset = open_file->position,
        .async_buf_slot = buf_slot,
    };
    *handled_out = true;
    return VFS_CORE_OK;
}

static enum vfs_core_error submit_mfs_async_write(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    uint64_t write_offset,
    uint32_t write_count,
    const struct vfs_io *io,
    struct vfs_result_action *action,
    bool *handled_out
)
{
    struct vfs_vnode *vnode = &state->vnodes[open_file->vnode - 1];
    size_t open_file_slot = (size_t)(open_file - state->open_files);
    size_t slot = vfs_find_free_pending_slot(state);
    enum vfs_result result = VFS_RESULT_OK;

    *handled_out = false;
    if (slot >= VFS_PENDING_OPERATION_CAPACITY) {
        if (vfs_io_drain_mfs_if_needed(state, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        return VFS_CORE_OK;
    }
    if (
        state->async_mfs_inflight >= VFS_ASYNC_MFS_SLOTS
        || mfs_vnode_has_active_async(state, open_file->vnode)
    ) {
        if (vfs_validate_application_range(request, io, GRANT_PERMISSION_READ, &result) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (result != VFS_RESULT_OK) {
            vfs_prepare_result(request, result, action);
            *handled_out = true;
            return VFS_CORE_OK;
        }
        if (state->next_pending_seq == 0U) {
            vfs_prepare_result(request, VFS_RESULT_NO_SPACE, action);
            *handled_out = true;
            return VFS_CORE_OK;
        }
        state->pending_ops[slot] = (struct vfs_pending_operation){
            .state = VFS_PENDING_MFS_WRITE_QUEUED,
            .process_slot = (uint16_t)process_slot,
            .descriptor = (uint16_t)request->descriptor,
            .open_file = (uint16_t)open_file_slot,
            .vnode = open_file->vnode,
            .endpoint = request->source,
            .reply_token = request->reply_token,
            .application_grant = request->grant,
            .tty_grant = GRANT_NONE,
            .application_offset = request->grant_offset,
            .count = request->count,
            .enqueue_seq = state->next_pending_seq++,
        };
        *handled_out = true;
        return VFS_CORE_OK;
    }

    uint8_t buf_slot = 0U;
    grant_t grant = GRANT_NONE;
    enum vfs_client_result copy_result;
    struct vfs_ramfs_request ramfs_req;
    uint32_t async_id;

    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (!mfs_alloc_async_buf(state, &buf_slot)) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    copy_result = io->client_copy(
        io->context, VFS_CLIENT_FROM_APPLICATION, request->source,
        request->grant, request->grant_offset,
        state->async_pages[buf_slot], write_count
    );
    if (copy_result == VFS_CLIENT_REJECTED) {
        mfs_release_async_buf(state, buf_slot);
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        *handled_out = true;
        return VFS_CORE_OK;
    }
    if (copy_result != VFS_CLIENT_OK) {
        mfs_release_async_buf(state, buf_slot);
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (write_offset > vfs_node_file_size_limit(state, vnode->node)) {
        mfs_release_async_buf(state, buf_slot);
        vfs_prepare_result(request, VFS_RESULT_RANGE, action);
        *handled_out = true;
        return VFS_CORE_OK;
    }
    if (
        vfs_create_backend_grant(
            state, io, state->ramfs_endpoint, state->async_pages[buf_slot],
            write_count, GRANT_PERMISSION_READ, &grant, &result
        ) != VFS_CORE_OK
    ) {
        mfs_release_async_buf(state, buf_slot);
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (result != VFS_RESULT_OK) {
        mfs_release_async_buf(state, buf_slot);
        vfs_prepare_result(request, result, action);
        *handled_out = true;
        return VFS_CORE_OK;
    }
    async_id = mfs_next_async_id(state);
    vfs_zero_bytes(&ramfs_req, sizeof(ramfs_req));
    ramfs_req.operation = VFS_RAMFS_WRITE;
    ramfs_req.node = vnode->node;
    ramfs_req.file_offset = write_offset;
    ramfs_req.count = write_count;
    ramfs_req.file_size = vnode->size;
    ramfs_req.grant = grant;
    if (io->mfs_send_async(io->context, &ramfs_req, async_id) != VFS_BACKEND_OK) {
        (void)vfs_revoke_backend_grant(io, grant);
        mfs_release_async_buf(state, buf_slot);
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->pending_ops[slot] = (struct vfs_pending_operation){
        .state = VFS_PENDING_MFS_WRITE_ASYNC,
        .process_slot = (uint16_t)process_slot,
        .descriptor = (uint16_t)request->descriptor,
        .open_file = (uint16_t)open_file_slot,
        .vnode = open_file->vnode,
        .endpoint = request->source,
        .reply_token = request->reply_token,
        .application_grant = GRANT_NONE,
        .tty_grant = grant,
        .count = write_count,
        .request_id = async_id,
        .file_offset = write_offset,
        .async_buf_slot = buf_slot,
    };
    *handled_out = true;
    return VFS_CORE_OK;
}

static enum vfs_core_error vfs_io_pump_mfs_queued(
    struct vfs_state *state,
    const struct vfs_io *io
)
{
    while (state->async_mfs_inflight < VFS_ASYNC_MFS_SLOTS) {
        size_t best = VFS_PENDING_OPERATION_CAPACITY;
        uint64_t best_seq = UINT64_MAX;

        for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
            const struct vfs_pending_operation *p = &state->pending_ops[i];

            if (
                vfs_pending_is_mfs_queued_state(p->state)
                && !mfs_vnode_has_active_async(state, p->vnode)
                && p->enqueue_seq < best_seq
            ) {
                best = i;
                best_seq = p->enqueue_seq;
            }
        }
        if (best >= VFS_PENDING_OPERATION_CAPACITY) {
            return VFS_CORE_OK;
        }
        struct vfs_pending_operation q;
        struct vfs_request req;
        struct vfs_result_action immediate;
        enum vfs_core_error err;

        vfs_copy_bytes(&q, &state->pending_ops[best], sizeof(q));
        vfs_zero_bytes(&state->pending_ops[best], sizeof(state->pending_ops[best]));
        vfs_zero_bytes(&req, sizeof(req));
        vfs_zero_bytes(&immediate, sizeof(immediate));
        req.version = VFS_PROTOCOL_VERSION;
        req.source = q.endpoint;
        req.reply_token = q.reply_token;
        req.descriptor = q.descriptor;
        req.grant = q.application_grant;
        req.grant_offset = q.application_offset;
        req.count = (uint32_t)q.count;
        if (q.state == VFS_PENDING_MFS_READ_QUEUED) {
            req.type = VFS_MESSAGE_READ;
            err = vfs_io_handle_regular_read(
                state, q.process_slot, &state->open_files[q.open_file], &req, io, &immediate
            );
        } else {
            req.type = VFS_MESSAGE_WRITE;
            err = vfs_io_handle_regular_write(
                state, q.process_slot, &state->open_files[q.open_file], &req, io, &immediate
            );
        }
        if (err != VFS_CORE_OK) {
            return err;
        }
        if (immediate.active) {
            if (io == NULL || io->reply_application == NULL
                || io->reply_application(io->context, &immediate) != VFS_BACKEND_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_handle_mfs_async_result(
    struct vfs_state *state,
    uint32_t async_id,
    uint32_t request_type,
    const struct vfs_ramfs_response *response,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    size_t slot = VFS_PENDING_OPERATION_CAPACITY;
    struct vfs_pending_operation pending;

    if (state == NULL || response == NULL || io == NULL || action == NULL || async_id == 0U) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    vfs_zero_bytes(action, sizeof(*action));
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        if (
            vfs_pending_is_mfs_active_state(state->pending_ops[i].state)
            && state->pending_ops[i].request_id == async_id
        ) {
            slot = i;
            break;
        }
    }
    if (slot >= VFS_PENDING_OPERATION_CAPACITY) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    vfs_copy_bytes(&pending, &state->pending_ops[slot], sizeof(pending));
    vfs_zero_bytes(&state->pending_ops[slot], sizeof(state->pending_ops[slot]));
    if (vfs_revoke_backend_grant(io, pending.tty_grant) != VFS_CORE_OK) {
        mfs_release_async_buf(state, pending.async_buf_slot);
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (pending.state == VFS_PENDING_MFS_CANCELLED) {
        if (
            pending.flags == 1U
            && request_type == MFS_MESSAGE_WRITE
            && response->result == RAMFS_RESULT_OK
            && response->count == pending.count
            && pending.vnode > 0U
            && pending.vnode <= VFS_VNODE_CAPACITY
            && UINT64_MAX - pending.file_offset >= pending.count
        ) {
            struct vfs_vnode *v = &state->vnodes[pending.vnode - 1];
            uint64_t end_pos = pending.file_offset + pending.count;

            if (
                v->state == VFS_VNODE_ACTIVE
                && v->node == pending.enqueue_seq
                && end_pos > v->size
                && end_pos <= io_node_file_size_limit(state, v->node)
            ) {
                v->size = end_pos;
            }
        }
        mfs_release_async_buf(state, pending.async_buf_slot);
        return vfs_io_pump_mfs_queued(state, io);
    }

    struct vfs_open_file *open_file = &state->open_files[pending.open_file];
    struct vfs_vnode *vnode = &state->vnodes[pending.vnode - 1];
    struct vfs_request req;

    vfs_zero_bytes(&req, sizeof(req));
    req.source = pending.endpoint;
    req.reply_token = pending.reply_token;

    if (pending.state == VFS_PENDING_MFS_READ_ASYNC) {
        struct vfs_ramfs_response resp_copy;

        vfs_copy_bytes(&resp_copy, response, sizeof(resp_copy));

        if (request_type != MFS_MESSAGE_READ) {
            mfs_release_async_buf(state, pending.async_buf_slot);
            return VFS_CORE_ERROR_INVARIANT;
        }
        req.type = VFS_MESSAGE_READ;
        if (resp_copy.result != RAMFS_RESULT_OK) {
            mfs_release_async_buf(state, pending.async_buf_slot);
            if (!map_read_failure(&resp_copy)) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(&req, resp_copy.failure, action);
            return vfs_io_pump_mfs_queued(state, io);
        }
        if (
            resp_copy.count > pending.count
            || pending.file_offset > UINT64_MAX - resp_copy.count
        ) {
            mfs_release_async_buf(state, pending.async_buf_slot);
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (resp_copy.count != 0U) {
            enum vfs_client_result copy_result;

            if (io->client_copy == NULL) {
                mfs_release_async_buf(state, pending.async_buf_slot);
                return VFS_CORE_ERROR_INVARIANT;
            }
            copy_result = io->client_copy(
                io->context, VFS_CLIENT_TO_APPLICATION,
                pending.endpoint, pending.application_grant, pending.application_offset,
                state->async_pages[pending.async_buf_slot], resp_copy.count
            );
            if (copy_result == VFS_CLIENT_OK
                && (pending.file_offset & (VFS_TRANSFER_MAX - 1U)) == 0U
                && (resp_copy.count == VFS_TRANSFER_MAX
                    || pending.file_offset + resp_copy.count >= vnode->size)) {
                if (vfs_pcache_insert_page(
                        state, io, vnode->node,
                        pending.file_offset / VFS_TRANSFER_MAX,
                        state->async_pages[pending.async_buf_slot], resp_copy.count
                    ) != VFS_CORE_OK) {
                    mfs_release_async_buf(state, pending.async_buf_slot);
                    return VFS_CORE_ERROR_INVARIANT;
                }
            }
            mfs_release_async_buf(state, pending.async_buf_slot);
            if (copy_result == VFS_CLIENT_REJECTED) {
                vfs_prepare_result(&req, VFS_RESULT_GRANT, action);
                return vfs_io_pump_mfs_queued(state, io);
            }
            if (copy_result != VFS_CLIENT_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            mfs_release_async_buf(state, pending.async_buf_slot);
        }
        open_file->position = pending.file_offset + resp_copy.count;
        vfs_prepare_result(&req, VFS_RESULT_OK, action);
        action->transferred_count = resp_copy.count;
        action->position = open_file->position;
        return vfs_io_pump_mfs_queued(state, io);
    }

    if (pending.state == VFS_PENDING_MFS_WRITE_ASYNC) {
        enum vfs_result mapped = VFS_RESULT_OK;
        uint64_t expected_position;
        uint64_t expected_size;

        if (request_type != MFS_MESSAGE_WRITE) {
            mfs_release_async_buf(state, pending.async_buf_slot);
            return VFS_CORE_ERROR_INVARIANT;
        }
        req.type = VFS_MESSAGE_WRITE;
        if (response->result != RAMFS_RESULT_OK) {
            mfs_release_async_buf(state, pending.async_buf_slot);
            if (!map_write_result(response, &mapped)) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(&req, mapped, action);
            return vfs_io_pump_mfs_queued(state, io);
        }
        if (
            response->count != pending.count
            || UINT64_MAX - pending.file_offset < pending.count
        ) {
            mfs_release_async_buf(state, pending.async_buf_slot);
            return VFS_CORE_ERROR_INVARIANT;
        }
        expected_position = pending.file_offset + pending.count;
        expected_size = vnode->size < expected_position ? expected_position : vnode->size;
        if (
            (response->file_size != 0U && response->file_size != expected_size)
            || expected_size > io_node_file_size_limit(state, vnode->node)
        ) {
            mfs_release_async_buf(state, pending.async_buf_slot);
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (vfs_pcache_update_bytes(
                state, io, vnode->node, pending.file_offset,
                state->async_pages[pending.async_buf_slot], pending.count
            ) != VFS_CORE_OK) {
            mfs_release_async_buf(state, pending.async_buf_slot);
            return VFS_CORE_ERROR_INVARIANT;
        }
        mfs_release_async_buf(state, pending.async_buf_slot);
        vnode->size = expected_size;
        open_file->position = expected_position;
        vfs_prepare_result(&req, VFS_RESULT_OK, action);
        action->transferred_count = pending.count;
        action->position = expected_position;
        return vfs_io_pump_mfs_queued(state, io);
    }

    mfs_release_async_buf(state, pending.async_buf_slot);
    return VFS_CORE_ERROR_INVARIANT;
}

enum vfs_core_error vfs_io_cleanup_mfs_pending(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    bool send_interrupted
)
{
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        struct vfs_pending_operation *p = &state->pending_ops[i];

        if (p->endpoint != endpoint) {
            continue;
        }
        if (vfs_pending_is_mfs_queued_state(p->state)) {
            uint64_t reply_token = p->reply_token;
            uint32_t req_type = p->state == VFS_PENDING_MFS_READ_QUEUED
                ? VFS_MESSAGE_READ : VFS_MESSAGE_WRITE;

            vfs_zero_bytes(p, sizeof(*p));
            if (send_interrupted && reply_token != 0U) {
                struct vfs_request req;
                struct vfs_result_action reply;

                vfs_zero_bytes(&req, sizeof(req));
                req.type = req_type;
                req.source = endpoint;
                req.reply_token = reply_token;
                vfs_prepare_result(&req, VFS_RESULT_INTERRUPTED, &reply);
                if (io == NULL || io->reply_application == NULL
                    || io->reply_application(io->context, &reply) != VFS_BACKEND_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
            }
        } else if (
            p->state == VFS_PENDING_MFS_READ_ASYNC
            || p->state == VFS_PENDING_MFS_WRITE_ASYNC
        ) {
            uint64_t reply_token = p->reply_token;
            bool is_write = p->state == VFS_PENDING_MFS_WRITE_ASYNC;
            uint32_t req_type = is_write ? VFS_MESSAGE_WRITE : VFS_MESSAGE_READ;
            grant_t keep_grant = p->tty_grant;
            uint64_t keep_id = p->request_id;
            uint8_t keep_buf = p->async_buf_slot;
            uint16_t keep_vnode = p->vnode;
            uint64_t keep_file_offset = p->file_offset;
            uint64_t keep_count = p->count;
            uint64_t keep_node_id =
                (keep_vnode > 0U && keep_vnode <= VFS_VNODE_CAPACITY)
                    ? state->vnodes[keep_vnode - 1].node : 0U;

            vfs_zero_bytes(p, sizeof(*p));
            p->state = VFS_PENDING_MFS_CANCELLED;
            p->vnode = keep_vnode;
            p->flags = is_write ? 1U : 0U;
            p->application_grant = GRANT_NONE;
            p->tty_grant = keep_grant;
            p->count = keep_count;
            p->request_id = keep_id;
            p->enqueue_seq = keep_node_id;
            p->file_offset = keep_file_offset;
            p->async_buf_slot = keep_buf;
            if (send_interrupted && reply_token != 0U) {
                struct vfs_request req;
                struct vfs_result_action reply;

                vfs_zero_bytes(&req, sizeof(req));
                req.type = req_type;
                req.source = endpoint;
                req.reply_token = reply_token;
                vfs_prepare_result(&req, VFS_RESULT_INTERRUPTED, &reply);
                if (io == NULL || io->reply_application == NULL
                    || io->reply_application(io->context, &reply) != VFS_BACKEND_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
            }
        }
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_abort_all_mfs_async(
    struct vfs_state *state,
    const struct vfs_io *io
)
{
    if (state == NULL) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        struct vfs_pending_operation *p = &state->pending_ops[i];
        enum vfs_pending_state st = p->state;

        if (!vfs_pending_is_mfs_active_state(st) && !vfs_pending_is_mfs_queued_state(st)) {
            continue;
        }
        uint64_t reply_token = p->reply_token;
        endpoint_t ep = p->endpoint;
        uint32_t req_type = (st == VFS_PENDING_MFS_READ_ASYNC || st == VFS_PENDING_MFS_READ_QUEUED)
            ? VFS_MESSAGE_READ : VFS_MESSAGE_WRITE;

        if (vfs_pending_is_mfs_active_state(st)) {
            if (io != NULL && io->backend_grant_revoke != NULL && p->tty_grant != GRANT_NONE) {
                (void)io->backend_grant_revoke(io->context, p->tty_grant);
            }
            mfs_release_async_buf(state, p->async_buf_slot);
        }
        vfs_zero_bytes(p, sizeof(*p));
        if (st != VFS_PENDING_MFS_CANCELLED && reply_token != 0U && io != NULL
            && io->reply_application != NULL) {
            struct vfs_request req;
            struct vfs_result_action reply;

            vfs_zero_bytes(&req, sizeof(req));
            req.type = req_type;
            req.source = ep;
            req.reply_token = reply_token;
            vfs_prepare_result(&req, VFS_RESULT_IO, &reply);
            (void)io->reply_application(io->context, &reply);
        }
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_io_handle_regular_read(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];
    struct vfs_ramfs_request ramfs_request;
    struct vfs_ramfs_response response;
    enum vfs_result result;
    enum vfs_core_error error;
    grant_t grant = GRANT_NONE;

    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = VFS_RAMFS_READ;
    ramfs_request.node = vnode->node;
    ramfs_request.file_offset = open_file->position;
    ramfs_request.count = request->count;
    ramfs_request.file_size = vnode->size;
    vfs_zero_bytes(&response, sizeof(response));

    if (
        (open_file->open_flags & VFS_OPEN_RSYNC) != 0
        && (open_file->open_flags & (VFS_OPEN_SYNC | VFS_OPEN_DSYNC)) != 0
    ) {
        if (vfs_vnode_has_pending_mfs(state, open_file->vnode)) {
            error = vfs_io_drain_mfs_if_needed(state, io);
            if (error != VFS_CORE_OK) {
                return error;
            }
        }
        error = sync_regular_vnode(state, vnode, io, &result);
        if (error != VFS_CORE_OK) {
            return error;
        }
        if (result != VFS_RESULT_OK) {
            vfs_prepare_result(request, result, action);
            return VFS_CORE_OK;
        }
    }
    if (!can_use_mfs_async(state, open_file, vnode, io)
        && vfs_vnode_has_pending_mfs(state, open_file->vnode)) {
        error = vfs_io_drain_mfs_if_needed(state, io);
        if (error != VFS_CORE_OK) {
            return error;
        }
    }
    if (open_file->position >= vnode->size) {
        if (!vfs_vnode_has_pending_mfs(state, open_file->vnode)) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->position = open_file->position;
            return VFS_CORE_OK;
        }
    }
    if (!vfs_vnode_has_pending_mfs(state, open_file->vnode)) {
        uint32_t hit_count = 0U;
        bool pc_handled = false;
        enum vfs_result pc_res = VFS_RESULT_OK;

        error = vfs_pcache_try_read_to_app(
            state, request, io, vnode->node, open_file->position, vnode->size,
            &hit_count, &pc_handled, &pc_res
        );
        if (error != VFS_CORE_OK) {
            return error;
        }
        if (pc_handled) {
            if (pc_res == VFS_RESULT_OK) {
                open_file->position += (uint64_t)hit_count;
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                action->transferred_count = hit_count;
                action->position = open_file->position;
            } else {
                vfs_prepare_result(request, pc_res, action);
            }
            return VFS_CORE_OK;
        }
    }
    if (can_use_mfs_async(state, open_file, vnode, io)) {
        bool handled = false;

        error = submit_mfs_async_read(
            state, process_slot, open_file, request, io, action, &handled
        );
        if (error != VFS_CORE_OK || handled) {
            return error;
        }
        if (open_file->position >= vnode->size) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->position = open_file->position;
            return VFS_CORE_OK;
        }
    }
    ramfs_request.file_offset = open_file->position;
    ramfs_request.file_size = vnode->size;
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
        error != VFS_CORE_OK
        || result != VFS_RESULT_OK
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
    if (error != VFS_CORE_OK) {
        return error;
    }
    if (response.failure != VFS_RESULT_OK) {
        vfs_prepare_result(request, response.failure, action);
        return VFS_CORE_OK;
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

enum vfs_core_error vfs_io_handle_regular_write(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];
    uint64_t write_offset = (open_file->open_flags & VFS_OPEN_APPEND) != 0
        ? vnode->size : open_file->position;
    uint64_t fsize_limit =
        state->process_rlimits[process_slot][PM_RLIMIT_FSIZE].cur;
    uint32_t write_count = request->count;
    struct vfs_ramfs_request ramfs_request;
    struct vfs_ramfs_response response;
    enum vfs_result result;
    enum vfs_client_result copy_result;
    grant_t grant = GRANT_NONE;
    uint64_t expected_position;
    uint64_t expected_size;

    vfs_zero_bytes(&response, sizeof(response));
    if (vfs_mount_is_readonly(state, (uint8_t)open_file->mount_id)) {
        vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
        return VFS_CORE_OK;
    }
    if (!can_use_mfs_async(state, open_file, vnode, io)
        && vfs_vnode_has_pending_mfs(state, open_file->vnode)) {
        enum vfs_core_error drain_err = vfs_io_drain_mfs_if_needed(state, io);

        if (drain_err != VFS_CORE_OK) {
            return drain_err;
        }
        write_offset = (open_file->open_flags & VFS_OPEN_APPEND) != 0
            ? vnode->size : open_file->position;
    }
    if (write_count > 0 && fsize_limit != PM_RLIM_INFINITY) {
        if (write_offset >= fsize_limit) {
            vfs_prepare_result(request, VFS_RESULT_FILE_TOO_LARGE, action);
            return VFS_CORE_OK;
        }
        if ((uint64_t)write_count > fsize_limit - write_offset) {
            write_count = (uint32_t)(fsize_limit - write_offset);
        }
    }
    if (write_count > 0 && can_use_mfs_async(state, open_file, vnode, io)) {
        bool handled = false;
        enum vfs_core_error async_err = submit_mfs_async_write(
            state, process_slot, open_file, request, write_offset, write_count,
            io, action, &handled
        );

        if (async_err != VFS_CORE_OK || handled) {
            return async_err;
        }
        write_offset = (open_file->open_flags & VFS_OPEN_APPEND) != 0
            ? vnode->size : open_file->position;
        write_count = request->count;
        if (write_count > 0 && fsize_limit != PM_RLIM_INFINITY) {
            if (write_offset >= fsize_limit) {
                vfs_prepare_result(request, VFS_RESULT_FILE_TOO_LARGE, action);
                return VFS_CORE_OK;
            }
            if ((uint64_t)write_count > fsize_limit - write_offset) {
                write_count = (uint32_t)(fsize_limit - write_offset);
            }
        }
    }
    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = VFS_RAMFS_WRITE;
    ramfs_request.node = vnode->node;
    ramfs_request.file_offset = write_offset;
    ramfs_request.count = write_count;
    ramfs_request.file_size = vnode->size;
    if (
        io == NULL
        || io->client_copy == NULL
        || state->backend_page_owner != VFS_PAGE_FREE
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = VFS_PAGE_SYNCHRONOUS;
    copy_result = io->client_copy(
        io->context,
        VFS_CLIENT_FROM_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        state->backend_page,
        write_count
    );
    if (copy_result == VFS_CLIENT_REJECTED) {
        state->backend_page_owner = VFS_PAGE_FREE;
        vfs_prepare_result(
            request,
            VFS_RESULT_GRANT,
            action
        );
        return VFS_CORE_OK;
    }
    if (copy_result != VFS_CLIENT_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    /* Backends still check the write extent after their ordinary admission. */
    if (write_offset > vfs_node_file_size_limit(state, vnode->node)) {
        state->backend_page_owner = VFS_PAGE_FREE;
        vfs_prepare_result(request, VFS_RESULT_RANGE, action);
        return VFS_CORE_OK;
    }
    if (vfs_node_is_tmpfs(vnode->node)) {
        ramfs_request.direct_buf = state->backend_page;
        grant = GRANT_NONE;
    } else {
        if (
            vfs_create_backend_grant(
                state,
                io,
                state->ramfs_endpoint,
                state->backend_page,
                write_count,
                GRANT_PERMISSION_READ,
                &grant,
                &result
            ) != VFS_CORE_OK
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (result != VFS_RESULT_OK) {
            state->backend_page_owner = VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return VFS_CORE_OK;
        }
        ramfs_request.grant = grant;
    }
    bool called = vfs_backend_call(state, io, &ramfs_request, &response) == VFS_BACKEND_OK;
    if ((grant != GRANT_NONE && vfs_revoke_backend_grant(io, grant) != VFS_CORE_OK)
        || !called) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (response.result != RAMFS_RESULT_OK) {
        state->backend_page_owner = VFS_PAGE_FREE;
        if (!map_write_result(&response, &result)) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    if (
        UINT64_MAX - write_offset < write_count
    ) {
        state->backend_page_owner = VFS_PAGE_FREE;
        return VFS_CORE_ERROR_INVARIANT;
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
        state->backend_page_owner = VFS_PAGE_FREE;
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_pcache_update_bytes(
            state, io, vnode->node, write_offset, state->backend_page, write_count
        ) != VFS_CORE_OK) {
        state->backend_page_owner = VFS_PAGE_FREE;
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->backend_page_owner = VFS_PAGE_FREE;
    vnode->size = response.file_size;
    open_file->position = response.position;
    if ((open_file->open_flags & (VFS_OPEN_SYNC | VFS_OPEN_DSYNC)) != 0) {
        enum vfs_result sync_result = VFS_RESULT_OK;
        enum vfs_core_error sync_error =
            sync_regular_vnode(state, vnode, io, &sync_result);

        if (sync_error != VFS_CORE_OK) {
            return sync_error;
        }
        if (sync_result != VFS_RESULT_OK) {
            vfs_prepare_result(request, sync_result, action);
            return VFS_CORE_OK;
        }
    }
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->transferred_count = response.count;
    action->position = response.position;
    return VFS_CORE_OK;
}

static size_t backend_directory_record_size(
    const struct vfs_state *state,
    bool is_tmpfs,
    bool posix_mode
)
{
    if (is_tmpfs) {
        return VFS_BACKEND_DIRENT_SIZE;
    }
    if (!state->mfs_root) {
        return RAMFS_DIRECTORY_RECORD_SIZE;
    }
    if (state->ext2_root) {
        return MFS_DIRENT_EXT256_SIZE;
    }
    return posix_mode ? MFS_DIRENT_EXT_SIZE : MFS_DIRENT_SIZE;
}

static bool valid_ramfs_directory_record(
    bool is_tmpfs, const uint8_t *source, uint32_t mode, uint32_t name_length
)
{
    uint64_t handle = vfs_read_u64_le(&source[0]);
    size_t max_name = is_tmpfs ? VFS_NAME_MAX : RAMFS_NAME_MAX;
    size_t rec_size = is_tmpfs ? VFS_BACKEND_DIRENT_SIZE : RAMFS_DIRECTORY_RECORD_SIZE;

    return (is_tmpfs ? vfs_node_is_tmpfs(handle) : vfs_ramfs_handle_is_canonical(handle))
        && (vfs_mode_is_canonical(mode) || vfs_mode_is_symlink(mode))
        && name_length <= max_name
        && vfs_bytes_are_zero(&source[16 + name_length], rec_size - 16 - name_length);
}

static uint32_t mfs_directory_mode(uint32_t type)
{
    switch (type) {
    case MFS_DTYPE_REG: return MFS_MODE_REGULAR;
    case MFS_DTYPE_DIR: return MFS_MODE_DIRECTORY;
    case MFS_DTYPE_SYMLINK: return VFS_MODE_SYMLINK;
    case MFS_DTYPE_FIFO: return VFS_MODE_FIFO;
    case MFS_DTYPE_SOCK: return VFS_MODE_SOCK;
    default: return 0;
    }
}

static bool parse_backend_directory_record(
    const struct vfs_state *state,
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

        if (state->ext2_root) {
            uint32_t generation = vfs_read_u32_le(source + 4);
            uint32_t reserved = vfs_read_u32_le(source + 12);

            fields = vfs_read_u32_le(source + 8);
            mode = mfs_directory_mode(fields >> 16);
            name_length = fields & UINT16_MAX;
            name = source + 16;
            if (inode == 0 || inode > state->ext2_inode_count || generation == 0
                || (generation & UINT32_C(0x80000000)) != 0U
                || reserved != 0 || mode == 0 || name_length > MFS_EXT2_NAME_MAX
                || !vfs_bytes_are_zero(name + name_length, 256U - name_length)) {
                return false;
            }
            ino = posix_mode ? (((uint64_t)generation << 32) | (uint64_t)(inode - 1U)) : 0;
        } else if (posix_mode) {
            uint32_t generation = vfs_read_u32_le(source + 4);
            uint32_t reserved = vfs_read_u32_le(source + 12);

            fields = vfs_read_u32_le(source + 8);
            mode = mfs_directory_mode(fields >> 16);
            name_length = fields & UINT16_MAX;
            name = source + 16;
            if (inode == 0 || inode >= MFS_INODE_CAPACITY || generation == 0
                || reserved != 0 || mode == 0 || name_length > MFS_NAME_MAX
                || !vfs_bytes_are_zero(name + name_length, MFS_NAME_MAX - name_length)) {
                return false;
            }
            ino = ((uint64_t)generation << 32) | (uint64_t)(inode - 1U);
        } else {
            fields = vfs_read_u32_le(source + 4);
            mode = mfs_directory_mode(fields >> 16);
            name_length = fields & UINT16_MAX;
            name = source + 8;
            if (inode == 0 || inode >= MFS_INODE_CAPACITY || mode == 0
                || name_length > MFS_NAME_MAX
                || !vfs_bytes_are_zero(name + name_length, MFS_NAME_MAX - name_length)) {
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
    if (name_length == 0 || name_length > VFS_NAME_MAX) {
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
    const struct vfs_state *state, bool is_tmpfs, const uint8_t *source, uint8_t *destination
)
{
    uint64_t ino = 0;
    uint32_t mode = 0;
    const uint8_t *name = NULL;
    uint32_t name_length = 0;

    if (!parse_backend_directory_record(state, is_tmpfs, false, source, &ino, &mode, &name, &name_length)) {
        return false;
    }
    vfs_zero_bytes(destination, VFS_DIRECTORY_RECORD_SIZE);
    vfs_write_u32_le(destination, VFS_DIRECTORY_RECORD_SIZE);
    vfs_write_u32_le(destination + 4, mode);
    vfs_write_u32_le(destination + 8, name_length);
    vfs_copy_bytes(destination + 16, name, name_length);
    return true;
}

static enum vfs_core_error translate_directory_records(
    struct vfs_state *state,
    bool is_tmpfs,
    size_t backend_count,
    size_t *application_count
)
{
    size_t backend_offset;
    size_t application_offset = 0;
    size_t record_size = backend_directory_record_size(state, is_tmpfs, false);

    if (
        backend_count > VFS_TRANSFER_MAX
        || backend_count % record_size != 0
        || backend_count / record_size > VFS_TRANSFER_MAX / VFS_DIRECTORY_RECORD_SIZE
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = VFS_PAGE_SYNCHRONOUS;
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
            return VFS_CORE_ERROR_INVARIANT;
        }
        application_offset += VFS_DIRECTORY_RECORD_SIZE;
    }
    *application_count = application_offset;
    return VFS_CORE_OK;
}

static enum vfs_core_error translate_posix_directory_records(
    struct vfs_state *state,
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
    if (backend_count > VFS_TRANSFER_MAX || backend_count % record_size != 0) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = VFS_PAGE_SYNCHRONOUS;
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
            return VFS_CORE_ERROR_INVARIANT;
        }
        reclen = (VFS_POSIX_DENT_HEADER_SIZE + (size_t)name_length + 1U
                  + (VFS_POSIX_DENT_ALIGN - 1U))
            & ~(size_t)(VFS_POSIX_DENT_ALIGN - 1U);
        if (reclen > max_bytes - application_offset) {
            if (application_offset == 0) {
                *too_small = true;
                return VFS_CORE_OK;
            }
            return VFS_CORE_ERROR_INVARIANT;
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
    return VFS_CORE_OK;
}

static enum vfs_core_error prepare_getdents_transfer(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_ramfs_request *ramfs_request,
    size_t *backend_count,
    grant_t *grant,
    enum vfs_result *result,
    struct vfs_result_action *action
)
{
    bool posix_mode = (request->flags & VFS_GETDENTS_POSIX) != 0;
    bool is_tmpfs = vfs_node_is_tmpfs(ramfs_request->node);
    size_t rec_size = backend_directory_record_size(state, is_tmpfs, posix_mode);
    size_t record_capacity;
    size_t maximum = VFS_TRANSFER_MAX / rec_size;

    if (posix_mode) {
        /* RAMFS (<=60) and MFS v2 (<=56) dirents always fit in 72-byte aligned posix_dent. */
        const size_t legacy_max_dent =
            (VFS_POSIX_DENT_HEADER_SIZE + RAMFS_NAME_MAX + 1U + (VFS_POSIX_DENT_ALIGN - 1U))
            & ~(size_t)(VFS_POSIX_DENT_ALIGN - 1U);
        size_t max_dent = (is_tmpfs || state->ext2_root)
            ? VFS_POSIX_DENT_MAX_SIZE : legacy_max_dent;

        record_capacity = request->count >= max_dent
            ? (request->count / max_dent)
            : 1U;
    } else {
        record_capacity = request->count / VFS_DIRECTORY_RECORD_SIZE;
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
                GRANT_PERMISSION_WRITE,
                result
            ) != VFS_CORE_OK
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (*result != VFS_RESULT_OK) {
            vfs_prepare_result(request, *result, action);
            return VFS_CORE_OK;
        }
    } else {
        *result = VFS_RESULT_OK;
    }
    state->backend_page_owner = VFS_PAGE_SYNCHRONOUS;
    if (is_tmpfs) {
        *grant = GRANT_NONE;
        ramfs_request->direct_buf = state->backend_page;
        ramfs_request->count = (uint32_t)*backend_count;
        return VFS_CORE_OK;
    }
    if (
        vfs_create_backend_grant(
            state,
            io,
            state->ramfs_endpoint,
            state->backend_page,
            *backend_count,
            GRANT_PERMISSION_WRITE,
            grant,
            result
        ) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != VFS_RESULT_OK) {
        state->backend_page_owner = VFS_PAGE_FREE;
        vfs_prepare_result(request, *result, action);
        return VFS_CORE_OK;
    }
    ramfs_request->grant = *grant;
    ramfs_request->count = (uint32_t)*backend_count;
    return VFS_CORE_OK;
}

static enum vfs_core_error call_getdents_backend(
    struct vfs_state *state,
    const struct vfs_open_file *open_file,
    const struct vfs_io *io,
    const struct vfs_ramfs_request *ramfs_request,
    size_t backend_count,
    grant_t grant,
    struct vfs_ramfs_response *response
)
{
    bool posix_mode = (ramfs_request->attr_mask & MFS_GETDENTS_FLAG_EXT) != 0;
    bool is_tmpfs = vfs_node_is_tmpfs(ramfs_request->node);
    bool called = vfs_backend_call(state, io, ramfs_request, response) == VFS_BACKEND_OK;
    if ((grant != GRANT_NONE && vfs_revoke_backend_grant(io, grant) != VFS_CORE_OK)
        || !called) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (response->result != RAMFS_RESULT_OK) {
        state->backend_page_owner = VFS_PAGE_FREE;
        return map_read_failure(response)
            ? VFS_CORE_OK : VFS_CORE_ERROR_INVARIANT;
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
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error copy_getdents_records(
    struct vfs_state *state,
    bool is_tmpfs,
    const struct vfs_request *request,
    const struct vfs_io *io,
    size_t backend_count,
    size_t *application_count,
    enum vfs_result *result,
    struct vfs_result_action *action
)
{
    bool posix_mode = (request->flags & VFS_GETDENTS_POSIX) != 0;
    enum vfs_client_result copy_result;

    if (posix_mode) {
        bool too_small = false;

        if (translate_posix_directory_records(
                state, is_tmpfs, backend_count, request->count, application_count, &too_small
            ) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (too_small) {
            state->client_page_owner = VFS_PAGE_FREE;
            state->backend_page_owner = VFS_PAGE_FREE;
            *result = VFS_RESULT_RANGE;
            vfs_prepare_result(request, *result, action);
            return VFS_CORE_OK;
        }
    } else if (
        translate_directory_records(
            state,
            is_tmpfs,
            backend_count,
            application_count
        ) != VFS_CORE_OK
        || *application_count > request->count
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (*application_count == 0) {
        return VFS_CORE_OK;
    }
    if (io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    copy_result = io->client_copy(
        io->context,
        VFS_CLIENT_TO_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        state->client_page,
        *application_count
    );
    if (copy_result == VFS_CLIENT_REJECTED) {
        state->client_page_owner = VFS_PAGE_FREE;
        state->backend_page_owner = VFS_PAGE_FREE;
        *result = VFS_RESULT_GRANT;
        vfs_prepare_result(request, *result, action);
        return VFS_CORE_OK;
    }
    if (copy_result != VFS_CLIENT_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_io_handle_getdents(
    struct vfs_state *state,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    bool posix_mode = (request->flags & VFS_GETDENTS_POSIX) != 0;
    struct vfs_vnode *vnode =
        &state->vnodes[open_file->vnode - 1];
    struct vfs_ramfs_request ramfs_request;
    struct vfs_ramfs_response response;
    enum vfs_result result;
    enum vfs_core_error error;
    grant_t grant = GRANT_NONE;
    size_t backend_count;
    size_t application_count;

    vfs_zero_bytes(&ramfs_request, sizeof(ramfs_request));
    ramfs_request.operation = VFS_RAMFS_GETDENTS;
    ramfs_request.node = vnode->node;
    ramfs_request.cursor = open_file->position;
    ramfs_request.attr_mask = (!vfs_node_is_tmpfs(vnode->node) && state->ext2_root)
        ? MFS_GETDENTS_FLAG_EXT256
        : ((state->mfs_root && posix_mode) ? MFS_GETDENTS_FLAG_EXT : 0U);
    vfs_zero_bytes(&response, sizeof(response));

    if (open_file->position == vfs_node_directory_end(state, vnode->node)) {
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        if (posix_mode) {
            action->mode = VFS_GETDENTS_POSIX;
        }
        action->position = open_file->position;
        return VFS_CORE_OK;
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
        error != VFS_CORE_OK
        || result != VFS_RESULT_OK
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
    if (error != VFS_CORE_OK) {
        return error;
    }
    if (response.failure != VFS_RESULT_OK) {
        vfs_prepare_result(request, response.failure, action);
        return VFS_CORE_OK;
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
        error != VFS_CORE_OK
        || result != VFS_RESULT_OK
    ) {
        return error;
    }
    state->client_page_owner = VFS_PAGE_FREE;
    state->backend_page_owner = VFS_PAGE_FREE;
    open_file->position = response.position;
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    if (posix_mode) {
        action->mode = VFS_GETDENTS_POSIX;
    }
    action->transferred_count = application_count;
    action->position = response.position;
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_transfer_request(
    const struct vfs_request *request,
    enum vfs_result *result,
    struct vfs_result_action *action
)
{
    *result = VFS_RESULT_OK;
    if (
        request->path_length != 0
        || request->open_flags != 0
        || request->mode != 0
    ) {
        *result = VFS_RESULT_MALFORMED;
    } else if (request->count > VFS_TRANSFER_MAX) {
        *result = VFS_RESULT_RANGE;
    } else if (
        request->count == 0
        && (
            request->grant != 0
            || request->grant_offset != 0
        )
    ) {
        *result = VFS_RESULT_MALFORMED;
    } else if (
        request->type == VFS_MESSAGE_GETDENTS
        && (request->flags & VFS_GETDENTS_POSIX) == 0
        && request->count != 0
        && (
            request->count < VFS_DIRECTORY_RECORD_SIZE
            || (
                request->count
                    % VFS_DIRECTORY_RECORD_SIZE
            ) != 0
        )
    ) {
        *result = VFS_RESULT_RANGE;
    }
    if (*result != VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error resolve_transfer_target(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    size_t *open_file_slot,
    struct vfs_open_file **open_file,
    enum vfs_result *result,
    struct vfs_result_action *action
)
{
    uint32_t required_access =
        request->type == VFS_MESSAGE_WRITE
            ? VFS_ACCESS_WRITE
            : VFS_ACCESS_READ;

    *result = vfs_resolve_descriptor(
        state,
        process_slot,
        request->descriptor,
        open_file_slot,
        open_file
    );
    if (*result != VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
        return VFS_CORE_OK;
    }
    if (((*open_file)->access & required_access) == 0) {
        *result = VFS_RESULT_ACCESS;
    } else if (request->read_deadline != 0
               && (*open_file)->kind != VFS_OBJECT_CONSOLE
               && (*open_file)->kind != VFS_OBJECT_PTY_SLAVE) {
        *result = VFS_RESULT_NOT_TTY;
    } else if (request->type == VFS_MESSAGE_GETDENTS) {
        bool valid_dir =
            ((*open_file)->kind == VFS_OBJECT_RAMFS
             && vfs_mode_is_directory(state->vnodes[(*open_file)->vnode - 1].mode))
            || ((*open_file)->kind == VFS_OBJECT_VIRTUAL
                && vfs_virtual_open_file_is_dir(*open_file));

        if (!valid_dir) {
            *result = VFS_RESULT_NOT_DIRECTORY;
        }
    } else if ((*open_file)->kind == VFS_OBJECT_RAMFS) {
        const struct vfs_vnode *vnode =
            &state->vnodes[(*open_file)->vnode - 1];

        if (vfs_mode_is_directory(vnode->mode)) {
            *result = VFS_RESULT_IS_DIRECTORY;
        }
    } else if (
        (*open_file)->kind == VFS_OBJECT_VIRTUAL
        && vfs_virtual_open_file_is_dir(*open_file)
    ) {
        *result = VFS_RESULT_IS_DIRECTORY;
    }
    if (
        *result == VFS_RESULT_OK
        && vfs_endpoint_has_tty_pending(state, request->source)
    ) {
        *result = VFS_RESULT_BUSY;
    }
    if (*result != VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error route_console_transfer(
    struct vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    enum vfs_result *result,
    struct vfs_result_action *action
)
{
    enum vfs_core_error error;

    if (request->type == VFS_MESSAGE_READ) {
        error = vfs_console_handle_read(
            state,
            process_slot,
            open_file_slot,
            request,
            io,
            result,
            action
        );
    } else if (request->type == VFS_MESSAGE_WRITE) {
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
        *result = VFS_RESULT_STATE;
        vfs_prepare_result(request, *result, action);
        return VFS_CORE_OK;
    }
    if (error != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (*result != VFS_RESULT_OK) {
        vfs_prepare_result(request, *result, action);
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error route_regular_transfer(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    if (request->type == VFS_MESSAGE_READ) {
        return vfs_io_handle_regular_read(
            state,
            process_slot,
            open_file,
            request,
            io,
            action
        );
    }
    if (request->type == VFS_MESSAGE_WRITE) {
        return vfs_io_handle_regular_write(
            state,
            process_slot,
            open_file,
            request,
            io,
            action
        );
    }
    if (request->type == VFS_MESSAGE_GETDENTS) {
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
        VFS_RESULT_STATE,
        action
    );
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_io_handle_transfer(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_open_file *open_file;
    enum vfs_result result;
    enum vfs_core_error error;
    size_t open_file_slot;

    error = validate_transfer_request(request, &result, action);
    if (
        error != VFS_CORE_OK
        || result != VFS_RESULT_OK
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
        error != VFS_CORE_OK
        || result != VFS_RESULT_OK
    ) {
        return error;
    }
    if (request->count == 0
        && !(request->type == VFS_MESSAGE_GETDENTS
             && (request->flags & VFS_GETDENTS_POSIX) != 0)) {
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        action->position = open_file->position;
        return VFS_CORE_OK;
    }
    switch ((enum vfs_object_kind)open_file->kind) {
    case VFS_OBJECT_CONSOLE:
        return route_console_transfer(
            state,
            process_slot,
            open_file_slot,
            request,
            io,
            &result,
            action
        );
    case VFS_OBJECT_RAMFS:
        if (
            request->type == VFS_MESSAGE_WRITE
            && (state->shutdown_flags & VFS_SHUTDOWN_QUIESCING) != 0
        ) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            return VFS_CORE_OK;
        }
        return route_regular_transfer(state, process_slot, open_file, request, io, action);
    case VFS_OBJECT_PIPE:
        return vfs_pipe_handle_transfer(state, process_slot, open_file, request, io, action);
    case VFS_OBJECT_PTY_MASTER:
    case VFS_OBJECT_PTY_SLAVE:
        return vfs_pty_transfer(state, process_slot, open_file, request, io, false, action);
    case VFS_OBJECT_SOCKET:
        return vfs_socket_handle_rw(state, process_slot, open_file, request, io, action);
    case VFS_OBJECT_CHARDEV:
    case VFS_OBJECT_VIRTUAL:
        return vfs_virtual_transfer(state, process_slot, open_file, request, io, action);
    case VFS_OBJECT_NONE:
        break;
    }
    return VFS_CORE_ERROR_INVARIANT;
}

enum vfs_core_error vfs_release_process_map_pins(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io
)
{
    struct vfs_process_record *process = &state->processes[process_slot];

    for (size_t pin = 0; pin < VFS_MAP_PIN_CAPACITY; ++pin) {
        uint16_t raw = process->map_pins[pin];

        if (raw == 0) {
            continue;
        }
        process->map_pins[pin] = 0;
        if (vfs_release_vnode_reference(
                state, (size_t)(raw & VFS_MAP_PIN_VNODE_MASK) - 1, io
            ) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error map_io_pread(
    struct vfs_state *state,
    const struct vfs_vnode *vnode,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    uint64_t offset = (uint64_t)request->seek_offset;
    struct vfs_ramfs_request ramfs_req;
    struct vfs_ramfs_response response;
    enum vfs_result result = VFS_RESULT_OK;
    enum vfs_core_error error;
    grant_t grant = GRANT_NONE;

    vfs_zero_bytes(&ramfs_req, sizeof(ramfs_req));
    ramfs_req.operation = VFS_RAMFS_READ;
    ramfs_req.node = vnode->node;
    ramfs_req.file_offset = offset;
    ramfs_req.count = request->count;
    ramfs_req.file_size = vnode->size;
    vfs_zero_bytes(&response, sizeof(response));

    if (request->count == 0 || offset >= vnode->size) {
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }
    if (state->backend_page_owner != VFS_PAGE_FREE || io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    {
        uint32_t hit_count = 0U;
        bool pc_handled = false;
        enum vfs_result pc_res = VFS_RESULT_OK;

        error = vfs_pcache_try_read_to_app(
            state, request, io, vnode->node, offset, vnode->size,
            &hit_count, &pc_handled, &pc_res
        );
        if (error != VFS_CORE_OK) {
            return error;
        }
        if (pc_handled) {
            vfs_prepare_result(request, pc_res, action);
            if (pc_res == VFS_RESULT_OK) {
                action->transferred_count = hit_count;
            }
            return VFS_CORE_OK;
        }
    }
    error = prepare_regular_read_transfer(state, request, io, &ramfs_req, &grant, &result, action);
    if (error != VFS_CORE_OK || result != VFS_RESULT_OK) {
        return error;
    }
    bool called = vfs_backend_call(state, io, &ramfs_req, &response) == VFS_BACKEND_OK;
    if ((grant != GRANT_NONE && vfs_revoke_backend_grant(io, grant) != VFS_CORE_OK)
        || !called) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (response.result != RAMFS_RESULT_OK) {
        state->backend_page_owner = VFS_PAGE_FREE;
        if (!map_read_failure(&response)) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, response.failure, action);
        return VFS_CORE_OK;
    }
    uint64_t expected_count = request->count < vnode->size - offset
        ? request->count : vnode->size - offset;
    if (vfs_node_is_9p(state, vnode->node)) {
        if (
            response.node != 0 || response.mode != 0
            || response.file_size > io_node_file_size_limit(state, vnode->node)
            || response.count > request->count || response.position != offset + response.count
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        ((struct vfs_vnode *)vnode)->size = response.file_size;
    } else if (
        response.node != 0 || response.mode != 0 || response.file_size != vnode->size
        || response.count != expected_count || response.position != offset + response.count
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (response.count != 0) {
        enum vfs_client_result copy_res = io->client_copy(
            io->context, VFS_CLIENT_TO_APPLICATION, request->source,
            request->grant, request->grant_offset, state->backend_page, response.count
        );
        if (copy_res == VFS_CLIENT_REJECTED) {
            state->backend_page_owner = VFS_PAGE_FREE;
            vfs_prepare_result(request, VFS_RESULT_GRANT, action);
            return VFS_CORE_OK;
        }
        if (copy_res != VFS_CLIENT_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if ((offset & (VFS_TRANSFER_MAX - 1U)) == 0U
            && (response.count == VFS_TRANSFER_MAX || offset + response.count >= vnode->size)) {
            if (vfs_pcache_insert_page(
                    state, io, vnode->node, offset / VFS_TRANSFER_MAX,
                    state->backend_page, response.count
                ) != VFS_CORE_OK) {
                state->backend_page_owner = VFS_PAGE_FREE;
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    state->backend_page_owner = VFS_PAGE_FREE;
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->transferred_count = response.count;
    return VFS_CORE_OK;
}

static enum vfs_core_error map_io_pwrite(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_vnode *vnode,
    const struct vfs_request *request,
    const struct vfs_io *io,
    bool force_sync,
    struct vfs_result_action *action
)
{
    uint64_t write_offset = (uint64_t)request->seek_offset;
    uint32_t write_count = request->count;
    enum vfs_result result = VFS_RESULT_OK;

    if ((request->argument & VFS_MAP_IO_CLAMP_EOF) != 0) {
        if (write_offset >= vnode->size) {
            write_count = 0;
        } else if (write_count > vnode->size - write_offset) {
            write_count = (uint32_t)(vnode->size - write_offset);
        }
    }
    if ((request->argument & VFS_MAP_IO_USER_FD) != 0 && write_count != 0) {
        uint64_t fsize_limit =
            state->process_rlimits[process_slot][PM_RLIMIT_FSIZE].cur;

        if (fsize_limit != PM_RLIM_INFINITY) {
            if (write_offset >= fsize_limit) {
                vfs_prepare_result(request, VFS_RESULT_FILE_TOO_LARGE, action);
                return VFS_CORE_OK;
            }
            if ((uint64_t)write_count > fsize_limit - write_offset) {
                write_count = (uint32_t)(fsize_limit - write_offset);
            }
        }
    }
    if (write_count != 0) {
        struct vfs_ramfs_request ramfs_req;
        struct vfs_ramfs_response response;
        grant_t grant = GRANT_NONE;

        vfs_zero_bytes(&ramfs_req, sizeof(ramfs_req));
        ramfs_req.operation = VFS_RAMFS_WRITE;
        ramfs_req.node = vnode->node;
        ramfs_req.file_offset = write_offset;
        ramfs_req.count = write_count;
        ramfs_req.file_size = vnode->size;
        vfs_zero_bytes(&response, sizeof(response));

        if (io == NULL || io->client_copy == NULL || state->backend_page_owner != VFS_PAGE_FREE) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = VFS_PAGE_SYNCHRONOUS;
        enum vfs_client_result copy_res = io->client_copy(
            io->context, VFS_CLIENT_FROM_APPLICATION, request->source,
            request->grant, request->grant_offset, state->backend_page, write_count
        );
        if (copy_res == VFS_CLIENT_REJECTED) {
            state->backend_page_owner = VFS_PAGE_FREE;
            vfs_prepare_result(request, VFS_RESULT_GRANT, action);
            return VFS_CORE_OK;
        }
        if (copy_res != VFS_CLIENT_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (write_offset > io_node_file_size_limit(state, vnode->node)) {
            state->backend_page_owner = VFS_PAGE_FREE;
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            return VFS_CORE_OK;
        }
        if (vfs_node_is_tmpfs(vnode->node)) {
            ramfs_req.direct_buf = state->backend_page;
            grant = GRANT_NONE;
        } else {
            if (vfs_create_backend_grant(
                    state, io, state->ramfs_endpoint, state->backend_page, write_count,
                    GRANT_PERMISSION_READ, &grant, &result
                ) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            if (result != VFS_RESULT_OK) {
                state->backend_page_owner = VFS_PAGE_FREE;
                vfs_prepare_result(request, result, action);
                return VFS_CORE_OK;
            }
            ramfs_req.grant = grant;
        }
        bool called = vfs_backend_call(state, io, &ramfs_req, &response) == VFS_BACKEND_OK;
        if ((grant != GRANT_NONE && vfs_revoke_backend_grant(io, grant) != VFS_CORE_OK)
            || !called) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (response.result != RAMFS_RESULT_OK) {
            state->backend_page_owner = VFS_PAGE_FREE;
            if (!map_write_result(&response, &result)) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            vfs_prepare_result(request, result, action);
            return VFS_CORE_OK;
        }
        if (vfs_pcache_update_bytes(
                state, io, vnode->node, write_offset, state->backend_page, write_count
            ) != VFS_CORE_OK) {
            state->backend_page_owner = VFS_PAGE_FREE;
            return VFS_CORE_ERROR_INVARIANT;
        }
        state->backend_page_owner = VFS_PAGE_FREE;
        uint64_t expected_pos = write_offset + write_count;
        uint64_t expected_size = vnode->size < expected_pos ? expected_pos : vnode->size;
        if (
            response.node != 0 || response.mode != 0 || response.count != write_count
            || response.position != expected_pos
            || (!vfs_node_is_9p(state, vnode->node) && response.file_size != expected_size)
            || (vfs_node_is_9p(state, vnode->node) && response.file_size < expected_pos)
            || response.file_size > io_node_file_size_limit(state, vnode->node)
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vnode->size = response.file_size;
    }
    if (force_sync && state->mfs_root) {
        enum vfs_result sres = VFS_RESULT_OK;
        enum vfs_core_error serr = sync_regular_vnode(state, vnode, io, &sres);

        if (serr != VFS_CORE_OK) {
            return serr;
        }
        if (sres != VFS_RESULT_OK) {
            vfs_prepare_result(request, sres, action);
            return VFS_CORE_OK;
        }
    }
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->transferred_count = write_count;
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_io_handle_map_io(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_process_record *process = &state->processes[process_slot];
    struct vfs_open_file *open_file = NULL;
    size_t open_slot = 0;
    enum vfs_result res;

    if (request->path_length != 0 || request->open_flags != 0 || request->mode != 0
        || request->target_descriptor != 0 || request->flags != 0) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (vfs_has_any_pending_mfs(state) && vfs_io_drain_mfs_if_needed(state, io) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (request->command == VFS_MAP_IO_AUTH_PIN) {
        uint32_t pin_id = VFS_MAP_PIN_CAPACITY;

        if (request->grant != 0 || request->grant_offset != 0 || request->seek_offset != 0
            || request->count != 0
            || (request->argument & ~VFS_MAP_IO_AUTH_DEFINED_MASK) != 0) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (vfs_endpoint_has_tty_pending(state, request->source)) {
            vfs_prepare_result(request, VFS_RESULT_BUSY, action);
            return VFS_CORE_OK;
        }
        res = vfs_resolve_descriptor(state, process_slot, request->descriptor, &open_slot, &open_file);
        if (res != VFS_RESULT_OK) {
            vfs_prepare_result(request, res, action);
            return VFS_CORE_OK;
        }
        if (open_file->kind != VFS_OBJECT_RAMFS) {
            vfs_prepare_result(request, VFS_RESULT_NO_DEVICE, action);
            return VFS_CORE_OK;
        }
        struct vfs_vnode *vnode = &state->vnodes[open_file->vnode - 1];
        uint8_t file_mid = (uint8_t)open_file->mount_id;
        bool noexec_mount = vfs_mount_is_noexec(state, file_mid);
        if (vfs_mode_is_directory(vnode->mode) || vfs_mode_is_fifo(vnode->mode)
            || vfs_mode_is_symlink(vnode->mode) || vfs_mode_is_socket(vnode->mode)
            || (open_file->access & VFS_ACCESS_READ) == 0
            || ((request->argument & VFS_MAP_IO_AUTH_EXEC) != 0 && noexec_mount)
            || ((request->argument & (VFS_MAP_IO_AUTH_SHARED | VFS_MAP_IO_AUTH_WRITE))
                    == (VFS_MAP_IO_AUTH_SHARED | VFS_MAP_IO_AUTH_WRITE)
                && (open_file->access & VFS_ACCESS_WRITE) == 0)) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            return VFS_CORE_OK;
        }
        for (uint32_t i = 0; i < VFS_MAP_PIN_CAPACITY; ++i) {
            if (process->map_pins[i] == 0) {
                pin_id = i;
                break;
            }
        }
        if (pin_id >= VFS_MAP_PIN_CAPACITY || vnode->local_reference_count == UINT32_MAX) {
            vfs_prepare_result(request, VFS_RESULT_NO_SPACE, action);
            return VFS_CORE_OK;
        }
        bool is_shared_auth = (request->argument & VFS_MAP_IO_AUTH_SHARED) != 0U;
        bool cacheable = vfs_node_is_pcacheable(state, vnode->node);
        bool pcache_priv_auth = !is_shared_auth && cacheable
            && io != NULL && io->vm_authorize_shared != NULL;
        uint64_t out_backing_key = 0U;

        if (is_shared_auth) {
            uint32_t max_prot = VM_PROT_READ
                | (noexec_mount ? 0U : VM_PROT_EXEC)
                | ((open_file->access & VFS_ACCESS_WRITE) != 0 ? VM_PROT_WRITE : 0);
            uint32_t auth_flags = VM_AUTH_ALLOW_SHARED | (cacheable ? VM_AUTH_CACHED : 0U);
            if (io == NULL || io->vm_authorize_shared == NULL
                || !io->vm_authorize_shared(
                       io->context, request->source, vnode->node, max_prot, auth_flags
                   )) {
                vfs_prepare_result(request, VFS_RESULT_STATE, action);
                return VFS_CORE_OK;
            }
            out_backing_key = vnode->node;
        } else if (pcache_priv_auth) {
            /* MAP_PRIVATE COW on a pcacheable file allows PROT_WRITE even on O_RDONLY fd,
             * but explicitly omits VM_AUTH_ALLOW_SHARED so VM rejects MAP_SHARED redemption! */
            uint32_t max_prot = VM_PROT_READ | VM_PROT_WRITE | (noexec_mount ? 0U : VM_PROT_EXEC);
            if (io->vm_authorize_shared(
                    io->context, request->source, vnode->node, max_prot, VM_AUTH_CACHED
                )) {
                out_backing_key = vnode->node;
            }
        }
        process->map_pins[pin_id] = (uint16_t)(open_file->vnode
            | ((uint16_t)(file_mid & 0xfU) << VFS_MAP_PIN_MOUNT_SHIFT)
            | ((open_file->access & VFS_ACCESS_WRITE) != 0 ? VFS_MAP_PIN_WRITABLE : 0));
        ++vnode->local_reference_count;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        action->descriptor = pin_id;
        action->mode = open_file->access;
        action->transferred_count = vnode->size;
        action->position = out_backing_key;
        return VFS_CORE_OK;
    }
    if (request->command == VFS_MAP_IO_UNPIN) {
        if (request->argument != 0 || request->grant != 0 || request->grant_offset != 0
            || request->seek_offset != 0 || request->count != 0) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (vfs_endpoint_has_tty_pending(state, request->source)) {
            vfs_prepare_result(request, VFS_RESULT_BUSY, action);
            return VFS_CORE_OK;
        }
        if (request->descriptor >= VFS_MAP_PIN_CAPACITY
            || process->map_pins[request->descriptor] == 0) {
            vfs_prepare_result(request, VFS_RESULT_DESCRIPTOR, action);
            return VFS_CORE_OK;
        }
        uint16_t vref = (uint16_t)(process->map_pins[request->descriptor] & VFS_MAP_PIN_VNODE_MASK);
        process->map_pins[request->descriptor] = 0;
        if (vfs_release_vnode_reference(state, (size_t)vref - 1, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        return VFS_CORE_OK;
    }
    if (request->command == VFS_MAP_IO_PREAD || request->command == VFS_MAP_IO_PWRITE) {
        bool is_write = request->command == VFS_MAP_IO_PWRITE;
        uint32_t allowed = is_write
            ? (VFS_MAP_IO_USER_FD | VFS_MAP_IO_CLAMP_EOF | VFS_MAP_IO_FSYNC)
            : VFS_MAP_IO_USER_FD;
        struct vfs_vnode *vnode = NULL;

        if ((request->argument & ~allowed) != 0
            || (request->count == 0 ? (request->grant != 0 || request->grant_offset != 0)
                                    : (request->grant == 0 || request->grant == GRANT_NONE))) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (request->seek_offset < 0 || request->count > VFS_TRANSFER_MAX) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            return VFS_CORE_OK;
        }
        if (is_write && (state->shutdown_flags & VFS_SHUTDOWN_QUIESCING) != 0) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            return VFS_CORE_OK;
        }
        if (vfs_endpoint_has_tty_pending(state, request->source)) {
            vfs_prepare_result(request, VFS_RESULT_BUSY, action);
            return VFS_CORE_OK;
        }
        if ((request->argument & VFS_MAP_IO_USER_FD) != 0) {
            res = vfs_resolve_descriptor(state, process_slot, request->descriptor, &open_slot, &open_file);
            if (res != VFS_RESULT_OK) {
                vfs_prepare_result(request, res, action);
                return VFS_CORE_OK;
            }
            if (vfs_blk_open_file_is_blkdev(open_file)) {
                if ((open_file->access & (is_write ? VFS_ACCESS_WRITE : VFS_ACCESS_READ)) == 0) {
                    vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
                    return VFS_CORE_OK;
                }
                enum vfs_core_error berr = vfs_blk_handle_rw(
                    state, open_file, is_write, true,
                    (uint64_t)request->seek_offset, request, io, action
                );
                if (berr == VFS_CORE_OK && is_write
                    && action->result == VFS_RESULT_OK
                    && (request->argument & VFS_MAP_IO_FSYNC) != 0U) {
                    enum vfs_blk_dev_kind bkind =
                        open_file->virt_subkind == VFS_VIRT_SUB_CRYPT
                            ? VFS_BLK_DEV_CRYPT
                            : (open_file->virt_subkind == VFS_VIRT_SUB_VDISK
                                   ? VFS_BLK_DEV_VDISK
                                   : (open_file->virt_subkind == VFS_VIRT_SUB_PART
                                          ? VFS_BLK_DEV_PART
                                          : VFS_BLK_DEV_LOOP));
                    enum vfs_result sres = vfs_blk_sync_dev_ex(
                        state, io, bkind, (uint8_t)open_file->special
                    );
                    if (sres != VFS_RESULT_OK) {
                        vfs_prepare_result(request, sres, action);
                    }
                }
                return berr;
            }
            if (
                open_file->kind == VFS_OBJECT_VIRTUAL
                && open_file->virt_subkind == VFS_VIRT_SUB_NONE
                && open_file->special == VFS_VIRT_DEV_FB0
            ) {
                if (request->seek_offset < 0) {
                    vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                    return VFS_CORE_OK;
                }
                return vfs_fb_input_transfer(
                    state, process_slot, open_file, is_write, true,
                    (uint64_t)request->seek_offset, request, io, action
                );
            }
            if (open_file->kind != VFS_OBJECT_RAMFS) {
                vfs_prepare_result(request, VFS_RESULT_NOT_SEEKABLE, action);
                return VFS_CORE_OK;
            }
            vnode = &state->vnodes[open_file->vnode - 1];
            if ((open_file->access & (is_write ? VFS_ACCESS_WRITE : VFS_ACCESS_READ)) == 0) {
                vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
                return VFS_CORE_OK;
            }
            if (vfs_mode_is_directory(vnode->mode)) {
                vfs_prepare_result(request, VFS_RESULT_IS_DIRECTORY, action);
                return VFS_CORE_OK;
            }
            if (is_write && vfs_mount_is_readonly(state, (uint8_t)open_file->mount_id)) {
                vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
                return VFS_CORE_OK;
            }
        } else {
            if (request->descriptor >= VFS_MAP_PIN_CAPACITY
                || process->map_pins[request->descriptor] == 0) {
                vfs_prepare_result(request, VFS_RESULT_DESCRIPTOR, action);
                return VFS_CORE_OK;
            }
            uint16_t raw = process->map_pins[request->descriptor];
            uint8_t pin_mid = (uint8_t)((raw & VFS_MAP_PIN_MOUNT_MASK)
                                        >> VFS_MAP_PIN_MOUNT_SHIFT);
            if (is_write && (raw & VFS_MAP_PIN_WRITABLE) == 0) {
                vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
                return VFS_CORE_OK;
            }
            if (is_write && vfs_mount_is_readonly(state, pin_mid)) {
                vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
                return VFS_CORE_OK;
            }
            vnode = &state->vnodes[(raw & VFS_MAP_PIN_VNODE_MASK) - 1];
        }
        if (
            !is_write
            && open_file != NULL
            && (open_file->open_flags & VFS_OPEN_RSYNC) != 0
            && (open_file->open_flags & (VFS_OPEN_SYNC | VFS_OPEN_DSYNC)) != 0
        ) {
            enum vfs_result sres = VFS_RESULT_OK;
            enum vfs_core_error serr = sync_regular_vnode(state, vnode, io, &sres);

            if (serr != VFS_CORE_OK) {
                return serr;
            }
            if (sres != VFS_RESULT_OK) {
                vfs_prepare_result(request, sres, action);
                return VFS_CORE_OK;
            }
        }
        return is_write
            ? map_io_pwrite(
                state, process_slot, vnode, request, io,
                (request->argument & VFS_MAP_IO_FSYNC) != 0
                    || (open_file != NULL
                        && (open_file->open_flags
                            & (VFS_OPEN_SYNC | VFS_OPEN_DSYNC)) != 0),
                action
            )
            : map_io_pread(state, vnode, request, io, action);
    }
    if (request->command == VFS_MAP_IO_POPULATE) {
        enum vfs_result result = VFS_RESULT_OK;
        grant_t vm_grant = GRANT_NONE;
        int32_t vm_res = VM_USER_RESULT_STATE;

        if ((request->argument & ~VFS_MAP_IO_POPULATE_OVERWRITE) != 0
            || request->grant != 0 || request->count != 0) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (request->seek_offset < 0 || ((uint64_t)request->seek_offset & (VFS_TRANSFER_MAX - 1U)) != 0
            || !vm_dynamic_address_is_valid(request->grant_offset)
            || (request->grant_offset & (VFS_TRANSFER_MAX - 1U)) != 0) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            return VFS_CORE_OK;
        }
        if (vfs_endpoint_has_tty_pending(state, request->source)) {
            vfs_prepare_result(request, VFS_RESULT_BUSY, action);
            return VFS_CORE_OK;
        }
        if (request->descriptor >= VFS_MAP_PIN_CAPACITY
            || process->map_pins[request->descriptor] == 0) {
            vfs_prepare_result(request, VFS_RESULT_DESCRIPTOR, action);
            return VFS_CORE_OK;
        }
        if (io == NULL || io->vm_populate_shared == NULL
            || state->backend_page_owner != VFS_PAGE_FREE) {
            vfs_prepare_result(request, VFS_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        struct vfs_vnode *vnode = &state->vnodes[
            (process->map_pins[request->descriptor] & VFS_MAP_PIN_VNODE_MASK) - 1
        ];
        uint64_t offset = (uint64_t)request->seek_offset;

        /* Fast-path: attach directly from VM unified page cache with zero MFS/BLK I/O! */
        if ((request->argument & VFS_MAP_IO_POPULATE_OVERWRITE) == 0U
            && vfs_node_is_pcacheable(state, vnode->node)) {
            int32_t try_res = VM_USER_RESULT_STATE;

            if (io->vm_populate_shared(
                    io->context, request->source, request->grant_offset, 0U,
                    VM_POPULATE_TRY_CACHE, vnode->node, offset / VFS_TRANSFER_MAX, &try_res
                ) && try_res == VM_USER_RESULT_OK) {
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                return VFS_CORE_OK;
            }
        }

        vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
        state->backend_page_owner = VFS_PAGE_SYNCHRONOUS;
        if (offset < vnode->size) {
            uint32_t to_read = vnode->size - offset < VFS_TRANSFER_MAX
                ? (uint32_t)(vnode->size - offset) : VFS_TRANSFER_MAX;
            struct vfs_ramfs_request rreq;
            struct vfs_ramfs_response rresp;
            grant_t fs_grant = GRANT_NONE;

            vfs_zero_bytes(&rreq, sizeof(rreq));
            rreq.operation = VFS_RAMFS_READ;
            rreq.node = vnode->node;
            rreq.file_offset = offset;
            rreq.count = to_read;
            rreq.file_size = vnode->size;
            vfs_zero_bytes(&rresp, sizeof(rresp));

            if (vfs_node_is_tmpfs(vnode->node)) {
                rreq.direct_buf = state->backend_page;
                fs_grant = GRANT_NONE;
            } else {
                if (vfs_create_backend_grant(
                        state, io, state->ramfs_endpoint, state->backend_page, to_read,
                        GRANT_PERMISSION_WRITE, &fs_grant, &result
                    ) != VFS_CORE_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                if (result != VFS_RESULT_OK) {
                    state->backend_page_owner = VFS_PAGE_FREE;
                    vfs_prepare_result(request, result, action);
                    return VFS_CORE_OK;
                }
                rreq.grant = fs_grant;
            }
            bool called = vfs_backend_call(state, io, &rreq, &rresp) == VFS_BACKEND_OK;
            if ((fs_grant != GRANT_NONE && vfs_revoke_backend_grant(io, fs_grant) != VFS_CORE_OK)
                || !called) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            if (rresp.result != RAMFS_RESULT_OK) {
                vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
                state->backend_page_owner = VFS_PAGE_FREE;
                if (!map_read_failure(&rresp)) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                vfs_prepare_result(request, rresp.failure, action);
                return VFS_CORE_OK;
            }
            if (vfs_node_is_9p(state, vnode->node)) {
                if (rresp.node != 0 || rresp.mode != 0
                    || rresp.file_size > io_node_file_size_limit(state, vnode->node)
                    || rresp.count > to_read || rresp.position != offset + rresp.count) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                vnode->size = rresp.file_size;
            } else if (rresp.node != 0 || rresp.mode != 0 || rresp.file_size != vnode->size
                || rresp.count != to_read || rresp.position != offset + to_read) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (vfs_create_backend_grant(
                state, io, state->vm_endpoint, state->backend_page, VFS_TRANSFER_MAX,
                GRANT_PERMISSION_READ, &vm_grant, &result
            ) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (result != VFS_RESULT_OK) {
            vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
            state->backend_page_owner = VFS_PAGE_FREE;
            vfs_prepare_result(request, result, action);
            return VFS_CORE_OK;
        }
        bool vm_ok = io->vm_populate_shared(
            io->context, request->source, request->grant_offset, vm_grant,
            request->argument, vnode->node, offset / VFS_TRANSFER_MAX, &vm_res
        );
        if (vfs_revoke_backend_grant(io, vm_grant) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        vfs_zero_bytes(state->backend_page, VFS_TRANSFER_MAX);
        state->backend_page_owner = VFS_PAGE_FREE;
        if (!vm_ok) {
            vfs_prepare_result(request, VFS_RESULT_STATE, action);
            return VFS_CORE_OK;
        }
        if (vm_res == VM_USER_RESULT_OK) {
            result = VFS_RESULT_OK;
        } else if (vm_res == VM_USER_RESULT_NO_SPACE) {
            result = VFS_RESULT_NO_SPACE;
        } else if (vm_res == VM_USER_RESULT_ACCESS) {
            result = VFS_RESULT_ACCESS;
        } else if (vm_res == VM_USER_RESULT_RANGE) {
            result = VFS_RESULT_RANGE;
        } else {
            result = VFS_RESULT_STATE;
        }
        vfs_prepare_result(request, result, action);
        return VFS_CORE_OK;
    }
    vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
    return VFS_CORE_OK;
}
