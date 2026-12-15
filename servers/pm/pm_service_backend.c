#include "servers/pm/pm_service_internal.h"

static micros_runtime_result_t service_backend_reserve(
    void *context, struct micros_pm_reservation_result *result
)
{
    (void)context;
    return micros_pm_control_reserve(result);
}

static micros_runtime_result_t service_backend_abort_reserved(void *context, uint64_t transaction)
{
    (void)context;
    return micros_pm_control_abort(transaction);
}

static micros_runtime_result_t service_backend_prepare(
    void *context, uint64_t transaction, uint64_t load_token, uint64_t generation,
    struct micros_pm_prepared_result *result
)
{
    (void)context;
    return micros_pm_control_prepare_execution(transaction, load_token, generation, result);
}

static micros_runtime_result_t service_backend_prepare_fork(
    void *context, uint64_t transaction, uint64_t load_token, uint64_t generation,
    micros_endpoint_t parent_endpoint, uint64_t child_pid,
    struct micros_pm_prepared_result *result
)
{
    (void)context;
    return micros_pm_control_prepare_fork(
        transaction, load_token, generation, parent_endpoint, child_pid, result
    );
}

static micros_runtime_result_t service_backend_abort_prepared(
    void *context, uint64_t transaction, uint64_t load_token, uint64_t generation, uint64_t prepared
)
{
    (void)context;
    return micros_pm_control_abort_prepared(transaction, load_token, generation, prepared);
}

static micros_runtime_result_t service_backend_activate(
    void *context, uint64_t transaction, uint64_t load_token, uint64_t generation, uint64_t prepared
)
{
    (void)context;
    return micros_pm_control_activate(transaction, load_token, generation, prepared);
}

static micros_runtime_result_t service_backend_exit_begin(
    void *context, micros_endpoint_t endpoint, struct micros_pm_exit_begin_result *result
)
{
    (void)context;
    return micros_pm_control_exit_begin(endpoint, result);
}

static micros_runtime_result_t service_backend_exit_detach(
    void *context, uint64_t transaction, micros_endpoint_t endpoint
)
{
    (void)context;
    return micros_pm_control_exit_detach(transaction, endpoint);
}

static micros_runtime_result_t service_backend_release(void *context, uint64_t transaction)
{
    (void)context;
    return micros_pm_control_release_exited_process(transaction);
}

static micros_runtime_result_t service_backend_exec_begin(
    void *context, micros_endpoint_t caller_endpoint, uint64_t reservation_token,
    uint64_t staging_load_token, uint64_t staging_mapping_generation
)
{
    (void)context;
    return micros_pm_control_exec_begin(
        caller_endpoint, reservation_token, staging_load_token, staging_mapping_generation
    );
}

static micros_runtime_result_t service_backend_exec_finish(
    void *context, micros_endpoint_t caller_endpoint, uint64_t reservation_token,
    uint64_t final_load_token, uint64_t staging_mapping_generation, bool stop_on_entry
)
{
    (void)context;
    return micros_pm_control_exec_finish(
        caller_endpoint, reservation_token, final_load_token,
        staging_mapping_generation, stop_on_entry
    );
}

static micros_runtime_result_t service_backend_signal_stage(
    void *context, micros_endpoint_t endpoint, const struct micros_pm_signal_delivery *delivery
)
{
    (void)context;
    return micros_pm_control_signal_stage(endpoint, delivery);
}

static micros_runtime_result_t service_backend_signal_return(
    void *context, micros_endpoint_t endpoint, uint64_t frame_sp,
    struct micros_pm_signal_return_result *result
)
{
    (void)context;
    return micros_pm_control_signal_return(endpoint, frame_sp, result);
}

static micros_runtime_result_t service_backend_signal_stop(
    void *context, micros_endpoint_t endpoint, bool stop
)
{
    (void)context;
    return micros_pm_control_signal_stop(endpoint, stop);
}

static micros_runtime_result_t service_backend_kill_begin(
    void *context, micros_endpoint_t endpoint, struct micros_pm_exit_begin_result *result
)
{
    (void)context;
    return micros_pm_control_kill_begin(endpoint, result);
}

static micros_runtime_result_t service_backend_clock_read(
    void *context, micros_endpoint_t endpoint, struct micros_pm_clock_info *result
)
{
    (void)context;
    return micros_pm_control_clock_read(endpoint, result);
}

static micros_runtime_result_t service_backend_timer_arm(void *context, uint64_t deadline_ns)
{
    (void)context;
    return micros_pm_control_timer_arm(deadline_ns);
}

static micros_runtime_result_t service_backend_rusage_read(
    void *context, micros_endpoint_t endpoint, struct micros_pm_rusage_snapshot *result
)
{
    (void)context;
    return micros_pm_control_rusage_read(endpoint, result);
}

static micros_runtime_result_t service_backend_trace_regs(
    void *context, micros_endpoint_t endpoint, bool write, struct micros_user_context *regs
)
{
    (void)context;
    return micros_pm_control_trace_regs(endpoint, write, regs);
}

static micros_runtime_result_t service_backend_trace_mem(
    void *context, micros_endpoint_t endpoint, uint32_t mode, uint64_t target_va,
    void *buffer, uint32_t length
)
{
    (void)context;
    return micros_pm_control_trace_mem(endpoint, mode, target_va, buffer, length);
}

static micros_runtime_result_t service_backend_trace_resume(
    void *context, micros_endpoint_t endpoint
)
{
    (void)context;
    return micros_pm_control_trace_resume(endpoint);
}

static micros_runtime_result_t service_backend_trace_syscall(
    void *context, micros_endpoint_t endpoint, bool enable
)
{
    (void)context;
    return micros_pm_control_trace_syscall(endpoint, enable);
}

static micros_runtime_result_t service_backend_system_shutdown(
    void *context, uint32_t mode
)
{
    (void)context;
    return micros_pm_control_shutdown(mode);
}

static micros_runtime_result_t service_backend_query_load(
    void *context, struct micros_load_info *info_out
)
{
    (void)context;
    return micros_pm_control_query_load(info_out);
}

static micros_runtime_result_t service_backend_system_snapshot(
    void *context, struct micros_kernel_system_snapshot *snapshot_out
)
{
    (void)context;
    return micros_pm_control_system_snapshot(snapshot_out);
}

static micros_runtime_result_t service_backend_set_priority(
    void *context, micros_endpoint_t endpoint, uint8_t priority
)
{
    (void)context;
    return micros_pm_control_set_priority(endpoint, priority);
}

static micros_runtime_result_t service_backend_set_affinity(
    void *context, micros_endpoint_t endpoint, uint64_t cpu_mask
)
{
    (void)context;
    return micros_pm_control_set_affinity(endpoint, cpu_mask);
}

static micros_runtime_result_t service_backend_get_affinity(
    void *context, micros_endpoint_t endpoint
)
{
    (void)context;
    return micros_pm_control_get_affinity(endpoint);
}

static micros_runtime_result_t service_backend_grant_create(
    void *context, micros_endpoint_t grantee, uintptr_t base, size_t size,
    uint32_t permissions, micros_grant_t *grant
)
{
    (void)context;
    return micros_runtime_grant_create(grantee, base, size, permissions, grant);
}

static micros_runtime_result_t service_backend_grant_revoke(void *context, micros_grant_t grant)
{
    (void)context;
    return micros_runtime_grant_revoke(grant);
}

static micros_runtime_result_t service_backend_reincarnate_core_service(
    void *context, micros_endpoint_t old_endpoint, struct micros_pm_reincarnate_result *result
)
{
    (void)context;
    return micros_pm_control_service_reincarnate(old_endpoint, result);
}

static micros_runtime_result_t service_backend_grant_copy(
    void *context, micros_endpoint_t grantor, micros_grant_t grant, size_t offset,
    uintptr_t local, size_t size
)
{
    (void)context;
    return micros_runtime_grant_copy_from(grantor, grant, offset, local, size);
}

static micros_runtime_result_t service_backend_grant_copy_to(
    void *context, micros_endpoint_t grantor, micros_grant_t grant, size_t offset,
    uintptr_t local, size_t size
)
{
    (void)context;
    return micros_runtime_grant_copy_to(grantor, grant, offset, local, size);
}

static micros_runtime_result_t service_backend_call(
    void *context, micros_endpoint_t peer, struct micros_ipc_message *message
)
{
    (void)context;
    return micros_runtime_call(peer, message);
}

static micros_runtime_result_t service_backend_reply(
    void *context, uint64_t token, const struct micros_ipc_message *message
)
{
    micros_runtime_result_t res = micros_runtime_reply(token, message);

    (void)context;
    if (res == MICROS_SYSCALL_ABI_REPLY_TOKEN) {
        return MICROS_SYSCALL_ABI_OK;
    }
    return res;
}

const struct micros_pm_coordinator_backend *pm_service_backend_get(void)
{
    static const struct micros_pm_coordinator_backend backend = {
        .reserve = service_backend_reserve,
        .abort_reserved = service_backend_abort_reserved,
        .prepare_execution = service_backend_prepare,
        .prepare_fork = service_backend_prepare_fork,
        .abort_prepared = service_backend_abort_prepared,
        .activate = service_backend_activate,
        .exit_begin = service_backend_exit_begin,
        .exit_detach = service_backend_exit_detach,
        .release_exited_process = service_backend_release,
        .exec_begin = service_backend_exec_begin,
        .exec_finish = service_backend_exec_finish,
        .signal_stage = service_backend_signal_stage,
        .signal_return = service_backend_signal_return,
        .signal_stop = service_backend_signal_stop,
        .kill_begin = service_backend_kill_begin,
        .clock_read = service_backend_clock_read,
        .timer_arm = service_backend_timer_arm,
        .rusage_read = service_backend_rusage_read,
        .trace_regs = service_backend_trace_regs,
        .trace_mem = service_backend_trace_mem,
        .trace_resume = service_backend_trace_resume,
        .trace_syscall = service_backend_trace_syscall,
        .system_shutdown = service_backend_system_shutdown,
        .query_load = service_backend_query_load,
        .system_snapshot = service_backend_system_snapshot,
        .set_priority = service_backend_set_priority,
        .set_affinity = service_backend_set_affinity,
        .get_affinity = service_backend_get_affinity,
        .reincarnate_core_service = service_backend_reincarnate_core_service,
        .grant_create = service_backend_grant_create,
        .grant_revoke = service_backend_grant_revoke,
        .grant_copy_from = service_backend_grant_copy,
        .grant_copy_to = service_backend_grant_copy_to,
        .call = service_backend_call,
        .reply = service_backend_reply,
    };

    return &backend;
}
