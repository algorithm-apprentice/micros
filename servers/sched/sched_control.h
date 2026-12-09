#ifndef MICROS_SERVERS_SCHED_CONTROL_H
#define MICROS_SERVERS_SCHED_CONTROL_H

#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/load_info.h"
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

#endif
