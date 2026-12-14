#ifndef MICROS_SERVERS_SCHED_CORE_H
#define MICROS_SERVERS_SCHED_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/kernel_objects.h"
#include "micros/load_info.h"
#include "micros/lockstat.h"
#include "micros/perf.h"
#include "micros/sched.h"

struct micros_sched_slot {
    bool active;
    uint8_t max_priority;
    uint8_t current_priority;
    uint8_t reserved0;
    micros_endpoint_t endpoint;
    uint16_t active_pos;
    uint16_t reserved1;
    uint64_t quantum_ticks;
    uint64_t no_quantum_count;
    uint64_t balance_boost_count;
};

struct micros_sched_state {
    bool initialized;
    uint8_t reserved0[3];
    micros_endpoint_t self_endpoint;
    micros_endpoint_t controller_endpoint;
    uint16_t active_count;
    uint16_t reserved1;
    uint16_t active_slots[MICROS_PROCESS_CAPACITY];
    struct micros_sched_slot slots[MICROS_PROCESS_CAPACITY];
};

struct micros_sched_backend {
    void *context;
    int64_t (*set_policy)(
        void *context,
        micros_endpoint_t target_endpoint,
        uint8_t priority,
        uint64_t quantum_ticks,
        uint32_t flags
    );
    int64_t (*query_load)(
        void *context,
        struct micros_load_info *info_out
    );
    int64_t (*grant_copy_to)(
        void *context,
        micros_endpoint_t grantor,
        micros_grant_t grant,
        const void *src,
        size_t size
    );
    int64_t (*perf_query)(
        void *context,
        struct micros_perf_snapshot *snap_out
    );
    int64_t (*perf_control)(
        void *context,
        uint32_t op,
        uint32_t period_ticks,
        uint32_t flags,
        micros_endpoint_t target_endpoint
    );
    int64_t (*perf_drain)(
        void *context,
        struct micros_perf_sample_batch *batch_out,
        uint32_t max_samples
    );
    int64_t (*lockstat_query)(
        void *context,
        struct micros_lockstat_snapshot *snap_out
    );
};

bool micros_sched_state_initialize(
    struct micros_sched_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t controller_endpoint
);

void micros_sched_handle_request(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
);

void micros_sched_handle_no_quantum(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend,
    const struct micros_sched_quantum_event *event
);

void micros_sched_balance_queues(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend
);

#endif
