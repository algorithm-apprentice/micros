#ifndef KERNEL_IPC_FILTER_H
#define KERNEL_IPC_FILTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/ipc.h"
#include "micros/ipc_filter.h"
#include "micros/kernel_objects.h"

#define IPC_FILTER_NS_PER_TICK UINT64_C(100)

enum ipc_filter_slot_state {
    IPC_FILTER_SLOT_FREE = 0,
    IPC_FILTER_SLOT_ACTIVE = 1,
};

struct ipc_filter_slot {
    uint8_t state;
    uint8_t filter_type;
    uint8_t element_count;
    uint8_t reserved0;
    uint16_t owner_slot;
    uint16_t next_slot;
    endpoint_t owner_endpoint;
    uint32_t reserved1;
    struct ipc_filter_element elements[IPC_FILTER_MAX_ELEMENTS];
};

struct ipc_filter_endpoint {
    endpoint_t endpoint;
    uint8_t filter_type;
    uint8_t filter_count;
    uint8_t alarm_armed;
    uint8_t alarm_pending;
    uint16_t head;
    uint16_t tail;
    uint16_t total_elements;
    uint16_t reserved1;
    uint64_t alarm_deadline;
};

struct ipc_filter_registry {
    uint64_t magic;
    uint32_t active_count;
    uint16_t free_head;
    uint16_t reserved;
    uint64_t armed_bitmap;
    struct ipc_filter_endpoint endpoints[PROCESS_CAPACITY];
    struct ipc_filter_slot slots[IPC_FILTER_POOL_CAPACITY];
};

void ipc_filter_registry_initialize(
    struct ipc_filter_registry *filter_reg
);

void ipc_filter_bind_runtime_registry(
    struct ipc_filter_registry *filter_reg
);

struct ipc_filter_registry *
ipc_filter_bound_runtime_registry(void);

bool ipc_filter_registry_validate(
    const struct ipc_filter_registry *filter_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);

/* Fast O(1)-when-empty acceptance predicate across all four IPC delivery paths. */
bool ipc_filter_allows(
    const struct ipc_filter_registry *filter_reg,
    uint16_t receiver_slot,
    endpoint_t receiver_endpoint,
    endpoint_t source_endpoint,
    uint32_t message_type
);

/* Endpoint validator callback matching micros_endpoint_message_filter_fn. */
bool ipc_filter_endpoint_predicate(
    const void *context,
    uint16_t receiver_slot,
    endpoint_t receiver_endpoint,
    endpoint_t source_endpoint,
    uint32_t message_type
);

enum micros_ipc_error ipc_filter_add(
    struct ipc_filter_registry *filter_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t caller_endpoint,
    uint32_t filter_type,
    const struct ipc_filter_element *elements,
    size_t element_count
);

enum micros_ipc_error ipc_filter_clear(
    struct ipc_filter_registry *filter_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t caller_endpoint,
    size_t *cleared_out
);

enum micros_ipc_error ipc_filter_status(
    const struct ipc_filter_registry *filter_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t caller_endpoint,
    struct ipc_filter_status *status_out
);

enum micros_ipc_error ipc_filter_set_alarm(
    struct ipc_filter_registry *filter_reg,
    struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t caller_endpoint,
    uint64_t timeout_ns,
    uint64_t now_counter
);

size_t ipc_filter_check_alarms(
    struct ipc_filter_registry *filter_reg,
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    uint64_t now_counter
);

enum micros_ipc_error ipc_filter_find_pending_alarm(
    const struct ipc_filter_registry *filter_reg,
    uint16_t destination_slot,
    endpoint_t destination_endpoint,
    endpoint_t source_filter,
    struct ipc_message *message_out
);

void ipc_filter_consume_pending_alarm(
    struct ipc_filter_registry *filter_reg,
    uint16_t destination_slot
);

bool ipc_filter_close_endpoint(
    struct ipc_filter_registry *filter_reg,
    endpoint_t closing_endpoint
);

#endif
