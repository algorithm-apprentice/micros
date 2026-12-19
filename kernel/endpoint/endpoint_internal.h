#ifndef ENDPOINT_INTERNAL_H
#define ENDPOINT_INTERNAL_H

#include "micros/endpoint.h"

struct endpoint_selection {
    const struct endpoint_record *record;
    const struct micros_process *process;
};

enum micros_endpoint_error endpoint_preflight_registry(
    const struct micros_endpoint_registry *registry
);

enum micros_endpoint_error endpoint_preflight_process(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle handle,
    const struct micros_process **process
);

bool endpoint_names_slot(endpoint_t endpoint, uint16_t slot);

bool endpoint_reply_token_slot(uint64_t token, uint16_t *slot);
bool endpoint_next_reply_token(uint64_t previous, uint16_t slot, uint64_t *token);

enum micros_endpoint_error endpoint_select(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    struct endpoint_selection *selection
);

bool endpoint_queue_member_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct endpoint_selection *destination,
    struct micros_thread_handle handle,
    enum micros_ipc_queue_kind kind,
    const struct micros_thread **result
);

bool endpoint_thread_ipc_state_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle handle
);

bool endpoint_select_staged_request(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle receiver_handle,
    struct micros_thread_handle *caller_handle
);

bool endpoint_pending_notification_state_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct endpoint_record *endpoint
);

enum micros_endpoint_error endpoint_preflight_publish(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    uint8_t profile_id
);

void endpoint_commit_publish_prevalidated(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    uint8_t profile_id
);

enum micros_endpoint_error
endpoint_preflight_source_only(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint
);

enum micros_endpoint_error
endpoint_preflight_source_only_for_teardown(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint
);

void endpoint_commit_source_only_prevalidated(
    struct micros_endpoint_registry *registry,
    endpoint_t endpoint
);

void endpoint_close_commit_prevalidated(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_process_handle owner
);

#endif
