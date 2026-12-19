#include "servers/vfs/vfs_internal.h"

size_t vfs_descriptor_user_count(
    const struct micros_vfs_state *state,
    size_t open_file_slot
)
{
    size_t count = 0;
    size_t process_slot;

    for (
        process_slot = 0;
        process_slot < MICROS_VFS_PROCESS_CAPACITY;
        ++process_slot
    ) {
        const struct micros_vfs_process_record *process =
            &state->processes[process_slot];
        size_t descriptor;

        if (process->state != MICROS_VFS_PROCESS_ACTIVE) {
            continue;
        }
        for (
            descriptor = 0;
            descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY;
            ++descriptor
        ) {
            if (
                process->descriptors[descriptor]
                    == open_file_slot + 1
            ) {
                ++count;
            }
        }
    }
    if (
        state->spawn.phase
            == MICROS_VFS_SPAWN_DESCRIPTORS_PREPARED
    ) {
        size_t descriptor;

        for (
            descriptor = 0;
            descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY;
            ++descriptor
        ) {
            if (
                state->spawn.child_descriptors[descriptor]
                    == open_file_slot + 1
            ) {
                ++count;
            }
        }
    }
    for (size_t s = 0; s < MICROS_VFS_SOCKET_CAPACITY; ++s) {
        const struct micros_vfs_socket *sock = &state->sockets[s];

        if (sock->state == MICROS_VFS_SOCK_FREE) {
            continue;
        }
        for (uint16_t k = 0; k < sock->rights_count; ++k) {
            uint16_t idx = (uint16_t)((sock->rights_head + k) % MICROS_VFS_SOCKET_RIGHTS_MAX);

            if (sock->rights_files[idx] == open_file_slot + 1) {
                ++count;
            }
        }
    }
    return count;
}

size_t vfs_vnode_user_count(
    const struct micros_vfs_state *state,
    size_t vnode_slot
)
{
    size_t count = vnode_slot == 0 ? 1 : 0;
    size_t process_slot;
    size_t open_file_slot;

    if (
        state->spawn.phase != MICROS_VFS_SPAWN_IDLE
        && state->spawn.executable_vnode == vnode_slot + 1
    ) {
        ++count;
    }
    if (
        state->spawn.phase
            == MICROS_VFS_SPAWN_DESCRIPTORS_PREPARED
    ) {
        if (state->spawn.child_root_vnode == vnode_slot + 1) {
            ++count;
        }
        if (
            state->spawn.child_working_directory_vnode
                == vnode_slot + 1
        ) {
            ++count;
        }
    }

    for (
        process_slot = 0;
        process_slot < MICROS_VFS_PROCESS_CAPACITY;
        ++process_slot
    ) {
        const struct micros_vfs_process_record *process =
            &state->processes[process_slot];

        if (process->state != MICROS_VFS_PROCESS_ACTIVE) {
            continue;
        }
        if (process->root_vnode == vnode_slot + 1) {
            ++count;
        }
        if (
            process->working_directory_vnode
                == vnode_slot + 1
        ) {
            ++count;
        }
        for (size_t pin = 0; pin < MICROS_VFS_MAP_PIN_CAPACITY; ++pin) {
            if ((process->map_pins[pin] & MICROS_VFS_MAP_PIN_VNODE_MASK) == vnode_slot + 1) {
                ++count;
            }
        }
    }
    for (
        open_file_slot = 0;
        open_file_slot < MICROS_VFS_OPEN_FILE_CAPACITY;
        ++open_file_slot
    ) {
        const struct micros_vfs_open_file *open_file =
            &state->open_files[open_file_slot];

        if (
            open_file->state == MICROS_VFS_OPEN_FILE_ACTIVE
            && open_file->kind == MICROS_VFS_OBJECT_RAMFS
            && open_file->vnode == vnode_slot + 1
        ) {
            ++count;
        }
    }
    for (
        size_t pipe_slot = 0;
        pipe_slot < MICROS_VFS_PIPE_CAPACITY;
        ++pipe_slot
    ) {
        if (state->pipes[pipe_slot].vnode == vnode_slot + 1) {
            ++count;
        }
    }
    for (uint8_t mid = 1U; mid < MICROS_VFS_MOUNT_CAPACITY; ++mid) {
        const struct micros_vfs_mount *m = &state->mounts[mid];

        if (m->kind == MICROS_VFS_MOUNT_KIND_FREE) {
            continue;
        }
        if (m->mountpoint_vnode == vnode_slot + 1) {
            ++count;
        }
        if (m->root_vnode == vnode_slot + 1) {
            ++count;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_LOOP_CAPACITY; ++i) {
        if (state->loops[i].in_use != 0U && state->loops[i].backing_vnode == vnode_slot + 1) {
            ++count;
        }
    }
    for (size_t i = 0U; i < MICROS_VFS_CRYPT_CAPACITY; ++i) {
        if (state->crypts[i].in_use != 0U && state->crypts[i].backing_is_loop == 0U
            && state->crypts[i].backing_vnode == vnode_slot + 1) {
            ++count;
        }
    }
    return count;
}

bool vfs_find_process(
    const struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    size_t *process_slot
)
{
    size_t slot;

    if (!vfs_endpoint_is_canonical(endpoint)) {
        return false;
    }
    slot = vfs_endpoint_slot(endpoint);
    if (
        state->processes[slot].state == MICROS_VFS_PROCESS_ACTIVE
        && state->processes[slot].endpoint == endpoint
    ) {
        *process_slot = slot;
        return true;
    }
    return false;
}

bool vfs_find_free_open_files(
    const struct micros_vfs_state *state,
    size_t required,
    size_t *slots
)
{
    size_t count = 0;
    size_t index;

    for (
        index = 0;
        index < MICROS_VFS_OPEN_FILE_CAPACITY
            && count < required;
        ++index
    ) {
        if (
            state->open_files[index].state
                == MICROS_VFS_OPEN_FILE_FREE
        ) {
            slots[count] = index;
            ++count;
        }
    }
    return count == required;
}

enum micros_vfs_core_error vfs_putnode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node,
    uint32_t count
)
{
    struct micros_vfs_ramfs_request request;
    struct micros_vfs_ramfs_response response;

    vfs_zero_bytes(&request, sizeof(request));
    request.operation = MICROS_VFS_RAMFS_PUTNODE;
    request.node = node;
    request.count = count;
    vfs_zero_bytes(&response, sizeof(response));

    if (
        state == NULL
        || count == 0
        || vfs_backend_call(
            state,
            io,
            &request,
            &response
        ) != MICROS_VFS_BACKEND_OK
        || response.result != MICROS_RAMFS_RESULT_OK
        || response.node != 0
        || response.file_size != 0
        || response.position != 0
        || response.count != 0
        || response.mode != 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_release_vnode_reference(
    struct micros_vfs_state *state,
    size_t vnode_slot,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_vnode *vnode;

    if (
        vnode_slot >= MICROS_VFS_VNODE_CAPACITY
        || state->vnodes[vnode_slot].state
            != MICROS_VFS_VNODE_ACTIVE
        || state->vnodes[vnode_slot].local_reference_count == 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vnode = &state->vnodes[vnode_slot];
    --vnode->local_reference_count;
    if (vnode->local_reference_count != 0) {
        if (
            !state->mfs_root
            && vnode->backend_reference_count > MICROS_VFS_BACKEND_REFERENCE_THRESHOLD
        ) {
            if (
                vfs_putnode(state, io, vnode->node, vnode->backend_reference_count - 1)
                    != MICROS_VFS_CORE_OK
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            vnode->backend_reference_count = 1;
        }
        return MICROS_VFS_CORE_OK;
    }
    if (
        vnode_slot == 0
        || vnode->mount_root
        || vnode->backend_reference_count == 0
        || vfs_putnode(
            state,
            io,
            vnode->node,
            vnode->backend_reference_count
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_vnode_hash_remove(state, vnode_slot);
    vfs_zero_bytes(vnode, sizeof(*vnode));
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_release_open_file_reference(
    struct micros_vfs_state *state,
    size_t open_file_slot,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_open_file *open_file;
    struct micros_vfs_open_file closing;

    if (
        open_file_slot >= MICROS_VFS_OPEN_FILE_CAPACITY
        || state->open_files[open_file_slot].state
            != MICROS_VFS_OPEN_FILE_ACTIVE
        || state->open_files[open_file_slot].reference_count == 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    open_file = &state->open_files[open_file_slot];
    if (open_file->reference_count > 1) {
        --open_file->reference_count;
        return MICROS_VFS_CORE_OK;
    }
    closing = *open_file;
    vfs_zero_bytes(open_file, sizeof(*open_file));
    switch (closing.kind) {
    case MICROS_VFS_OBJECT_RAMFS:
        if (vfs_flock_release_ofd(state, (uint16_t)(open_file_slot + 1U), closing.vnode, io)
            != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        return vfs_release_vnode_reference(state, closing.vnode - 1, io);
    case MICROS_VFS_OBJECT_PIPE:
        return vfs_pipe_release_end(state, closing.pipe - 1, closing.access, io);
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
        return vfs_pty_release(state, &closing, io);
    case MICROS_VFS_OBJECT_SOCKET:
        return vfs_socket_release(state, (size_t)(closing.socket - 1U), io);
    case MICROS_VFS_OBJECT_CONSOLE:
    case MICROS_VFS_OBJECT_CHARDEV:
        return MICROS_VFS_CORE_OK;
    case MICROS_VFS_OBJECT_VIRTUAL:
        vfs_virtual_release(state, open_file, &closing);
        return MICROS_VFS_CORE_OK;
    case MICROS_VFS_OBJECT_NONE:
        break;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

bool vfs_find_free_descriptor(
    const struct micros_vfs_state *state,
    size_t process_slot,
    size_t min_descriptor,
    size_t *descriptor
)
{
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint64_t soft = state->process_rlimits[process_slot][MICROS_PM_RLIMIT_NOFILE].cur;
    size_t limit = soft <= MICROS_VFS_DESCRIPTOR_CAPACITY
        ? (size_t)soft
        : (size_t)MICROS_VFS_DESCRIPTOR_CAPACITY;
    size_t index;

    for (
        index = min_descriptor;
        index < limit;
        ++index
    ) {
        if (process->descriptors[index] == 0) {
            *descriptor = index;
            return true;
        }
    }
    return false;
}

enum micros_vfs_core_error vfs_close_descriptor(
    struct micros_vfs_state *state, size_t process_slot, uint32_t descriptor,
    const struct micros_vfs_io *io
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint16_t reference = process->descriptors[descriptor];
    const struct micros_vfs_open_file *file = &state->open_files[reference - 1];
    uint16_t vnode = file->kind == MICROS_VFS_OBJECT_RAMFS ? file->vnode : 0;

    process->descriptors[descriptor] = 0;
    process->descriptor_flags[descriptor] = 0;
    if (vnode != 0
        && vfs_flock_release_process_vnode(state, process_slot, vnode, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return vfs_release_open_file_reference(state, reference - 1, io);
}

bool vfs_find_free_vnode(
    const struct micros_vfs_state *state,
    size_t *vnode_slot
)
{
    size_t index;

    for (
        index = 1;
        index < MICROS_VFS_VNODE_CAPACITY;
        ++index
    ) {
        if (
            state->vnodes[index].state
                == MICROS_VFS_VNODE_FREE
        ) {
            *vnode_slot = index;
            return true;
        }
    }
    return false;
}

size_t vfs_free_vnode_count(
    const struct micros_vfs_state *state
)
{
    size_t count = 0;
    size_t index;

    for (
        index = 1;
        index < MICROS_VFS_VNODE_CAPACITY;
        ++index
    ) {
        if (
            state->vnodes[index].state
                == MICROS_VFS_VNODE_FREE
        ) {
            ++count;
        }
    }
    return count;
}

size_t vfs_vnode_hash_bucket(uint64_t node)
{
    uint64_t mixed = node ^ (node >> 16) ^ (node >> 32) ^ (node >> 48);

    return (size_t)(mixed & (uint64_t)(MICROS_VFS_VNODE_HASH_BUCKETS - 1U));
}

void vfs_vnode_hash_insert(struct micros_vfs_state *state, size_t vnode_slot)
{
    size_t bucket = vfs_vnode_hash_bucket(state->vnodes[vnode_slot].node);

    state->vnode_hash_next[vnode_slot] = state->vnode_hash_head[bucket];
    state->vnode_hash_head[bucket] = (uint16_t)(vnode_slot + 1U);
}

void vfs_vnode_hash_remove(struct micros_vfs_state *state, size_t vnode_slot)
{
    size_t bucket = vfs_vnode_hash_bucket(state->vnodes[vnode_slot].node);
    uint16_t target = (uint16_t)(vnode_slot + 1U);
    uint16_t *link = &state->vnode_hash_head[bucket];
    size_t steps = 0;

    while (*link != 0 && steps < MICROS_VFS_VNODE_CAPACITY) {
        if (*link == target) {
            *link = state->vnode_hash_next[vnode_slot];
            state->vnode_hash_next[vnode_slot] = 0;
            return;
        }
        link = &state->vnode_hash_next[*link - 1U];
        ++steps;
    }
    state->vnode_hash_next[vnode_slot] = 0;
}

bool vfs_find_vnode_by_node(
    const struct micros_vfs_state *state,
    uint64_t node,
    size_t *vnode_slot
)
{
    size_t bucket = vfs_vnode_hash_bucket(node);
    uint16_t ref = state->vnode_hash_head[bucket];
    size_t steps = 0;

    while (ref != 0 && steps < MICROS_VFS_VNODE_CAPACITY) {
        size_t index = (size_t)ref - 1U;

        if (index >= MICROS_VFS_VNODE_CAPACITY) {
            return false;
        }
        if (
            state->vnodes[index].state == MICROS_VFS_VNODE_ACTIVE
            && state->vnodes[index].node == node
        ) {
            *vnode_slot = index;
            return true;
        }
        ref = state->vnode_hash_next[index];
        ++steps;
    }
    return false;
}

enum micros_vfs_result vfs_resolve_descriptor(
    struct micros_vfs_state *state,
    size_t process_slot,
    uint32_t descriptor,
    size_t *open_file_slot,
    struct micros_vfs_open_file **open_file
)
{
    uint16_t reference;

    if (descriptor >= MICROS_VFS_DESCRIPTOR_CAPACITY) {
        return MICROS_VFS_RESULT_DESCRIPTOR;
    }
    reference = state->processes[process_slot]
        .descriptors[descriptor];
    if (reference == 0) {
        return MICROS_VFS_RESULT_DESCRIPTOR;
    }
    *open_file_slot = reference - 1;
    *open_file = &state->open_files[*open_file_slot];
    return MICROS_VFS_RESULT_OK;
}

/* ---- Direct-grant and bounce-page transfer primitives (consolidated from vfs_transfer.c) ---- */

enum micros_vfs_core_error vfs_create_backend_grant(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    micros_endpoint_t endpoint,
    uint8_t *local,
    size_t length,
    uint32_t permission,
    micros_grant_t *grant,
    enum micros_vfs_result *result
)
{
    enum micros_vfs_backend_grant_result grant_result;
    /* Short controls and NET delegation use client_page while console I/O retains backend_page. */
    enum micros_vfs_page_owner owner =
        local == state->client_page
            && (endpoint == state->tty_endpoint
                || (state->net_endpoint != 0U && endpoint == state->net_endpoint))
        ? state->client_page_owner : state->backend_page_owner;

    if (
        io == NULL
        || io->backend_grant_create == NULL
        || grant == NULL
        || result == NULL
        || owner != MICROS_VFS_PAGE_SYNCHRONOUS
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    grant_result = io->backend_grant_create(
        io->context,
        endpoint,
        local,
        length,
        permission,
        grant
    );
    if (grant_result == MICROS_VFS_BACKEND_GRANT_CAPACITY) {
        *result = MICROS_VFS_RESULT_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    if (grant_result == MICROS_VFS_BACKEND_GRANT_DEAD_ENDPOINT) {
        *result = MICROS_VFS_RESULT_CONN_RESET;
        return MICROS_VFS_CORE_OK;
    }
    if (
        grant_result != MICROS_VFS_BACKEND_GRANT_OK
        || *grant == MICROS_GRANT_NONE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_revoke_backend_grant(
    const struct micros_vfs_io *io,
    micros_grant_t grant
)
{
    if (
        io == NULL
        || io->backend_grant_revoke == NULL
        || grant == MICROS_GRANT_NONE
        || io->backend_grant_revoke(
            io->context,
            grant
        ) != MICROS_VFS_BACKEND_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_copy_application_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
)
{
    enum micros_vfs_client_result copy_result;
    size_t index;

    if (
        io == NULL
        || io->client_copy == NULL
        || state->client_page_owner != MICROS_VFS_PAGE_FREE
        || request->path_length < 2
        || request->path_length > MICROS_VFS_PATH_MAX
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->client_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    copy_result = io->client_copy(
        io->context,
        MICROS_VFS_CLIENT_FROM_APPLICATION,
        request->source,
        request->grant,
        request->grant_offset,
        state->client_page,
        request->path_length
    );
    if (copy_result == MICROS_VFS_CLIENT_REJECTED) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_GRANT;
        return MICROS_VFS_CORE_OK;
    }
    if (copy_result != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (state->client_page[request->path_length - 1] != 0) {
        state->client_page_owner = MICROS_VFS_PAGE_FREE;
        *result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    for (index = 0; index + 1 < request->path_length; ++index) {
        if (state->client_page[index] == 0) {
            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            *result = MICROS_VFS_RESULT_MALFORMED;
            return MICROS_VFS_CORE_OK;
        }
    }
    if (request->type != MICROS_VFS_MESSAGE_OPEN && request->type != MICROS_VFS_MESSAGE_STAT
        && request->type != MICROS_VFS_MESSAGE_ACCESS && request->type != MICROS_VFS_MESSAGE_READLINK
        && request->type != MICROS_VFS_MESSAGE_STATVFS
        && request->type != MICROS_VFS_MESSAGE_UNVEIL) {
        size_t pslot = MICROS_VFS_PROCESS_CAPACITY;
        (void)vfs_find_process(state, request->source, &pslot);
        bool is_console_pty =
            vfs_console_path_selected_for(state, pslot, state->client_page, request->path_length)
            || vfs_pty_path_selected_for(state, pslot, state->client_page, request->path_length)
            || vfs_ctty_path_selected_for(state, pslot, state->client_page, request->path_length);
        bool is_virt = false;

        if (!is_console_pty) {
            is_virt = vfs_virtual_path_is_selected(
                state, pslot, request, state->client_page, request->path_length
            );
        }
        if (is_console_pty || is_virt) {
            if (
                pslot < MICROS_VFS_PROCESS_CAPACITY
                && !vfs_sandbox_check_virtual_path(
                    state, pslot, request, state->client_page, request->path_length,
                    state->active_unveil_req, io, result
                )
            ) {
                state->client_page_owner = MICROS_VFS_PAGE_FREE;
                return MICROS_VFS_CORE_OK;
            }
            bool virt_dir = is_virt && vfs_virtual_path_is_dir(
                state, pslot, request, state->client_page, request->path_length
            );

            state->client_page_owner = MICROS_VFS_PAGE_FREE;
            if (request->type == MICROS_VFS_MESSAGE_RMDIR) {
                *result = virt_dir ? MICROS_VFS_RESULT_BUSY : MICROS_VFS_RESULT_NOT_DIRECTORY;
            } else if (
                request->type == MICROS_VFS_MESSAGE_SWAPON
                || request->type == MICROS_VFS_MESSAGE_SWAPOFF
            ) {
                *result = MICROS_VFS_RESULT_MALFORMED;
            } else if (
                request->type == MICROS_VFS_MESSAGE_CHDIR
                || request->type == MICROS_VFS_MESSAGE_CHROOT
                || request->type == MICROS_VFS_MESSAGE_UMOUNT
            ) {
                *result = request->type == MICROS_VFS_MESSAGE_UMOUNT
                    ? MICROS_VFS_RESULT_BUSY
                    : (virt_dir ? MICROS_VFS_RESULT_ACCESS : MICROS_VFS_RESULT_NOT_DIRECTORY);
            } else {
                *result = MICROS_VFS_RESULT_ACCESS;
            }
            return MICROS_VFS_CORE_OK;
        }
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_validate_application_range(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    uint32_t permission,
    enum micros_vfs_result *result
)
{
    enum micros_vfs_client_result validate_result;

    if (io == NULL || io->client_validate == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    validate_result = io->client_validate(
        io->context,
        request->source,
        request->grant,
        request->grant_offset,
        request->count,
        permission
    );
    if (validate_result == MICROS_VFS_CLIENT_REJECTED) {
        *result = MICROS_VFS_RESULT_GRANT;
        return MICROS_VFS_CORE_OK;
    }
    if (validate_result != MICROS_VFS_CLIENT_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = MICROS_VFS_RESULT_OK;
    return MICROS_VFS_CORE_OK;
}
