#include "servers/pm/pm_control.h"

#include <stddef.h>
#include <stdint.h>

#include "lib/runtime/raw_syscall.h"
#include "micros/endpoint.h"
#include "micros/syscall_abi.h"

micros_runtime_result_t micros_pm_control_reserve(
    struct micros_pm_reservation_result *result
)
{
    if (result == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_RESERVE,
        (uint64_t)(uintptr_t)result,
        MICROS_PM_RESERVATION_SIZE,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_abort(uint64_t transaction)
{
    if (transaction == 0) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_ABORT_RESERVED,
        transaction,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_prepare_execution(
    uint64_t transaction,
    uint64_t load_token,
    uint64_t mapping_generation,
    struct micros_pm_prepared_result *result
)
{
    if (
        transaction == 0
        || load_token == 0
        || mapping_generation == 0
        || result == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_PREPARE_EXECUTION,
        transaction,
        load_token,
        mapping_generation,
        (uint64_t)(uintptr_t)result,
        MICROS_PM_PREPARED_SIZE,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_abort_prepared(
    uint64_t transaction,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t prepared_token
)
{
    if (
        transaction == 0
        || load_token == 0
        || mapping_generation == 0
        || prepared_token == 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_ABORT_PREPARED,
        transaction,
        load_token,
        mapping_generation,
        prepared_token,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_activate(
    uint64_t transaction,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t prepared_token
)
{
    if (
        transaction == 0
        || load_token == 0
        || mapping_generation == 0
        || prepared_token == 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_ACTIVATE,
        transaction,
        load_token,
        mapping_generation,
        prepared_token,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_exit_begin(
    uint32_t endpoint,
    struct micros_pm_exit_begin_result *result
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || result == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_EXIT_BEGIN,
        endpoint,
        (uint64_t)(uintptr_t)result,
        MICROS_PM_EXIT_BEGIN_SIZE,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_exit_detach(
    uint64_t exit_token,
    uint32_t endpoint
)
{
    if (
        exit_token == 0
        || endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_EXIT_DETACH,
        exit_token,
        endpoint,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_release_exited_process(
    uint64_t exit_token
)
{
    if (exit_token == 0) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_RELEASE_EXITED_PROCESS,
        exit_token,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_fault_dequeue(
    struct micros_pm_fault_exit_info *info
)
{
    if (info == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_FAULT_DEQUEUE,
        (uint64_t)(uintptr_t)info,
        MICROS_PM_FAULT_EXIT_INFO_SIZE,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_exec_begin(
    uint32_t caller_endpoint,
    uint64_t reservation_token,
    uint64_t staging_load_token,
    uint64_t staging_mapping_generation
)
{
    if (
        caller_endpoint == MICROS_ENDPOINT_NONE
        || caller_endpoint == MICROS_ENDPOINT_ANY
        || reservation_token == 0
        || staging_load_token == 0
        || staging_mapping_generation == 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_EXEC_BEGIN,
        caller_endpoint,
        reservation_token,
        staging_load_token,
        staging_mapping_generation,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_exec_finish(
    uint32_t caller_endpoint,
    uint64_t reservation_token,
    uint64_t final_load_token,
    uint64_t staging_mapping_generation,
    bool stop_on_entry
)
{
    if (
        caller_endpoint == MICROS_ENDPOINT_NONE
        || caller_endpoint == MICROS_ENDPOINT_ANY
        || reservation_token == 0
        || final_load_token == 0
        || staging_mapping_generation == 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_EXEC_FINISH,
        caller_endpoint,
        reservation_token,
        final_load_token,
        staging_mapping_generation,
        stop_on_entry ? 1U : 0U,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_prepare_fork(
    uint64_t transaction,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint32_t parent_endpoint,
    uint64_t child_pid,
    struct micros_pm_prepared_result *result
)
{
    if (
        transaction == 0
        || load_token == 0
        || mapping_generation == 0
        || parent_endpoint == MICROS_ENDPOINT_NONE
        || parent_endpoint == MICROS_ENDPOINT_ANY
        || child_pid == 0
        || result == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_PREPARE_FORK,
        transaction,
        load_token,
        mapping_generation,
        parent_endpoint,
        child_pid,
        (uint64_t)(uintptr_t)result,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_signal_stage(
    uint32_t endpoint,
    const struct micros_pm_signal_delivery *delivery
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || delivery == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_SIGNAL_STAGE,
        endpoint,
        ((uint64_t)(delivery->signo & UINT32_C(0xff)))
            | ((uint64_t)(uint8_t)(int8_t)delivery->si_code << 8)
            | ((uint64_t)(delivery->si_pid & UINT32_C(0xffff)) << 16)
            | ((uint64_t)(delivery->flags & UINT32_C(0xff)) << 32)
            | ((uint64_t)(delivery->si_uid & UINT32_C(0xffffff)) << 40),
        delivery->handler_pc,
        delivery->restorer_pc,
        delivery->saved_mask,
        delivery->si_value,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_signal_return(
    uint32_t endpoint,
    uint64_t frame_sp,
    struct micros_pm_signal_return_result *result
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || frame_sp == 0
        || result == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_SIGNAL_RETURN,
        endpoint,
        frame_sp,
        (uint64_t)(uintptr_t)result,
        MICROS_PM_SIGNAL_RETURN_SIZE,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_signal_stop(
    uint32_t endpoint,
    bool stop
)
{
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_SIGNAL_STOP,
        endpoint,
        stop ? 1 : 0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_kill_begin(
    uint32_t endpoint,
    struct micros_pm_exit_begin_result *result
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || result == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_KILL_BEGIN,
        endpoint,
        (uint64_t)(uintptr_t)result,
        MICROS_PM_EXIT_BEGIN_SIZE,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_clock_read(
    uint32_t endpoint,
    struct micros_pm_clock_info *result
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || result == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_CLOCK_READ,
        endpoint,
        (uint64_t)(uintptr_t)result,
        MICROS_PM_CLOCK_INFO_SIZE,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_timer_arm(uint64_t deadline_ns)
{
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_TIMER_ARM,
        deadline_ns,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_rusage_read(
    uint32_t endpoint,
    struct micros_pm_rusage_snapshot *result
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || result == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_RUSAGE_READ,
        endpoint,
        (uint64_t)(uintptr_t)result,
        MICROS_PM_RUSAGE_SNAPSHOT_SIZE,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_trace_regs(
    uint32_t endpoint,
    bool write,
    struct micros_user_context *context
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || context == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_TRACE_REGS,
        endpoint,
        write ? 1U : 0U,
        (uint64_t)(uintptr_t)context,
        sizeof(*context),
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_trace_mem(
    uint32_t endpoint,
    uint32_t mode,
    uint64_t target_va,
    void *buffer,
    uint32_t length
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || mode > MICROS_PM_TRACE_MEM_WRITE_TEXT
        || target_va == 0
        || buffer == NULL
        || length == 0
        || length > MICROS_PM_TRACE_MEM_MAX
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_TRACE_MEM,
        endpoint,
        mode,
        target_va,
        (uint64_t)(uintptr_t)buffer,
        length,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_trace_resume(uint32_t endpoint)
{
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_TRACE_RESUME,
        endpoint,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_trace_syscall(
    uint32_t endpoint,
    bool enable
)
{
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_TRACE_SYSCALL,
        endpoint,
        enable ? 1U : 0U,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_shutdown(uint32_t mode)
{
    if (
        mode != MICROS_PM_SHUTDOWN_POWEROFF
        && mode != MICROS_PM_SHUTDOWN_REBOOT
        && mode != MICROS_PM_SHUTDOWN_HALT
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_SHUTDOWN,
        mode,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_query_load(
    struct micros_load_info *info_out
)
{
    if (info_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_QUERY_LOAD,
        (uint64_t)(uintptr_t)info_out,
        MICROS_LOAD_INFO_SIZE,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_system_snapshot(
    struct micros_kernel_system_snapshot *snapshot_out
)
{
    if (snapshot_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_SYSTEM_SNAPSHOT,
        (uint64_t)(uintptr_t)snapshot_out,
        MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_set_priority(
    uint32_t endpoint,
    uint8_t priority
)
{
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_SET_PRIORITY,
        endpoint,
        (uint64_t)priority,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_set_affinity(
    uint32_t endpoint,
    uint64_t cpu_mask
)
{
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY || cpu_mask == 0U) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_SET_AFFINITY,
        endpoint,
        cpu_mask,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_get_affinity(
    uint32_t endpoint
)
{
    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_GET_AFFINITY,
        endpoint,
        0,
        0,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}

micros_runtime_result_t micros_pm_control_service_reincarnate(
    uint32_t endpoint,
    struct micros_pm_reincarnate_result *result
)
{
    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || result == NULL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return micros_runtime_raw_syscall(
        MICROS_PM_CONTROL_SERVICE_REINCARNATE,
        endpoint,
        (uint64_t)(uintptr_t)result,
        MICROS_PM_REINCARNATE_RESULT_SIZE,
        0,
        0,
        0,
        MICROS_SYSCALL_ABI_PM_CONTROL
    );
}
