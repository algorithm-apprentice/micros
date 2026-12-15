#ifndef MICROS_SERVERS_PM_CONTROL_H
#define MICROS_SERVERS_PM_CONTROL_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/pm.h"
#include "micros/runtime.h"
#include "micros/signal.h"

micros_runtime_result_t micros_pm_control_reserve(
    struct micros_pm_reservation_result *result
);

micros_runtime_result_t micros_pm_control_abort(uint64_t transaction);

micros_runtime_result_t micros_pm_control_prepare_execution(
    uint64_t transaction,
    uint64_t load_token,
    uint64_t mapping_generation,
    struct micros_pm_prepared_result *result
);

micros_runtime_result_t micros_pm_control_prepare_fork(
    uint64_t transaction,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint32_t parent_endpoint,
    uint64_t child_pid,
    struct micros_pm_prepared_result *result
);

micros_runtime_result_t micros_pm_control_abort_prepared(
    uint64_t transaction,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t prepared_token
);

micros_runtime_result_t micros_pm_control_activate(
    uint64_t transaction,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t prepared_token
);

micros_runtime_result_t micros_pm_control_exit_begin(
    uint32_t endpoint,
    struct micros_pm_exit_begin_result *result
);

micros_runtime_result_t micros_pm_control_exit_detach(
    uint64_t exit_token,
    uint32_t endpoint
);

micros_runtime_result_t micros_pm_control_release_exited_process(
    uint64_t exit_token
);

micros_runtime_result_t micros_pm_control_fault_dequeue(
    struct micros_pm_fault_exit_info *info
);

micros_runtime_result_t micros_pm_control_exec_begin(
    uint32_t caller_endpoint,
    uint64_t reservation_token,
    uint64_t staging_load_token,
    uint64_t staging_mapping_generation
);

micros_runtime_result_t micros_pm_control_exec_finish(
    uint32_t caller_endpoint,
    uint64_t reservation_token,
    uint64_t final_load_token,
    uint64_t staging_mapping_generation,
    bool stop_on_entry
);

micros_runtime_result_t micros_pm_control_signal_stage(
    uint32_t endpoint,
    const struct micros_pm_signal_delivery *delivery
);

micros_runtime_result_t micros_pm_control_signal_return(
    uint32_t endpoint,
    uint64_t frame_sp,
    struct micros_pm_signal_return_result *result
);

micros_runtime_result_t micros_pm_control_signal_stop(
    uint32_t endpoint,
    bool stop
);

micros_runtime_result_t micros_pm_control_kill_begin(
    uint32_t endpoint,
    struct micros_pm_exit_begin_result *result
);

micros_runtime_result_t micros_pm_control_clock_read(
    uint32_t endpoint,
    struct micros_pm_clock_info *result
);

micros_runtime_result_t micros_pm_control_timer_arm(uint64_t deadline_ns);

micros_runtime_result_t micros_pm_control_rusage_read(
    uint32_t endpoint,
    struct micros_pm_rusage_snapshot *result
);

micros_runtime_result_t micros_pm_control_trace_regs(
    uint32_t endpoint,
    bool write,
    struct micros_user_context *context
);

micros_runtime_result_t micros_pm_control_trace_mem(
    uint32_t endpoint,
    uint32_t mode,
    uint64_t target_va,
    void *buffer,
    uint32_t length
);

micros_runtime_result_t micros_pm_control_trace_resume(uint32_t endpoint);

micros_runtime_result_t micros_pm_control_trace_syscall(
    uint32_t endpoint,
    bool enable
);

micros_runtime_result_t micros_pm_control_shutdown(uint32_t mode);

micros_runtime_result_t micros_pm_control_query_load(
    struct micros_load_info *info_out
);

micros_runtime_result_t micros_pm_control_system_snapshot(
    struct micros_kernel_system_snapshot *snapshot_out
);

micros_runtime_result_t micros_pm_control_set_priority(
    uint32_t endpoint,
    uint8_t priority
);

micros_runtime_result_t micros_pm_control_set_affinity(
    uint32_t endpoint,
    uint64_t cpu_mask
);

micros_runtime_result_t micros_pm_control_get_affinity(
    uint32_t endpoint
);

micros_runtime_result_t micros_pm_control_service_reincarnate(
    uint32_t endpoint,
    struct micros_pm_reincarnate_result *result
);

#endif
