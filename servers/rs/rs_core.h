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

struct rs_service {
    bool in_use;
    bool in_active_list;
    bool has_checkpoint;
    bool auto_ready;
    bool has_hw_policy;
    bool update_has_hw_policy;
    bool update_hw_transferred;
    uint8_t state;
    uint8_t state_policy;
    uint8_t max_restarts;
    uint8_t restart_count;
    uint8_t sched_max_prio;
    uint8_t sched_init_prio;
    uint8_t heartbeat_limit;
    uint8_t missed_heartbeats;
    uint8_t label_length;
    uint8_t reserved0;
    uint16_t active_pos;
    uint16_t update_count;
    uint16_t reserved2;
    endpoint_t endpoint;
    endpoint_t last_crashed_endpoint;
    endpoint_t update_endpoint;
    uint32_t instance_id;
    uint32_t reserved1;
    uint64_t sched_quantum;
    uint64_t checkpoint;
    struct rs_hw_policy hw_policy;
    struct rs_hw_policy update_hw_policy;
    char label[RS_LABEL_BUFFER_SIZE];
};

struct rs_dependency {
    bool in_use;
    bool wildcard;
    uint8_t label_length;
    uint8_t reserved0;
    endpoint_t subscriber;
    char label[RS_LABEL_BUFFER_SIZE];
};

struct rs_state {
    bool initialized;
    bool shutting_down;
    uint8_t reserved0[2];
    endpoint_t self_endpoint;
    endpoint_t admin_endpoint;
    uint16_t service_count;
    uint16_t active_count;
    uint16_t dependency_count;
    uint16_t reserved1;
    uint16_t active_services[RS_SERVICE_CAPACITY];
    int16_t hash_table[RS_HASH_CAPACITY];
    int16_t endpoint_index[PROCESS_CAPACITY];
    struct rs_service services[RS_SERVICE_CAPACITY];
    struct rs_dependency dependencies[RS_DEPENDENCY_CAPACITY];
    struct rs_service_info list_scratch[RS_SERVICE_CAPACITY];
};

struct rs_backend {
    void *context;
    bool (*copy_label_from_caller)(
        void *context,
        endpoint_t caller,
        grant_t grant,
        uint8_t *dst,
        size_t length
    );
    bool (*copy_to_caller)(
        void *context,
        endpoint_t caller,
        grant_t grant,
        const void *src,
        size_t length
    );
    bool (*ds_publish_endpoint)(
        void *context,
        const char *key,
        size_t key_len,
        endpoint_t owner,
        endpoint_t value,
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
        endpoint_t owner
    );
    bool (*sched_start)(
        void *context,
        endpoint_t target,
        uint8_t max_prio,
        uint8_t init_prio,
        uint64_t quantum
    );
    bool (*sched_stop)(
        void *context,
        endpoint_t target
    );
    void (*notify_dependency)(
        void *context,
        endpoint_t subscriber,
        uint64_t event_mask
    );
    bool (*hw_policy_apply)(
        void *context,
        endpoint_t target,
        const struct rs_hw_policy *hw
    );
    void (*hw_policy_revoke)(
        void *context,
        endpoint_t target,
        const struct rs_hw_policy *hw
    );
};

bool rs_state_initialize(
    struct rs_state *state,
    endpoint_t self_endpoint,
    endpoint_t admin_endpoint
);

void rs_handle_request(
    struct rs_state *state,
    const struct rs_backend *backend,
    const struct ipc_message *request,
    struct ipc_message *response
);

#endif
