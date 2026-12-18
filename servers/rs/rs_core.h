#ifndef MICROS_SERVERS_RS_CORE_H
#define MICROS_SERVERS_RS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/kernel_objects.h"
#include "micros/rs.h"

struct micros_rs_service {
    bool in_use;
    bool in_active_list;
    bool has_checkpoint;
    bool auto_ready;
    bool has_hw_policy;
    uint8_t state;
    uint8_t state_policy;
    uint8_t max_restarts;
    uint8_t restart_count;
    uint8_t sched_max_prio;
    uint8_t sched_init_prio;
    uint8_t heartbeat_limit;
    uint8_t missed_heartbeats;
    uint8_t label_length;
    uint16_t active_pos;
    micros_endpoint_t endpoint;
    micros_endpoint_t last_crashed_endpoint;
    uint32_t instance_id;
    uint32_t reserved1;
    uint64_t sched_quantum;
    uint64_t checkpoint;
    struct micros_rs_hw_policy hw_policy;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
};

struct micros_rs_dependency {
    bool in_use;
    bool wildcard;
    uint8_t label_length;
    uint8_t reserved0;
    micros_endpoint_t subscriber;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
};

struct micros_rs_state {
    bool initialized;
    bool shutting_down;
    uint8_t reserved0[2];
    micros_endpoint_t self_endpoint;
    micros_endpoint_t admin_endpoint;
    uint16_t service_count;
    uint16_t active_count;
    uint16_t dependency_count;
    uint16_t reserved1;
    uint16_t active_services[MICROS_RS_SERVICE_CAPACITY];
    int16_t hash_table[MICROS_RS_HASH_CAPACITY];
    int16_t endpoint_index[MICROS_PROCESS_CAPACITY];
    struct micros_rs_service services[MICROS_RS_SERVICE_CAPACITY];
    struct micros_rs_dependency dependencies[MICROS_RS_DEPENDENCY_CAPACITY];
    struct micros_rs_service_info list_scratch[MICROS_RS_SERVICE_CAPACITY];
};

struct micros_rs_backend {
    void *context;
    bool (*copy_label_from_caller)(
        void *context,
        micros_endpoint_t caller,
        micros_grant_t grant,
        uint8_t *dst,
        size_t length
    );
    bool (*copy_to_caller)(
        void *context,
        micros_endpoint_t caller,
        micros_grant_t grant,
        const void *src,
        size_t length
    );
    bool (*ds_publish_endpoint)(
        void *context,
        const char *key,
        size_t key_len,
        micros_endpoint_t owner,
        micros_endpoint_t value,
        bool replace_owner
    );
    bool (*ds_publish_u64)(
        void *context,
        const char *key,
        size_t key_len,
        uint64_t value
    );
    bool (*ds_unpublish)(
        void *context,
        const char *key,
        size_t key_len
    );
    bool (*ds_purge_owner)(
        void *context,
        micros_endpoint_t owner
    );
    bool (*sched_start)(
        void *context,
        micros_endpoint_t target,
        uint8_t max_prio,
        uint8_t init_prio,
        uint64_t quantum
    );
    bool (*sched_stop)(
        void *context,
        micros_endpoint_t target
    );
    void (*notify_dependency)(
        void *context,
        micros_endpoint_t subscriber,
        uint64_t event_mask
    );
    bool (*hw_policy_apply)(
        void *context,
        micros_endpoint_t target,
        const struct micros_rs_hw_policy *hw
    );
    void (*hw_policy_revoke)(
        void *context,
        micros_endpoint_t target,
        const struct micros_rs_hw_policy *hw
    );
};

bool micros_rs_state_initialize(
    struct micros_rs_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t admin_endpoint
);

void micros_rs_handle_request(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
);

#endif
