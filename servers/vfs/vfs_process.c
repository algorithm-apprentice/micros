#include "servers/vfs/vfs_internal.h"

static bool pending_cleanup_debt_exists(
    const struct micros_vfs_state *state
)
{
    return (
        state->pending.state
            == MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
        || state->pending.state
            == MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE
#endif
    );
}

static bool spawn_names_process(
    const struct micros_vfs_state *state,
    micros_endpoint_t endpoint
)
{
    return (
        (
            state->spawn.phase != MICROS_VFS_SPAWN_IDLE
            && !state->spawn.trusted_init
            && state->spawn.parent_endpoint == endpoint
        )
        || (
            state->spawn.phase
                == MICROS_VFS_SPAWN_HIDDEN_COMMITTED
            && state->spawn.child_endpoint == endpoint
        )
    );
}

static enum micros_vfs_core_error release_process_descriptors(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io
)
{
    const struct micros_vfs_process_record *process = &state->processes[process_slot];
    uint32_t descriptor;

    for (
        descriptor = 0;
        descriptor < MICROS_VFS_DESCRIPTOR_CAPACITY;
        ++descriptor
    ) {
        if (process->descriptors[descriptor] != 0
            && vfs_close_descriptor(state, process_slot, descriptor, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error
release_process_directories(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const struct micros_vfs_io *io
)
{
    if (
        vfs_release_vnode_reference(
            state,
            process->working_directory_vnode - 1,
            io
        ) != MICROS_VFS_CORE_OK
        || vfs_release_vnode_reference(
            state,
            process->root_vnode - 1,
            io
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_core_error release_process_owned_state(
    struct micros_vfs_state *state,
    size_t process_slot,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    bool *debt
)
{
    struct micros_vfs_process_record *process =
        &state->processes[process_slot];
    uint16_t pty = process->waiter_kind == MICROS_VFS_WAITER_PTY
        ? state->waiters[process_slot].pty.pair : 0;
    uint16_t pipe;

    if (vfs_console_cleanup_pending_operation(state, endpoint, io, debt) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (vfs_flock_cancel_waiter(state, process_slot, io, false) != MICROS_VFS_CORE_OK
        || vfs_poll_cancel_waiter(state, process_slot, io, false) != MICROS_VFS_CORE_OK
        || vfs_socket_cancel_waiter(state, process_slot, io, false) != MICROS_VFS_CORE_OK
        || vfs_pty_cancel(state, process_slot, io, false) != MICROS_VFS_CORE_OK
        || vfs_pipe_cancel_wait(state, process_slot, io, &pipe) != MICROS_VFS_CORE_OK
        || release_process_descriptors(
            state,
            process_slot,
            io
        ) != MICROS_VFS_CORE_OK
        || vfs_release_process_map_pins(
            state,
            process_slot,
            io
        ) != MICROS_VFS_CORE_OK
        || release_process_directories(
            state,
            process,
            io
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    vfs_zero_bytes(process, sizeof(*process));
    vfs_zero_bytes(
        state->process_rlimits[process_slot],
        sizeof(state->process_rlimits[process_slot])
    );
    vfs_sandbox_clear_process(state, process_slot);
    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    /* Removing a large waiting write may make the next write ready. Check
     * after closing descriptors, including any read end owned by the exiter. */
    if (pty != 0 && vfs_pty_wake(state, pty, io) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return pipe == 0 ? MICROS_VFS_CORE_OK : vfs_pipe_wake(state, pipe, io);
}

enum micros_vfs_core_error vfs_process_attach_console(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    uint16_t root_vnode,
    enum micros_vfs_trusted_result *result
)
{
    size_t process_slot;
    size_t open_file_slots[3];
    struct micros_vfs_process_record *process;
    struct micros_vfs_vnode *root;

    process_slot = vfs_endpoint_slot(endpoint);
    if (state->processes[process_slot].state != MICROS_VFS_PROCESS_FREE) {
        *result = state->processes[process_slot].endpoint == endpoint
            ? MICROS_VFS_TRUSTED_EXISTS
            : MICROS_VFS_TRUSTED_BUSY;
        return MICROS_VFS_CORE_OK;
    }
    if (
        state->vnodes[root_vnode].state
            != MICROS_VFS_VNODE_ACTIVE
        || !state->vnodes[root_vnode].mount_root
    ) {
        return MICROS_VFS_CORE_ERROR_ARGUMENT;
    }
    if (
        !vfs_find_free_open_files(state, 3, open_file_slots)
        || state->vnodes[root_vnode].local_reference_count
            > UINT32_MAX - 2
    ) {
        *result = MICROS_VFS_TRUSTED_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    process = &state->processes[process_slot];
    process->state = MICROS_VFS_PROCESS_ACTIVE;
    process->endpoint = endpoint;
    process->root_vnode = (uint16_t)(root_vnode + 1);
    process->working_directory_vnode =
        (uint16_t)(root_vnode + 1);
    process->pgid = 1;
    process->sid = 1;
    process->has_ctty = true;
    process->umask = MICROS_VFS_DEFAULT_UMASK;
    vfs_rlimit_init_defaults(state, process_slot);
    if (state->ctty_sid == 0) {
        state->ctty_sid = 1;
        state->ctty_fg_pgid = 1;
    }
    process->descriptors[0] =
        (uint16_t)(open_file_slots[0] + 1);
    process->descriptors[1] =
        (uint16_t)(open_file_slots[1] + 1);
    process->descriptors[2] =
        (uint16_t)(open_file_slots[2] + 1);
    state->open_files[open_file_slots[0]] =
        (struct micros_vfs_open_file){
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_CONSOLE,
            .access = MICROS_VFS_ACCESS_READ,
            .open_flags = MICROS_VFS_OPEN_READ,
            .reference_count = 1,
        };
    state->open_files[open_file_slots[1]] =
        (struct micros_vfs_open_file){
            .state = MICROS_VFS_OPEN_FILE_ACTIVE,
            .kind = MICROS_VFS_OBJECT_CONSOLE,
            .access = MICROS_VFS_ACCESS_WRITE,
            .open_flags = MICROS_VFS_OPEN_WRITE,
            .reference_count = 1,
        };
    state->open_files[open_file_slots[2]] =
        state->open_files[open_file_slots[1]];
    root = &state->vnodes[root_vnode];
    root->local_reference_count += 2;
    *result = MICROS_VFS_TRUSTED_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_process_share_descriptor(
    struct micros_vfs_state *state,
    micros_endpoint_t source_endpoint,
    uint32_t source_descriptor,
    micros_endpoint_t destination_endpoint,
    uint32_t destination_descriptor,
    enum micros_vfs_trusted_result *result
)
{
    size_t source_process_slot;
    size_t destination_process_slot;
    uint16_t reference;
    struct micros_vfs_open_file *open_file;

    if (
        !vfs_find_process(
            state,
            source_endpoint,
            &source_process_slot
        )
        || !vfs_find_process(
            state,
            destination_endpoint,
            &destination_process_slot
        )
    ) {
        *result = MICROS_VFS_TRUSTED_NOT_FOUND;
        return MICROS_VFS_CORE_OK;
    }
    if (
        state->spawn.phase
            == MICROS_VFS_SPAWN_HIDDEN_COMMITTED
        && (
            source_endpoint == state->spawn.child_endpoint
            || destination_endpoint
                == state->spawn.child_endpoint
        )
    ) {
        *result = MICROS_VFS_TRUSTED_BUSY;
        return MICROS_VFS_CORE_OK;
    }
    reference = state->processes[source_process_slot]
        .descriptors[source_descriptor];
    if (reference == 0) {
        *result = MICROS_VFS_TRUSTED_NOT_FOUND;
        return MICROS_VFS_CORE_OK;
    }
    if (
        state->processes[destination_process_slot]
            .descriptors[destination_descriptor] != 0
    ) {
        *result = MICROS_VFS_TRUSTED_EXISTS;
        return MICROS_VFS_CORE_OK;
    }
    open_file = &state->open_files[reference - 1];
    if (open_file->reference_count == UINT32_MAX) {
        *result = MICROS_VFS_TRUSTED_NO_SPACE;
        return MICROS_VFS_CORE_OK;
    }
    state->processes[destination_process_slot]
        .descriptors[destination_descriptor] = reference;
    ++open_file->reference_count;
    *result = MICROS_VFS_TRUSTED_OK;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_process_detach(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    enum micros_vfs_trusted_result *result
)
{
    size_t process_slot;
    bool debt;

    if (!vfs_find_process(state, endpoint, &process_slot)) {
        *result = MICROS_VFS_TRUSTED_NOT_FOUND;
        return MICROS_VFS_CORE_OK;
    }
    if (spawn_names_process(state, endpoint)) {
        *result = MICROS_VFS_TRUSTED_BUSY;
        return MICROS_VFS_CORE_OK;
    }
    if (pending_cleanup_debt_exists(state)) {
        *result = MICROS_VFS_TRUSTED_BUSY;
        return MICROS_VFS_CORE_OK;
    }
    if (
        release_process_owned_state(
            state,
            process_slot,
            endpoint,
            io,
            &debt
        ) != MICROS_VFS_CORE_OK
        || vfs_container_release_process(
            state,
            process_slot,
            io
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    *result = debt
        ? MICROS_VFS_TRUSTED_PENDING
        : MICROS_VFS_TRUSTED_OK;
    return MICROS_VFS_CORE_OK;
}

static bool exit_request_is_canonical(
    const struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request
)
{
    /* VFS validates token/PID shape; its cleanup identity is the endpoint. */
    return (
        request->version == MICROS_VFS_PROTOCOL_VERSION
        && request->command == MICROS_VFS_CONTROL_EXIT_PROCESS
        && request->source == state->pm_endpoint
        && request->reply_token != 0
        && request->lifecycle_token != 0
        && request->image_token == 0
        && request->descriptor_token == 0
        && request->semantic_pid != 0
        && request->parent_endpoint == 0
        && request->request_grant == 0
        && request->request_size == 0
        && !request->trusted_init
        && vfs_endpoint_is_canonical(request->child_endpoint)
        && request->child_endpoint != state->self_endpoint
        && request->child_endpoint != state->vm_endpoint
        && request->child_endpoint != state->pm_endpoint
        && request->child_endpoint != state->ramfs_endpoint
        && request->child_endpoint != state->tty_endpoint
        && state->phase == MICROS_VFS_PHASE_MOUNTED
    );
}

static bool vfs_state_names_process(
    const struct micros_vfs_state *state,
    micros_endpoint_t endpoint
)
{
    size_t process_slot;

    return (
        vfs_find_process(state, endpoint, &process_slot)
        || state->pending.endpoint == endpoint
        || state->spawn.parent_endpoint == endpoint
        || state->spawn.child_endpoint == endpoint
    );
}

enum micros_vfs_core_error vfs_process_exit(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    size_t process_slot;
    bool debt;

    if (
        !exit_request_is_canonical(state, request)
        || state->spawn.phase != MICROS_VFS_SPAWN_IDLE
        || !vfs_find_process(
            state,
            request->child_endpoint,
            &process_slot
        )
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
    if (io->file_exit != NULL && !io->file_exit(io->context, request->child_endpoint)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (io->rng_driver_op != NULL) {
        (void)io->rng_driver_op(
            io->context, MICROS_VFS_RNG_DRV_DETACH, request->child_endpoint, NULL, 0U, NULL
        );
    }
    uint16_t controlling_pty = vfs_pty_for_session(state, request->semantic_pid);

    if (controlling_pty != 0 && state->processes[process_slot].sid == request->semantic_pid
        && vfs_pty_detach_session(&state->ptys[controlling_pty - 1], io, false) != MICROS_VFS_CORE_OK) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (
        release_process_owned_state(
            state,
            process_slot,
            request->child_endpoint,
            io,
            &debt
        ) != MICROS_VFS_CORE_OK
        || vfs_container_release_process(
            state,
            process_slot,
            io
        ) != MICROS_VFS_CORE_OK
        || vfs_state_names_process(
            state,
            request->child_endpoint
        )
    ) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    (void)debt;
    {
        size_t active = 0;

        for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            if (state->processes[i].state == MICROS_VFS_PROCESS_ACTIVE) {
                ++active;
            }
        }
        if (active <= 1) {
            for (size_t i = 0; i < MICROS_VFS_VNODE_CAPACITY; ++i) {
                if (state->vnodes[i].state == MICROS_VFS_VNODE_ACTIVE
                    && state->vnodes[i].backend_reference_count > 1) {
                    if (vfs_putnode(
                            state, io, state->vnodes[i].node,
                            state->vnodes[i].backend_reference_count - 1
                        ) != MICROS_VFS_CORE_OK) {
                        return MICROS_VFS_CORE_ERROR_INVARIANT;
                    }
                    state->vnodes[i].backend_reference_count = 1;
                }
            }
        }
    }
    vfs_prepare_control_result(
        request,
        MICROS_VFS_CONTROL_RESULT_OK,
        action
    );
    return MICROS_VFS_CORE_OK;
}

static bool interrupt_request_is_canonical(
    const struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request
)
{
    return (
        request->version == MICROS_VFS_PROTOCOL_VERSION
        && request->command == MICROS_VFS_CONTROL_INTERRUPT_PROCESS
        && request->source == state->pm_endpoint
        && request->reply_token != 0
        && (request->lifecycle_token == MICROS_VFS_INTERRUPT_ALL
            || request->lifecycle_token == MICROS_VFS_INTERRUPT_CONSOLE_ONLY)
        && request->image_token == 0
        && request->descriptor_token == 0
        && request->semantic_pid == 0
        && request->parent_endpoint == 0
        && request->request_grant == 0
        && request->request_size == 0
        && !request->trusted_init
        && vfs_endpoint_is_canonical(request->child_endpoint)
        && request->child_endpoint != state->self_endpoint
        && request->child_endpoint != state->vm_endpoint
        && request->child_endpoint != state->pm_endpoint
        && request->child_endpoint != state->ramfs_endpoint
        && request->child_endpoint != state->tty_endpoint
        && state->phase == MICROS_VFS_PHASE_MOUNTED
    );
}

enum micros_vfs_core_error vfs_process_interrupt(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    size_t process_slot;
    uint16_t pipe = 0;

    bool console_only = request->lifecycle_token == MICROS_VFS_INTERRUPT_CONSOLE_ONLY;

    if (!interrupt_request_is_canonical(state, request)) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!vfs_find_process(state, request->child_endpoint, &process_slot)) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!console_only && io != NULL && io->file_pending != NULL
        && io->file_pending(io->context, request->child_endpoint)) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!console_only && state->processes[process_slot].waiter_kind == MICROS_VFS_WAITER_BG_JOB) {
        uint32_t req_type = state->waiters[process_slot].bg_job.type != 0
            ? state->waiters[process_slot].bg_job.type : MICROS_VFS_MESSAGE_READ;
        struct micros_vfs_request req;
        struct micros_vfs_result_action reply;

        vfs_zero_bytes(&req, sizeof(req));
        req.type = req_type;
        req.source = request->child_endpoint;
        req.reply_token = state->processes[process_slot].bg_ttin_reply_token;

        if (io == NULL || io->reply_application == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        state->processes[process_slot].bg_ttin_pending = false;
        state->processes[process_slot].bg_ttin_reply_token = 0;
        state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_NONE;
        vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
        vfs_prepare_result(&req, MICROS_VFS_RESULT_INTERRUPTED, &reply);
        if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else if (!console_only && state->processes[process_slot].waiter_kind == MICROS_VFS_WAITER_PTY) {
        if (vfs_pty_cancel(state, process_slot, io, true) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else if (!console_only && state->processes[process_slot].waiter_kind == MICROS_VFS_WAITER_FLOCK) {
        if (vfs_flock_cancel_waiter(state, process_slot, io, true) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else if (!console_only && state->processes[process_slot].waiter_kind == MICROS_VFS_WAITER_POLL) {
        if (vfs_poll_cancel_waiter(state, process_slot, io, true) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else if (!console_only && state->processes[process_slot].waiter_kind == MICROS_VFS_WAITER_SOCKET) {
        if (vfs_socket_cancel_waiter(state, process_slot, io, true) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else if (!console_only && state->processes[process_slot].waiter_kind == MICROS_VFS_WAITER_PIPE) {
        struct micros_vfs_pipe_waiter waiter;
        struct micros_vfs_request req;
        struct micros_vfs_result_action reply;

        vfs_copy_bytes(&waiter, &state->waiters[process_slot].pipe, sizeof(waiter));
        vfs_zero_bytes(&req, sizeof(req));
        req.type = waiter.type;
        req.source = waiter.endpoint;
        req.reply_token = waiter.reply_token;

        if (io == NULL || io->reply_application == NULL
            || vfs_pipe_cancel_wait(state, process_slot, io, &pipe) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        vfs_prepare_result(&req, MICROS_VFS_RESULT_INTERRUPTED, &reply);
        if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (pipe != 0 && vfs_pipe_wake(state, pipe, io) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    } else if (
        state->pending.endpoint == request->child_endpoint
        && (state->pending.state == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION
            || state->pending.state == MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION)
    ) {
        struct micros_vfs_pending_operation saved;
        struct micros_vfs_request req;
        struct micros_vfs_result_action reply;
        bool debt = false;
        struct micros_vfs_tty_response completion;

        vfs_copy_bytes(&saved, &state->pending, sizeof(saved));
        vfs_zero_bytes(&req, sizeof(req));
        req.type = saved.state == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION
            ? MICROS_VFS_MESSAGE_READ : MICROS_VFS_MESSAGE_WRITE;
        req.source = saved.endpoint;
        req.reply_token = saved.reply_token;

        if (io == NULL || io->reply_application == NULL
            || vfs_console_cancel_or_collect(
                state, request->child_endpoint, io, &debt, &completion
            ) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (debt && completion.result == MICROS_TTY_RESULT_OK) {
            uint64_t collected = completion.transferred_count;

            if (saved.state == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION) {
                enum micros_vfs_client_result copy_result;

                if (collected == 0) {
                    copy_result = MICROS_VFS_CLIENT_OK;
                } else if (io->client_copy == NULL) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                } else {
                    copy_result = io->client_copy(
                        io->context, MICROS_VFS_CLIENT_TO_APPLICATION,
                        saved.endpoint, saved.application_grant, saved.application_offset,
                        state->backend_page, collected
                    );
                }
                if (copy_result == MICROS_VFS_CLIENT_INVARIANT) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                if (copy_result == MICROS_VFS_CLIENT_OK) {
                    vfs_prepare_result(&req, MICROS_VFS_RESULT_OK, &reply);
                    reply.transferred_count = collected;
                    /* A timed continuation still needs the last accepted arrival.
                     * Suppress newly offered timing: this read was interrupted. */
                    reply.position = completion.read_timing == 0 ? completion.deadline : 0;
                } else {
                    vfs_prepare_result(&req, MICROS_VFS_RESULT_GRANT, &reply);
                }
            } else {
                vfs_prepare_result(&req, MICROS_VFS_RESULT_OK, &reply);
                reply.transferred_count = collected;
            }
        } else {
            vfs_prepare_result(&req, MICROS_VFS_RESULT_INTERRUPTED, &reply);
        }
        if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_process_check_tty(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    size_t process_slot;
    size_t open_slot;
    struct micros_vfs_open_file *open_file;

    if (
        state->phase != MICROS_VFS_PHASE_MOUNTED
        || !vfs_endpoint_is_canonical(request->child_endpoint)
        || !vfs_find_process(state, request->child_endpoint, &process_slot)
    ) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_resolve_descriptor(
            state, process_slot, request->request_size, &open_slot, &open_file
        ) != MICROS_VFS_RESULT_OK
    ) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_DESCRIPTOR, action);
        return MICROS_VFS_CORE_OK;
    }
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    if (open_file->kind == MICROS_VFS_OBJECT_PTY_SLAVE) {
        const struct micros_vfs_pty *pair = &state->ptys[open_file->pty - 1];

        if (pair->session != 0 && pair->session == state->processes[process_slot].sid) {
            action->descriptor_token = pair->session;
            action->image_token = pair->foreground;
            return MICROS_VFS_CORE_OK;
        }
    }
    if (open_file->kind != MICROS_VFS_OBJECT_CONSOLE) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_process_sync_job_state(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    size_t process_slot;
    uint32_t flags = request->request_size;
    uint64_t new_ctty_sid = request->lifecycle_token;
    uint64_t new_ctty_fg_pgid = request->descriptor_token;

    if (state->phase != MICROS_VFS_PHASE_MOUNTED || (flags & ~UINT32_C(0x3)) != 0) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if ((flags & UINT32_C(0x2)) != 0) {
        uint64_t detached_sid = request->image_token;

        for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            if (state->processes[i].state == MICROS_VFS_PROCESS_ACTIVE
                && state->processes[i].sid == detached_sid) {
                state->processes[i].has_ctty = false;
            }
        }
    }
    state->ctty_sid = new_ctty_sid;
    state->ctty_fg_pgid = new_ctty_fg_pgid;
    if (request->child_endpoint != 0) {
        if (!vfs_find_process(state, request->child_endpoint, &process_slot)) {
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
            return MICROS_VFS_CORE_OK;
        }
        state->processes[process_slot].pgid = request->semantic_pid;
        state->processes[process_slot].sid = request->image_token;
        state->processes[process_slot].has_ctty = (flags & UINT32_C(0x1)) != 0;
    }
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_process_pop_bg_ttin(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
)
{
    size_t process_slot;

    if (state->phase != MICROS_VFS_PHASE_MOUNTED) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (request->lifecycle_token == MICROS_VFS_BG_TTIN_PEEK) {
        micros_endpoint_t found = 0;
        uint64_t flags = 0;

        for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            const struct micros_vfs_process_record *proc = &state->processes[i];

            if (proc->state == MICROS_VFS_PROCESS_ACTIVE && proc->waiter_kind == MICROS_VFS_WAITER_BG_JOB) {
                const struct micros_vfs_bg_job *job = &state->waiters[i].bg_job;

                found = proc->endpoint;
                if (job->pty != 0) {
                    const struct micros_vfs_pty *pair = &state->ptys[job->pty - 1];

                    flags |= MICROS_VFS_BG_JOB_PTY;
                    if (pair->session == 0 || pair->session != proc->sid || proc->pgid == pair->foreground) {
                        flags |= MICROS_VFS_BG_JOB_NOT_BG;
                    }
                }
                if (job->is_ttou) {
                    flags |= MICROS_VFS_BG_JOB_TTOU;
                }
                break;
            }
        }
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
        action->descriptor_token = found;
        action->image_token = flags;
        return MICROS_VFS_CORE_OK;
    }
    if (
        (request->lifecycle_token != MICROS_VFS_BG_TTIN_REPLY_IO
            && request->lifecycle_token != MICROS_VFS_BG_TTIN_REPLY_EINTR
            && request->lifecycle_token != MICROS_VFS_BG_TTIN_REPLY_ALLOW)
        || !vfs_endpoint_is_canonical(request->child_endpoint)
    ) {
        vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
        return MICROS_VFS_CORE_OK;
    }
    if (
        vfs_find_process(state, request->child_endpoint, &process_slot)
        && state->processes[process_slot].waiter_kind == MICROS_VFS_WAITER_BG_JOB
    ) {
        struct micros_vfs_bg_job job = state->waiters[process_slot].bg_job;
        uint32_t req_type = job.type != 0 ? job.type : MICROS_VFS_MESSAGE_READ;
        struct micros_vfs_request req = {
            .type = req_type,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = request->child_endpoint,
            .reply_token = state->processes[process_slot].bg_ttin_reply_token,
            .descriptor = job.descriptor,
            .command = job.command,
            .grant = job.grant,
            .grant_offset = job.grant_offset,
            .count = job.count,
        };
        struct micros_vfs_result_action reply;

        vfs_zero_bytes(&reply, sizeof(reply));

        if (io == NULL || io->reply_application == NULL) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (request->lifecycle_token == MICROS_VFS_BG_TTIN_REPLY_ALLOW && !job.is_ttou) {
            vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_STATE, action);
            return MICROS_VFS_CORE_OK;
        }
        state->processes[process_slot].bg_ttin_pending = false;
        state->processes[process_slot].bg_ttin_reply_token = 0;
        state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_NONE;
        vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
        if (request->lifecycle_token == MICROS_VFS_BG_TTIN_REPLY_ALLOW) {
            enum micros_vfs_core_error error = MICROS_VFS_CORE_OK;

            if (job.type == MICROS_VFS_MESSAGE_TTY_IOCTL) {
                error = vfs_tty_handle_ioctl(state, process_slot, &req, io, true, &reply);
            } else {
                struct micros_vfs_open_file *file;
                size_t open_slot;

                if (vfs_resolve_descriptor(state, process_slot, job.descriptor, &open_slot, &file) != MICROS_VFS_RESULT_OK) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                if (file->kind == MICROS_VFS_OBJECT_CONSOLE) {
                    if (state->pending.state != MICROS_VFS_PENDING_NONE) {
                        vfs_prepare_result(&req, MICROS_VFS_RESULT_BUSY, &reply);
                    } else {
                        enum micros_vfs_result immediate = MICROS_VFS_RESULT_OK;

                        error = vfs_console_handle_write(state, process_slot, open_slot, &req, io, true, &immediate);
                        if (error == MICROS_VFS_CORE_OK && immediate != MICROS_VFS_RESULT_OK) {
                            vfs_prepare_result(&req, immediate, &reply);
                        }
                    }
                } else if (file->kind == MICROS_VFS_OBJECT_PTY_SLAVE && file->pty == job.pty) {
                    error = vfs_pty_transfer(state, process_slot, file, &req, io, true, &reply);
                } else {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
            }
            if (error != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            if (reply.active && io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            enum micros_vfs_result app_result =
                request->lifecycle_token == MICROS_VFS_BG_TTIN_REPLY_IO
                    ? MICROS_VFS_RESULT_IO : MICROS_VFS_RESULT_INTERRUPTED;

            vfs_prepare_result(&req, app_result, &reply);
            if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}
