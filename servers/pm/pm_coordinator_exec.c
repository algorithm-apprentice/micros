#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

static bool exec_backend_is_complete(const struct micros_pm_coordinator_backend *backend)
{
    return backend != NULL
        && backend->reserve != NULL
        && backend->abort_reserved != NULL
        && backend->exec_begin != NULL
        && backend->exec_finish != NULL
        && backend->grant_create != NULL
        && backend->grant_revoke != NULL
        && backend->grant_copy_from != NULL
        && backend->call != NULL;
}

static bool caller_grant_failure_is_expected(micros_runtime_result_t status)
{
    switch (status) {
    case MICROS_SYSCALL_ABI_ARGUMENT:
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
    case MICROS_SYSCALL_ABI_MEMORY_FAULT:
    case MICROS_SYSCALL_ABI_STALE_GRANT:
    case MICROS_SYSCALL_ABI_RANGE:
        return true;
    default:
        return false;
    }
}

static enum micros_pm_coordinator_error rollback_exec_staging(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t exec_token,
    uint64_t image_token,
    uint64_t reservation_token
)
{
    if (image_token != 0) {
        uint64_t arguments[5] = {exec_token, image_token, 0, 0, 0};
        struct micros_pm_coordinator_control_result result;

        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_RELEASE_IMAGE, arguments, &result
            ) != MICROS_PM_COORDINATOR_OK
            || result.result != MICROS_VFS_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (reservation_token != 0) {
        if (backend->abort_reserved(backend_context, reservation_token) != MICROS_SYSCALL_ABI_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error finish_exec_rejection(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t reply_token,
    uint64_t exec_token,
    uint64_t image_token,
    uint64_t reservation_token,
    enum micros_pm_result rejection,
    struct micros_pm_coordinator_response *response
)
{
    enum micros_pm_coordinator_error error = rollback_exec_staging(
        coordinator, backend, backend_context, exec_token, image_token, reservation_token
    );

    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    return pm_coordinator_reply_response(
        MICROS_PM_MESSAGE_EXEC, reply_token, rejection, 0,
        MICROS_PM_EXIT_NONE, 0, response
    );
}

static enum pm_coordinator_step classify_exec_vfs_prepare(
    int32_t vfs_result, enum micros_pm_result *rejection
)
{
    if (vfs_result == MICROS_VFS_CONTROL_RESULT_OK) {
        return PM_COORDINATOR_ADVANCED;
    }
    switch (vfs_result) {
    case MICROS_VFS_CONTROL_RESULT_NO_SPACE:
        *rejection = MICROS_PM_RESULT_NO_SPACE;
        return PM_COORDINATOR_REJECTED;
    case MICROS_VFS_CONTROL_RESULT_NOT_FOUND:
        *rejection = MICROS_PM_RESULT_NOT_FOUND;
        return PM_COORDINATOR_REJECTED;
    case MICROS_VFS_CONTROL_RESULT_ACCESS:
        *rejection = MICROS_PM_RESULT_ACCESS;
        return PM_COORDINATOR_REJECTED;
    case MICROS_VFS_CONTROL_RESULT_TOO_BIG:
        *rejection = MICROS_PM_RESULT_TOO_BIG;
        return PM_COORDINATOR_REJECTED;
    case MICROS_VFS_CONTROL_RESULT_IO:
        *rejection = MICROS_PM_RESULT_IO;
        return PM_COORDINATOR_REJECTED;
    case MICROS_VFS_CONTROL_RESULT_EXECUTABLE:
        *rejection = MICROS_PM_RESULT_EXECUTABLE;
        return PM_COORDINATOR_REJECTED;
    case MICROS_VFS_CONTROL_RESULT_DESCRIPTOR:
        *rejection = MICROS_PM_RESULT_DESCRIPTOR;
        return PM_COORDINATOR_REJECTED;
    default:
        return PM_COORDINATOR_CORRUPT;
    }
}

static enum pm_coordinator_step classify_exec_vm_load(
    int32_t vm_result, enum micros_pm_result *rejection
)
{
    if (vm_result == MICROS_VM_CONTROL_RESULT_OK) {
        return PM_COORDINATOR_ADVANCED;
    }
    switch (vm_result) {
    case MICROS_VM_CONTROL_RESULT_NO_SPACE:
        *rejection = MICROS_PM_RESULT_NO_SPACE;
        return PM_COORDINATOR_REJECTED;
    case MICROS_VM_CONTROL_RESULT_EXECUTABLE:
        *rejection = MICROS_PM_RESULT_EXECUTABLE;
        return PM_COORDINATOR_REJECTED;
    case MICROS_VM_CONTROL_RESULT_TOO_BIG:
        *rejection = MICROS_PM_RESULT_TOO_BIG;
        return PM_COORDINATOR_REJECTED;
    default:
        return PM_COORDINATOR_CORRUPT;
    }
}

enum micros_pm_coordinator_error micros_pm_coordinator_exec_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle caller;
    const struct micros_pm_process_record *record;
    struct micros_spawn_request decoded_spawn;
    struct micros_spawn_stack_layout layout;
    struct micros_pm_command_name new_command;
    struct micros_pm_reservation_result reservation;
    struct micros_pm_coordinator_control_result vfs_result;
    struct micros_pm_coordinator_control_result vm_result;
    micros_grant_t vfs_grant = 0;
    enum micros_pm_result rejection = MICROS_PM_RESULT_STATE;
    enum pm_coordinator_step step;
    micros_runtime_result_t status;
    uint64_t exec_token = 0;
    uint64_t reservation_token = 0;
    uint64_t image_token = 0;
    uint64_t staging_load_token = 0;
    uint64_t staging_mapping_generation = 0;
    uint64_t final_load_token = 0;
    uint64_t old_load_token;
    uint64_t caller_pid;
    micros_endpoint_t caller_endpoint;

    if (
        coordinator == NULL
        || !exec_backend_is_complete(backend)
        || message == NULL
        || response == NULL
    ) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_EXEC, message, &request, &caller, &rejection
    );
    if (step == PM_COORDINATOR_REJECTED) {
        return pm_coordinator_reply_response(
            message->type, message->reply_token, rejection, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (step != PM_COORDINATOR_ADVANCED) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (
        coordinator->spawn_pending
        || !pm_common_handle_is_none(coordinator->table->spawning)
        || coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_IDLE
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_EXEC, request.reply_token, MICROS_PM_RESULT_BUSY, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (
        pm_validation_resolve_record(coordinator->table, caller, &record)
            != MICROS_PM_MODEL_OK
        || record->state != MICROS_PM_PROCESS_RUNNING
        || record->load_token == 0
        || record->mapping_generation == 0
        || coordinator->last_spawn_token == UINT64_MAX
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    caller_pid = record->pid;
    caller_endpoint = record->endpoint;
    old_load_token = record->load_token;

    /* Phase 1: Copy and validate canonical exec request (zero descriptor actions). */
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
    status = backend->grant_copy_from(
        backend_context, request.source, request.grant, 0,
        (uintptr_t)coordinator->request_bytes, request.request_size
    );
    if (status != MICROS_SYSCALL_ABI_OK) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        if (!caller_grant_failure_is_expected(status)) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_EXEC, request.reply_token, MICROS_PM_RESULT_GRANT, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (
        micros_spawn_request_decode(
            coordinator->request_bytes, request.request_size, &decoded_spawn
        ) != MICROS_SPAWN_REQUEST_OK
        || decoded_spawn.descriptor_action_count != 0
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_EXEC, request.reply_token, MICROS_PM_RESULT_MALFORMED, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    step = pm_coordinator_prepare_snapshot(
        coordinator, coordinator->request_bytes, request.request_size,
        false, &layout, &rejection
    );
    if (step == PM_COORDINATOR_REJECTED) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_EXEC, request.reply_token, rejection, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (
        step != PM_COORDINATOR_ADVANCED
        || micros_pm_command_name_build(
            coordinator->request_bytes, request.request_size, &new_command
        ) != MICROS_PM_MODEL_OK
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }

    /* Phase 2: Reserve hidden staging process slot S in kernel. */
    pm_common_zero_bytes(&reservation, sizeof(reservation));
    status = backend->reserve(backend_context, &reservation);
    if (status == MICROS_SYSCALL_ABI_CAPACITY) {
        return finish_exec_rejection(
            coordinator, backend, backend_context, request.reply_token,
            0, 0, 0, MICROS_PM_RESULT_NO_SPACE, response
        );
    }
    if (
        status != MICROS_SYSCALL_ABI_OK
        || reservation.version != MICROS_PM_RESERVATION_VERSION
        || reservation.size != MICROS_PM_RESERVATION_SIZE
        || reservation.transaction == 0
        || reservation.reserved[0] != 0
        || reservation.reserved[1] != 0
    ) {
        pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    reservation_token = reservation.transaction;
    ++coordinator->last_spawn_token;
    exec_token = coordinator->last_spawn_token;

    /* Phase 3: Prepare executable image in VFS (using caller's root/cwd). */
    status = backend->grant_create(
        backend_context, coordinator->bindings.vfs,
        (uintptr_t)coordinator->request_bytes, request.request_size,
        MICROS_GRANT_PERMISSION_READ, &vfs_grant
    );
    if (status == MICROS_SYSCALL_ABI_CAPACITY) {
        return finish_exec_rejection(
            coordinator, backend, backend_context, request.reply_token,
            exec_token, 0, reservation_token, MICROS_PM_RESULT_NO_SPACE, response
        );
    }
    if (status != MICROS_SYSCALL_ABI_OK || vfs_grant == 0) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    {
        uint64_t vfs_args[5] = {
            exec_token,
            caller_pid,
            caller_endpoint,
            ((uint64_t)request.request_size << 32) | vfs_grant,
            (request.flags & MICROS_PM_EXEC_FLAG_FD) != 0
                ? (MICROS_VFS_PREPARE_IMAGE_BY_FD | (uint64_t)request.time_arg0)
                : 0,
        };
        enum micros_pm_coordinator_error exchange_error = pm_coordinator_vfs_exchange(
            coordinator, backend, backend_context,
            MICROS_VFS_CONTROL_PREPARE_IMAGE, vfs_args, &vfs_result
        );

        if (backend->grant_revoke(backend_context, vfs_grant) != MICROS_SYSCALL_ABI_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        if (exchange_error != MICROS_PM_COORDINATOR_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    step = classify_exec_vfs_prepare(vfs_result.result, &rejection);
    if (step == PM_COORDINATOR_REJECTED) {
        return finish_exec_rejection(
            coordinator, backend, backend_context, request.reply_token,
            exec_token, 0, reservation_token, rejection, response
        );
    }
    uint64_t expected_stack = MICROS_APPLICATION_STACK_TOP - layout.occupied_size;

    if (
        step != PM_COORDINATOR_ADVANCED
        || (vfs_result.output[3] == 0U
            && (uint32_t)(vfs_result.output[2] >> 32) != request.request_size)
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (vfs_result.output[3] != 0U) {
        expected_stack = vfs_result.output[3];
    }
    image_token = vfs_result.output[0];

    /* Phase 4: Load and freeze new ELF image in VM staging slot S. */
    {
        uint64_t vm_args[5] = {
            reservation_token,
            caller_pid,
            vfs_result.output[1],
            vfs_result.output[2],
            old_load_token,
        };
        if (
            pm_coordinator_vm_exchange(
                coordinator, backend, backend_context,
                MICROS_VM_CONTROL_EXEC_LOAD, vm_args, &vm_result
            ) != MICROS_PM_COORDINATOR_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    step = classify_exec_vm_load(vm_result.result, &rejection);
    if (step == PM_COORDINATOR_REJECTED) {
        return finish_exec_rejection(
            coordinator, backend, backend_context, request.reply_token,
            exec_token, image_token, reservation_token, rejection, response
        );
    }
    if (
        step != PM_COORDINATOR_ADVANCED
        || vm_result.output[3] != expected_stack
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    staging_load_token = vm_result.output[0];
    staging_mapping_generation = vm_result.output[1];

    /* Phase 5 (Commit point): Kernel EXEC_BEGIN enters non-failing commit. */
    if (
        backend->exec_begin(
            backend_context, caller_endpoint, reservation_token,
            staging_load_token, staging_mapping_generation
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }

    /* Phase 6: VFS EXEC_COMMIT closes FD_CLOEXEC descriptors, calls file_exit, releases image. */
    uint64_t exec_setid = 0;
    uint64_t exec_owner = 0;
    {
        uint64_t vfs_commit_args[5] = {
            exec_token,
            image_token,
            caller_endpoint,
            caller_pid,
            0,
        };
        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_EXEC_COMMIT, vfs_commit_args, &vfs_result
            ) != MICROS_PM_COORDINATOR_OK
            || vfs_result.result != MICROS_VFS_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        exec_setid = vfs_result.output[0];
        exec_owner = vfs_result.output[1];
    }

    /* Phase 7: VM EXEC_COMMIT tears down old dynamic pages/tables and swaps Sv39 root. */
    {
        uint64_t vm_commit_args[5] = {
            caller_endpoint,
            staging_load_token,
            staging_mapping_generation,
            caller_pid,
            old_load_token,
        };
        if (
            pm_coordinator_vm_exchange(
                coordinator, backend, backend_context,
                MICROS_VM_CONTROL_EXEC_COMMIT, vm_commit_args, &vm_result
            ) != MICROS_PM_COORDINATOR_OK
            || vm_result.result != MICROS_VM_CONTROL_RESULT_OK
            || vm_result.output[0] == 0
            || vm_result.output[1] != staging_mapping_generation
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        final_load_token = vm_result.output[0];
    }

    /* Suppress setuid/setgid elevation when traced by a non-root tracer or sandboxed (NO_NEW_PRIVS). */
    if (exec_setid != 0
        && ((pm_ptrace_is_traced(coordinator->table, caller.slot)
             && !pm_ptrace_tracer_is_root(coordinator->table, caller.slot))
            || pm_sandbox_blocks_setid(coordinator->table, caller.slot))) {
        exec_setid = 0;
    }

    /* Apply setuid/setgid & exec sandbox transitions BEFORE resuming execution. */
    if (
        micros_pm_exec_complete(
            coordinator->table, caller, final_load_token,
            staging_mapping_generation, &new_command
        ) != MICROS_PM_MODEL_OK
        || pm_sandbox_on_exec(
            coordinator, backend, backend_context, caller.slot
        ) != MICROS_PM_COORDINATOR_OK
        || pm_timer_rearm_kernel(coordinator, backend, backend_context) != MICROS_PM_COORDINATOR_OK
        || (exec_setid != 0
            && pm_cred_apply_exec_setid(
                coordinator, backend, backend_context,
                &coordinator->table->records[caller.slot], exec_setid, exec_owner
            ) != MICROS_PM_COORDINATOR_OK)
        /* Phase 8: Kernel EXEC_FINISH revokes old grants, frees staging S, resets thread &
         * either resumes or holds stopped at _start atomically for traced processes. */
        || backend->exec_finish(
            backend_context, caller_endpoint, reservation_token,
            final_load_token, staging_mapping_generation,
            pm_ptrace_is_traced(coordinator->table, caller.slot)
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (pm_ptrace_is_traced(coordinator->table, caller.slot)) {
        coordinator->table->ext[caller.slot].trace_flags &= MICROS_PM_TRACE_FLAG_SYSGOOD;
        coordinator->table->ext[caller.slot].trace_event_msg = 0;
        if (
            pm_ptrace_stop_and_notify(
                coordinator, backend, backend_context, caller,
                MICROS_SIGTRAP, false, true
            ) != MICROS_PM_COORDINATOR_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    pm_common_zero_bytes(coordinator->request_bytes, sizeof(coordinator->request_bytes));
    pm_coordinator_no_reply_response(
        MICROS_PM_COORDINATOR_RESPONSE_EXEC_COMMITTED, response
    );
    return MICROS_PM_COORDINATOR_OK;
}
