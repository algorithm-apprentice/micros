#include "servers/vfs/vfs_internal.h"

#include "lib/vfs/vfs_protocol.h"

#include <stddef.h>
#include <stdint.h>

bool micros_vfs_application_type_is_known(uint32_t type)
{
    switch (type) {
    case MICROS_VFS_MESSAGE_OPEN:
    case MICROS_VFS_MESSAGE_CLOSE:
    case MICROS_VFS_MESSAGE_READ:
    case MICROS_VFS_MESSAGE_WRITE:
    case MICROS_VFS_MESSAGE_GETDENTS:
    case MICROS_VFS_MESSAGE_MKDIR:
    case MICROS_VFS_MESSAGE_CHDIR:
    case MICROS_VFS_MESSAGE_CHROOT:
    case MICROS_VFS_MESSAGE_MOUNT:
    case MICROS_VFS_MESSAGE_UMOUNT:
    case MICROS_VFS_MESSAGE_SWAPON:
    case MICROS_VFS_MESSAGE_SWAPOFF:
    case MICROS_VFS_MESSAGE_BLKCTL:
    case MICROS_VFS_MESSAGE_UNVEIL:
    case MICROS_VFS_MESSAGE_PIPE:
    case MICROS_VFS_MESSAGE_DUP:
    case MICROS_VFS_MESSAGE_DUP2:
    case MICROS_VFS_MESSAGE_FCNTL:
    case MICROS_VFS_MESSAGE_LSEEK:
    case MICROS_VFS_MESSAGE_FSTAT:
    case MICROS_VFS_MESSAGE_STAT:
    case MICROS_VFS_MESSAGE_UNLINK:
    case MICROS_VFS_MESSAGE_RMDIR:
    case MICROS_VFS_MESSAGE_RENAME:
    case MICROS_VFS_MESSAGE_TRUNCATE:
    case MICROS_VFS_MESSAGE_FTRUNCATE:
    case MICROS_VFS_MESSAGE_LINK:
    case MICROS_VFS_MESSAGE_MKFIFO:
    case MICROS_VFS_MESSAGE_FSYNC:
    case MICROS_VFS_MESSAGE_UMASK:
    case MICROS_VFS_MESSAGE_CHMOD:
    case MICROS_VFS_MESSAGE_FCHMOD:
    case MICROS_VFS_MESSAGE_CHOWN:
    case MICROS_VFS_MESSAGE_FCHOWN:
    case MICROS_VFS_MESSAGE_ACCESS:
    case MICROS_VFS_MESSAGE_TTY_IOCTL:
    case MICROS_VFS_MESSAGE_SYMLINK:
    case MICROS_VFS_MESSAGE_READLINK:
    case MICROS_VFS_MESSAGE_FLOCK:
    case MICROS_VFS_MESSAGE_POLL:
    case MICROS_VFS_MESSAGE_MAP_IO:
    case MICROS_VFS_MESSAGE_SOCKET:
    case MICROS_VFS_MESSAGE_SYNC:
    case MICROS_VFS_MESSAGE_STATVFS:
    case MICROS_VFS_MESSAGE_FSTATVFS:
    case MICROS_VFS_MESSAGE_FCHDIR:
    case MICROS_VFS_MESSAGE_UTIMENS:
    case MICROS_VFS_MESSAGE_FUTIMENS:
        return true;
    default:
        return false;
    }
}

enum micros_vfs_core_error micros_vfs_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
)
{
    enum micros_vfs_core_error error;

    if (
        state == NULL
        || io == NULL
        || io->ramfs_call == NULL
        || !vfs_state_header_is_valid(state)
        || state->phase != MICROS_VFS_PHASE_READY_UNMOUNTED
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_namespace_mount(state, io);
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (
        !vfs_state_header_is_valid(state)
        || state->phase != MICROS_VFS_PHASE_MOUNTED
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error micros_vfs_attach_console(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    uint16_t root_vnode,
    enum micros_vfs_trusted_result *result
)
{
    enum micros_vfs_core_error error;
    enum micros_vfs_trusted_result transition_result;

    if (
        state == NULL
        || result == NULL
        || !vfs_endpoint_is_canonical(endpoint)
        || endpoint == state->self_endpoint
        || endpoint == state->vm_endpoint
        || endpoint == state->pm_endpoint
        || endpoint == state->ramfs_endpoint
        || endpoint == state->tty_endpoint
        || root_vnode >= MICROS_VFS_VNODE_CAPACITY
        || !vfs_state_header_is_valid(state)
        || state->phase != MICROS_VFS_PHASE_MOUNTED
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_process_attach_console(
        state,
        endpoint,
        root_vnode,
        &transition_result
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (!vfs_state_header_is_valid(state)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = transition_result;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error micros_vfs_share_descriptor(
    struct micros_vfs_state *state,
    micros_endpoint_t source_endpoint,
    uint32_t source_descriptor,
    micros_endpoint_t destination_endpoint,
    uint32_t destination_descriptor,
    enum micros_vfs_trusted_result *result
)
{
    enum micros_vfs_core_error error;
    enum micros_vfs_trusted_result transition_result;

    if (
        state == NULL
        || result == NULL
        || !vfs_endpoint_is_canonical(source_endpoint)
        || !vfs_endpoint_is_canonical(destination_endpoint)
        || source_descriptor >= MICROS_VFS_DESCRIPTOR_CAPACITY
        || destination_descriptor >= MICROS_VFS_DESCRIPTOR_CAPACITY
        || !vfs_state_header_is_valid(state)
        || state->phase != MICROS_VFS_PHASE_MOUNTED
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_process_share_descriptor(
        state,
        source_endpoint,
        source_descriptor,
        destination_endpoint,
        destination_descriptor,
        &transition_result
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (!vfs_state_header_is_valid(state)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = transition_result;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error micros_vfs_detach(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    enum micros_vfs_trusted_result *result
)
{
    enum micros_vfs_core_error error;
    enum micros_vfs_trusted_result transition_result;

    if (
        state == NULL
        || io == NULL
        || io->ramfs_call == NULL
        || result == NULL
        || !vfs_endpoint_is_canonical(endpoint)
        || !vfs_state_header_is_valid(state)
        || state->phase != MICROS_VFS_PHASE_MOUNTED
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_process_detach(
        state,
        endpoint,
        io,
        &transition_result
    );
    if (error != MICROS_VFS_CORE_OK) {
        return error;
    }
    if (!vfs_state_header_is_valid(state)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = transition_result;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error micros_vfs_handle_tty_notification(
    struct micros_vfs_state *state,
    uint64_t events,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_core_error error;

    if (
        state == NULL
        || io == NULL
        || action == NULL
        || events == 0
        || (
            events
                & ~(
                    MICROS_TTY_EVENT_COMPLETION
                    | MICROS_TTY_EVENT_WRITABLE
                    | MICROS_TTY_EVENT_SIGNAL_MASK
                )
        ) != 0
        || !vfs_state_header_is_valid(state)
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    error = vfs_console_handle_notification(
        state,
        events,
        io,
        action
    );
    if (
        error == MICROS_VFS_CORE_OK
        && !vfs_state_header_is_valid(state)
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return error;
}

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
enum micros_vfs_core_error micros_vfs_begin_test_drain(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    uint64_t reply_token,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    enum micros_vfs_core_error error;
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
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    (void)process_slot;
    vfs_zero_bytes(action, sizeof(*action));
    error = vfs_console_begin_test_drain(
        state,
        reply_token,
        io,
        action
    );
    if (
        error == MICROS_VFS_CORE_OK
        && !vfs_state_header_is_valid(state)
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return error;
}
#endif

enum micros_vfs_core_error micros_vfs_handle_control(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    enum micros_vfs_core_error error;

    if (
        state == NULL
        || request == NULL
        || action == NULL
        || !vfs_state_header_is_valid(state)
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    vfs_zero_bytes(action, sizeof(*action));
    if (
        request->source != state->pm_endpoint
        || request->reply_token == 0
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (request->command == MICROS_VFS_CONTROL_PREPARE_IMAGE) {
        error = vfs_spawn_prepare_image(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_RELEASE_IMAGE
    ) {
        error = vfs_spawn_release_image(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command
            == MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS
    ) {
        error = vfs_spawn_prepare_descriptors(
            state,
            request,
            action
        );
    } else if (
        request->command
            == MICROS_VFS_CONTROL_ABORT_DESCRIPTORS
    ) {
        error = vfs_spawn_abort_descriptors(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_COMMIT_HIDDEN
    ) {
        error = vfs_spawn_commit_hidden(
            state,
            request,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_REVERT_HIDDEN
    ) {
        error = vfs_spawn_revert_hidden(
            state,
            request,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_EXIT_PROCESS
    ) {
        error = vfs_process_exit(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_EXEC_COMMIT
    ) {
        error = vfs_spawn_exec_commit(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_FORK_PROCESS
    ) {
        error = vfs_spawn_fork_process(
            state,
            request,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_INTERRUPT_PROCESS
    ) {
        error = vfs_process_interrupt(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_CHECK_TTY
    ) {
        error = vfs_process_check_tty(
            state,
            request,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_SYNC_JOB_STATE
    ) {
        error = vfs_process_sync_job_state(
            state,
            request,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_POP_BG_TTIN
    ) {
        error = vfs_process_pop_bg_ttin(
            state,
            request,
            io,
            action
        );
    } else if (
        request->command == MICROS_VFS_CONTROL_SYNC_CRED
    ) {
        error = vfs_cred_handle_sync(
            state,
            request,
            action
        );
    } else if (request->command == MICROS_VFS_CONTROL_PTY_JOB) {
        error = vfs_pty_job(state, request, action);
    } else if (request->command == MICROS_VFS_CONTROL_WRITE_CORE) {
        error = vfs_namespace_write_core(state, request, io, action);
    } else if (request->command == MICROS_VFS_CONTROL_QUIESCE) {
        error = vfs_namespace_handle_quiesce(state, request, io, action);
    } else if (request->command == MICROS_VFS_CONTROL_SYNC_CLOCK) {
        error = vfs_cred_handle_sync_clock(state, request, action);
    } else if (request->command == MICROS_VFS_CONTROL_SYNC_RLIMIT) {
        error = vfs_cred_handle_sync_rlimit(state, request, action);
    } else if (request->command == MICROS_VFS_CONTROL_SYNC_SANDBOX) {
        error = vfs_sandbox_handle_sync(state, request, action);
    } else if (request->command == MICROS_VFS_CONTROL_SYNC_CONTAINER) {
        error = vfs_container_handle_sync(state, request, io, action);
    } else {
        vfs_prepare_control_result(
            request,
            MICROS_VFS_CONTROL_RESULT_STATE,
            action
        );
        error = MICROS_VFS_CORE_OK;
    }
    if (
        error == MICROS_VFS_CORE_OK
        && !vfs_state_header_is_valid(state)
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return error;
}

static enum micros_vfs_core_error prepare_application_request(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    size_t *process_slot,
    struct micros_vfs_result_action *action
)
{
    if (request->reply_token == 0) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (!micros_vfs_application_type_is_known(request->type)) {
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_BAD_TYPE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (request->version != MICROS_VFS_PROTOCOL_VERSION) {
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_BAD_VERSION,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (!micros_vfs_request_flags_are_valid(request->type, request->flags)
        || ((request->flags & MICROS_VFS_READ_FLAG_DEADLINE) == 0) != (request->read_deadline == 0)
        || (request->read_deadline == 0 && request->read_interval != 0)
        || ((request->flags & MICROS_VFS_PATH_AT_DIRFD) == 0 && request->dirfd != 0)
        || ((request->flags & MICROS_VFS_PATH_AT_DIRFD2) == 0 && request->dirfd2 != 0)) {
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_MALFORMED,
            action
        );
        return MICROS_VFS_CORE_OK;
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
            MICROS_VFS_RESULT_CALLER,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if (state->phase != MICROS_VFS_PHASE_MOUNTED) {
        vfs_prepare_result(
            request,
            MICROS_VFS_RESULT_STATE,
            action
        );
        return MICROS_VFS_CORE_OK;
    }
    if ((state->shutdown_flags & MICROS_VFS_SHUTDOWN_UNMOUNTED) != 0) {
        if (
            request->type != MICROS_VFS_MESSAGE_SYNC
            && request->type != MICROS_VFS_MESSAGE_CLOSE
        ) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    if ((state->shutdown_flags & MICROS_VFS_SHUTDOWN_QUIESCING) != 0) {
        bool mutating =
            (request->type == MICROS_VFS_MESSAGE_OPEN
             && (request->open_flags
                 & (MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_TRUNC)) != 0)
            || request->type == MICROS_VFS_MESSAGE_MKDIR
            || request->type == MICROS_VFS_MESSAGE_UNLINK
            || request->type == MICROS_VFS_MESSAGE_RMDIR
            || request->type == MICROS_VFS_MESSAGE_RENAME
            || request->type == MICROS_VFS_MESSAGE_LINK
            || request->type == MICROS_VFS_MESSAGE_TRUNCATE
            || request->type == MICROS_VFS_MESSAGE_FTRUNCATE
            || request->type == MICROS_VFS_MESSAGE_MKFIFO
            || request->type == MICROS_VFS_MESSAGE_CHMOD
            || request->type == MICROS_VFS_MESSAGE_FCHMOD
            || request->type == MICROS_VFS_MESSAGE_CHOWN
            || request->type == MICROS_VFS_MESSAGE_FCHOWN
            || request->type == MICROS_VFS_MESSAGE_SYMLINK
            || request->type == MICROS_VFS_MESSAGE_UTIMENS
            || request->type == MICROS_VFS_MESSAGE_FUTIMENS
            || request->type == MICROS_VFS_MESSAGE_MOUNT
            || request->type == MICROS_VFS_MESSAGE_UMOUNT
            || request->type == MICROS_VFS_MESSAGE_SWAPON
            || request->type == MICROS_VFS_MESSAGE_SWAPOFF;

        if (mutating) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_READ_ONLY, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    if (state->processes[*process_slot].waiter_kind != MICROS_VFS_WAITER_NONE) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error dispatch_application_request(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    switch (request->type) {
    case MICROS_VFS_MESSAGE_OPEN:
        return vfs_namespace_handle_open(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_CLOSE:
        return vfs_io_handle_close(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_READ:
    case MICROS_VFS_MESSAGE_WRITE:
    case MICROS_VFS_MESSAGE_GETDENTS:
        return vfs_io_handle_transfer(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_MKDIR:
        return vfs_namespace_handle_mkdir(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_CHDIR:
        return vfs_namespace_handle_chdir(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_CHROOT:
        return vfs_namespace_handle_chroot(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_MOUNT:
        return vfs_mount_handle_mount(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_UMOUNT:
        return vfs_mount_handle_umount(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_SWAPON:
        return vfs_mount_handle_swapon(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_SWAPOFF:
        return vfs_mount_handle_swapoff(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_BLKCTL:
        return vfs_blk_handle_blkctl(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_UNVEIL:
        return vfs_sandbox_handle_unveil(
            state,
            process_slot,
            request,
            io,
            action
        );
    case MICROS_VFS_MESSAGE_STAT:
        return vfs_namespace_handle_stat(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_UNLINK:
    case MICROS_VFS_MESSAGE_RMDIR:
        return vfs_namespace_handle_unlink_or_rmdir(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_RENAME:
        return vfs_namespace_handle_rename(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_LINK:
        return vfs_namespace_handle_link(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_TRUNCATE:
        return vfs_namespace_handle_truncate(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_MKFIFO:
        return vfs_namespace_handle_mkfifo(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_PIPE:
        return vfs_descriptor_handle_pipe(state, process_slot, request, action);
    case MICROS_VFS_MESSAGE_DUP:
    case MICROS_VFS_MESSAGE_DUP2:
    case MICROS_VFS_MESSAGE_FCNTL:
    case MICROS_VFS_MESSAGE_LSEEK:
    case MICROS_VFS_MESSAGE_FSTAT:
    case MICROS_VFS_MESSAGE_FTRUNCATE:
    case MICROS_VFS_MESSAGE_FSYNC:
    case MICROS_VFS_MESSAGE_FSTATVFS:
    case MICROS_VFS_MESSAGE_FCHDIR:
        return vfs_descriptor_handle_request(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_UMASK:
        return vfs_cred_handle_umask(state, process_slot, request, action);
    case MICROS_VFS_MESSAGE_CHMOD:
    case MICROS_VFS_MESSAGE_FCHMOD:
        return vfs_cred_handle_chmod(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_CHOWN:
    case MICROS_VFS_MESSAGE_FCHOWN:
        return vfs_cred_handle_chown(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_ACCESS:
        return vfs_cred_handle_access(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_UTIMENS:
    case MICROS_VFS_MESSAGE_FUTIMENS:
        return vfs_cred_handle_utimens(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_TTY_IOCTL:
        return vfs_tty_handle_ioctl(state, process_slot, request, io, false, action);
    case MICROS_VFS_MESSAGE_SYMLINK:
        return vfs_namespace_handle_symlink(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_READLINK:
        return vfs_namespace_handle_readlink(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_FLOCK:
        return vfs_flock_handle(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_POLL:
        return vfs_poll_handle(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_MAP_IO:
        return vfs_io_handle_map_io(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_SOCKET:
        return vfs_socket_handle(state, process_slot, request, io, action);
    case MICROS_VFS_MESSAGE_SYNC:
        return vfs_namespace_handle_sync(state, request, io, action);
    case MICROS_VFS_MESSAGE_STATVFS:
        return vfs_namespace_handle_statvfs(state, process_slot, request, io, action);
    default:
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
}

enum micros_vfs_core_error micros_vfs_handle_request(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    size_t process_slot;
    enum micros_vfs_core_error error;

    if (
        state == NULL
        || request == NULL
        || action == NULL
        || !vfs_state_header_is_valid(state)
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    vfs_zero_bytes(action, sizeof(*action));
    error = prepare_application_request(
        state,
        request,
        &process_slot,
        action
    );
    if (
        error != MICROS_VFS_CORE_OK
        || action->active
    ) {
        return error;
    }
    if (!vfs_sandbox_check_request(state, process_slot, request, io, action)) {
        state->active_unveil_req = 0U;
        state->active_sandbox_flags = 0U;
        return MICROS_VFS_CORE_OK;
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
    if (
        error == MICROS_VFS_CORE_OK
        && !vfs_state_header_is_valid(state)
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return error;
}
