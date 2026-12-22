#include "servers/vfs/vfs_internal.h"

#include "lib/runtime/memory.h"
#include "lib/spawn/spawn_request.h"

#define VFS_INITIALIZATION_MAGIC \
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

size_t vfs_endpoint_slot(endpoint_t endpoint)
{
    uint32_t slot_mask =
        (UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1;

    return (size_t)(endpoint & slot_mask);
}

bool vfs_endpoint_is_canonical(endpoint_t endpoint)
{
    uint32_t slot_mask =
        (UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1;
    uint32_t slot = endpoint & slot_mask;
    uint32_t generation = endpoint >> ENDPOINT_SLOT_BITS;

    return (
        endpoint != ENDPOINT_NONE
        && endpoint != ENDPOINT_ANY
        && slot < PROCESS_CAPACITY
        && generation != 0
        && generation <= ENDPOINT_GENERATION_MAX
    );
}

bool vfs_pending_is_tty_active_state(enum vfs_pending_state st)
{
    return (
        st == VFS_PENDING_TTY_READ_WAIT_COMPLETION
        || st == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        || st == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
        || st == VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE
#endif
    );
}

bool vfs_pending_is_tty_queued_state(enum vfs_pending_state st)
{
    return (
        st == VFS_PENDING_TTY_READ_QUEUED
        || st == VFS_PENDING_TTY_WRITE_QUEUED
    );
}

bool vfs_pending_is_mfs_active_state(enum vfs_pending_state st)
{
    return (
        st == VFS_PENDING_MFS_READ_ASYNC
        || st == VFS_PENDING_MFS_WRITE_ASYNC
        || st == VFS_PENDING_MFS_CANCELLED
    );
}

bool vfs_pending_is_mfs_queued_state(enum vfs_pending_state st)
{
    return (
        st == VFS_PENDING_MFS_READ_QUEUED
        || st == VFS_PENDING_MFS_WRITE_QUEUED
    );
}

size_t vfs_find_active_tty_pending(const struct vfs_state *state)
{
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        if (vfs_pending_is_tty_active_state(state->pending_ops[i].state)) {
            return i;
        }
    }
    return VFS_PENDING_OPERATION_CAPACITY;
}

size_t vfs_find_free_pending_slot(const struct vfs_state *state)
{
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        if (state->pending_ops[i].state == VFS_PENDING_NONE) {
            return i;
        }
    }
    return VFS_PENDING_OPERATION_CAPACITY;
}

size_t vfs_find_pending_by_endpoint(const struct vfs_state *state, endpoint_t endpoint)
{
    if (endpoint == ENDPOINT_NONE) {
        return VFS_PENDING_OPERATION_CAPACITY;
    }
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        if (
            state->pending_ops[i].state != VFS_PENDING_NONE
            && state->pending_ops[i].endpoint == endpoint
        ) {
            return i;
        }
    }
    return VFS_PENDING_OPERATION_CAPACITY;
}

size_t vfs_find_tty_pending_by_endpoint(const struct vfs_state *state, endpoint_t endpoint)
{
    if (endpoint == ENDPOINT_NONE) {
        return VFS_PENDING_OPERATION_CAPACITY;
    }
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        enum vfs_pending_state st = state->pending_ops[i].state;

        if (
            (vfs_pending_is_tty_active_state(st) || vfs_pending_is_tty_queued_state(st))
            && state->pending_ops[i].endpoint == endpoint
        ) {
            return i;
        }
    }
    return VFS_PENDING_OPERATION_CAPACITY;
}

bool vfs_endpoint_has_tty_pending(const struct vfs_state *state, endpoint_t endpoint)
{
    return vfs_find_tty_pending_by_endpoint(state, endpoint) < VFS_PENDING_OPERATION_CAPACITY;
}

bool vfs_endpoint_has_any_pending(const struct vfs_state *state, endpoint_t endpoint)
{
    return vfs_find_pending_by_endpoint(state, endpoint) < VFS_PENDING_OPERATION_CAPACITY;
}

bool vfs_descriptor_has_pending(
    const struct vfs_state *state,
    endpoint_t endpoint,
    uint32_t descriptor
)
{
    if (endpoint == ENDPOINT_NONE) {
        return false;
    }
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        const struct vfs_pending_operation *p = &state->pending_ops[i];

        if (
            p->state != VFS_PENDING_NONE
            && p->endpoint == endpoint
            && p->descriptor == descriptor
        ) {
            return true;
        }
    }
    return false;
}

bool vfs_vnode_has_pending_mfs(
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
        if (p->state == VFS_PENDING_MFS_CANCELLED) {
            if (v->state == VFS_VNODE_ACTIVE && v->node == p->enqueue_seq) {
                return true;
            }
            continue;
        }
        if (vfs_pending_is_mfs_active_state(p->state) || vfs_pending_is_mfs_queued_state(p->state)) {
            return true;
        }
    }
    return false;
}

bool vfs_has_any_pending_mfs(const struct vfs_state *state)
{
    if (state->async_mfs_inflight != 0U) {
        return true;
    }
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        if (vfs_pending_is_mfs_queued_state(state->pending_ops[i].state)) {
            return true;
        }
    }
    return false;
}

bool vfs_pending_has_grant(const struct vfs_state *state, grant_t grant)
{
    if (grant == 0U || grant == GRANT_NONE) {
        return false;
    }
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        const struct vfs_pending_operation *p = &state->pending_ops[i];

        if (p->state != VFS_PENDING_NONE && p->tty_grant == grant) {
            return true;
        }
    }
    return false;
}

bool vfs_state_header_is_valid(const struct vfs_state *state)
{
    if (
        state == NULL
        || state->initialization_magic
            != VFS_INITIALIZATION_MAGIC
        || (
            state->phase != VFS_PHASE_READY_UNMOUNTED
            && state->phase != VFS_PHASE_MOUNTED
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
        || state->dynamic_mount_count >= VFS_MOUNT_CAPACITY
        || (state->dynamic_mount_count == 0U && state->indirect_mount_mask != 0U)
        || state->reserved != 0
        || (state->shutdown_flags & ~VFS_SHUTDOWN_DEFINED_MASK) != 0
        || state->client_page_owner != VFS_PAGE_FREE
        || state->backend_page_owner != VFS_PAGE_FREE
        || state->async_mfs_inflight > VFS_ASYNC_MFS_SLOTS
        || state->async_reserved != 0
        || state->spawn.phase > VFS_SPAWN_HIDDEN_COMMITTED
    ) {
        return false;
    }
    if (state->phase == VFS_PHASE_MOUNTED) {
        size_t active_tty = vfs_find_active_tty_pending(state);
        enum vfs_pending_state active_tty_state = active_tty < VFS_PENDING_OPERATION_CAPACITY
            ? state->pending_ops[active_tty].state : VFS_PENDING_NONE;

        if (
            state->vnodes[0].state != VFS_VNODE_ACTIVE
            || !state->vnodes[0].mount_root
            || !vfs_mode_is_directory(state->vnodes[0].mode)
            || state->vnodes[0].local_reference_count == 0
            || state->vnodes[0].backend_reference_count == 0
            || (state->mfs_root && state->vnodes[0].backend_reference_count != 1)
        ) {
            return false;
        }
        switch (active_tty_state) {
        case VFS_PENDING_NONE:
        case VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT:
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
        case VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE:
#endif
            if (state->tty_page_owner != VFS_PAGE_FREE) {
                return false;
            }
            break;
        case VFS_PENDING_TTY_READ_WAIT_COMPLETION:
            if (state->tty_page_owner != VFS_PAGE_TTY_READ) {
                return false;
            }
            break;
        case VFS_PENDING_TTY_WRITE_WAIT_COMPLETION:
            if (state->tty_page_owner != VFS_PAGE_TTY_WRITE) {
                return false;
            }
            break;
        case VFS_PENDING_TTY_READ_QUEUED:
        case VFS_PENDING_TTY_WRITE_QUEUED:
        case VFS_PENDING_MFS_READ_ASYNC:
        case VFS_PENDING_MFS_WRITE_ASYNC:
        case VFS_PENDING_MFS_READ_QUEUED:
        case VFS_PENDING_MFS_WRITE_QUEUED:
        case VFS_PENDING_MFS_CANCELLED:
        default:
            return false;
        }
        if (state->spawn.phase == VFS_SPAWN_IDLE) {
            if (
                state->spawn.descriptor_action_count != 0
                || state->spawn.request_size != 0
                || state->spawn.executable_size != 0
                || state->spawn.executable_vnode != 0
                || state->spawn.reserved1 != 0
                || state->spawn.interp_rewritten
            ) {
                return false;
            }
        } else if (
            state->spawn.descriptor_action_count
                > SPAWN_DESCRIPTOR_ACTION_CAPACITY
            || (state->spawn.trusted_init
                && state->spawn.descriptor_action_count != 0)
            || state->spawn.request_size < SPAWN_REQUEST_SIZE_MIN
            || state->spawn.request_size > SPAWN_REQUEST_SIZE_MAX
            || state->spawn.executable_size == 0
            || state->spawn.executable_size > SPAWN_APP_EXECUTABLE_SIZE_MAX
            || !vfs_reference_is_valid(
                state->spawn.executable_vnode,
                VFS_VNODE_CAPACITY
            )
            || state->spawn.reserved1 != 0
        ) {
            return false;
        }
    } else if (
        state->vnodes[0].state != VFS_VNODE_FREE
        || state->backend_page_owner != VFS_PAGE_FREE
        || state->tty_page_owner != VFS_PAGE_FREE
        || state->async_mfs_inflight != 0
        || state->async_buf_in_use_mask != 0
        || vfs_find_active_tty_pending(state) != VFS_PENDING_OPERATION_CAPACITY
        || state->spawn.phase != VFS_SPAWN_IDLE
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
        && slot < RAMFS_NODE_CAPACITY
        && reserved == 0
        && generation != 0
    );
}

bool vfs_filesystem_node_is_valid(const struct vfs_state *state, uint64_t node)
{
    if (vfs_node_is_tmpfs(node)) {
        return vfs_tmpfs_node_is_valid(state, node);
    }
    if (state->mfs_root) {
        uint32_t max_slot = state->ext2_root ? state->ext2_inode_count : (MFS_INODE_CAPACITY - 1U);

        return (uint32_t)node < max_slot && (node >> 32) != 0 && (node & VFS_TMPFS_NODE_TAG) == 0;
    }
    return vfs_ramfs_handle_is_canonical(node);
}

uint64_t vfs_file_size_limit(const struct vfs_state *state)
{
    return state->mfs_root ? MFS_FILE_SIZE_MAX : RAMFS_FILE_SIZE_MAX;
}

uint64_t vfs_node_file_size_limit(const struct vfs_state *state, uint64_t node)
{
    if (vfs_node_is_tmpfs(node)) {
        uint8_t mid = vfs_tmpfs_node_mount_id(node);

        if (mid > 0U && mid < VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_MFS_BLK
                || state->mounts[mid].kind == VFS_MOUNT_KIND_VFAT
                || state->mounts[mid].kind == VFS_MOUNT_KIND_EXT2
                || state->mounts[mid].kind == VFS_MOUNT_KIND_USERFS) {
                return MFS_FILE_SIZE_MAX;
            }
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_9P) {
                return UINT64_C(0x40000000);
            }
        }
        return (uint64_t)VFS_TMPFS_DIRECT_BLOCKS * VFS_TRANSFER_MAX;
    }
    return vfs_file_size_limit(state);
}

uint64_t vfs_directory_end(const struct vfs_state *state)
{
    if (state->ext2_root) {
        return MFS_EXT2_CURSOR_END;
    }
    return state->mfs_root ? MFS_DIRECTORY_SLOTS_MAX : RAMFS_DIRECTORY_CURSOR_END;
}

uint64_t vfs_node_directory_end(const struct vfs_state *state, uint64_t node)
{
    if (vfs_node_is_tmpfs(node)) {
        uint8_t mid = vfs_tmpfs_node_mount_id(node);

        if (mid > 0U && mid < VFS_MOUNT_CAPACITY) {
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_MFS_BLK) {
                return MFS_DIRECTORY_SLOTS_MAX;
            }
            if (state->mounts[mid].kind == VFS_MOUNT_KIND_9P
                || state->mounts[mid].kind == VFS_MOUNT_KIND_VFAT
                || state->mounts[mid].kind == VFS_MOUNT_KIND_EXT2
                || state->mounts[mid].kind == VFS_MOUNT_KIND_USERFS) {
                return UINT64_C(0xffffffff);
            }
        }
        return UINT64_C(2) + (uint64_t)VFS_TMPFS_DIRENT_CAPACITY;
    }
    return vfs_directory_end(state);
}

bool vfs_mode_is_canonical(uint32_t mode)
{
    uint32_t type = mode & RAMFS_MODE_TYPE_MASK;

    return (
        (
            type == RAMFS_MODE_DIRECTORY
            || type == RAMFS_MODE_REGULAR
            || type == RAMFS_MODE_FIFO
            || type == RAMFS_MODE_SOCKET
        )
        && (
            mode
            & ~(
                RAMFS_MODE_TYPE_MASK
                | RAMFS_MODE_PERMISSIONS
            )
        ) == 0
    );
}

bool vfs_mode_is_directory(uint32_t mode)
{
    return (
        mode & RAMFS_MODE_TYPE_MASK
    ) == RAMFS_MODE_DIRECTORY;
}

bool vfs_mode_is_fifo(uint32_t mode)
{
    return (
        mode & RAMFS_MODE_TYPE_MASK
    ) == RAMFS_MODE_FIFO;
}

bool vfs_mode_is_symlink(uint32_t mode)
{
    return (
        mode & RAMFS_MODE_TYPE_MASK
    ) == VFS_MODE_SYMLINK;
}

bool vfs_mode_is_socket(uint32_t mode)
{
    return (
        mode & RAMFS_MODE_TYPE_MASK
    ) == VFS_MODE_SOCK;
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
    const struct vfs_ramfs_response *response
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
    const struct vfs_request *request,
    enum vfs_result result,
    struct vfs_result_action *action
)
{
    vfs_zero_bytes(action, sizeof(*action));
    action->active = true;
    action->reply_token = request->reply_token;
    action->request_type = request->type;
    action->result = result;
}

void vfs_prepare_control_result(
    const struct vfs_control_request *request,
    enum vfs_control_result result,
    struct vfs_control_result_action *action
)
{
    vfs_zero_bytes(action, sizeof(*action));
    action->active = true;
    action->reply_token = request->reply_token;
    action->command = request->command;
    action->result = result;
}

static bool free_process_is_canonical(
    const struct vfs_process_record *process
)
{
    return vfs_bytes_are_zero(process, sizeof(*process));
}

static bool free_open_file_is_canonical(
    const struct vfs_open_file *open_file
)
{
    return vfs_bytes_are_zero(open_file, sizeof(*open_file));
}

static bool free_vnode_is_canonical(
    const struct vfs_vnode *vnode
)
{
    return vfs_bytes_are_zero(vnode, sizeof(*vnode));
}

static bool pending_debt_is_canonical(
    const struct vfs_pending_operation *pending
)
{
    struct vfs_pending_operation expected = {
        .state = pending->state,
    };

    return vfs_bytes_are_zero(
        (const uint8_t *)pending + sizeof(pending->state),
        sizeof(*pending) - sizeof(pending->state)
    ) && expected.state == pending->state;
}

static enum vfs_core_error validate_processes(
    const struct vfs_state *state
)
{
    size_t process_slot;

    for (
        process_slot = 0;
        process_slot < VFS_PROCESS_CAPACITY;
        ++process_slot
    ) {
        const struct vfs_process_record *process =
            &state->processes[process_slot];

        if (process->state == VFS_PROCESS_FREE) {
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
                return VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        if (
            process->state != VFS_PROCESS_ACTIVE
            || !vfs_endpoint_is_canonical(process->endpoint)
            || vfs_endpoint_slot(process->endpoint) != process_slot
            || process->endpoint == state->self_endpoint
            || process->endpoint == state->vm_endpoint
            || process->endpoint == state->pm_endpoint
            || process->endpoint == state->ramfs_endpoint
            || process->endpoint == state->tty_endpoint
            || !vfs_reference_is_valid(
                process->root_vnode,
                VFS_VNODE_CAPACITY
            )
            || !vfs_reference_is_valid(
                process->working_directory_vnode,
                VFS_VNODE_CAPACITY
            )
            || (process->bg_ttin_pending != (process->bg_ttin_reply_token != 0))
            || process->waiter_kind > VFS_WAITER_USERFS
            || (process->bg_ttin_pending != (process->waiter_kind == VFS_WAITER_BG_JOB))
            || process->ngroups > PM_CRED_GROUPS_MAX
            || (process->umask & ~UINT32_C(0777)) != 0
            || process->cred_reserved != 0
            || state->process_rlimits[process_slot][PM_RLIMIT_NOFILE].cur
                > VFS_DESCRIPTOR_CAPACITY
            || state->process_rlimits[process_slot][PM_RLIMIT_NOFILE].max
                > VFS_DESCRIPTOR_CAPACITY
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        for (size_t r = 0; r < PM_RLIMIT_COUNT; ++r) {
            if (state->process_rlimits[process_slot][r].cur
                > state->process_rlimits[process_slot][r].max) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (process->waiter_kind == VFS_WAITER_NONE) {
            if (!vfs_bytes_are_zero(&state->waiters[process_slot], sizeof(state->waiters[process_slot]))) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else if (process->waiter_kind == VFS_WAITER_BG_JOB) {
            const struct vfs_bg_job *job = &state->waiters[process_slot].bg_job;

            if (!vfs_bytes_are_zero(job->reserved, sizeof(job->reserved))
                || !vfs_bytes_are_zero(
                    (const uint8_t *)&state->waiters[process_slot] + sizeof(*job),
                    sizeof(state->waiters[process_slot]) - sizeof(*job)
                )
                || job->pty > VFS_PTY_CAPACITY
                || job->descriptor >= VFS_DESCRIPTOR_CAPACITY
                || vfs_endpoint_has_tty_pending(state, process->endpoint)
                || (job->is_ttou
                    ? ((job->type != VFS_MESSAGE_WRITE || job->count == 0
                        || job->count > VFS_TRANSFER_MAX
                        || job->grant == 0 || job->grant == GRANT_NONE
                        || job->count > UINT64_MAX - job->grant_offset)
                       && job->type != VFS_MESSAGE_TTY_IOCTL)
                    : (job->type != 0 && job->type != VFS_MESSAGE_READ))) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            if (job->type != 0) {
                uint16_t file_ref = process->descriptors[job->descriptor];

                if (!vfs_reference_is_valid(file_ref, VFS_OPEN_FILE_CAPACITY)) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                const struct vfs_open_file *file = &state->open_files[file_ref - 1];

                if (file->state != VFS_OPEN_FILE_ACTIVE
                    || (job->pty == 0
                        ? file->kind != VFS_OBJECT_CONSOLE
                        : (file->kind != VFS_OBJECT_PTY_SLAVE || file->pty != job->pty))
                    || (job->type == VFS_MESSAGE_WRITE
                        && (file->access & VFS_ACCESS_WRITE) == 0)
                    || (job->type == VFS_MESSAGE_READ
                        && (file->access & VFS_ACCESS_READ) == 0)) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
            }
        }
        for (size_t g = process->ngroups; g < PM_CRED_GROUPS_MAX; ++g) {
            if (process->groups[g] != 0) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (
            state->vnodes[process->root_vnode - 1].state
                != VFS_VNODE_ACTIVE
            || !vfs_mode_is_directory(
                state->vnodes[process->root_vnode - 1].mode
            )
            || state->vnodes[
                process->working_directory_vnode - 1
            ].state != VFS_VNODE_ACTIVE
            || !vfs_mode_is_directory(
                state->vnodes[
                    process->working_directory_vnode - 1
                ].mode
            )
            || process->root_mount_id >= VFS_MOUNT_CAPACITY
            || state->mounts[process->root_mount_id].kind == VFS_MOUNT_KIND_FREE
            || process->cwd_mount_id >= VFS_MOUNT_CAPACITY
            || state->mounts[process->cwd_mount_id].kind == VFS_MOUNT_KIND_FREE
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_open_file_shape(
    const struct vfs_state *state,
    size_t open_file_slot
)
{
    const struct vfs_open_file *open_file =
        &state->open_files[open_file_slot];
    const struct vfs_vnode *vnode;

    if (open_file->state == VFS_OPEN_FILE_FREE) {
        return free_open_file_is_canonical(open_file)
            ? VFS_CORE_OK
            : VFS_CORE_ERROR_INVARIANT;
    }
    if (
        open_file->state != VFS_OPEN_FILE_ACTIVE
        || (open_file->kind != VFS_OBJECT_VIRTUAL
            && open_file->kind != VFS_OBJECT_PIPE
            && open_file->virt_subkind != 0)
        || (open_file->kind == VFS_OBJECT_VIRTUAL
            && (open_file->virt_flags & (uint8_t)~VFS_VIRT_FLAG_EOF) != 0)
        || (open_file->kind == VFS_OBJECT_RAMFS
            && ((open_file->virt_flags & (uint8_t)~VFS_OPEN_FLAG_UNVEIL_EXEC) != 0
                || ((open_file->virt_flags & VFS_OPEN_FLAG_UNVEIL_EXEC) != 0
                    && (open_file->access & VFS_ACCESS_EXEC) == 0)))
        || (open_file->kind != VFS_OBJECT_VIRTUAL
            && open_file->kind != VFS_OBJECT_RAMFS
            && open_file->virt_flags != 0)
        || open_file->access == 0
        || (
            open_file->access
                & ~VFS_ACCESS_DEFINED_MASK
        ) != 0
        || (
            open_file->open_flags
                & ~(VFS_OPEN_DEFINED_MASK
                    & ~(VFS_OPEN_CLOEXEC | VFS_OPEN_CLOFORK))
        ) != 0
        || open_file->access
            != (
                open_file->open_flags
                & VFS_ACCESS_DEFINED_MASK
            )
        || (
            (
                open_file->open_flags
                & VFS_OPEN_EXCLUSIVE
            ) != 0
            && (
                open_file->open_flags
                & VFS_OPEN_CREATE
            ) == 0
        )
        || (
            (open_file->access & VFS_ACCESS_EXEC) != 0
            && (
                open_file->access != VFS_ACCESS_EXEC
                || (open_file->kind != VFS_OBJECT_RAMFS
                    && !(open_file->kind == VFS_OBJECT_VIRTUAL
                         && open_file->virt_subkind == VFS_VIRT_SUB_USERFS))
                || (open_file->open_flags
                    & (VFS_OPEN_CREATE | VFS_OPEN_TRUNC)) != 0
            )
        )
        || (
            open_file->open_flags
                & (
                    VFS_OPEN_CREATE
                    | VFS_OPEN_DIRECTORY
                )
        ) == (
            VFS_OPEN_CREATE
            | VFS_OPEN_DIRECTORY
        )
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    switch ((enum vfs_object_kind)open_file->kind) {
    case VFS_OBJECT_PTY_MASTER:
    case VFS_OBJECT_PTY_SLAVE:
        return vfs_pty_file_is_valid(state, open_file) ? VFS_CORE_OK : VFS_CORE_ERROR_INVARIANT;
    case VFS_OBJECT_CONSOLE:
        return open_file->vnode == 0 && open_file->pipe == 0
            && (open_file->open_flags & ~VFS_STATUS_SETTABLE_MASK) == open_file->access
            && open_file->position == 0
            ? VFS_CORE_OK : VFS_CORE_ERROR_INVARIANT;
    case VFS_OBJECT_PIPE: {
        if (open_file->vnode != 0
            || (open_file->open_flags & ~VFS_STATUS_SETTABLE_MASK) != open_file->access
            || open_file->position != 0
            || !vfs_reference_is_valid(open_file->pipe, VFS_PIPE_CAPACITY)) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        const struct vfs_pipe *pipe = &state->pipes[open_file->pipe - 1];

        if (pipe->vnode == 0) {
            if (open_file->pipe_mount_id != 0U
                || open_file->access == (VFS_ACCESS_READ | VFS_ACCESS_WRITE)) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else if (open_file->pipe_mount_id >= VFS_MOUNT_CAPACITY
                   || state->mounts[open_file->pipe_mount_id].kind == VFS_MOUNT_KIND_FREE) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if ((open_file->access & VFS_ACCESS_READ) != 0 && pipe->reader_count == 0) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if ((open_file->access & VFS_ACCESS_WRITE) != 0 && pipe->writer_count == 0) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        return VFS_CORE_OK;
    }
    case VFS_OBJECT_SOCKET:
        if (open_file->vnode != 0
            || open_file->access != (VFS_ACCESS_READ | VFS_ACCESS_WRITE)
            || (open_file->open_flags & ~VFS_STATUS_SETTABLE_MASK) != open_file->access
            || open_file->position != 0
            || !vfs_reference_is_valid(open_file->socket, VFS_SOCKET_CAPACITY)
            || state->sockets[open_file->socket - 1].state == VFS_SOCK_FREE
            || state->sockets[open_file->socket - 1].open_refs == 0) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        return VFS_CORE_OK;
    case VFS_OBJECT_CHARDEV:
    case VFS_OBJECT_VIRTUAL:
        return vfs_virtual_file_is_valid(open_file)
            ? VFS_CORE_OK : VFS_CORE_ERROR_INVARIANT;
    case VFS_OBJECT_NONE:
        return VFS_CORE_ERROR_INVARIANT;
    case VFS_OBJECT_RAMFS:
        break;
    }
    if (
        open_file->kind != VFS_OBJECT_RAMFS
        || open_file->mount_id >= VFS_MOUNT_CAPACITY
        || state->mounts[open_file->mount_id].kind == VFS_MOUNT_KIND_FREE
        || !vfs_reference_is_valid(
            open_file->vnode,
            VFS_VNODE_CAPACITY
        )
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    vnode = &state->vnodes[open_file->vnode - 1];
    if (
        vnode->state != VFS_VNODE_ACTIVE
        || vfs_mode_is_fifo(vnode->mode)
        || vfs_mode_is_socket(vnode->mode)
        || (
            vfs_mode_is_directory(vnode->mode)
            && (
                (open_file->access & VFS_ACCESS_WRITE)
                    != 0
                || (
                    open_file->open_flags
                    & VFS_OPEN_CREATE
                ) != 0
            )
        )
        || (
            !vfs_mode_is_directory(vnode->mode)
            && (
                open_file->open_flags
                & VFS_OPEN_DIRECTORY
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
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_descriptor_references(
    const struct vfs_state *state
)
{
    size_t process_slot;

    for (
        process_slot = 0;
        process_slot < VFS_PROCESS_CAPACITY;
        ++process_slot
    ) {
        const struct vfs_process_record *process =
            &state->processes[process_slot];
        size_t descriptor;

        if (process->state != VFS_PROCESS_ACTIVE) {
            continue;
        }
        for (
            descriptor = 0;
            descriptor < VFS_DESCRIPTOR_CAPACITY;
            ++descriptor
        ) {
            uint16_t reference =
                process->descriptors[descriptor];
            uint8_t flags = process->descriptor_flags[descriptor];

            if (
                (flags & ~VFS_FD_DEFINED_MASK) != 0
                || (reference == 0 && flags != 0)
                || (reference != 0 && (
                    !vfs_reference_is_valid(
                        reference,
                        VFS_OPEN_FILE_CAPACITY
                    )
                    || state->open_files[reference - 1].state
                        != VFS_OPEN_FILE_ACTIVE
                ))
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
        for (size_t pin = 0; pin < VFS_MAP_PIN_CAPACITY; ++pin) {
            uint16_t raw = process->map_pins[pin];
            uint16_t vref = (uint16_t)(raw & VFS_MAP_PIN_VNODE_MASK);

            if (raw == 0) {
                continue;
            }
            if (
                !vfs_reference_is_valid(vref, VFS_VNODE_CAPACITY)
                || state->vnodes[vref - 1].state != VFS_VNODE_ACTIVE
                || vfs_mode_is_directory(state->vnodes[vref - 1].mode)
                || vfs_mode_is_fifo(state->vnodes[vref - 1].mode)
                || vfs_mode_is_symlink(state->vnodes[vref - 1].mode)
                || vfs_mode_is_socket(state->vnodes[vref - 1].mode)
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_reference_counts(
    const struct vfs_state *state
)
{
    size_t slot;

    for (
        slot = 0;
        slot < VFS_OPEN_FILE_CAPACITY;
        ++slot
    ) {
        const struct vfs_open_file *open_file =
            &state->open_files[slot];

        if (
            open_file->state == VFS_OPEN_FILE_ACTIVE
            && (
                open_file->reference_count == 0
                || vfs_descriptor_user_count(state, slot)
                    != open_file->reference_count
            )
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    for (
        slot = 0;
        slot < VFS_VNODE_CAPACITY;
        ++slot
    ) {
        const struct vfs_vnode *vnode =
            &state->vnodes[slot];

        if (
            vnode->state == VFS_VNODE_ACTIVE
            && (
                vnode->local_reference_count == 0
                || vnode->local_reference_count
                    != vfs_vnode_user_count(state, slot)
            )
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_open_files(
    const struct vfs_state *state
)
{
    size_t open_file_slot;

    for (
        open_file_slot = 0;
        open_file_slot < VFS_OPEN_FILE_CAPACITY;
        ++open_file_slot
    ) {
        if (
            validate_open_file_shape(state, open_file_slot)
                != VFS_CORE_OK
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (
        validate_descriptor_references(state)
            != VFS_CORE_OK
        || validate_reference_counts(state)
            != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_vnodes(
    const struct vfs_state *state
)
{
    uint8_t seen_hash[VFS_VNODE_CAPACITY / 8];
    size_t bucket;
    size_t vnode_slot;

    vfs_zero_bytes(seen_hash, sizeof(seen_hash));
    for (bucket = 0; bucket < VFS_VNODE_HASH_BUCKETS; ++bucket) {
        uint16_t ref = state->vnode_hash_head[bucket];

        while (ref != 0) {
            size_t slot = (size_t)ref - 1U;
            uint16_t prev;

            if (
                slot >= VFS_VNODE_CAPACITY
                || (seen_hash[slot / 8U] & (UINT8_C(1) << (slot % 8U))) != 0
                || state->vnodes[slot].state != VFS_VNODE_ACTIVE
                || vfs_vnode_hash_bucket(state->vnodes[slot].node) != bucket
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            seen_hash[slot / 8U] |= (uint8_t)(UINT8_C(1) << (slot % 8U));
            for (
                prev = state->vnode_hash_head[bucket];
                prev != ref;
                prev = state->vnode_hash_next[prev - 1U]
            ) {
                if (state->vnodes[prev - 1U].node == state->vnodes[slot].node) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
            }
            ref = state->vnode_hash_next[slot];
        }
    }
    for (
        vnode_slot = 0;
        vnode_slot < VFS_VNODE_CAPACITY;
        ++vnode_slot
    ) {
        const struct vfs_vnode *vnode =
            &state->vnodes[vnode_slot];
        bool in_hash =
            (seen_hash[vnode_slot / 8U] & (UINT8_C(1) << (vnode_slot % 8U))) != 0;

        if (vnode->state == VFS_VNODE_FREE) {
            if (
                !free_vnode_is_canonical(vnode)
                || in_hash
                || state->vnode_hash_next[vnode_slot] != 0
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        if (
            vnode->state != VFS_VNODE_ACTIVE
            || !in_hash
            || vnode->mount_root != (vnode_slot == 0)
            || !vfs_filesystem_node_is_valid(state, vnode->node)
            || (
                vnode_slot == 0
                && (state->mfs_root
                    ? (uint32_t)vnode->node != (state->ext2_root ? (EXT2_ROOT_INO - 1U) : 0U)
                    : vnode->node != VFS_RAMFS_ROOT_NODE)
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
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (
        state->vnodes[0].state != VFS_VNODE_ACTIVE
        || !state->vnodes[0].mount_root
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

static bool pending_has_process_owner(uint32_t pending_state)
{
    return (
        pending_state == VFS_PENDING_TTY_READ_WAIT_COMPLETION
        || pending_state == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        || pending_state == VFS_PENDING_TTY_READ_QUEUED
        || pending_state == VFS_PENDING_TTY_WRITE_QUEUED
        || pending_state == VFS_PENDING_MFS_READ_ASYNC
        || pending_state == VFS_PENDING_MFS_WRITE_ASYNC
        || pending_state == VFS_PENDING_MFS_READ_QUEUED
        || pending_state == VFS_PENDING_MFS_WRITE_QUEUED
    );
}

static enum vfs_core_error validate_pending_slot_shape(
    const struct vfs_pending_operation *pending
)
{
    if (pending->state == VFS_PENDING_NONE) {
        return vfs_bytes_are_zero(pending, sizeof(*pending))
            ? VFS_CORE_OK
            : VFS_CORE_ERROR_INVARIANT;
    }
    if (pending->state == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT) {
        return pending_debt_is_canonical(pending)
            ? VFS_CORE_OK
            : VFS_CORE_ERROR_INVARIANT;
    }
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    if (pending->state == VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE) {
        return (
            pending->reply_token != 0
            && pending->request_id != 0
            && pending->application_grant == GRANT_NONE
            && pending->tty_grant == GRANT_NONE
            && pending->process_slot == 0
            && pending->descriptor == 0
            && pending->open_file == 0
            && pending->vnode == 0
            && pending->reserved == 0
            && pending->endpoint == 0
            && pending->application_offset == 0
            && pending->count == 0
            && pending->enqueue_seq == 0
            && pending->file_offset == 0
            && pending->read_interval == 0
            && pending->async_buf_slot == 0
        )
            ? VFS_CORE_OK
            : VFS_CORE_ERROR_INVARIANT;
    }
#endif
    if (pending->state == VFS_PENDING_MFS_CANCELLED) {
        return (
            pending->process_slot == 0
            && pending->descriptor == 0
            && pending->open_file == 0
            && pending->vnode > 0
            && pending->vnode <= VFS_VNODE_CAPACITY
            && pending->flags <= 1U
            && pending->endpoint == 0
            && pending->reply_token == 0
            && pending->application_grant == GRANT_NONE
            && pending->tty_grant != GRANT_NONE
            && pending->count > 0
            && pending->count <= VFS_TRANSFER_MAX
            && pending->request_id != 0
            && pending->enqueue_seq != 0
            && pending->async_buf_slot < VFS_ASYNC_MFS_SLOTS
            && pending->reserved == 0
        )
            ? VFS_CORE_OK
            : VFS_CORE_ERROR_INVARIANT;
    }
    if (
        !pending_has_process_owner(pending->state)
        || pending->process_slot >= VFS_PROCESS_CAPACITY
        || pending->descriptor >= VFS_DESCRIPTOR_CAPACITY
        || pending->open_file >= VFS_OPEN_FILE_CAPACITY
        || pending->reserved != 0
        || !vfs_endpoint_is_canonical(pending->endpoint)
        || pending->reply_token == 0
        || pending->count == 0
        || pending->count > VFS_TRANSFER_MAX
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (
        pending->state == VFS_PENDING_TTY_READ_WAIT_COMPLETION
        || pending->state == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION
        || pending->state == VFS_PENDING_MFS_READ_ASYNC
        || pending->state == VFS_PENDING_MFS_WRITE_ASYNC
    ) {
        if (pending->request_id == 0) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_pending_slot_owner(
    const struct vfs_state *state,
    const struct vfs_pending_operation *pending
)
{
    const struct vfs_process_record *process;
    const struct vfs_open_file *open_file;

    if (!pending_has_process_owner(pending->state)) {
        return VFS_CORE_OK;
    }
    process = &state->processes[pending->process_slot];
    open_file = &state->open_files[pending->open_file];
    if (
        process->state != VFS_PROCESS_ACTIVE
        || process->endpoint != pending->endpoint
        || process->descriptors[pending->descriptor] != pending->open_file + 1
        || open_file->state != VFS_OPEN_FILE_ACTIVE
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (
        pending->state == VFS_PENDING_MFS_READ_ASYNC
        || pending->state == VFS_PENDING_MFS_WRITE_ASYNC
        || pending->state == VFS_PENDING_MFS_READ_QUEUED
        || pending->state == VFS_PENDING_MFS_WRITE_QUEUED
    ) {
        if (
            open_file->kind != VFS_OBJECT_RAMFS
            || pending->vnode == 0
            || pending->vnode != open_file->vnode
            || pending->vnode > VFS_VNODE_CAPACITY
            || state->vnodes[pending->vnode - 1].state != VFS_VNODE_ACTIVE
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        return VFS_CORE_OK;
    }
    if (open_file->kind != VFS_OBJECT_CONSOLE || pending->vnode != 0) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_pending(
    const struct vfs_state *state
)
{
    size_t active_tty_count = 0;
    size_t queued_tty_count = 0;
    size_t active_mfs_count = 0;
    size_t queued_mfs_count = 0;
    enum vfs_page_owner expected_tty_owner = VFS_PAGE_FREE;
    uint8_t seen_buf_mask = 0U;

    if (
        state->client_page_owner != VFS_PAGE_FREE
        || state->backend_page_owner != VFS_PAGE_FREE
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    for (size_t i = 0; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        const struct vfs_pending_operation *p = &state->pending_ops[i];
        const struct vfs_open_file *open_file = NULL;

        if (
            validate_pending_slot_shape(p) != VFS_CORE_OK
            || validate_pending_slot_owner(state, p) != VFS_CORE_OK
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (p->state == VFS_PENDING_NONE) {
            continue;
        }
        if (pending_has_process_owner(p->state)) {
            open_file = &state->open_files[p->open_file];
        }
        for (size_t j = 0; j < i; ++j) {
            const struct vfs_pending_operation *q = &state->pending_ops[j];

            if (q->state == VFS_PENDING_NONE) {
                continue;
            }
            if (p->reply_token != 0 && p->reply_token == q->reply_token) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            if (
                vfs_pending_is_mfs_active_state(p->state)
                && vfs_pending_is_mfs_active_state(q->state)
                && p->request_id == q->request_id
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
        switch (p->state) {
        case VFS_PENDING_TTY_READ_WAIT_COMPLETION:
            ++active_tty_count;
            expected_tty_owner = VFS_PAGE_TTY_READ;
            if (
                p->application_grant == GRANT_NONE
                || p->tty_grant == GRANT_NONE
                || (open_file->access & VFS_ACCESS_READ) == 0
                || UINT64_MAX - p->application_offset < p->count
                || state->next_tty_request_id != vfs_tty_request_id_successor(p->request_id)
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            break;
        case VFS_PENDING_TTY_WRITE_WAIT_COMPLETION:
            ++active_tty_count;
            expected_tty_owner = VFS_PAGE_TTY_WRITE;
            if (
                p->application_grant != GRANT_NONE
                || p->tty_grant == GRANT_NONE
                || (open_file->access & VFS_ACCESS_WRITE) == 0
                || p->application_offset != 0
                || state->next_tty_request_id != vfs_tty_request_id_successor(p->request_id)
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            break;
        case VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT:
            ++active_tty_count;
            break;
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
        case VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE:
            ++active_tty_count;
            if (state->next_tty_request_id != p->request_id) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            break;
#endif
        case VFS_PENDING_TTY_READ_QUEUED:
            ++queued_tty_count;
            if (
                p->application_grant == GRANT_NONE
                || p->tty_grant != GRANT_NONE
                || (open_file->access & VFS_ACCESS_READ) == 0
                || UINT64_MAX - p->application_offset < p->count
                || p->enqueue_seq == 0
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            break;
        case VFS_PENDING_TTY_WRITE_QUEUED:
            ++queued_tty_count;
            if (
                p->application_grant == GRANT_NONE
                || p->tty_grant != GRANT_NONE
                || (open_file->access & VFS_ACCESS_WRITE) == 0
                || UINT64_MAX - p->application_offset < p->count
                || p->enqueue_seq == 0
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            break;
        case VFS_PENDING_MFS_READ_ASYNC:
            ++active_mfs_count;
            if (
                p->application_grant == GRANT_NONE
                || p->tty_grant == GRANT_NONE
                || (open_file->access & VFS_ACCESS_READ) == 0
                || UINT64_MAX - p->application_offset < p->count
                || p->async_buf_slot >= VFS_ASYNC_MFS_SLOTS
                || (seen_buf_mask & (uint8_t)(1U << p->async_buf_slot)) != 0U
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            seen_buf_mask |= (uint8_t)(1U << p->async_buf_slot);
            break;
        case VFS_PENDING_MFS_WRITE_ASYNC:
            ++active_mfs_count;
            if (
                p->application_grant != GRANT_NONE
                || p->tty_grant == GRANT_NONE
                || (open_file->access & VFS_ACCESS_WRITE) == 0
                || p->async_buf_slot >= VFS_ASYNC_MFS_SLOTS
                || (seen_buf_mask & (uint8_t)(1U << p->async_buf_slot)) != 0U
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            seen_buf_mask |= (uint8_t)(1U << p->async_buf_slot);
            break;
        case VFS_PENDING_MFS_CANCELLED:
            ++active_mfs_count;
            if ((seen_buf_mask & (uint8_t)(1U << p->async_buf_slot)) != 0U) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            seen_buf_mask |= (uint8_t)(1U << p->async_buf_slot);
            break;
        case VFS_PENDING_MFS_READ_QUEUED:
            ++queued_mfs_count;
            if (
                p->application_grant == GRANT_NONE
                || p->tty_grant != GRANT_NONE
                || (open_file->access & VFS_ACCESS_READ) == 0
                || UINT64_MAX - p->application_offset < p->count
                || p->enqueue_seq == 0
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            break;
        case VFS_PENDING_MFS_WRITE_QUEUED:
            ++queued_mfs_count;
            if (
                p->application_grant == GRANT_NONE
                || p->tty_grant != GRANT_NONE
                || (open_file->access & VFS_ACCESS_WRITE) == 0
                || UINT64_MAX - p->application_offset < p->count
                || p->enqueue_seq == 0
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            break;
        case VFS_PENDING_NONE:
            break;
        }
    }
    if (
        active_tty_count > 1
        || (queued_tty_count != 0 && active_tty_count == 0)
        || state->tty_page_owner != expected_tty_owner
        || active_mfs_count != state->async_mfs_inflight
        || seen_buf_mask != state->async_buf_in_use_mask
        || (queued_mfs_count != 0 && active_mfs_count == 0)
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

static bool spawn_descriptor_metadata_is_zero(
    const struct vfs_spawn_transaction *spawn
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

static enum vfs_core_error
validate_trusted_spawn_descriptors(
    const struct vfs_state *state,
    const struct vfs_spawn_transaction *spawn
)
{
    size_t descriptor;

    if (
        spawn->child_root_vnode != 1
        || spawn->child_working_directory_vnode != 1
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    for (
        descriptor = 0;
        descriptor < VFS_DESCRIPTOR_CAPACITY;
        ++descriptor
    ) {
        uint16_t reference =
            spawn->child_descriptors[descriptor];
        const struct vfs_open_file *open_file;
        size_t prior;

        if (descriptor >= 3) {
            if (reference != 0) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        if (
            !vfs_reference_is_valid(
                reference,
                VFS_OPEN_FILE_CAPACITY
            )
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        open_file = &state->open_files[reference - 1];
        if (
            open_file->state != VFS_OPEN_FILE_ACTIVE
            || open_file->kind != VFS_OBJECT_CONSOLE
            || open_file->access
                != (
                    descriptor == 0
                        ? VFS_ACCESS_READ
                        : VFS_ACCESS_WRITE
                )
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        for (prior = 0; prior < descriptor; ++prior) {
            if (
                spawn->child_descriptors[prior] == reference
            ) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error
validate_public_spawn_descriptors(
    const struct vfs_spawn_transaction *spawn,
    const struct spawn_request *decoded,
    const struct vfs_process_record *parent
)
{
    uint16_t expected_descriptors[
        VFS_DESCRIPTOR_CAPACITY
    ];
    size_t descriptor;

    vfs_zero_bytes(expected_descriptors, sizeof(expected_descriptors));

    if (
        spawn->child_root_vnode != parent->root_vnode
        || spawn->child_working_directory_vnode
            != parent->working_directory_vnode
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    for (
        descriptor = 0;
        descriptor < decoded->descriptor_action_count;
        ++descriptor
    ) {
        const struct spawn_descriptor_action *item =
            &decoded->descriptor_actions[descriptor];
        uint16_t reference = parent->descriptors[item->source];

        if (reference == 0) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        expected_descriptors[item->destination] = reference;
    }
    for (
        descriptor = 0;
        descriptor < VFS_DESCRIPTOR_CAPACITY;
        ++descriptor
    ) {
        if (
            spawn->child_descriptors[descriptor]
                != expected_descriptors[descriptor]
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error
validate_hidden_spawn_process(
    const struct vfs_spawn_transaction *spawn,
    const struct vfs_process_record *child
)
{
    size_t descriptor;

    if (
        child->root_vnode != spawn->child_root_vnode
        || child->working_directory_vnode
            != spawn->child_working_directory_vnode
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    for (
        descriptor = 0;
        descriptor < VFS_DESCRIPTOR_CAPACITY;
        ++descriptor
    ) {
        if (
            child->descriptors[descriptor]
                != spawn->child_descriptors[descriptor]
            || child->descriptor_flags[descriptor] != 0
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error
validate_spawn_descriptor_state(
    const struct vfs_state *state,
    const struct spawn_request *decoded,
    const struct vfs_process_record *parent,
    bool hidden_committed
)
{
    const struct vfs_spawn_transaction *spawn =
        &state->spawn;
    const struct vfs_process_record *child = NULL;
    enum vfs_core_error error;

    if (
        spawn->reserved1 != 0
        || spawn->descriptor_token == 0
        || spawn->descriptor_token != state->last_descriptor_token
        || !vfs_reference_is_valid(
            spawn->child_root_vnode,
            VFS_VNODE_CAPACITY
        )
        || !vfs_reference_is_valid(
            spawn->child_working_directory_vnode,
            VFS_VNODE_CAPACITY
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
        return VFS_CORE_ERROR_INVARIANT;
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
            return VFS_CORE_ERROR_INVARIANT;
        }
        child = &state->processes[vfs_endpoint_slot(spawn->child_endpoint)];
        if (
            child->state != VFS_PROCESS_ACTIVE
            || child->endpoint != spawn->child_endpoint
            || child->semantic_pid != spawn->semantic_pid
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    } else if (spawn->child_endpoint != 0) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    error = spawn->trusted_init
        ? validate_trusted_spawn_descriptors(state, spawn)
        : validate_public_spawn_descriptors(
            spawn,
            decoded,
            parent
        );
    if (error != VFS_CORE_OK) {
        return error;
    }
    if (hidden_committed) {
        return validate_hidden_spawn_process(spawn, child);
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_spawn_stage_metadata(
    const struct vfs_state *state,
    struct spawn_request *decoded,
    bool *descriptors_reserved,
    bool *hidden_committed
)
{
    const struct vfs_spawn_transaction *spawn =
        &state->spawn;
    struct spawn_stack_layout stack_layout;

    *hidden_committed =
        spawn->phase == VFS_SPAWN_HIDDEN_COMMITTED;
    *descriptors_reserved =
        spawn->phase == VFS_SPAWN_DESCRIPTORS_PREPARED;
    *descriptors_reserved =
        *descriptors_reserved || *hidden_committed;
    if (
        (
            spawn->phase != VFS_SPAWN_IMAGE_PREPARED
            && !*descriptors_reserved
        )
        || spawn->exec_mount_id >= VFS_MOUNT_CAPACITY
        || state->mounts[spawn->exec_mount_id].kind == VFS_MOUNT_KIND_FREE
        || spawn->child_root_mount_id >= VFS_MOUNT_CAPACITY
        || spawn->child_cwd_mount_id >= VFS_MOUNT_CAPACITY
        || state->mounts[spawn->child_root_mount_id].kind == VFS_MOUNT_KIND_FREE
        || state->mounts[spawn->child_cwd_mount_id].kind == VFS_MOUNT_KIND_FREE
        || (!*descriptors_reserved
            && (spawn->child_root_mount_id != 0U || spawn->child_cwd_mount_id != 0U))
        || spawn->reserved1 != 0
        || spawn->pm_spawn_token == 0
        || spawn->image_token == 0
        || spawn->image_token != state->last_image_token
        || spawn->semantic_pid == 0
        || spawn->request_size < SPAWN_REQUEST_SIZE_MIN
        || spawn->request_size > SPAWN_REQUEST_SIZE_MAX
        || spawn->executable_size == 0
        || spawn->executable_size
            > SPAWN_APP_EXECUTABLE_SIZE_MAX
        || spawn_request_decode(
            state->spawn_request_bytes,
            spawn->request_size,
            decoded
        ) != SPAWN_REQUEST_OK
        || spawn_stack_layout_plan(
            decoded,
            &stack_layout
        ) != SPAWN_STACK_LAYOUT_OK
        || spawn->descriptor_action_count
            != decoded->descriptor_action_count
        || (
            !*descriptors_reserved
            && !spawn_descriptor_metadata_is_zero(spawn)
        )
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    for (
        size_t index = 0;
        index < SPAWN_DESCRIPTOR_ACTION_CAPACITY;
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
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else if (
            !vfs_bytes_are_zero(
                &spawn->descriptor_actions[index],
                sizeof(spawn->descriptor_actions[index])
            )
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_spawn_image_ownership(
    const struct vfs_state *state,
    const struct spawn_request *decoded,
    const struct vfs_process_record **parent
)
{
    const struct vfs_spawn_transaction *spawn =
        &state->spawn;
    const struct vfs_vnode *vnode;
    size_t process_slot;

    if (
        !vfs_reference_is_valid(
            spawn->executable_vnode,
            VFS_VNODE_CAPACITY
        )
        || spawn->executable_grant == 0
        || spawn->executable_grant == GRANT_NONE
        || spawn->request_grant == 0
        || spawn->request_grant == GRANT_NONE
        || spawn->request_grant == spawn->executable_grant
        || vfs_pending_has_grant(state, spawn->executable_grant)
        || vfs_pending_has_grant(state, spawn->request_grant)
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
        return VFS_CORE_ERROR_INVARIANT;
    }
    vnode = &state->vnodes[spawn->executable_vnode - 1];
    if (
        vnode->state != VFS_VNODE_ACTIVE
        || vfs_mode_is_directory(vnode->mode)
        || (
            vnode->mode & RAMFS_MODE_TYPE_MASK
        ) != RAMFS_MODE_REGULAR
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (spawn->trusted_init) {
        if (
            spawn->parent_endpoint != 0
            || state->spawn_request_bytes[decoded->path.offset]
                != '/'
            || decoded->descriptor_action_count != 0
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    } else {
        if (!vfs_endpoint_is_canonical(spawn->parent_endpoint)) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (
            !vfs_find_process(
                state,
                spawn->parent_endpoint,
                &process_slot
            )
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        *parent = &state->processes[process_slot];
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_spawn(
    const struct vfs_state *state
)
{
    const struct vfs_spawn_transaction *spawn =
        &state->spawn;
    const struct vfs_process_record *parent = NULL;
    struct spawn_request decoded;
    bool descriptors_reserved;
    bool hidden_committed;

    if (spawn->phase == VFS_SPAWN_IDLE) {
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
            ? VFS_CORE_OK
            : VFS_CORE_ERROR_INVARIANT;
    }
    if (
        validate_spawn_stage_metadata(
            state,
            &decoded,
            &descriptors_reserved,
            &hidden_committed
        ) != VFS_CORE_OK
        || validate_spawn_image_ownership(
            state,
            &decoded,
            &parent
        ) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (!descriptors_reserved) {
        return VFS_CORE_OK;
    }
    return validate_spawn_descriptor_state(
        state,
        &decoded,
        parent,
        hidden_committed
    );
}

enum vfs_core_error vfs_state_initialize(
    struct vfs_state *state,
    endpoint_t self_endpoint,
    endpoint_t vm_endpoint,
    endpoint_t pm_endpoint,
    endpoint_t ramfs_endpoint,
    endpoint_t tty_endpoint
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
        return VFS_CORE_ERROR_ARGUMENT;
    }
    vfs_zero_bytes(state, sizeof(*state));
    state->initialization_magic = VFS_INITIALIZATION_MAGIC;
    state->phase = VFS_PHASE_READY_UNMOUNTED;
    state->self_endpoint = self_endpoint;
    state->vm_endpoint = vm_endpoint;
    state->pm_endpoint = pm_endpoint;
    state->ramfs_endpoint = ramfs_endpoint;
    state->tty_endpoint = tty_endpoint;
    state->next_tty_request_id = 1;
    state->next_pending_seq = 1;
    state->next_mfs_async_id = 1;
    return VFS_CORE_OK;
}

static enum vfs_core_error validate_state_core(
    const struct vfs_state *state
)
{
    if (state == NULL) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    if (!vfs_state_header_is_valid(state)) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (state->phase == VFS_PHASE_READY_UNMOUNTED) {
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
#if MICROS_VFS_BUILTIN_SECONDARY_FS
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
#endif
            || !vfs_bytes_are_zero(
                state->vdisks,
                sizeof(state->vdisks)
            )
            || !vfs_bytes_are_zero(
                state->parts,
                sizeof(state->parts)
            )
            || !vfs_bytes_are_zero(
                state->pending_ops,
                sizeof(state->pending_ops)
            )
            || state->last_image_token != 0
            || state->last_descriptor_token != 0
            || !vfs_bytes_are_zero(
                &state->spawn,
                sizeof(state->spawn)
            )
            || state->client_page_owner != VFS_PAGE_FREE
            || state->backend_page_owner != VFS_PAGE_FREE
            || state->tty_page_owner != VFS_PAGE_FREE
            || state->async_mfs_inflight != 0
            || state->async_buf_in_use_mask != 0
            || !vfs_bytes_are_zero(
                state->spawn_request_bytes,
                sizeof(state->spawn_request_bytes)
            )
            || !vfs_bytes_are_zero(
                state->spawn_executable_bytes,
                sizeof(state->spawn_executable_bytes)
            )
        ) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        return VFS_CORE_OK;
    }
    if (
        validate_processes(state) != VFS_CORE_OK
        || validate_open_files(state) != VFS_CORE_OK
        || !vfs_mount_state_is_valid(state)
        || validate_vnodes(state) != VFS_CORE_OK
        || validate_pending(state) != VFS_CORE_OK
        || validate_spawn(state) != VFS_CORE_OK
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_state_validate(const struct vfs_state *state)
{
    enum vfs_core_error error = validate_state_core(state);

    if (error == VFS_CORE_OK
        && (!vfs_pipe_state_is_valid(state) || !vfs_pty_state_is_valid(state)
            || !vfs_flock_state_is_valid(state) || !vfs_poll_state_is_valid(state)
            || !vfs_socket_state_is_valid(state) || !vfs_blk_state_is_valid(state)
            || !vfs_sandbox_validate_state(state))) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return error;
}
