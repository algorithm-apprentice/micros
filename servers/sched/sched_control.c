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
