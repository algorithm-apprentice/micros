#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"

struct coordinator_exit_transaction {
    struct micros_pm_coordinator *coordinator;
    const struct micros_pm_coordinator_backend *backend;
    void *context;
    struct micros_pm_process_handle process;
    micros_endpoint_t endpoint;
    uint64_t pid;
    uint64_t pgid;
    uint64_t sid;
    uint64_t child_slot_mask;
    bool had_ctty;
    bool self_was_orphaned;
    uint64_t exit_token;
    uint64_t load_token;
    uint64_t mapping_generation;
    struct micros_pm_process_handle former_tracer;
    uint32_t core_signal;
    uint8_t exited_pid_ns;
    uint8_t exited_cgroup_id;
    bool was_ns_init;
    uint64_t cpu_usage_ns;
};

static void capture_exit_job_context(struct coordinator_exit_transaction *exit)
{
    const struct micros_pm_table *table = exit->coordinator->table;
    const struct micros_pm_process_record *rec = &table->records[exit->process.slot];
    uint64_t mask = 0;

    exit->exited_pid_ns = table->container[exit->process.slot].pid_ns;
    exit->exited_cgroup_id = table->container[exit->process.slot].cgroup_id;
    exit->was_ns_init = pm_container_is_ns_init(table, exit->process.slot);
    exit->cpu_usage_ns = table->ext[exit->process.slot].self_rusage.utime_ns
        + table->ext[exit->process.slot].self_rusage.stime_ns;
    exit->pgid = rec->pgid;
    exit->sid = rec->sid;
    exit->had_ctty = rec->has_ctty;
    exit->self_was_orphaned = pm_job_is_pgrp_orphaned(table, rec->pgid, rec->sid);
    if (!rec->reaper) {
        for (uint16_t i = 0; i < MICROS_PM_PROCESS_CAPACITY; ++i) {
            const struct micros_pm_process_record *child = &table->records[i];

            if (
                child->state == MICROS_PM_PROCESS_RUNNING
                && pm_common_handles_equal(child->parent, exit->process)
                && child->sid == rec->sid
                && child->pgid != rec->pgid
            ) {
                mask |= UINT64_C(1) << i;
            }
        }
    }
    exit->child_slot_mask = mask;
}

static enum micros_pm_coordinator_error release_vfs_process(
    struct coordinator_exit_transaction *exit
)
{
    uint64_t arguments[5] = {exit->exit_token, exit->endpoint, exit->pid, 0, 0};
    struct micros_pm_coordinator_control_result result;

    if (pm_coordinator_vfs_exchange(
        exit->coordinator, exit->backend, exit->context, MICROS_VFS_CONTROL_EXIT_PROCESS,
        arguments, &result
    ) != MICROS_PM_COORDINATOR_OK || result.result != MICROS_VFS_CONTROL_RESULT_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error detach_execution(
    struct coordinator_exit_transaction *exit
)
{
    if (
        exit->backend->exit_detach(exit->context, exit->exit_token, exit->endpoint)
            != MICROS_SYSCALL_ABI_OK
        || micros_pm_exit_detach(exit->coordinator->table, exit->process, exit->exit_token)
            != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error release_vm_mappings(
    struct coordinator_exit_transaction *exit
)
{
    uint64_t arguments[5] = {
        exit->exit_token, exit->load_token, exit->mapping_generation, exit->pid, 0,
    };
    struct micros_pm_coordinator_control_result result;

    if (
        pm_coordinator_vm_exchange(
            exit->coordinator, exit->backend, exit->context, MICROS_VM_CONTROL_EXIT_RELEASE,
            arguments, &result
        ) != MICROS_PM_COORDINATOR_OK || result.result != MICROS_VM_CONTROL_RESULT_OK
        || micros_pm_exit_release_vm(
            exit->coordinator->table, exit->process, exit->exit_token
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error release_process_and_complete_waits(
    struct coordinator_exit_transaction *exit
)
{
    struct micros_pm_wait_outcomes outcomes;

    if (
        exit->backend->release_exited_process(exit->context, exit->exit_token)
            != MICROS_SYSCALL_ABI_OK
        || micros_pm_exit_release_process(
            exit->coordinator->table, exit->process, exit->exit_token, &outcomes
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return pm_coordinator_complete_wait_outcomes(
        exit->coordinator, exit->backend, exit->context, &outcomes
    );
}

static enum micros_pm_coordinator_error run_stopped_exit(
    struct coordinator_exit_transaction *exit
)
{
    struct micros_pm_process_handle parent =
        exit->coordinator->table->records[exit->process.slot].parent;
    enum micros_pm_coordinator_error error = release_vfs_process(exit);

    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    error = detach_execution(exit);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    error = release_vm_mappings(exit);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    error = release_process_and_complete_waits(exit);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    error = pm_ptrace_on_tracer_exit(
        exit->coordinator, exit->backend, exit->context, exit->process
    );
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    error = pm_ptrace_on_tracee_exit(
        exit->coordinator, exit->backend, exit->context, exit->process, exit->former_tracer
    );
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    error = pm_timer_rearm_kernel(exit->coordinator, exit->backend, exit->context);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    if (!pm_common_handle_is_none(parent)) {
        bool ignored_died = false;

        error = pm_coordinator_post_signal(
            exit->coordinator, exit->backend, exit->context, parent,
            MICROS_SIGCHLD, false, &ignored_died
        );
        if (error != MICROS_PM_COORDINATOR_OK) {
            return error;
        }
    }
    error = pm_job_on_process_exit(
        exit->coordinator, exit->backend, exit->context,
        exit->pid, exit->pgid, exit->sid, exit->had_ctty,
        exit->self_was_orphaned, exit->child_slot_mask
    );
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    error = pm_container_on_process_exit(
        exit->coordinator, exit->backend, exit->context,
        exit->exited_pid_ns, exit->was_ns_init, exit->exited_cgroup_id, exit->cpu_usage_ns
    );
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    pm_service_on_process_exit(exit->coordinator, exit->process, exit->endpoint);
    return pm_shutdown_on_process_exit(exit->coordinator, exit->backend, exit->context);
}

static bool exit_backend_is_complete(const struct micros_pm_coordinator_backend *backend)
{
    return backend != NULL && backend->exit_begin != NULL && backend->exit_detach != NULL
        && backend->release_exited_process != NULL && backend->call != NULL && backend->reply != NULL;
}

static enum micros_pm_coordinator_error stop_and_commit_exit(
    struct coordinator_exit_transaction *exit, struct pm_exit_begin_plan *plan,
    bool *rejected
)
{
    struct micros_pm_exit_begin_result result;
    struct micros_pm_exit_effects effects;
    micros_runtime_result_t status;

    *rejected = false;
    pm_common_zero_bytes(&result, sizeof(result));
    status = exit->backend->exit_begin(exit->context, exit->endpoint, &result);
    if (status == MICROS_SYSCALL_ABI_STATE) {
        *rejected = true;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (
        status != MICROS_SYSCALL_ABI_OK || result.version != MICROS_PM_EXIT_BEGIN_VERSION
        || result.size != MICROS_PM_EXIT_BEGIN_SIZE || result.exit_token == 0
        || result.reserved[0] != 0 || result.reserved[1] != 0
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    exit->exit_token = result.exit_token;
    pm_rusage_snapshot_process(
        exit->coordinator->table, exit->backend, exit->context,
        exit->process.slot, exit->endpoint
    );
    if (
        exit->core_signal != 0
        && pm_core_dump_try_write(
            exit->coordinator, exit->backend, exit->context,
            exit->process, exit->endpoint, exit->core_signal
        )
    ) {
        plan->exit_code |= MICROS_PM_EXIT_FLAG_COREDUMP;
    }
    exit->former_tracer = exit->coordinator->table->ext[exit->process.slot].tracer;
    pm_common_zero_bytes(
        &exit->coordinator->table->ext[exit->process.slot].tracer,
        sizeof(exit->coordinator->table->ext[exit->process.slot].tracer)
    );
    exit->coordinator->table->ext[exit->process.slot].trace_flags = 0;
    exit->coordinator->table->ext[exit->process.slot].trace_stop_signal = 0;
    capture_exit_job_context(exit);
    pm_exit_commit_begin(plan, result.exit_token, &effects);
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error micros_pm_coordinator_exit_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct coordinator_exit_transaction exit;
    struct pm_exit_begin_plan plan;
    enum micros_pm_result rejection;
    enum micros_pm_model_error model_error;
    enum micros_pm_coordinator_error error;
    enum pm_coordinator_step step;
    bool rejected;

    if (coordinator == NULL || message == NULL || response == NULL
        || !exit_backend_is_complete(backend)) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&exit, sizeof(exit));
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_EXIT, message, &request, &exit.process, &rejection
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (step == PM_COORDINATOR_REJECTED) {
        return pm_coordinator_reply_response(
            message->type, message->reply_token, rejection, 0, MICROS_PM_EXIT_NONE, 0, response
        );
    }
    model_error = pm_exit_prepare_begin(
        coordinator->table, exit.process, MICROS_PM_EXIT_NORMAL, request.exit_code, &plan
    );
    if (model_error == MICROS_PM_MODEL_ERROR_BUSY) {
        return pm_coordinator_reply_response(
            request.type, request.reply_token, MICROS_PM_RESULT_BUSY, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    if (model_error != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    exit.coordinator = coordinator;
    exit.backend = backend;
    exit.context = backend_context;
    exit.endpoint = request.source;
    exit.pid = plan.record->pid;
    exit.load_token = plan.record->load_token;
    exit.mapping_generation = plan.record->mapping_generation;
    error = stop_and_commit_exit(&exit, &plan, &rejected);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    if (rejected) {
        return pm_coordinator_reply_response(
            request.type, request.reply_token, MICROS_PM_RESULT_STATE, 0,
            MICROS_PM_EXIT_NONE, 0, response
        );
    }
    error = run_stopped_exit(&exit);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    error = pm_service_drain_pending_restarts(coordinator, backend, backend_context);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    pm_coordinator_no_reply_response(MICROS_PM_COORDINATOR_RESPONSE_EXIT_ACCEPTED, response);
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error micros_pm_coordinator_fault_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t endpoint,
    int32_t exit_code
)
{
    struct coordinator_exit_transaction exit;
    struct pm_exit_begin_plan plan;
    enum micros_pm_model_error model_error;
    enum micros_pm_coordinator_error error;
    uint64_t pid = 0;
    bool rejected = false;

    if (coordinator == NULL || !exit_backend_is_complete(backend)) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (
        pm_coordinator_validate_instance(coordinator) != MICROS_PM_COORDINATOR_OK
        || !coordinator->table->runtime_enabled
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (pm_service_on_core_fault(coordinator, endpoint)) {
        return pm_service_drain_pending_restarts(coordinator, backend, backend_context);
    }
    pm_common_zero_bytes(&exit, sizeof(exit));
    model_error = pm_core_find_running_by_endpoint_prevalidated(
        coordinator->table, endpoint, &exit.process, &pid
    );
    if (model_error != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_STATE;
    }
    {
        struct micros_pm_process_record *rec = &coordinator->table->records[exit.process.slot];
        enum micros_pm_exit_kind kind = MICROS_PM_EXIT_FAULT;
        int32_t final_code = exit_code;

        if (rec->signals.deferred_kill_signal != 0) {
            kind = MICROS_PM_EXIT_SIGNALED;
            final_code = (int32_t)rec->signals.deferred_kill_signal;
            rec->signals.deferred_kill_signal = 0;
            exit.core_signal = (uint32_t)final_code;
        } else if (exit_code == (int32_t)MICROS_FAULT_CAUSE_SIGNAL_STACK) {
            kind = MICROS_PM_EXIT_SIGNALED;
            final_code = (int32_t)MICROS_SIGSEGV;
            exit.core_signal = MICROS_SIGSEGV;
        } else if (exit_code == (int32_t)MICROS_FAULT_CAUSE_OOM) {
            kind = MICROS_PM_EXIT_SIGNALED;
            final_code = (int32_t)MICROS_SIGKILL;
            exit.core_signal = 0U;
        } else if (
            exit_code == (int32_t)MICROS_FAULT_CAUSE_SYSCALL_ENTRY
            || exit_code == (int32_t)MICROS_FAULT_CAUSE_SYSCALL_EXIT
        ) {
            if (
                pm_ptrace_is_traced(coordinator->table, exit.process.slot)
                && (coordinator->table->ext[exit.process.slot].trace_flags
                    & MICROS_PM_TRACE_FLAG_SYSCALL) != 0U
            ) {
                return pm_ptrace_stop_syscall(
                    coordinator, backend, backend_context, exit.process,
                    exit_code == (int32_t)MICROS_FAULT_CAUSE_SYSCALL_ENTRY
                        ? MICROS_PM_PTRACE_EVENT_SYSCALL_ENTRY
                        : MICROS_PM_PTRACE_EVENT_SYSCALL_EXIT
                );
            }
            if (backend->trace_syscall != NULL) {
                (void)backend->trace_syscall(backend_context, rec->endpoint, false);
            }
            if (
                backend->trace_resume == NULL
                || backend->trace_resume(backend_context, rec->endpoint)
                    != MICROS_SYSCALL_ABI_OK
            ) {
                return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
            }
            return MICROS_PM_COORDINATOR_OK;
        } else if (
            pm_ptrace_is_traced(coordinator->table, exit.process.slot)
            && pm_signal_fault_cause_to_signo(exit_code) != 0
        ) {
            return pm_ptrace_stop_and_notify(
                coordinator, backend, backend_context, exit.process,
                pm_signal_fault_cause_to_signo(exit_code), true, false
            );
        } else if (
            pm_coordinator_try_deliver_fault_signal(
                coordinator, backend, backend_context, exit.process, exit_code, &error
            )
        ) {
            return error;
        } else {
            exit.core_signal = pm_signal_fault_cause_to_signo(exit_code);
        }
        model_error = pm_exit_prepare_begin(
            coordinator->table, exit.process, kind, final_code, &plan
        );
    }
    if (model_error != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    exit.coordinator = coordinator;
    exit.backend = backend;
    exit.context = backend_context;
    exit.endpoint = endpoint;
    exit.pid = pid;
    exit.load_token = plan.record->load_token;
    exit.mapping_generation = plan.record->mapping_generation;
    error = stop_and_commit_exit(&exit, &plan, &rejected);
    if (error != MICROS_PM_COORDINATOR_OK || rejected) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    error = run_stopped_exit(&exit);
    if (error != MICROS_PM_COORDINATOR_OK) {
        return error;
    }
    return pm_service_drain_pending_restarts(coordinator, backend, backend_context);
}

enum micros_pm_coordinator_error pm_coordinator_kill_process(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target,
    uint32_t signo,
    bool *deferred
)
{
    struct coordinator_exit_transaction exit;
    struct pm_exit_begin_plan plan;
    struct micros_pm_exit_begin_result result;
    struct micros_pm_exit_effects effects;
    enum micros_pm_model_error model_error;
    micros_runtime_result_t status;

    *deferred = false;
    if (
        coordinator == NULL || backend == NULL || backend->kill_begin == NULL
        || backend->exit_detach == NULL || backend->release_exited_process == NULL
        || backend->call == NULL || backend->reply == NULL
    ) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&exit, sizeof(exit));
    exit.process = target;
    model_error = pm_exit_prepare_begin(
        coordinator->table, target, MICROS_PM_EXIT_SIGNALED, (int32_t)signo, &plan
    );
    if (model_error == MICROS_PM_MODEL_ERROR_BUSY) {
        *deferred = true;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (model_error != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    exit.coordinator = coordinator;
    exit.backend = backend;
    exit.context = backend_context;
    exit.endpoint = plan.record->endpoint;
    exit.pid = plan.record->pid;
    exit.load_token = plan.record->load_token;
    exit.mapping_generation = plan.record->mapping_generation;
    pm_common_zero_bytes(&result, sizeof(result));
    status = backend->kill_begin(backend_context, exit.endpoint, &result);
    if (status == MICROS_SYSCALL_ABI_STATE) {
        *deferred = true;
        return MICROS_PM_COORDINATOR_OK;
    }
    if (
        status != MICROS_SYSCALL_ABI_OK || result.version != MICROS_PM_EXIT_BEGIN_VERSION
        || result.size != MICROS_PM_EXIT_BEGIN_SIZE || result.exit_token == 0
        || result.reserved[0] != 0 || result.reserved[1] != 0
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    exit.exit_token = result.exit_token;
    pm_rusage_snapshot_process(
        coordinator->table, backend, backend_context, target.slot, exit.endpoint
    );
    if (
        pm_core_dump_try_write(
            coordinator, backend, backend_context, target, exit.endpoint, signo
        )
    ) {
        plan.exit_code |= MICROS_PM_EXIT_FLAG_COREDUMP;
    }
    exit.former_tracer = coordinator->table->ext[target.slot].tracer;
    pm_common_zero_bytes(
        &coordinator->table->ext[target.slot].tracer,
        sizeof(coordinator->table->ext[target.slot].tracer)
    );
    coordinator->table->ext[target.slot].trace_flags = 0;
    coordinator->table->ext[target.slot].trace_stop_signal = 0;
    capture_exit_job_context(&exit);
    pm_exit_commit_begin(&plan, result.exit_token, &effects);
    return run_stopped_exit(&exit);
}
