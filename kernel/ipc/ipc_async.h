#ifndef MICROS_KERNEL_IPC_ASYNC_H
#define MICROS_KERNEL_IPC_ASYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/ipc.h"
#include "micros/ipc_async.h"
#include "micros/kernel_objects.h"

enum micros_ipc_async_slot_state {
    MICROS_IPC_ASYNC_SLOT_FREE = 0,
    MICROS_IPC_ASYNC_SLOT_QUEUED = 1,
    MICROS_IPC_ASYNC_SLOT_QUARANTINED = 2,
};

struct micros_ipc_async_slot {
    uint8_t state;
    uint8_t reserved0;
    uint16_t sender_slot;
    uint16_t dest_slot;
    uint16_t prev_dest;
    uint16_t next_dest;
    uint16_t prev_sender;
    uint16_t next_sender;
    uint16_t reserved1;
    uint32_t generation;
    micros_endpoint_t sender_endpoint;
    micros_endpoint_t dest_endpoint;
    struct micros_ipc_message message;
};

struct micros_ipc_async_endpoint {
    micros_endpoint_t endpoint;
    uint16_t inbound_head;
    uint16_t inbound_tail;
    uint16_t outbound_head;
    uint16_t outbound_tail;
    uint16_t inbound_count;
    uint16_t outbound_count;
    uint32_t delivered_count;
    uint32_t canceled_count;
    uint32_t dead_endpoint_count;
};

struct micros_ipc_async_registry {
    uint64_t magic;
    uint32_t active_count;
    uint16_t free_head;
    uint16_t reserved;
    struct micros_ipc_async_endpoint endpoints[MICROS_PROCESS_CAPACITY];
    struct micros_ipc_async_slot slots[MICROS_IPC_ASYNC_POOL_CAPACITY];
};

void micros_ipc_async_registry_initialize(
    struct micros_ipc_async_registry *async_reg
);

struct micros_ipc_filter_registry;

bool micros_ipc_async_registry_validate(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);

bool micros_ipc_async_registry_validate_with_filter(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_ipc_filter_registry *filter_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
);

/* Nonblocking rendezvous send (portable; caller is scheduler-held/INACTIVE). */
enum micros_ipc_error micros_ipc_sendnb(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle sender,
    micros_endpoint_t destination,
    const struct micros_ipc_message *message
);

enum micros_ipc_error micros_ipc_sendnb_with_filter(
    struct micros_endpoint_registry *registry,
    const struct micros_ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle sender,
    micros_endpoint_t destination,
    const struct micros_ipc_message *message
);

/* Asynchronous batch submit (caller may be current OR scheduler-held/INACTIVE). */
enum micros_ipc_error micros_ipc_senda_batch(
    struct micros_endpoint_registry *registry,
    struct micros_ipc_async_registry *async_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle sender,
    struct micros_ipc_async_entry *entries,
    size_t count,
    size_t *accepted_out
);

enum micros_ipc_error micros_ipc_senda_batch_with_filter(
    struct micros_endpoint_registry *registry,
    struct micros_ipc_async_registry *async_reg,
    const struct micros_ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle sender,
    struct micros_ipc_async_entry *entries,
    size_t count,
    size_t *accepted_out
);

enum micros_ipc_error micros_ipc_async_cancel(
    struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t caller_endpoint,
    micros_ipc_async_id_t async_id
);

enum micros_ipc_error micros_ipc_async_cancel_dest(
    struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t caller_endpoint,
    micros_endpoint_t destination,
    size_t *canceled_out
);

enum micros_ipc_error micros_ipc_async_status(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t caller_endpoint,
    struct micros_ipc_async_status *status_out
);

bool micros_ipc_async_close_endpoint(
    struct micros_ipc_async_registry *async_reg,
    micros_endpoint_t closing_endpoint
);

/* Internal helpers used by receive / reply_receive with async support. */
enum micros_ipc_error micros_ipc_async_find_pending(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t destination_endpoint,
    micros_endpoint_t source_filter,
    uint16_t *slot_ref_out,
    struct micros_ipc_message *message_out
);

enum micros_ipc_error micros_ipc_async_find_pending_with_filter(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_ipc_filter_registry *filter_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t destination_endpoint,
    micros_endpoint_t source_filter,
    uint16_t *slot_ref_out,
    struct micros_ipc_message *message_out
);

void micros_ipc_async_consume_pending(
    struct micros_ipc_async_registry *async_reg,
    uint16_t slot_ref
);

enum micros_ipc_error micros_ipc_receive_with_async(
    struct micros_endpoint_registry *registry,
    struct micros_ipc_async_registry *async_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle receiver,
    micros_endpoint_t source,
    uintptr_t receive_buffer
);

enum micros_ipc_error micros_ipc_reply_receive_with_async(
    struct micros_endpoint_registry *registry,
    struct micros_ipc_async_registry *async_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle replier,
    uint64_t reply_token,
    const struct micros_ipc_message *reply_message,
    micros_endpoint_t source,
    uintptr_t receive_buffer
);

#endif
