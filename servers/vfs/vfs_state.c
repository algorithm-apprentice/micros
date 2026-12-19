#include "servers/vfs/vfs_internal.h"

#include "lib/runtime/memory.h"
#include "lib/spawn/spawn_request.h"

#define MICROS_VFS_INITIALIZATION_MAGIC \
    UINT64_C(0x4d4943524f535646)

void vfs_zero_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

void vfs_copy_bytes(
    void *destination,
    const void *source,
    size_t size
)
{
    if (destination != source) {
        (void)micros_runtime_memcpy(destination, source, size);
    }
}

bool vfs_bytes_are_zero(const void *storage, size_t size)
{
    const uint8_t *bytes = storage;
    size_t offset = 0;

    while (offset < size && (((uintptr_t)(bytes + offset) & (sizeof(uint64_t) - 1U)) != 0)) {
        if (bytes[offset] != 0) {
            return false;
        }
        ++offset;
    }
    while (size - offset >= sizeof(uint64_t)) {
        uint64_t word = 0;

        micros_runtime_memcpy(&word, bytes + offset, sizeof(word));
        if (word != 0) {
            return false;
        }
        offset += sizeof(uint64_t);
    }
    while (offset < size) {
        if (bytes[offset] != 0) {
            return false;
        }
        ++offset;
    }
    return true;
}

size_t vfs_endpoint_slot(micros_endpoint_t endpoint)
{
    uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;

    return (size_t)(endpoint & slot_mask);
}

bool vfs_endpoint_is_canonical(micros_endpoint_t endpoint)
{
    uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
    uint32_t slot = endpoint & slot_mask;
    uint32_t generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;

    return (
        endpoint != MICROS_ENDPOINT_NONE
        && endpoint != MICROS_ENDPOINT_ANY
        && slot < MICROS_PROCESS_CAPACITY
        && generation != 0
        && generation <= MICROS_ENDPOINT_GENERATION_MAX
    );
}

bool vfs_state_header_is_valid(const struct micros_vfs_state *state)
{
    if (
        state == NULL
        || state->initialization_magic
            != MICROS_VFS_INITIALIZATION_MAGIC
        || (
            state->phase != MICROS_VFS_PHASE_READY_UNMOUNTED
            && state->phase != MICROS_VFS_PHASE_MOUNTED
        )
        || !vfs_endpoint_is_canonical(state->self_endpoint)
        || !vfs_endpoint_is_canonical(state->vm_endpoint)
        || !vfs_endpoint_is_canonical(state->pm_endpoint)
        || !vfs_endpoint_is_canonical(state->ramfs_endpoint)
        || !vfs_endpoint_is_canonical(state->tty_endpoint)
        || state->self_endpoint == state->vm_endpoint
        || state->self_endpoint == state->pm_endpoint
        || state->self_endpoint == state->ramfs_endpoint
        || state->self_endpoint == state->tty_endpoint
        || state->vm_endpoint == state->pm_endpoint
        || state->vm_endpoint == state->ramfs_endpoint
        || state->vm_endpoint == state->tty_endpoint
        || state->pm_endpoint == state->ramfs_endpoint
        || state->pm_endpoint == state->tty_endpoint
        || state->ramfs_endpoint == state->tty_endpoint
        || state->dynamic_mount_count >= MICROS_VFS_MOUNT_CAPACITY
        || (state->dynamic_mount_count == 0U && state->indirect_mount_mask != 0U)
        || state->reserved != 0
        || (state->shutdown_flags & ~MICROS_VFS_SHUTDOWN_DEFINED_MASK) != 0
        || state->client_page_owner != MICROS_VFS_PAGE_FREE
        || state->spawn.phase > MICROS_VFS_SPAWN_HIDDEN_COMMITTED
    ) {
        return false;
    }
    if (state->phase == MICROS_VFS_PHASE_MOUNTED) {
        if (
            state->vnodes[0].state != MICROS_VFS_VNODE_ACTIVE
            || !state->vnodes[0].mount_root
            || !vfs_mode_is_directory(state->vnodes[0].mode)
            || state->vnodes[0].local_reference_count == 0
            || state->vnodes[0].backend_reference_count == 0
            || (state->mfs_root && state->vnodes[0].backend_reference_count != 1)
        ) {
            return false;
        }
        switch (state->pending.state) {
        case MICROS_VFS_PENDING_NONE:
        case MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT:
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
        case MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE:
#endif
            if (state->backend_page_owner != MICROS_VFS_PAGE_FREE) {
                return false;
            }
            break;
        case MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION:
            if (state->backend_page_owner != MICROS_VFS_PAGE_TTY_READ) {
                return false;
            }
            break;
        case MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION:
            if (state->backend_page_owner != MICROS_VFS_PAGE_TTY_WRITE) {
                return false;
            }
            break;
        default:
            return false;
        }
        if (state->spawn.phase == MICROS_VFS_SPAWN_IDLE) {
            if (
                state->spawn.descriptor_action_count != 0
                || state->spawn.request_size != 0
                || state->spawn.executable_size != 0
                || state->spawn.executable_vnode != 0
                || state->spawn.reserved1 != 0
            ) {
                return false;
            }
        } else if (
            state->spawn.descriptor_action_count
                > MICROS_SPAWN_DESCRIPTOR_ACTION_CAPACITY
            || (state->spawn.trusted_init
                && state->spawn.descriptor_action_count != 0)
            || state->spawn.request_size < MICROS_SPAWN_REQUEST_SIZE_MIN
            || state->spawn.request_size > MICROS_SPAWN_REQUEST_SIZE_MAX
            || state->spawn.executable_size == 0
            || state->spawn.executable_size > MICROS_APPLICATION_EXECUTABLE_SIZE_MAX
            || !vfs_reference_is_valid(
                state->spawn.executable_vnode,
                MICROS_VFS_VNODE_CAPACITY
            )
            || state->spawn.reserved1 != 0
        ) {
            return false;
        }
    } else if (
        state->vnodes[0].state != MICROS_VFS_VNODE_FREE
        || state->backend_page_owner != MICROS_VFS_PAGE_FREE
        || state->pending.state != MICROS_VFS_PENDING_NONE
        || state->spawn.phase != MICROS_VFS_SPAWN_IDLE
    ) {
        return false;
    }
    return true;
}

bool vfs_ramfs_handle_is_canonical(uint64_t node)
{
    uint16_t slot = (uint16_t)node;
    uint16_t reserved = (uint16_t)(node >> 16);
    uint32_t generation = (uint32_t)(node >> 32);

    return (
        node != 0
        && slot < MICROS_RAMFS_NODE_CAPACITY
        && reserved == 0
        && generation != 0
    );
}

bool vfs_filesystem_node_is_valid(const struct micros_vfs_state *state, uint64_t node)
{
    if (vfs_node_is_tmpfs(node)) {
        return vfs_tmpfs_node_is_valid(state, node);
    }
    if (state->mfs_root) {
        return (uint32_t)node < MICROS_MFS_INODE_CAPACITY - 1 && (node >> 32) != 0;
    }
    return vfs_ramfs_handle_is_canonical(node);
}

uint64_t vfs_file_size_limit(const struct micros_vfs_state *state)
{
    return state->mfs_root ? MICROS_MFS_FILE_SIZE_MAX : MICROS_RAMFS_FILE_SIZE_MAX;
}

uint64_t vfs_node_file_size_limit(const struct micros_vfs_state *state, uint64_t node)
{
    if (vfs_node_is_tmpfs(node)) {
        uint8_t mid = vfs_tmpfs_node_mount_id(node);

        if (mid > 0U && mid < MICROS_VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_MFS_BLK
                || state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_VFAT
                || state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_EXT2) {
                return MICROS_MFS_FILE_SIZE_MAX;
            }
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_9P) {
                return UINT64_C(0x40000000);
            }
        }
        return (uint64_t)MICROS_VFS_TMPFS_DIRECT_BLOCKS * MICROS_VFS_TRANSFER_MAX;
    }
    return vfs_file_size_limit(state);
}

uint64_t vfs_directory_end(const struct micros_vfs_state *state)
{
    return state->mfs_root ? MICROS_MFS_DIRECTORY_SLOTS_MAX : MICROS_RAMFS_DIRECTORY_CURSOR_END;
}

uint64_t vfs_node_directory_end(const struct micros_vfs_state *state, uint64_t node)
{
    if (vfs_node_is_tmpfs(node)) {
        uint8_t mid = vfs_tmpfs_node_mount_id(node);

        if (mid > 0U && mid < MICROS_VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_MFS_BLK) {
                return MICROS_MFS_DIRECTORY_SLOTS_MAX;
            }
            if (state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_9P
                || state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_VFAT
                || state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_EXT2) {
                return UINT64_C(0xffffffff);
            }
        }
        return UINT64_C(2) + (uint64_t)MICROS_VFS_TMPFS_DIRENT_CAPACITY;
    }
    return vfs_directory_end(state);
}

bool vfs_mode_is_canonical(uint32_t mode)
{
    uint32_t type = mode & MICROS_RAMFS_MODE_TYPE_MASK;

    return (
        (
            type == MICROS_RAMFS_MODE_DIRECTORY
            || type == MICROS_RAMFS_MODE_REGULAR
            || type == MICROS_RAMFS_MODE_FIFO
            || type == MICROS_RAMFS_MODE_SOCKET
        )
        && (
            mode
            & ~(
                MICROS_RAMFS_MODE_TYPE_MASK
                | MICROS_RAMFS_MODE_PERMISSIONS
            )
        ) == 0
    );
}

bool vfs_mode_is_directory(uint32_t mode)
{
    return (
        mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_RAMFS_MODE_DIRECTORY;
}

bool vfs_mode_is_fifo(uint32_t mode)
{
    return (
        mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_RAMFS_MODE_FIFO;
}

bool vfs_mode_is_symlink(uint32_t mode)
{
    return (
        mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_VFS_MODE_SYMLINK;
}

bool vfs_mode_is_socket(uint32_t mode)
{
    return (
        mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_VFS_MODE_SOCK;
}

bool vfs_reference_is_valid(
    uint16_t reference,
    size_t capacity
)
{
    return reference != 0 && (size_t)(reference - 1) < capacity;
}

uint64_t vfs_tty_request_id_successor(uint64_t request_id)
{
    return request_id == UINT64_MAX ? 0 : request_id + 1;
}

bool vfs_ramfs_response_fields_are_zero(
    const struct micros_vfs_ramfs_response *response
)
{
    return (
        response->node == 0
        && response->file_size == 0
        && response->position == 0
        && response->count == 0
        && response->mode == 0
    );
}

void vfs_prepare_result(
    const struct micros_vfs_request *request,
    enum micros_vfs_result result,
    struct micros_vfs_result_action *action
)
{
    vfs_zero_bytes(action, sizeof(*action));
    action->active = true;
    action->reply_token = request->reply_token;
    action->request_type = request->type;
    action->result = result;
}

void vfs_prepare_control_result(
    const struct micros_vfs_control_request *request,
    enum micros_vfs_control_result result,
    struct micros_vfs_control_result_action *action
)
{
    vfs_zero_bytes(action, sizeof(*action));
    action->active = true;
    action->reply_token = request->reply_token;
    action->command = request->command;
    action->result = result;
}

static bool free_process_is_canonical(
    const struct micros_vfs_process_record *process
)
{
    return vfs_bytes_are_zero(process, sizeof(*process));
}

static bool free_open_file_is_canonical(
    const struct micros_vfs_open_file *open_file
)
{
    return vfs_bytes_are_zero(open_file, sizeof(*open_file));
}

static bool free_vnode_is_canonical(
    const struct micros_vfs_vnode *vnode
)
{
    return vfs_bytes_are_zero(vnode, sizeof(*vnode));
}

static bool pending_debt_is_canonical(
    const struct micros_vfs_pending_operation *pending
)
{
    struct micros_vfs_pending_operation expected = {
        .state = pending->state,
    };

    return vfs_bytes_are_zero(
        (const uint8_t *)pending + sizeof(pending->state),
        sizeof(*pending) - sizeof(pending->state)
    ) && expected.state == pending->state;
}

static enum micros_vfs_core_error validate_processes(
    const struct micros_vfs_state *state
)
{
    size_t process_slot;

    for (
        process_slot = 0;
        process_slot < MICROS_VFS_PROCESS_CAPACITY;
        ++process_slot
    ) {
        const struct micros_vfs_process_record *process =
            &state->processes[process_slot];

        if (process->state == MICROS_VFS_PROCESS_FREE) {
            if (!free_process_is_canonical(process)
                || !vfs_bytes_are_zero(
                    state->process_rlimits[process_slot],
                    sizeof(state->process_rlimits[process_slot])
                )
                || !vfs_bytes_are_zero(
                    &state->sandbox[process_slot],
                    sizeof(state->sandbox[process_slot])
                )
                || !vfs_bytes_are_zero(&state->waiters[process_slot], sizeof(state->waiters[process_slot]))) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        if (
            process->state != MICROS_VFS_PROCESS_ACTIVE
            || !vfs_endpoint_is_canonical(process->endpoint)
            || vfs_endpoint_slot(process->endpoint) != process_slot
            || process->endpoint == state->self_endpoint
            || process->endpoint == state->vm_endpoint
            || process->endpoint == state->pm_endpoint
            || process->endpoint == state->ramfs_endpoint
            || process->endpoint == state->tty_endpoint
            || !vfs_reference_is_valid(
                process->root_vnode,
                MICROS_VFS_VNODE_CAPACITY
            )
            || !vfs_reference_is_valid(
                process->working_directory_vnode,
                MICROS_VFS_VNODE_CAPACITY
            )
            || (process->bg_ttin_pending != (process->bg_ttin_reply_token != 0))
            || process->waiter_kind > MICROS_VFS_WAITER_SOCKET
            || (process->bg_ttin_pending != (process->waiter_kind == MICROS_VFS_WAITER_BG_JOB))
            || process->ngroups > MICROS_CRED_GROUPS_MAX
            || (process->umask & ~UINT32_C(0777)) != 0
            || process->cred_reserved != 0
            || state->process_rlimits[process_slot][MICROS_PM_RLIMIT_NOFILE].cur
                > MICROS_VFS_DESCRIPTOR_CAPACITY
            || state->process_rlimits[process_slot][MICROS_PM_RLIMIT_NOFILE].max
                > MICROS_VFS_DESCRIPTOR_CAPACITY
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        for (size_t r = 0; r < MICROS_PM_RLIMIT_COUNT; ++r) {
            if (state->process_rlimits[process_slot][r].cur
                > state->process_rlimits[process_slot][r].max) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (process->waiter_kind == MICROS_VFS_WAITER_NONE) {
            if (!vfs_bytes_are_zero(&state->waiters[process_slot], sizeof(state->waiters[process_slot]))) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else if (process->waiter_kind == MICROS_VFS_WAITER_BG_JOB) {
            const struct micros_vfs_bg_job *job = &state->waiters[process_slot].bg_job;

            if (!vfs_bytes_are_zero(job->reserved, sizeof(job->reserved))
                || !vfs_bytes_are_zero(
                    (const uint8_t *)&state->waiters[process_slot] + sizeof(*job),
                    sizeof(state->waiters[process_slot]) - sizeof(*job)
                )
                || job->pty > MICROS_VFS_PTY_CAPACITY
                || job->descriptor >= MICROS_VFS_DESCRIPTOR_CAPACITY
                || state->pending.endpoint == process->endpoint
                || (job->is_ttou
                    ? ((job->type != MICROS_VFS_MESSAGE_WRITE || job->count == 0
                        || job->count > MICROS_VFS_TRANSFER_MAX
                        || job->grant == 0 || job->grant == MICROS_GRANT_NONE
                        || job->count > UINT64_MAX - job->grant_offset)
                       && job->type != MICROS_VFS_MESSAGE_TTY_IOCTL)
                    : (job->type != 0 && job->type != MICROS_VFS_MESSAGE_READ))) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (job->type != 0) {
                uint16_t file_ref = process->descriptors[job->descriptor];

                if (!vfs_reference_is_valid(file_ref, MICROS_VFS_OPEN_FILE_CAPACITY)) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                const struct micros_vfs_open_file *file = &state->open_files[file_ref - 1];

                if (file->state != MICROS_VFS_OPEN_FILE_ACTIVE
                    || (job->pty == 0
                        ? file->kind != MICROS_VFS_OBJECT_CONSOLE
                        : (file->kind != MICROS_VFS_OBJECT_PTY_SLAVE || file->pty != job->pty))
                    || (job->type == MICROS_VFS_MESSAGE_WRITE
                        && (file->access & MICROS_VFS_ACCESS_WRITE) == 0)
                    || (job->type == MICROS_VFS_MESSAGE_READ
                        && (file->access & MICROS_VFS_ACCESS_READ) == 0)) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
            }
        }
        for (size_t g = process->ngroups; g < MICROS_CRED_GROUPS_MAX; ++g) {
            if (process->groups[g] != 0) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (
            state->vnodes[process->root_vnode - 1].state
                != MICROS_VFS_VNODE_ACTIVE
            || !vfs_mode_is_directory(
                state->vnodes[process->root_vnode - 1].mode
            )
            || state->vnodes[
                process->working_directory_vnode - 1
            ].state != MICROS_VFS_VNODE_ACTIVE
            || !vfs_mode_is_directory(
                state->vnodes[
                    process->working_directory_vnode - 1
                ].mode
            )
            || process->root_mount_id >= MICROS_VFS_MOUNT_CAPACITY
            || state->mounts[process->root_mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE
            || process->cwd_mount_id >= MICROS_VFS_MOUNT_CAPACITY
            || state->mounts[process->cwd_mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_open_file_shape(
    const struct micros_vfs_state *state,
    size_t open_file_slot
)
{
    const struct micros_vfs_open_file *open_file =
        &state->open_files[open_file_slot];
    const struct micros_vfs_vnode *vnode;

    if (open_file->state == MICROS_VFS_OPEN_FILE_FREE) {
        return free_open_file_is_canonical(open_file)
            ? MICROS_VFS_CORE_OK
            : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        open_file->state != MICROS_VFS_OPEN_FILE_ACTIVE
        || (open_file->kind != MICROS_VFS_OBJECT_VIRTUAL
            && open_file->kind != MICROS_VFS_OBJECT_PIPE
            && open_file->virt_subkind != 0)
        || (open_file->kind == MICROS_VFS_OBJECT_VIRTUAL
            && (open_file->virt_flags & (uint8_t)~MICROS_VFS_VIRT_FLAG_EOF) != 0)
        || (open_file->kind == MICROS_VFS_OBJECT_RAMFS
            && ((open_file->virt_flags & (uint8_t)~MICROS_VFS_OPEN_FLAG_UNVEIL_EXEC) != 0
                || ((open_file->virt_flags & MICROS_VFS_OPEN_FLAG_UNVEIL_EXEC) != 0
                    && (open_file->access & MICROS_VFS_ACCESS_EXEC) == 0)))
        || (open_file->kind != MICROS_VFS_OBJECT_VIRTUAL
            && open_file->kind != MICROS_VFS_OBJECT_RAMFS
            && open_file->virt_flags != 0)
        || open_file->access == 0
        || (
            open_file->access
                & ~MICROS_VFS_ACCESS_DEFINED_MASK
        ) != 0
        || (
            open_file->open_flags
                & ~(MICROS_VFS_OPEN_DEFINED_MASK
                    & ~(MICROS_VFS_OPEN_CLOEXEC | MICROS_VFS_OPEN_CLOFORK))
        ) != 0
        || open_file->access
            != (
                open_file->open_flags
                & MICROS_VFS_ACCESS_DEFINED_MASK
            )
        || (
            (
                open_file->open_flags
                & MICROS_VFS_OPEN_EXCLUSIVE
            ) != 0
            && (
                open_file->open_flags
                & MICROS_VFS_OPEN_CREATE
            ) == 0
        )
        || (
            (open_file->access & MICROS_VFS_ACCESS_EXEC) != 0
            && (
                open_file->access != MICROS_VFS_ACCESS_EXEC
                || open_file->kind != MICROS_VFS_OBJECT_RAMFS
                || (open_file->open_flags
                    & (MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_TRUNC)) != 0
            )
        )
        || (
            open_file->open_flags
                & (
                    MICROS_VFS_OPEN_CREATE
                    | MICROS_VFS_OPEN_DIRECTORY
                )
        ) == (
            MICROS_VFS_OPEN_CREATE
            | MICROS_VFS_OPEN_DIRECTORY
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    switch ((enum micros_vfs_object_kind)open_file->kind) {
    case MICROS_VFS_OBJECT_PTY_MASTER:
    case MICROS_VFS_OBJECT_PTY_SLAVE:
        return vfs_pty_file_is_valid(state, open_file) ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
    case MICROS_VFS_OBJECT_CONSOLE:
        return open_file->vnode == 0 && open_file->pipe == 0
            && (open_file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK) == open_file->access
            && open_file->position == 0
            ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
    case MICROS_VFS_OBJECT_PIPE: {
        if (open_file->vnode != 0
            || (open_file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK) != open_file->access
            || open_file->position != 0
            || !vfs_reference_is_valid(open_file->pipe, MICROS_VFS_PIPE_CAPACITY)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        const struct micros_vfs_pipe *pipe = &state->pipes[open_file->pipe - 1];

        if (pipe->vnode == 0) {
            if (open_file->pipe_mount_id != 0U
                || open_file->access == (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else if (open_file->pipe_mount_id >= MICROS_VFS_MOUNT_CAPACITY
                   || state->mounts[open_file->pipe_mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if ((open_file->access & MICROS_VFS_ACCESS_READ) != 0 && pipe->reader_count == 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if ((open_file->access & MICROS_VFS_ACCESS_WRITE) != 0 && pipe->writer_count == 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        return MICROS_VFS_CORE_OK;
    }
    case MICROS_VFS_OBJECT_SOCKET:
        if (open_file->vnode != 0
            || open_file->access != (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE)
            || (open_file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK) != open_file->access
            || open_file->position != 0
            || !vfs_reference_is_valid(open_file->socket, MICROS_VFS_SOCKET_CAPACITY)
            || state->sockets[open_file->socket - 1].state == MICROS_VFS_SOCK_FREE
            || state->sockets[open_file->socket - 1].open_refs == 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        return MICROS_VFS_CORE_OK;
    case MICROS_VFS_OBJECT_CHARDEV:
    case MICROS_VFS_OBJECT_VIRTUAL:
        return vfs_virtual_file_is_valid(open_file)
            ? MICROS_VFS_CORE_OK : MICROS_VFS_CORE_ERROR_INVARIANT;
    case MICROS_VFS_OBJECT_NONE:
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    case MICROS_VFS_OBJECT_RAMFS:
        break;
    }
    if (
        open_file->kind != MICROS_VFS_OBJECT_RAMFS
        || open_file->mount_id >= MICROS_VFS_MOUNT_CAPACITY
        || state->mounts[open_file->mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE
        || !vfs_reference_is_valid(
            open_file->vnode,
            MICROS_VFS_VNODE_CAPACITY
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vnode = &state->vnodes[open_file->vnode - 1];
    if (
        vnode->state != MICROS_VFS_VNODE_ACTIVE
        || vfs_mode_is_fifo(vnode->mode)
        || vfs_mode_is_socket(vnode->mode)
        || (
            vfs_mode_is_directory(vnode->mode)
            && (
                (open_file->access & MICROS_VFS_ACCESS_WRITE)
                    != 0
                || (
                    open_file->open_flags
                    & MICROS_VFS_OPEN_CREATE
                ) != 0
            )
        )
        || (
            !vfs_mode_is_directory(vnode->mode)
            && (
                open_file->open_flags
                & MICROS_VFS_OPEN_DIRECTORY
            ) != 0
        )
        || (
            vfs_mode_is_directory(vnode->mode)
            && open_file->position
                 > vfs_node_directory_end(state, vnode->node)
        )
        || (
            !vfs_mode_is_directory(vnode->mode)
            && open_file->position
                 > INT64_MAX
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_descriptor_references(
    const struct micros_vfs_state *state
)
{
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
            uint16_t reference =
                process->descriptors[descriptor];
            uint8_t flags = process->descriptor_flags[descriptor];

            if (
                (flags & ~MICROS_VFS_FD_DEFINED_MASK) != 0
                || (reference == 0 && flags != 0)
                || (reference != 0 && (
                    !vfs_reference_is_valid(
                        reference,
                        MICROS_VFS_OPEN_FILE_CAPACITY
                    )
                    || state->open_files[reference - 1].state
                        != MICROS_VFS_OPEN_FILE_ACTIVE
                ))
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        for (size_t pin = 0; pin < MICROS_VFS_MAP_PIN_CAPACITY; ++pin) {
            uint16_t raw = process->map_pins[pin];
            uint16_t vref = (uint16_t)(raw & MICROS_VFS_MAP_PIN_VNODE_MASK);

            if (raw == 0) {
                continue;
            }
            if (
                !vfs_reference_is_valid(vref, MICROS_VFS_VNODE_CAPACITY)
                || state->vnodes[vref - 1].state != MICROS_VFS_VNODE_ACTIVE
                || vfs_mode_is_directory(state->vnodes[vref - 1].mode)
                || vfs_mode_is_fifo(state->vnodes[vref - 1].mode)
                || vfs_mode_is_symlink(state->vnodes[vref - 1].mode)
                || vfs_mode_is_socket(state->vnodes[vref - 1].mode)
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_reference_counts(
    const struct micros_vfs_state *state
)
{
    size_t slot;

    for (
        slot = 0;
        slot < MICROS_VFS_OPEN_FILE_CAPACITY;
        ++slot
    ) {
        const struct micros_vfs_open_file *open_file =
            &state->open_files[slot];

        if (
            open_file->state == MICROS_VFS_OPEN_FILE_ACTIVE
            && (
                open_file->reference_count == 0
                || vfs_descriptor_user_count(state, slot)
                    != open_file->reference_count
            )
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    for (
        slot = 0;
        slot < MICROS_VFS_VNODE_CAPACITY;
        ++slot
    ) {
        const struct micros_vfs_vnode *vnode =
            &state->vnodes[slot];

        if (
            vnode->state == MICROS_VFS_VNODE_ACTIVE
            && (
                vnode->local_reference_count == 0
                || vnode->local_reference_count
                    != vfs_vnode_user_count(state, slot)
            )
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_open_files(
    const struct micros_vfs_state *state
)
{
    size_t open_file_slot;

    for (
        open_file_slot = 0;
        open_file_slot < MICROS_VFS_OPEN_FILE_CAPACITY;
        ++open_file_slot
    ) {
        if (
            validate_open_file_shape(state, open_file_slot)
                != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (
        validate_descriptor_references(state)
            != MICROS_VFS_CORE_OK
        || validate_reference_counts(state)
            != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_vnodes(
    const struct micros_vfs_state *state
)
{
    uint8_t seen_hash[MICROS_VFS_VNODE_CAPACITY / 8];
    size_t bucket;
    size_t vnode_slot;

    vfs_zero_bytes(seen_hash, sizeof(seen_hash));
    for (bucket = 0; bucket < MICROS_VFS_VNODE_HASH_BUCKETS; ++bucket) {
        uint16_t ref = state->vnode_hash_head[bucket];

        while (ref != 0) {
            size_t slot = (size_t)ref - 1U;
            uint16_t prev;

            if (
                slot >= MICROS_VFS_VNODE_CAPACITY
                || (seen_hash[slot / 8U] & (UINT8_C(1) << (slot % 8U))) != 0
                || state->vnodes[slot].state != MICROS_VFS_VNODE_ACTIVE
                || vfs_vnode_hash_bucket(state->vnodes[slot].node) != bucket
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            seen_hash[slot / 8U] |= (uint8_t)(UINT8_C(1) << (slot % 8U));
            for (
                prev = state->vnode_hash_head[bucket];
                prev != ref;
                prev = state->vnode_hash_next[prev - 1U]
            ) {
                if (state->vnodes[prev - 1U].node == state->vnodes[slot].node) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
            }
            ref = state->vnode_hash_next[slot];
        }
    }
    for (
        vnode_slot = 0;
        vnode_slot < MICROS_VFS_VNODE_CAPACITY;
        ++vnode_slot
    ) {
        const struct micros_vfs_vnode *vnode =
            &state->vnodes[vnode_slot];
        bool in_hash =
            (seen_hash[vnode_slot / 8U] & (UINT8_C(1) << (vnode_slot % 8U))) != 0;

        if (vnode->state == MICROS_VFS_VNODE_FREE) {
            if (
                !free_vnode_is_canonical(vnode)
                || in_hash
                || state->vnode_hash_next[vnode_slot] != 0
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        if (
            vnode->state != MICROS_VFS_VNODE_ACTIVE
            || !in_hash
            || vnode->mount_root != (vnode_slot == 0)
            || !vfs_filesystem_node_is_valid(state, vnode->node)
            || (
                vnode_slot == 0
                && (state->mfs_root ? (uint32_t)vnode->node != 0
                                    : vnode->node != MICROS_VFS_RAMFS_ROOT_NODE)
            )
            || !vfs_mode_is_canonical(vnode->mode)
            || vnode->backend_reference_count == 0
            || (state->mfs_root && vnode->backend_reference_count != 1)
            || (
                (vfs_mode_is_directory(vnode->mode) || vfs_mode_is_fifo(vnode->mode)
                    || vfs_mode_is_socket(vnode->mode))
                && vnode->size != 0
            )
            || vnode->size > vfs_node_file_size_limit(state, vnode->node)
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (
        state->vnodes[0].state != MICROS_VFS_VNODE_ACTIVE
        || !state->vnodes[0].mount_root
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static bool pending_has_process_owner(uint32_t pending_state)
{
    return (
        pending_state == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION
        || pending_state
            == MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
    );
}

static enum micros_vfs_core_error validate_pending_shape(
    const struct micros_vfs_pending_operation *pending
)
{
    if (pending->state == MICROS_VFS_PENDING_NONE) {
        return vfs_bytes_are_zero(pending, sizeof(*pending))
            ? MICROS_VFS_CORE_OK
            : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        pending->state
            == MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
    ) {
        return MICROS_VFS_CORE_OK;
    }
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    if (
        pending->state
            == MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE
    ) {
        return (
            pending->reply_token != 0
            && pending->request_id != 0
            && pending->application_grant == MICROS_GRANT_NONE
            && pending->tty_grant == MICROS_GRANT_NONE
            && pending->process_slot == 0
            && pending->descriptor == 0
            && pending->open_file == 0
            && pending->reserved == 0
            && pending->endpoint == 0
            && pending->application_offset == 0
            && pending->count == 0
        )
            ? MICROS_VFS_CORE_OK
            : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
#endif
    if (
        !pending_has_process_owner(pending->state)
        || pending->process_slot >= MICROS_VFS_PROCESS_CAPACITY
        || pending->descriptor >= MICROS_VFS_DESCRIPTOR_CAPACITY
        || pending->open_file >= MICROS_VFS_OPEN_FILE_CAPACITY
        || pending->reserved != 0
        || !vfs_endpoint_is_canonical(pending->endpoint)
        || pending->reply_token == 0
        || pending->count == 0
        || pending->count > MICROS_VFS_TRANSFER_MAX
        || pending->request_id == 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_pending_owner(
    const struct micros_vfs_state *state
)
{
    const struct micros_vfs_pending_operation *pending =
        &state->pending;
    const struct micros_vfs_process_record *process;
    const struct micros_vfs_open_file *open_file;

    if (!pending_has_process_owner(pending->state)) {
        return MICROS_VFS_CORE_OK;
    }
    process = &state->processes[pending->process_slot];
    open_file = &state->open_files[pending->open_file];
    if (
        process->state != MICROS_VFS_PROCESS_ACTIVE
        || process->endpoint != pending->endpoint
        || process->descriptors[pending->descriptor]
            != pending->open_file + 1
        || open_file->state != MICROS_VFS_OPEN_FILE_ACTIVE
        || open_file->kind != MICROS_VFS_OBJECT_CONSOLE
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_pending_resources(
    const struct micros_vfs_state *state
)
{
    const struct micros_vfs_pending_operation *pending =
        &state->pending;
    const struct micros_vfs_open_file *open_file;

    if (state->client_page_owner != MICROS_VFS_PAGE_FREE) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (pending->state == MICROS_VFS_PENDING_NONE) {
        return state->backend_page_owner == MICROS_VFS_PAGE_FREE
            ? MICROS_VFS_CORE_OK
            : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        pending->state
            == MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
    ) {
        return (
            pending_debt_is_canonical(pending)
            && state->backend_page_owner == MICROS_VFS_PAGE_FREE
        )
            ? MICROS_VFS_CORE_OK
            : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    if (
        pending->state
            == MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE
    ) {
        return (
            state->next_tty_request_id == pending->request_id
            && state->backend_page_owner == MICROS_VFS_PAGE_FREE
        )
            ? MICROS_VFS_CORE_OK
            : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
#endif
    open_file = &state->open_files[pending->open_file];
    switch (pending->state) {
    case MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION:
        if (
            pending->application_grant == MICROS_GRANT_NONE
            || pending->tty_grant == MICROS_GRANT_NONE
            || (
                open_file->access & MICROS_VFS_ACCESS_READ
            ) == 0
            || UINT64_MAX - pending->application_offset
                < pending->count
            || state->next_tty_request_id
                != vfs_tty_request_id_successor(
                    pending->request_id
                )
            || state->backend_page_owner
                != MICROS_VFS_PAGE_TTY_READ
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        return MICROS_VFS_CORE_OK;
    case MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION:
        if (
            pending->application_grant != MICROS_GRANT_NONE
            || pending->tty_grant == MICROS_GRANT_NONE
            || (
                open_file->access & MICROS_VFS_ACCESS_WRITE
            ) == 0
            || pending->application_offset != 0
            || state->next_tty_request_id
                != vfs_tty_request_id_successor(
                    pending->request_id
                )
            || state->backend_page_owner != MICROS_VFS_PAGE_TTY_WRITE
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        return MICROS_VFS_CORE_OK;
    case MICROS_VFS_PENDING_NONE:
    case MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT:
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    case MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE:
#endif
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_ERROR_INVARIANT;
}

static enum micros_vfs_core_error validate_pending(
    const struct micros_vfs_state *state
)
{
    if (
        validate_pending_shape(&state->pending)
            != MICROS_VFS_CORE_OK
        || validate_pending_owner(state) != MICROS_VFS_CORE_OK
        || validate_pending_resources(state) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static bool spawn_descriptor_metadata_is_zero(
    const struct micros_vfs_spawn_transaction *spawn
)
{
    return (
        spawn->reserved1 == 0
        && spawn->descriptor_token == 0
        && spawn->child_root_vnode == 0
        && spawn->child_working_directory_vnode == 0
        && vfs_bytes_are_zero(
            spawn->child_descriptors,
            sizeof(spawn->child_descriptors)
        )
        && spawn->child_endpoint == 0
    );
}

static enum micros_vfs_core_error
validate_trusted_spawn_descriptors(
    const struct micros_vfs_state *state,
    const struct micros_vfs_spawn_transaction *spawn
)
{
    size_t descriptor;

    if (
        spawn->child_root_vnode != 1
        || spawn->child_working_directory_vnode != 1
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    for (
        descriptor = 0;
        descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY;
        ++descriptor
    ) {
        uint16_t reference =
            spawn->child_descriptors[descriptor];
        const struct micros_vfs_open_file *open_file;
        size_t prior;

        if (descriptor >= 3) {
            if (reference != 0) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        if (
            !vfs_reference_is_valid(
                reference,
                MICROS_VFS_OPEN_FILE_CAPACITY
            )
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        open_file = &state->open_files[reference - 1];
        if (
            open_file->state != MICROS_VFS_OPEN_FILE_ACTIVE
            || open_file->kind != MICROS_VFS_OBJECT_CONSOLE
            || open_file->access
                != (
                    descriptor == 0
                        ? MICROS_VFS_ACCESS_READ
                        : MICROS_VFS_ACCESS_WRITE
                )
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        for (prior = 0; prior < descriptor; ++prior) {
            if (
                spawn->child_descriptors[prior] == reference
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error
validate_public_spawn_descriptors(
    const struct micros_vfs_spawn_transaction *spawn,
    const struct micros_spawn_request *decoded,
    const struct micros_vfs_process_record *parent
)
{
    uint16_t expected_descriptors[
        MICROS_VFS_DESCRIPTOR_CAPACITY
    ];
    size_t descriptor;

    vfs_zero_bytes(expected_descriptors, sizeof(expected_descriptors));

    if (
        spawn->child_root_vnode != parent->root_vnode
        || spawn->child_working_directory_vnode
            != parent->working_directory_vnode
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    for (
        descriptor = 0;
        descriptor < decoded->descriptor_action_count;
        ++descriptor
    ) {
        const struct micros_spawn_descriptor_action *item =
            &decoded->descriptor_actions[descriptor];
        uint16_t reference = parent->descriptors[item->source];

        if (reference == 0) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        expected_descriptors[item->destination] = reference;
    }
    for (
        descriptor = 0;
        descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY;
        ++descriptor
    ) {
        if (
            spawn->child_descriptors[descriptor]
                != expected_descriptors[descriptor]
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error
validate_hidden_spawn_process(
    const struct micros_vfs_spawn_transaction *spawn,
    const struct micros_vfs_process_record *child
)
{
    size_t descriptor;

    if (
        child->root_vnode != spawn->child_root_vnode
        || child->working_directory_vnode
            != spawn->child_working_directory_vnode
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    for (
        descriptor = 0;
        descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY;
        ++descriptor
    ) {
        if (
            child->descriptors[descriptor]
                != spawn->child_descriptors[descriptor]
            || child->descriptor_flags[descriptor] != 0
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error
validate_spawn_descriptor_state(
    const struct micros_vfs_state *state,
    const struct micros_spawn_request *decoded,
    const struct micros_vfs_process_record *parent,
    bool hidden_committed
)
{
    const struct micros_vfs_spawn_transaction *spawn =
        &state->spawn;
    const struct micros_vfs_process_record *child = NULL;
    enum micros_vfs_core_error error;

    if (
        spawn->reserved1 != 0
        || spawn->descriptor_token == 0
        || spawn->descriptor_token != state->last_descriptor_token
        || !vfs_reference_is_valid(
            spawn->child_root_vnode,
            MICROS_VFS_VNODE_CAPACITY
        )
        || !vfs_reference_is_valid(
            spawn->child_working_directory_vnode,
            MICROS_VFS_VNODE_CAPACITY
        )
        || !vfs_mode_is_directory(
            state->vnodes[spawn->child_root_vnode - 1].mode
        )
        || !vfs_mode_is_directory(
            state->vnodes[
                spawn->child_working_directory_vnode - 1
            ].mode
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (hidden_committed) {
        if (
            !vfs_endpoint_is_canonical(spawn->child_endpoint)
            || spawn->child_endpoint == state->self_endpoint
            || spawn->child_endpoint == state->vm_endpoint
            || spawn->child_endpoint == state->pm_endpoint
            || spawn->child_endpoint == state->ramfs_endpoint
            || spawn->child_endpoint == state->tty_endpoint
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        child = &state->processes[vfs_endpoint_slot(spawn->child_endpoint)];
        if (
            child->state != MICROS_VFS_PROCESS_ACTIVE
            || child->endpoint != spawn->child_endpoint
            || child->semantic_pid != spawn->semantic_pid
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else if (spawn->child_endpoint != 0) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    error = spawn->trusted_init
        ? validate_trusted_spawn_descriptors(state, spawn)
        : validate_public_spawn_descriptors(
            spawn,
            decoded,
            parent
        );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (hidden_committed) {
        return validate_hidden_spawn_process(spawn, child);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_spawn_stage_metadata(
    const struct micros_vfs_state *state,
    struct micros_spawn_request *decoded,
    bool *descriptors_reserved,
    bool *hidden_committed
)
{
    const struct micros_vfs_spawn_transaction *spawn =
        &state->spawn;
    struct micros_spawn_stack_layout stack_layout;

    *hidden_committed =
        spawn->phase == MICROS_VFS_SPAWN_HIDDEN_COMMITTED;
    *descriptors_reserved =
        spawn->phase == MICROS_VFS_SPAWN_DESCRIPTORS_PREPARED;
    *descriptors_reserved =
        *descriptors_reserved || *hidden_committed;
    if (
        (
            spawn->phase != MICROS_VFS_SPAWN_IMAGE_PREPARED
            && !*descriptors_reserved
        )
        || spawn->exec_mount_id >= MICROS_VFS_MOUNT_CAPACITY
        || state->mounts[spawn->exec_mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE
        || spawn->child_root_mount_id >= MICROS_VFS_MOUNT_CAPACITY
        || spawn->child_cwd_mount_id >= MICROS_VFS_MOUNT_CAPACITY
        || state->mounts[spawn->child_root_mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE
        || state->mounts[spawn->child_cwd_mount_id].kind == MICROS_VFS_MOUNT_KIND_FREE
        || (!*descriptors_reserved
            && (spawn->child_root_mount_id != 0U || spawn->child_cwd_mount_id != 0U))
        || spawn->reserved1 != 0
        || spawn->pm_spawn_token == 0
        || spawn->image_token == 0
        || spawn->image_token != state->last_image_token
        || spawn->semantic_pid == 0
        || spawn->request_size < MICROS_SPAWN_REQUEST_SIZE_MIN
        || spawn->request_size > MICROS_SPAWN_REQUEST_SIZE_MAX
        || spawn->executable_size == 0
        || spawn->executable_size
            > MICROS_APPLICATION_EXECUTABLE_SIZE_MAX
        || micros_spawn_request_decode(
            state->spawn_request_bytes,
            spawn->request_size,
            decoded
        ) != MICROS_SPAWN_REQUEST_OK
        || micros_spawn_stack_layout_plan(
            decoded,
            &stack_layout
        ) != MICROS_SPAWN_STACK_LAYOUT_OK
        || spawn->descriptor_action_count
            != decoded->descriptor_action_count
        || (
            !*descriptors_reserved
            && !spawn_descriptor_metadata_is_zero(spawn)
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    for (
        size_t index = 0;
        index < MICROS_SPAWN_DESCRIPTOR_ACTION_CAPACITY;
        ++index
    ) {
        if (index < decoded->descriptor_action_count) {
            if (
                spawn->descriptor_actions[index].source
                    != decoded->descriptor_actions[index].source
                || spawn->descriptor_actions[index].destination
                    != decoded->descriptor_actions[index].destination
                || spawn->descriptor_actions[index].operation
                    != decoded->descriptor_actions[index].operation
            ) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else if (
            !vfs_bytes_are_zero(
                &spawn->descriptor_actions[index],
                sizeof(spawn->descriptor_actions[index])
            )
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_spawn_image_ownership(
    const struct micros_vfs_state *state,
    const struct micros_spawn_request *decoded,
    const struct micros_vfs_process_record **parent
)
{
    const struct micros_vfs_spawn_transaction *spawn =
        &state->spawn;
    const struct micros_vfs_vnode *vnode;
    size_t process_slot;

    if (
        !vfs_reference_is_valid(
            spawn->executable_vnode,
            MICROS_VFS_VNODE_CAPACITY
        )
        || spawn->executable_grant == 0
        || spawn->executable_grant == MICROS_GRANT_NONE
        || spawn->request_grant == 0
        || spawn->request_grant == MICROS_GRANT_NONE
        || spawn->request_grant == spawn->executable_grant
        || (
            state->pending.tty_grant != 0
            && state->pending.tty_grant != MICROS_GRANT_NONE
            && (
                spawn->executable_grant
                    == state->pending.tty_grant
                || spawn->request_grant
                    == state->pending.tty_grant
            )
        )
        || !vfs_bytes_are_zero(
            &state->spawn_request_bytes[spawn->request_size],
            sizeof(state->spawn_request_bytes)
                - spawn->request_size
        )
        || !vfs_bytes_are_zero(
            &state->spawn_executable_bytes[
                spawn->executable_size
            ],
            sizeof(state->spawn_executable_bytes)
                - spawn->executable_size
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vnode = &state->vnodes[spawn->executable_vnode - 1];
    if (
        vnode->state != MICROS_VFS_VNODE_ACTIVE
        || vfs_mode_is_directory(vnode->mode)
        || (
            vnode->mode & MICROS_RAMFS_MODE_TYPE_MASK
        ) != MICROS_RAMFS_MODE_REGULAR
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (spawn->trusted_init) {
        if (
            spawn->parent_endpoint != 0
            || state->spawn_request_bytes[decoded->path.offset]
                != '/'
            || decoded->descriptor_action_count != 0
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else {
        if (!vfs_endpoint_is_canonical(spawn->parent_endpoint)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (
            !vfs_find_process(
                state,
                spawn->parent_endpoint,
                &process_slot
            )
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        *parent = &state->processes[process_slot];
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_spawn(
    const struct micros_vfs_state *state
)
{
    const struct micros_vfs_spawn_transaction *spawn =
        &state->spawn;
    const struct micros_vfs_process_record *parent = NULL;
    struct micros_spawn_request decoded;
    bool descriptors_reserved;
    bool hidden_committed;

    if (spawn->phase == MICROS_VFS_SPAWN_IDLE) {
        return (
            vfs_bytes_are_zero(spawn, sizeof(*spawn))
            && vfs_bytes_are_zero(
                state->spawn_request_bytes,
                sizeof(state->spawn_request_bytes)
            )
            && vfs_bytes_are_zero(
                state->spawn_executable_bytes,
                sizeof(state->spawn_executable_bytes)
            )
        )
            ? MICROS_VFS_CORE_OK
            : MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        validate_spawn_stage_metadata(
            state,
            &decoded,
            &descriptors_reserved,
            &hidden_committed
        ) != MICROS_VFS_CORE_OK
        || validate_spawn_image_ownership(
            state,
            &decoded,
            &parent
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (!descriptors_reserved) {
        return MICROS_VFS_CORE_OK;
    }
    return validate_spawn_descriptor_state(
        state,
        &decoded,
        parent,
        hidden_committed
    );
}

enum micros_vfs_core_error micros_vfs_state_initialize(
    struct micros_vfs_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t vm_endpoint,
    micros_endpoint_t pm_endpoint,
    micros_endpoint_t ramfs_endpoint,
    micros_endpoint_t tty_endpoint
)
{
    if (
        state == NULL
        || !vfs_endpoint_is_canonical(self_endpoint)
        || !vfs_endpoint_is_canonical(vm_endpoint)
        || !vfs_endpoint_is_canonical(pm_endpoint)
        || !vfs_endpoint_is_canonical(ramfs_endpoint)
        || !vfs_endpoint_is_canonical(tty_endpoint)
        || self_endpoint == vm_endpoint
        || self_endpoint == pm_endpoint
        || self_endpoint == ramfs_endpoint
        || self_endpoint == tty_endpoint
        || vm_endpoint == pm_endpoint
        || vm_endpoint == ramfs_endpoint
        || vm_endpoint == tty_endpoint
        || pm_endpoint == ramfs_endpoint
        || pm_endpoint == tty_endpoint
        || ramfs_endpoint == tty_endpoint
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    vfs_zero_bytes(state, sizeof(*state));
    state->initialization_magic = MICROS_VFS_INITIALIZATION_MAGIC;
    state->phase = MICROS_VFS_PHASE_READY_UNMOUNTED;
    state->self_endpoint = self_endpoint;
    state->vm_endpoint = vm_endpoint;
    state->pm_endpoint = pm_endpoint;
    state->ramfs_endpoint = ramfs_endpoint;
    state->tty_endpoint = tty_endpoint;
    state->next_tty_request_id = 1;
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error validate_state_core(
    const struct micros_vfs_state *state
)
{
    if (state == NULL) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    if (!vfs_state_header_is_valid(state)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (state->phase == MICROS_VFS_PHASE_READY_UNMOUNTED) {
        if (
            state->console_tostop
            || state->poll_waiter_count != 0
            || state->csprng_seeded
            || state->csprng_counter != 0
            || !vfs_bytes_are_zero(
                state->csprng_key,
                sizeof(state->csprng_key)
            )
            || !vfs_bytes_are_zero(
                state->waiters,
                sizeof(state->waiters)
            )
            || !vfs_bytes_are_zero(
                state->processes,
                sizeof(state->processes)
            )
            || !vfs_bytes_are_zero(
                state->open_files,
                sizeof(state->open_files)
            )
            || !vfs_bytes_are_zero(
                state->vnodes,
                sizeof(state->vnodes)
            )
            || !vfs_bytes_are_zero(
                state->vnode_hash_head,
                sizeof(state->vnode_hash_head)
            )
            || !vfs_bytes_are_zero(
                state->vnode_hash_next,
                sizeof(state->vnode_hash_next)
            )
            || !vfs_bytes_are_zero(
                state->locks,
                sizeof(state->locks)
            )
            || !vfs_bytes_are_zero(
                state->sockets,
                sizeof(state->sockets)
            )
            || !vfs_bytes_are_zero(
                state->loops,
                sizeof(state->loops)
            )
            || !vfs_bytes_are_zero(
                state->crypts,
                sizeof(state->crypts)
            )
            || !vfs_bytes_are_zero(
                state->mfs_vols,
                sizeof(state->mfs_vols)
            )
            || !vfs_bytes_are_zero(
                state->p9_vols,
                sizeof(state->p9_vols)
            )
            || !vfs_bytes_are_zero(
                state->vfat_vols,
                sizeof(state->vfat_vols)
            )
            || !vfs_bytes_are_zero(
                state->ext2_vols,
                sizeof(state->ext2_vols)
            )
            || !vfs_bytes_are_zero(
                state->vdisks,
                sizeof(state->vdisks)
            )
            || !vfs_bytes_are_zero(
                state->parts,
                sizeof(state->parts)
            )
            || !vfs_bytes_are_zero(
                &state->pending,
                sizeof(state->pending)
            )
            || state->last_image_token != 0
            || state->last_descriptor_token != 0
            || !vfs_bytes_are_zero(
                &state->spawn,
                sizeof(state->spawn)
            )
            || state->client_page_owner != MICROS_VFS_PAGE_FREE
            || state->backend_page_owner != MICROS_VFS_PAGE_FREE
            || !vfs_bytes_are_zero(
                state->spawn_request_bytes,
                sizeof(state->spawn_request_bytes)
            )
            || !vfs_bytes_are_zero(
                state->spawn_executable_bytes,
                sizeof(state->spawn_executable_bytes)
            )
        ) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        return MICROS_VFS_CORE_OK;
    }
    if (
        validate_processes(state) != MICROS_VFS_CORE_OK
        || validate_open_files(state) != MICROS_VFS_CORE_OK
        || !vfs_mount_state_is_valid(state)
        || validate_vnodes(state) != MICROS_VFS_CORE_OK
        || validate_pending(state) != MICROS_VFS_CORE_OK
        || validate_spawn(state) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error micros_vfs_state_validate(const struct micros_vfs_state *state)
{
    enum micros_vfs_core_error error = validate_state_core(state);

    if (error == MICROS_VFS_CORE_OK
        && (!vfs_pipe_state_is_valid(state) || !vfs_pty_state_is_valid(state)
            || !vfs_flock_state_is_valid(state) || !vfs_poll_state_is_valid(state)
            || !vfs_socket_state_is_valid(state) || !vfs_blk_state_is_valid(state)
            || !vfs_sandbox_validate_state(state))) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return error;
}
