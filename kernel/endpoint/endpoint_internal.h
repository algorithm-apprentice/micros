#ifndef ENDPOINT_INTERNAL_H
#define ENDPOINT_INTERNAL_H

#include "micros/endpoint.h"

struct endpoint_selection {
    const struct endpoint_record *record;
    const struct process *process;
};

enum endpoint_error endpoint_preflight_registry(
    const struct endpoint_registry *registry
);

enum endpoint_error endpoint_preflight_process(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle handle,
    const struct process **process
);

bool endpoint_names_slot(endpoint_t endpoint, uint16_t slot);

bool endpoint_reply_token_slot(uint64_t token, uint16_t *slot);
bool endpoint_next_reply_token(uint64_t previous, uint16_t slot, uint64_t *token);

enum endpoint_error endpoint_select(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t endpoint,
    struct endpoint_selection *selection
);

bool endpoint_queue_member_is_valid(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    const struct endpoint_selection *destination,
    struct thread_handle handle,
    enum ipc_queue_kind kind,
    const struct thread **result
);

bool endpoint_thread_ipc_state_is_valid(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct thread_handle handle
);

bool endpoint_select_staged_request(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct thread_handle receiver_handle,
    struct thread_handle *caller_handle
);

bool endpoint_pending_notification_state_is_valid(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    const struct endpoint_record *endpoint
);

enum endpoint_error endpoint_preflight_publish(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t endpoint,
    uint8_t profile_id
);

void endpoint_commit_publish_prevalidated(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    endpoint_t endpoint,
    uint8_t profile_id
);

enum endpoint_error
endpoint_preflight_source_only(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t endpoint
);

enum endpoint_error
endpoint_preflight_source_only_for_teardown(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t endpoint
);

void endpoint_commit_source_only_prevalidated(
    struct endpoint_registry *registry,
    endpoint_t endpoint
);

void endpoint_close_commit_prevalidated(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct process_handle owner
);

#endif
