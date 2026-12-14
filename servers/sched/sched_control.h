#ifndef MICROS_SERVERS_SCHED_CONTROL_H
#define MICROS_SERVERS_SCHED_CONTROL_H

#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/load_info.h"
#include "micros/lockstat.h"
#include "micros/perf.h"
#include "micros/runtime.h"
#include "micros/sched.h"

micros_runtime_result_t micros_sched_control_attach_syscall(
    uint64_t balance_interval_ticks
);

micros_runtime_result_t micros_sched_control_set_policy_syscall(
    micros_endpoint_t target_endpoint,
    uint8_t priority,
    uint64_t quantum_counter_ticks,
    uint32_t flags
);

micros_runtime_result_t micros_sched_control_poll_event_syscall(
    struct micros_sched_quantum_event *event_out
);

micros_runtime_result_t micros_sched_control_detach_syscall(void);

micros_runtime_result_t micros_sched_control_query_load_syscall(
    struct micros_load_info *info_out
);

micros_runtime_result_t micros_sched_control_perf_query_syscall(
    struct micros_perf_snapshot *snap_out
);

micros_runtime_result_t micros_sched_control_perf_control_syscall(
    uint32_t op,
    uint32_t period_ticks,
    uint32_t flags,
    micros_endpoint_t target_endpoint
);

micros_runtime_result_t micros_sched_control_perf_drain_syscall(
    struct micros_perf_sample_batch *batch_out,
    uint32_t max_samples
);

micros_runtime_result_t micros_sched_control_lockstat_syscall(
    struct micros_lockstat_snapshot *snap_out
);

#endif
