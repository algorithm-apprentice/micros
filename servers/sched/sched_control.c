#include "servers/sched/sched_control.h"

#include "lib/runtime/raw_syscall.h"
#include "micros/syscall_abi.h"

micros_runtime_result_t micros_sched_control_attach_syscall(
    uint64_t balance_interval_ticks
)
{
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_ATTACH,
        balance_interval_ticks,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}

micros_runtime_result_t micros_sched_control_set_policy_syscall(
    micros_endpoint_t target_endpoint,
    uint8_t priority,
    uint64_t quantum_counter_ticks,
    uint32_t flags
)
{
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_SET_POLICY,
        target_endpoint,
        priority,
        quantum_counter_ticks,
        flags,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}

micros_runtime_result_t micros_sched_control_poll_event_syscall(
    struct micros_sched_quantum_event *event_out
)
{
    if (event_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_POLL_EVENT,
        (uintptr_t)event_out,
        sizeof(*event_out),
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}

micros_runtime_result_t micros_sched_control_detach_syscall(void)
{
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_DETACH,
        0,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}

micros_runtime_result_t micros_sched_control_query_load_syscall(
    struct micros_load_info *info_out
)
{
    if (info_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_QUERY_LOAD,
        (uintptr_t)info_out,
        sizeof(*info_out),
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}

micros_runtime_result_t micros_sched_control_perf_query_syscall(
    struct micros_perf_snapshot *snap_out
)
{
    if (snap_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_PERF_QUERY,
        (uintptr_t)snap_out,
        sizeof(*snap_out),
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}

micros_runtime_result_t micros_sched_control_perf_control_syscall(
    uint32_t op,
    uint32_t period_ticks,
    uint32_t flags,
    micros_endpoint_t target_endpoint
)
{
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_PERF_CONTROL,
        op,
        period_ticks,
        flags,
        target_endpoint,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}

micros_runtime_result_t micros_sched_control_perf_drain_syscall(
    struct micros_perf_sample_batch *batch_out,
    uint32_t max_samples
)
{
    if (batch_out == NULL || max_samples == 0U || max_samples > MICROS_PERF_DRAIN_MAX) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_PERF_DRAIN,
        (uintptr_t)batch_out,
        sizeof(*batch_out),
        max_samples,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}

micros_runtime_result_t micros_sched_control_lockstat_syscall(
    struct micros_lockstat_snapshot *snap_out
)
{
    if (snap_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_SCHED_CONTROL_LOCKSTAT,
        (uintptr_t)snap_out,
        sizeof(*snap_out),
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_SCHED_CONTROL
    );
}
