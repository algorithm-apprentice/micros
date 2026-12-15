#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

static bool fork_backend_is_complete(const struct micros_pm_coordinator_backend *backend)
{
    return backend != NULL
        && backend->reserve != NULL
        && backend->abort_reserved != NULL
        && backend->prepare_fork != NULL
        && backend->abort_prepared != NULL
        && backend->activate != NULL
        && backend->call != NULL;
}

static enum micros_pm_coordinator_error rollback_fork_staging(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t fork_token,
    uint64_t child_pid,
    bool vfs_cloned,
    micros_endpoint_t child_endpoint,
    uint64_t prepared_token,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    uint64_t reservation_token
)
{
    if (vfs_cloned) {
        uint64_t arguments[5] = {fork_token, child_endpoint, child_pid, 0, 0};
        struct micros_pm_coordinator_control_result result;

        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_EXIT_PROCESS, arguments, &result
            ) != MICROS_PM_COORDINATOR_OK
            || result.result != MICROS_VFS_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (prepared_token != 0) {
        if (
            backend->abort_prepared(
                backend_context, reservation_token, child_load_token,
                child_mapping_generation, prepared_token
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (child_load_token != 0) {
        uint64_t arguments[5] = {
            child_load_token, child_mapping_generation, child_pid, 0, 0
        };
        struct micros_pm_coordinator_control_result result;

        if (
            pm_coordinator_vm_exchange(
                coordinator, backend, backend_context,
                MICROS_VM_CONTROL_ABORT_LOAD, arguments, &result
            ) != MICROS_PM_COORDINATOR_OK
            || result.result != MICROS_VM_CONTROL_RESULT_OK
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

static enum micros_pm_coordinator_error finish_fork_rejection(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t reply_token,
    uint64_t fork_token,
    uint64_t child_pid,
    bool vfs_cloned,
    micros_endpoint_t child_endpoint,
    uint64_t prepared_token,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    uint64_t reservation_token,
    enum micros_pm_result rejection,
    struct micros_pm_coordinator_response *response
)
{
    enum micros_pm_coordinator_error error = rollback_fork_staging(
        coordinator, backend, backend_context,
        fork_token, child_pid, vfs_cloned, child_endpoint, prepared_token,
        child_load_token, child_mapping_generation, reservation_token
    );

    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    return pm_coordinator_reply_response(
        MICROS_PM_MESSAGE_FORK, reply_token, rejection, 0,
        MICROS_PM_EXIT_NONE, 0, response
    );
}

static enum pm_coordinator_step classify_fork_vm_result(
    int32_t vm_result, enum micros_pm_result *rejection
)
{
    if (vm_result == MICROS_VM_CONTROL_RESULT_OK) {
        return PM_COORDINATOR_ADVANCED;
    }
    if (vm_result == MICROS_VM_CONTROL_RESULT_NO_SPACE) {
        *rejection = MICROS_PM_RESULT_NO_SPACE;
        return PM_COORDINATOR_REJECTED;
    }
    if (vm_result == MICROS_VM_CONTROL_RESULT_STATE) {
        *rejection = MICROS_PM_RESULT_STATE;
        return PM_COORDINATOR_REJECTED;
    }
    return PM_COORDINATOR_CORRUPT;
}

static enum pm_coordinator_step classify_fork_vfs_result(
    int32_t vfs_result, enum micros_pm_result *rejection
)
{
    if (vfs_result == MICROS_VFS_CONTROL_RESULT_OK) {
        return PM_COORDINATOR_ADVANCED;
    }
    if (vfs_result == MICROS_VFS_CONTROL_RESULT_NO_SPACE) {
        *rejection = MICROS_PM_RESULT_NO_SPACE;
        return PM_COORDINATOR_REJECTED;
    }
    if (vfs_result == MICROS_VFS_CONTROL_RESULT_STATE) {
        *rejection = MICROS_PM_RESULT_STATE;
        return PM_COORDINATOR_REJECTED;
    }
    return PM_COORDINATOR_CORRUPT;
}

enum micros_pm_coordinator_error micros_pm_coordinator_fork_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle parent;
    struct micros_pm_process_handle child_handle;
    const struct micros_pm_process_record *parent_record;
    struct micros_pm_command_name parent_command;
    struct micros_pm_reservation_result reservation;
    struct micros_pm_prepared_result prepared;
    struct micros_pm_coordinator_control_result vm_result;
    struct micros_pm_coordinator_control_result vfs_result;
    enum micros_pm_result rejection = MICROS_PM_RESULT_STATE;
    enum pm_coordinator_step step;
    enum micros_pm_model_error capacity_error;
    micros_runtime_result_t status;
    uint64_t fork_token = 0;
    uint64_t child_pid = 0;
    uint64_t reservation_token = 0;
    uint64_t child_load_token = 0;
    uint64_t child_mapping_generation = 0;
    uint64_t prepared_token = 0;
    micros_endpoint_t child_endpoint = MICROS_ENDPOINT_NONE;
    bool vfs_cloned = false;
    micros_endpoint_t parent_endpoint;
    uint64_t parent_load_token;

    if (
        coordinator == NULL
        || !fork_backend_is_complete(backend)
        || message == NULL
        || response == NULL
    ) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_FORK, message, &request, &parent, &rejection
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
        || coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_IDLE
        || !pm_common_handle_is_none(coordinator->table->spawning)
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_FORK, request.reply_token, MICROS_PM_RESULT_BUSY, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (
        pm_validation_resolve_record(coordinator->table, parent, &parent_record)
            != MICROS_PM_MODEL_OK
        || parent_record->state != MICROS_PM_PROCESS_RUNNING
        || parent_record->load_token == 0
        || parent_record->mapping_generation == 0
        || coordinator->last_spawn_token == UINT64_MAX
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    capacity_error = pm_spawn_check_capacity(coordinator->table);
    if (
        capacity_error == MICROS_PM_MODEL_ERROR_CAPACITY
        || !pm_signal_can_fork(coordinator->table, parent.slot)
        || !pm_container_can_fork(coordinator->table, parent.slot)
    ) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_FORK, request.reply_token, MICROS_PM_RESULT_NO_SPACE, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (capacity_error != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    parent_endpoint = parent_record->endpoint;
    parent_load_token = parent_record->load_token;
    parent_command = parent_record->command;
    child_pid = coordinator->table->last_pid + 1;
    fork_token = ++coordinator->last_spawn_token;

    /* Phase 1: Reserve kernel process slot for child. */
    pm_common_zero_bytes(&reservation, sizeof(reservation));
    status = backend->reserve(backend_context, &reservation);
    if (status == MICROS_SYSCALL_ABI_CAPACITY) {
        return pm_coordinator_reply_response(
            MICROS_PM_MESSAGE_FORK, request.reply_token, MICROS_PM_RESULT_NO_SPACE, 0,
            MICROS_PM_EXIT_NONE, 0, response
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
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    reservation_token = reservation.transaction;

    /* Phase 2: VM clones parent's static image and stack pages into child slot. */
    {
        uint64_t args[5] = {
            reservation_token, child_pid, parent_load_token, parent_endpoint, 0
        };
        if (
            pm_coordinator_vm_exchange(
                coordinator, backend, backend_context,
                MICROS_VM_CONTROL_FORK_STATIC, args, &vm_result
            ) != MICROS_PM_COORDINATOR_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        step = classify_fork_vm_result(vm_result.result, &rejection);
        if (step == PM_COORDINATOR_REJECTED) {
            return finish_fork_rejection(
                coordinator, backend, backend_context, request.reply_token,
                fork_token, child_pid, vfs_cloned, child_endpoint, prepared_token,
                child_load_token, child_mapping_generation, reservation_token,
                rejection, response
            );
        }
        if (step != PM_COORDINATOR_ADVANCED) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        child_load_token = vm_result.output[0];
        child_mapping_generation = vm_result.output[1];
    }

    /* Phase 3: Kernel prepares child thread, endpoint, context, and pid=0 reply buffer. */
    pm_common_zero_bytes(&prepared, sizeof(prepared));
    status = backend->prepare_fork(
        backend_context, reservation_token, child_load_token, child_mapping_generation,
        parent_endpoint,
        pm_container_predict_child_ns_pid(coordinator->table, parent.slot, child_pid),
        &prepared
    );
    if (status == MICROS_SYSCALL_ABI_CAPACITY || status == MICROS_SYSCALL_ABI_STATE) {
        rejection = status == MICROS_SYSCALL_ABI_CAPACITY
            ? MICROS_PM_RESULT_NO_SPACE : MICROS_PM_RESULT_STATE;
        return finish_fork_rejection(
            coordinator, backend, backend_context, request.reply_token,
            fork_token, child_pid, vfs_cloned, child_endpoint, prepared_token,
            child_load_token, child_mapping_generation, reservation_token,
            rejection, response
        );
    }
    if (
        status != MICROS_SYSCALL_ABI_OK
        || prepared.version != MICROS_PM_PREPARED_VERSION
        || prepared.size != MICROS_PM_PREPARED_SIZE
        || prepared.prepared_token == 0
        || !pm_common_endpoint_is_concrete(prepared.endpoint)
        || prepared.reserved0 != 0
        || prepared.reserved1 != 0
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    prepared_token = prepared.prepared_token;
    child_endpoint = prepared.endpoint;

    /* Phase 4: VFS clones parent descriptors (shared open files, FD_CLOEXEC preserved). */
    {
        uint64_t args[5] = {fork_token, parent_endpoint, child_endpoint, child_pid, 0};
        if (
            pm_coordinator_vfs_exchange(
                coordinator, backend, backend_context,
                MICROS_VFS_CONTROL_FORK_PROCESS, args, &vfs_result
            ) != MICROS_PM_COORDINATOR_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        step = classify_fork_vfs_result(vfs_result.result, &rejection);
        if (step == PM_COORDINATOR_REJECTED) {
            return finish_fork_rejection(
                coordinator, backend, backend_context, request.reply_token,
                fork_token, child_pid, vfs_cloned, child_endpoint, prepared_token,
                child_load_token, child_mapping_generation, reservation_token,
                rejection, response
            );
        }
        if (step != PM_COORDINATOR_ADVANCED) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        vfs_cloned = true;
    }

    /* Phase 5: VM clones dynamic COW regions and shares resident/hidden pages VM_SHARED. */
    {
        uint64_t args[5] = {
            parent_endpoint, parent_load_token, child_load_token, child_mapping_generation, 0
        };
        if (
            pm_coordinator_vm_exchange(
                coordinator, backend, backend_context,
                MICROS_VM_CONTROL_FORK_DYNAMIC, args, &vm_result
            ) != MICROS_PM_COORDINATOR_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
        step = classify_fork_vm_result(vm_result.result, &rejection);
        if (step == PM_COORDINATOR_REJECTED) {
            return finish_fork_rejection(
                coordinator, backend, backend_context, request.reply_token,
                fork_token, child_pid, vfs_cloned, child_endpoint, prepared_token,
                child_load_token, child_mapping_generation, reservation_token,
                rejection, response
            );
        }
        if (step != PM_COORDINATOR_ADVANCED) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }

    /* Phase 6 (Non-failing commit): Sync container VFS view, activate child, commit VM load, publish PM record. */
    uint8_t child_mnt_ns = coordinator->table->container[parent.slot].mnt_ns;
    uint8_t child_net_ns = coordinator->table->container[parent.slot].net_ns;
    {
        const struct micros_pm_container_proc *pcp = &coordinator->table->container[parent.slot];
        uint8_t child_pns = pcp->pending_pid_ns != 0U ? pcp->pending_pid_ns : pcp->pid_ns;
        uint64_t child_ns_pid = pm_container_predict_child_ns_pid(
            coordinator->table, parent.slot, child_pid
        );

        if (pm_container_sync_proc_before_activate(
                coordinator, backend, backend_context,
                child_endpoint, child_pid, child_ns_pid,
                pcp->uts_ns, child_pns, pcp->cgroup_id, false,
                &child_mnt_ns, &child_net_ns
            ) != MICROS_PM_COORDINATOR_OK) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (
        backend->activate(
            backend_context, reservation_token, child_load_token,
            child_mapping_generation, prepared_token
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    {
        uint64_t args[5] = {child_load_token, child_mapping_generation, child_pid, 0, 0};
        if (
            pm_coordinator_vm_exchange(
                coordinator, backend, backend_context,
                MICROS_VM_CONTROL_COMMIT_LOAD, args, &vm_result
            ) != MICROS_PM_COORDINATOR_OK
            || vm_result.result != MICROS_VM_CONTROL_RESULT_OK
        ) {
            return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
        }
    }
    if (
        micros_pm_fork_complete(
            coordinator->table, parent, &parent_command, child_pid,
            child_endpoint, child_load_token, child_mapping_generation, &child_handle
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    coordinator->table->container[child_handle.slot].mnt_ns = child_mnt_ns;
    coordinator->table->container[child_handle.slot].net_ns = child_net_ns;
    if (
        pm_container_sync_child_peers(
            coordinator, backend, backend_context, child_handle.slot, false
        ) != MICROS_PM_COORDINATOR_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    {
        uint8_t child_prio = pm_container_effective_priority(
            coordinator->table, child_handle.slot
        );
        if (child_prio != MICROS_APPLICATION_SCHEDULER_PRIORITY && backend->set_priority != NULL) {
            (void)backend->set_priority(backend_context, child_endpoint, child_prio);
        }
    }
    return pm_coordinator_reply_response(
        MICROS_PM_MESSAGE_FORK, request.reply_token, MICROS_PM_RESULT_OK,
        pm_container_visible_pid(coordinator->table, parent.slot, child_handle.slot),
        MICROS_PM_EXIT_NONE, 0, response
    );
}
