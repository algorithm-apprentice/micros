#ifndef ENDPOINT_PRIVATE_H
#define ENDPOINT_PRIVATE_H

#include "kernel/endpoint/endpoint_internal.h"
#include "micros/endpoint.h"

#define ENDPOINT_REGISTRY_MAGIC UINT64_C(0x4d4943524f534550)

bool endpoint_bytes_equal(const void *left, const void *right, size_t size);
bool endpoint_bytes_are_zero(const void *storage, size_t size);
bool endpoint_names_equal(const char *left, const char *right);
bool endpoint_profile_is_zero(const struct privilege_profile *profile);
bool endpoint_record_is_zero(const struct endpoint_record *endpoint);
bool endpoint_ipc_state_is_zero(const struct endpoint_record *endpoint);
bool endpoint_thread_handle_is_zero(struct thread_handle handle);
bool endpoint_queue_pair_is_shallow_valid(
    struct thread_handle head,
    struct thread_handle tail
);
bool endpoint_pending_notification_state_is_shallow_valid(
    const struct endpoint_record *endpoint
);
void endpoint_clear_endpoint_record(struct endpoint_record *endpoint);
bool endpoint_process_handles_equal(
    struct process_handle left,
    struct process_handle right
);
bool endpoint_thread_handles_equal(
    struct thread_handle left,
    struct thread_handle right
);
enum endpoint_error endpoint_canonicalize_profile(
    const struct privilege_profile *source,
    struct privilege_profile *destination
);
enum endpoint_error endpoint_require_initialized(
    const struct endpoint_registry *registry
);
enum endpoint_error endpoint_record_resolve_validated(
    const struct endpoint_registry *registry,
    endpoint_t endpoint,
    const struct endpoint_record **record
);
bool endpoint_process_has_current_thread(
    const struct kernel_objects *objects,
    struct process_handle process
);

bool endpoint_delivery_state_is_clear(const struct thread *thread);
bool endpoint_reply_wait_state_is_valid(
    const struct endpoint_registry *registry,
    const struct thread *thread
);
bool endpoint_source_only_process_threads_are_valid(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct process_handle process
);
bool endpoint_staged_delivery_state_is_valid(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct thread_handle handle,
    const struct thread *thread
);
bool endpoint_staged_delivery_selected_is_valid(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct thread_handle handle,
    const struct thread *thread,
    const struct endpoint_selection *owner
);
bool endpoint_staged_error_state_is_valid(
    const struct endpoint_registry *registry,
    const struct thread *thread
);
bool endpoint_staged_no_message_success_state_is_valid(
    const struct endpoint_registry *registry,
    const struct thread *thread
);
bool endpoint_staged_request_matches(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct thread_handle receiver_handle,
    const struct thread *caller,
    const struct endpoint_record *caller_endpoint
);
bool endpoint_queue_is_valid(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    const struct endpoint_record *endpoint,
    struct thread_handle head,
    struct thread_handle tail,
    enum ipc_queue_kind kind,
    bool seen[THREAD_CAPACITY]
);
bool endpoint_has_matchable_work(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    const struct endpoint_record *endpoint,
    endpoint_message_filter_fn filter_fn,
    const void *filter_context
);

#endif
