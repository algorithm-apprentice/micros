#include "servers/vfs/vfs_internal.h"

#include "lib/vfs/vfs_protocol.h"

#include <stddef.h>
#include <stdint.h>

bool vfs_application_type_is_known(uint32_t type)
{
    switch (type) {
    case VFS_MESSAGE_OPEN:
    case VFS_MESSAGE_CLOSE:
    case VFS_MESSAGE_READ:
    case VFS_MESSAGE_WRITE:
    case VFS_MESSAGE_GETDENTS:
    case VFS_MESSAGE_MKDIR:
    case VFS_MESSAGE_CHDIR:
    case VFS_MESSAGE_CHROOT:
    case VFS_MESSAGE_MOUNT:
    case VFS_MESSAGE_UMOUNT:
    case VFS_MESSAGE_SWAPON:
    case VFS_MESSAGE_SWAPOFF:
    case VFS_MESSAGE_BLKCTL:
    case VFS_MESSAGE_UNVEIL:
    case VFS_MESSAGE_PIPE:
    case VFS_MESSAGE_DUP:
    case VFS_MESSAGE_DUP2:
    case VFS_MESSAGE_FCNTL:
    case VFS_MESSAGE_LSEEK:
    case VFS_MESSAGE_FSTAT:
    case VFS_MESSAGE_STAT:
    case VFS_MESSAGE_UNLINK:
    case VFS_MESSAGE_RMDIR:
    case VFS_MESSAGE_RENAME:
    case VFS_MESSAGE_TRUNCATE:
    case VFS_MESSAGE_FTRUNCATE:
    case VFS_MESSAGE_LINK:
    case VFS_MESSAGE_MKFIFO:
    case VFS_MESSAGE_FSYNC:
    case VFS_MESSAGE_UMASK:
    case VFS_MESSAGE_CHMOD:
    case VFS_MESSAGE_FCHMOD:
    case VFS_MESSAGE_CHOWN:
    case VFS_MESSAGE_FCHOWN:
    case VFS_MESSAGE_ACCESS:
    case VFS_MESSAGE_TTY_IOCTL:
    case VFS_MESSAGE_SYMLINK:
    case VFS_MESSAGE_READLINK:
    case VFS_MESSAGE_FLOCK:
    case VFS_MESSAGE_POLL:
    case VFS_MESSAGE_MAP_IO:
    case VFS_MESSAGE_SOCKET:
    case VFS_MESSAGE_SYNC:
    case VFS_MESSAGE_STATVFS:
    case VFS_MESSAGE_FSTATVFS:
    case VFS_MESSAGE_FCHDIR:
    case VFS_MESSAGE_UTIMENS:
    case VFS_MESSAGE_FUTIMENS:
        return true;
    default:
        return false;
    }
}

enum vfs_core_error vfs_mount(
    struct vfs_state *state,
    const struct vfs_io *io
)
{
    enum vfs_core_error error;

    if (
        state == NULL
        || io == NULL
        || io->ramfs_call == NULL
        || !vfs_state_header_is_valid(state)
        || state->phase != VFS_PHASE_READY_UNMOUNTED
    ) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_namespace_mount(state, io);
    if (error != VFS_CORE_OK) {
        return error;
    }
    if (state->phase != VFS_PHASE_MOUNTED) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_attach_console(
    struct vfs_state *state,
    endpoint_t endpoint,
    uint16_t root_vnode,
    enum vfs_trusted_result *result
)
{
    enum vfs_core_error error;
    enum vfs_trusted_result transition_result;

    if (
        state == NULL
        || result == NULL
        || !vfs_endpoint_is_canonical(endpoint)
        || endpoint == state->self_endpoint
        || endpoint == state->vm_endpoint
        || endpoint == state->pm_endpoint
        || endpoint == state->ramfs_endpoint
        || endpoint == state->tty_endpoint
        || root_vnode >= VFS_VNODE_CAPACITY
        || !vfs_state_header_is_valid(state)
        || state->phase != VFS_PHASE_MOUNTED
    ) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_process_attach_console(
        state,
        endpoint,
        root_vnode,
        &transition_result
    );
    if (error != VFS_CORE_OK) {
        return error;
    }
    *result = transition_result;
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_share_descriptor(
    struct vfs_state *state,
    endpoint_t source_endpoint,
    uint32_t source_descriptor,
    endpoint_t destination_endpoint,
    uint32_t destination_descriptor,
    enum vfs_trusted_result *result
)
{
    enum vfs_core_error error;
    enum vfs_trusted_result transition_result;

    if (
        state == NULL
        || result == NULL
        || !vfs_endpoint_is_canonical(source_endpoint)
        || !vfs_endpoint_is_canonical(destination_endpoint)
        || source_descriptor >= VFS_DESCRIPTOR_CAPACITY
        || destination_descriptor >= VFS_DESCRIPTOR_CAPACITY
        || !vfs_state_header_is_valid(state)
        || state->phase != VFS_PHASE_MOUNTED
    ) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_process_share_descriptor(
        state,
        source_endpoint,
        source_descriptor,
        destination_endpoint,
        destination_descriptor,
        &transition_result
    );
    if (error != VFS_CORE_OK) {
        return error;
    }
    *result = transition_result;
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_detach(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    enum vfs_trusted_result *result
)
{
    enum vfs_core_error error;
    enum vfs_trusted_result transition_result;

    if (
        state == NULL
        || io == NULL
        || io->ramfs_call == NULL
        || result == NULL
        || !vfs_endpoint_is_canonical(endpoint)
        || !vfs_state_header_is_valid(state)
        || state->phase != VFS_PHASE_MOUNTED
    ) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_process_detach(
        state,
        endpoint,
        io,
        &transition_result
    );
    if (error != VFS_CORE_OK) {
        return error;
    }
    if (!vfs_state_header_is_valid(state)) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    *result = transition_result;
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_handle_tty_notification(
    struct vfs_state *state,
    uint64_t events,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    if (
        state == NULL
        || io == NULL
        || action == NULL
        || events == 0
        || (
            events
                & ~(
                    TTY_EVENT_COMPLETION
                    | TTY_EVENT_WRITABLE
                    | TTY_EVENT_SIGNAL_MASK
                )
        ) != 0
        || !vfs_state_header_is_valid(state)
    ) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    return vfs_console_handle_notification(
        state,
        events,
        io,
        action
    );
}

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
enum vfs_core_error vfs_begin_test_drain(
    struct vfs_state *state,
    endpoint_t endpoint,
    uint64_t reply_token,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    size_t process_slot;

    if (
        state == NULL
        || io == NULL
        || action == NULL
        || reply_token == 0
        || !vfs_endpoint_is_canonical(endpoint)
        || !vfs_state_header_is_valid(state)
        || !vfs_find_process(state, endpoint, &process_slot)
    ) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    (void)process_slot;
    vfs_zero_bytes(action, sizeof(*action));
    return vfs_console_begin_test_drain(
        state,
        reply_token,
        io,
        action
    );
}
#endif

enum vfs_core_error vfs_handle_control(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
)
{
    enum vfs_core_error error;

    if (
        state == NULL
        || request == NULL
        || action == NULL
        || !vfs_state_header_is_valid(state)
    ) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    vfs_zero_bytes(action, sizeof(*action));
    if (
        request->source != state->pm_endpoint
        || request->reply_token == 0
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (request->command == VFS_CONTROL_PREPARE_IMAGE) {
        error = vfs_spawn_prepare_image(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == VFS_CONTROL_RELEASE_IMAGE
    ) {
        error = vfs_spawn_release_image(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command
            == VFS_CONTROL_PREPARE_DESCRIPTORS
    ) {
        error = vfs_spawn_prepare_descriptors(
            state,
            request,
            action
        );
    } else if (
        request->command
            == VFS_CONTROL_ABORT_DESCRIPTORS
    ) {
        error = vfs_spawn_abort_descriptors(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == VFS_CONTROL_COMMIT_HIDDEN
    ) {
        error = vfs_spawn_commit_hidden(
            state,
            request,
            action
        );
    } else if (
        request->command == VFS_CONTROL_REVERT_HIDDEN
    ) {
        error = vfs_spawn_revert_hidden(
            state,
            request,
            action
        );
    } else if (
        request->command == VFS_CONTROL_EXIT_PROCESS
    ) {
        error = vfs_process_exit(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == VFS_CONTROL_EXEC_COMMIT
    ) {
        error = vfs_spawn_exec_commit(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == VFS_CONTROL_FORK_PROCESS
    ) {
        error = vfs_spawn_fork_process(
            state,
            request,
            action
        );
    } else if (
        request->command == VFS_CONTROL_INTERRUPT_PROCESS
    ) {
        error = vfs_process_interrupt(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == VFS_CONTROL_CHECK_TTY
    ) {
        error = vfs_process_check_tty(
            state,
            request,
            action
        );
    } else if (
        request->command == VFS_CONTROL_SYNC_JOB_STATE
    ) {
        error = vfs_process_sync_job_state(
            state,
            request,
            action
        );
    } else if (
        request->command == VFS_CONTROL_POP_BG_TTIN
    ) {
        error = vfs_process_pop_bg_ttin(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == VFS_CONTROL_SYNC_CRED
    ) {
        error = vfs_cred_handle_sync(
            state,
            request,
            action
        );
    } else if (request->command == VFS_CONTROL_PTY_JOB) {
        error = vfs_pty_job(state, request, action);
    } else if (request->command == VFS_CONTROL_WRITE_CORE) {
        error = vfs_namespace_write_core(state, request, io, action);
    } else if (request->command == VFS_CONTROL_QUIESCE) {
        error = vfs_namespace_handle_quiesce(state, request, io, action);
    } else if (request->command == VFS_CONTROL_SYNC_CLOCK) {
        error = vfs_cred_handle_sync_clock(state, request, action);
    } else if (request->command == VFS_CONTROL_SYNC_RLIMIT) {
        error = vfs_cred_handle_sync_rlimit(state, request, action);
    } else if (request->command == VFS_CONTROL_SYNC_SANDBOX) {
        error = vfs_sandbox_handle_sync(state, request, action);
    } else if (request->command == VFS_CONTROL_SYNC_CONTAINER) {
        error = vfs_container_handle_sync(state, request, io, action);
    } else {
        vfs_prepare_control_result(
            request,
            VFS_CONTROL_RESULT_STATE,
            action
        );
        error = VFS_CORE_OK;
    }
    return error;
}

static enum vfs_core_error prepare_application_request(
    struct vfs_state *state,
    const struct vfs_request *request,
    size_t *process_slot,
    struct vfs_result_action *action
)
{
    if (request->reply_token == 0) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (!vfs_application_type_is_known(request->type)) {
        vfs_prepare_result(
            request,
            VFS_RESULT_BAD_TYPE,
            action
        );
        return VFS_CORE_OK;
    }
    if (request->version != VFS_PROTOCOL_VERSION) {
        vfs_prepare_result(
            request,
            VFS_RESULT_BAD_VERSION,
            action
        );
        return VFS_CORE_OK;
    }
    if (!vfs_request_flags_are_valid(request->type, request->flags)
        || ((request->flags & VFS_READ_FLAG_DEADLINE) == 0) != (request->read_deadline == 0)
        || (request->read_deadline == 0 && request->read_interval != 0)
        || ((request->flags & VFS_PATH_AT_DIRFD) == 0 && request->dirfd != 0)
        || ((request->flags & VFS_PATH_AT_DIRFD2) == 0 && request->dirfd2 != 0)) {
        vfs_prepare_result(
            request,
            VFS_RESULT_MALFORMED,
            action
        );
        return VFS_CORE_OK;
    }
    if (
        !vfs_endpoint_is_canonical(request->source)
        || !vfs_find_process(
            state,
            request->source,
            process_slot
        )
    ) {
        vfs_prepare_result(
            request,
            VFS_RESULT_CALLER,
            action
        );
        return VFS_CORE_OK;
    }
    if (state->phase != VFS_PHASE_MOUNTED) {
        vfs_prepare_result(
            request,
            VFS_RESULT_STATE,
            action
        );
        return VFS_CORE_OK;
    }
    if ((state->shutdown_flags & VFS_SHUTDOWN_UNMOUNTED) != 0) {
        if (
            request->type != VFS_MESSAGE_SYNC
            && request->type != VFS_MESSAGE_CLOSE
        ) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            return VFS_CORE_OK;
        }
    }
    if ((state->shutdown_flags & VFS_SHUTDOWN_QUIESCING) != 0) {
        bool mutating =
            (request->type == VFS_MESSAGE_OPEN
             && (request->open_flags
                 & (VFS_OPEN_WRITE | VFS_OPEN_CREATE | VFS_OPEN_TRUNC)) != 0)
            || request->type == VFS_MESSAGE_MKDIR
            || request->type == VFS_MESSAGE_UNLINK
            || request->type == VFS_MESSAGE_RMDIR
            || request->type == VFS_MESSAGE_RENAME
            || request->type == VFS_MESSAGE_LINK
            || request->type == VFS_MESSAGE_TRUNCATE
            || request->type == VFS_MESSAGE_FTRUNCATE
            || request->type == VFS_MESSAGE_MKFIFO
            || request->type == VFS_MESSAGE_CHMOD
            || request->type == VFS_MESSAGE_FCHMOD
            || request->type == VFS_MESSAGE_CHOWN
            || request->type == VFS_MESSAGE_FCHOWN
            || request->type == VFS_MESSAGE_SYMLINK
            || request->type == VFS_MESSAGE_UTIMENS
            || request->type == VFS_MESSAGE_FUTIMENS
            || request->type == VFS_MESSAGE_MOUNT
            || request->type == VFS_MESSAGE_UMOUNT
            || request->type == VFS_MESSAGE_SWAPON
            || request->type == VFS_MESSAGE_SWAPOFF;

        if (mutating) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            return VFS_CORE_OK;
        }
    }
    if (state->processes[*process_slot].waiter_kind != VFS_WAITER_NONE) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error dispatch_application_request(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    if (state->userfs_mount_mask != 0U) {
        enum vfs_core_error ufs_err = VFS_CORE_OK;

        if (vfs_userfs_try_handle_request(state, process_slot, request, io, action, &ufs_err)) {
            return ufs_err;
        }
    }
    switch (request->type) {
    case VFS_MESSAGE_OPEN:
        return vfs_namespace_handle_open(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_CLOSE:
        return vfs_io_handle_close(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_READ:
    case VFS_MESSAGE_WRITE:
    case VFS_MESSAGE_GETDENTS:
        return vfs_io_handle_transfer(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_MKDIR:
        return vfs_namespace_handle_mkdir(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_CHDIR:
        return vfs_namespace_handle_chdir(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_CHROOT:
        return vfs_namespace_handle_chroot(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_MOUNT:
        return vfs_mount_handle_mount(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_UMOUNT:
        return vfs_mount_handle_umount(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_SWAPON:
        return vfs_mount_handle_swapon(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_SWAPOFF:
        return vfs_mount_handle_swapoff(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_BLKCTL:
        return vfs_blk_handle_blkctl(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_UNVEIL:
        return vfs_sandbox_handle_unveil(
            state,
            process_slot,
            request,
            io,
            action
        );
    case VFS_MESSAGE_STAT:
        return vfs_namespace_handle_stat(state, process_slot, request, io, action);
    case VFS_MESSAGE_UNLINK:
    case VFS_MESSAGE_RMDIR:
        return vfs_namespace_handle_unlink_or_rmdir(state, process_slot, request, io, action);
    case VFS_MESSAGE_RENAME:
        return vfs_namespace_handle_rename(state, process_slot, request, io, action);
    case VFS_MESSAGE_LINK:
        return vfs_namespace_handle_link(state, process_slot, request, io, action);
    case VFS_MESSAGE_TRUNCATE:
        return vfs_namespace_handle_truncate(state, process_slot, request, io, action);
    case VFS_MESSAGE_MKFIFO:
        return vfs_namespace_handle_mkfifo(state, process_slot, request, io, action);
    case VFS_MESSAGE_PIPE:
        return vfs_descriptor_handle_pipe(state, process_slot, request, action);
    case VFS_MESSAGE_DUP:
    case VFS_MESSAGE_DUP2:
    case VFS_MESSAGE_FCNTL:
    case VFS_MESSAGE_LSEEK:
    case VFS_MESSAGE_FSTAT:
    case VFS_MESSAGE_FTRUNCATE:
    case VFS_MESSAGE_FSYNC:
    case VFS_MESSAGE_FSTATVFS:
    case VFS_MESSAGE_FCHDIR:
        return vfs_descriptor_handle_request(state, process_slot, request, io, action);
    case VFS_MESSAGE_UMASK:
        return vfs_cred_handle_umask(state, process_slot, request, action);
    case VFS_MESSAGE_CHMOD:
    case VFS_MESSAGE_FCHMOD:
        return vfs_cred_handle_chmod(state, process_slot, request, io, action);
    case VFS_MESSAGE_CHOWN:
    case VFS_MESSAGE_FCHOWN:
        return vfs_cred_handle_chown(state, process_slot, request, io, action);
    case VFS_MESSAGE_ACCESS:
        return vfs_cred_handle_access(state, process_slot, request, io, action);
    case VFS_MESSAGE_UTIMENS:
    case VFS_MESSAGE_FUTIMENS:
        return vfs_cred_handle_utimens(state, process_slot, request, io, action);
    case VFS_MESSAGE_TTY_IOCTL:
        return vfs_tty_handle_ioctl(state, process_slot, request, io, false, action);
    case VFS_MESSAGE_SYMLINK:
        return vfs_namespace_handle_symlink(state, process_slot, request, io, action);
    case VFS_MESSAGE_READLINK:
        return vfs_namespace_handle_readlink(state, process_slot, request, io, action);
    case VFS_MESSAGE_FLOCK:
        return vfs_flock_handle(state, process_slot, request, io, action);
    case VFS_MESSAGE_POLL:
        return vfs_poll_handle(state, process_slot, request, io, action);
    case VFS_MESSAGE_MAP_IO:
        return vfs_io_handle_map_io(state, process_slot, request, io, action);
    case VFS_MESSAGE_SOCKET:
        return vfs_socket_handle(state, process_slot, request, io, action);
    case VFS_MESSAGE_SYNC:
        return vfs_namespace_handle_sync(state, request, io, action);
    case VFS_MESSAGE_STATVFS:
        return vfs_namespace_handle_statvfs(state, process_slot, request, io, action);
    default:
        return VFS_CORE_ERROR_INVARIANT;
    }
}

enum vfs_core_error vfs_handle_request(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    size_t process_slot;
    enum vfs_core_error error;

    if (
        state == NULL
        || request == NULL
        || action == NULL
        || !vfs_state_header_is_valid(state)
    ) {
        return VFS_CORE_ERROR_ARGUMENT;
    }
    vfs_zero_bytes(action, sizeof(*action));
    error = prepare_application_request(
        state,
        request,
        &process_slot,
        action
    );
    if (
        error != VFS_CORE_OK
        || action->active
    ) {
        return error;
    }
    if (!vfs_sandbox_check_request(state, process_slot, request, io, action)) {
        state->active_unveil_req = 0U;
        state->active_sandbox_flags = 0U;
        return VFS_CORE_OK;
    }
    error = dispatch_application_request(
        state,
        process_slot,
        request,
        io,
        action
    );
    state->active_unveil_req = 0U;
    state->active_sandbox_flags = 0U;
    return error;
}
