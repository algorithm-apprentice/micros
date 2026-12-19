#ifndef MICROS_SERVERS_DS_CORE_H
#define MICROS_SERVERS_DS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/ds.h"
#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/kernel_objects.h"

enum ds_model_error {
    DS_MODEL_OK = 0,
    DS_MODEL_ERROR_ARGUMENT,
    DS_MODEL_ERROR_STATE,
    DS_MODEL_ERROR_INVARIANT,
};

enum ds_copy_direction {
    DS_COPY_FROM_CALLER = 1,
    DS_COPY_TO_CALLER = 2,
};

enum ds_io_result {
    DS_IO_OK = 0,
    DS_IO_REJECTED,
    DS_IO_INVARIANT,
};

typedef enum ds_io_result (*ds_copy_fn)(
    void *context,
    enum ds_copy_direction direction,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *local,
    size_t length
);

typedef enum ds_io_result (*ds_notify_fn)(
    void *context,
    micros_endpoint_t target
);

struct micros_ds_io {
    void *context;
    ds_copy_fn copy;
    ds_notify_fn notify;
};

struct ds_entry {
    bool active;
    uint8_t key_length;
    uint16_t value_length;
    uint32_t type;
    uint32_t flags;
    micros_endpoint_t owner;
    uint64_t revision;
    uint64_t scalar_value;
    uint16_t hash_bucket;
    uint16_t hash_next;
    uint16_t owner_prev;
    uint16_t owner_next;
    uint16_t free_next;
    uint16_t reserved0;
    uint32_t reserved1;
    uint8_t key[DS_KEY_BUFFER_SIZE];
    uint8_t value[DS_VALUE_SIZE_MAX];
};

struct ds_subscription {
    bool active;
    bool prefix;
    uint8_t pattern_length;
    uint8_t reserved0;
    uint32_t flags;
    uint32_t generation;
    uint32_t subscription_id;
    uint8_t pattern[DS_KEY_BUFFER_SIZE];
};

struct ds_event {
    uint8_t key_length;
    uint8_t reserved0[3];
    uint32_t event_kind;
    uint32_t entry_type;
    micros_endpoint_t owner;
    uint64_t revision;
    uint8_t key[DS_KEY_BUFFER_SIZE];
};

struct ds_subscriber {
    bool active;
    bool notified;
    bool overflow;
    uint8_t reserved0;
    micros_endpoint_t endpoint;
    uint16_t subscription_count;
    uint16_t event_head;
    uint16_t event_count;
    uint16_t active_position;
    struct ds_subscription
        subscriptions[DS_SUBSCRIPTIONS_PER_CLIENT];
    struct ds_event
        events[DS_SUBSCRIBER_EVENT_CAPACITY];
};

struct micros_ds_state {
    uint64_t initialization_magic;
    micros_endpoint_t self_endpoint;
    micros_endpoint_t controller_endpoint;
    uint64_t next_revision;
    uint32_t next_subscription_generation;
    uint32_t active_entry_count;
    uint16_t free_entry_head;
    uint16_t active_subscriber_count;
    uint32_t reserved0;
    uint16_t hash_buckets[DS_HASH_BUCKET_COUNT];
    uint16_t owner_heads[MICROS_PROCESS_CAPACITY];
    uint16_t active_subscribers[DS_SUBSCRIBER_CAPACITY];
    struct ds_entry entries[DS_ENTRY_CAPACITY];
    struct ds_subscriber subscribers[DS_SUBSCRIBER_CAPACITY];
    uint8_t scratch_key[DS_KEY_BUFFER_SIZE];
    uint8_t scratch_value[DS_VALUE_SIZE_MAX];
};

enum ds_model_error ds_initialize(
    struct micros_ds_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t controller_endpoint
);

enum ds_model_error micros_ds_validate(
    const struct micros_ds_state *state
);

enum ds_model_error ds_handle_message(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
);

#endif
