#include "kernel/endpoint/endpoint_private.h"

#include "kernel/scheduler/scheduler_core_internal.h"
#include "micros/work_observation.h"

#ifndef MICROS_ENABLE_KERNEL_VALIDATORS
#define MICROS_ENABLE_KERNEL_VALIDATORS 1
#endif

static bool thread_has_no_ipc_flags(
    const struct thread *thread
)
{
    return (
        thread->runtime_flags
        & THREAD_RTS_IPC_MASK
    ) == 0;
}

bool endpoint_thread_ipc_state_is_valid(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    struct thread_handle handle
)
{
    const struct thread *thread;
    const struct process *process;
    struct endpoint_selection owner;
    struct endpoint_selection peer;
    uint16_t token_slot;

    if (
        scheduler_core_preflight_thread(objects, handle, &thread)
            != KERNEL_OBJECT_OK
    ) {
        return false;
    }
    process = &objects->processes[thread->owner.slot];
    if (process->primary_endpoint == PROCESS_ENDPOINT_NONE) {
        return process->privilege_profile == 0
            && thread_ipc_state_is_clear(thread)
            && thread_has_no_ipc_flags(thread);
    }
    if (
        endpoint_select(registry, objects, process->primary_endpoint, &owner)
            != ENDPOINT_OK
        || (owner.record->state == ENDPOINT_STATE_SOURCE_ONLY
            && (scheduler_core_thread_is_current(objects, handle)
                || (thread->runtime_flags != THREAD_RTS_INACTIVE
                    && thread->runtime_flags
                        != (THREAD_RTS_INACTIVE | THREAD_RTS_IPC_REPLY))))
    ) {
        return false;
    }
    if (thread_ipc_state_is_clear(thread)) {
        return thread_has_no_ipc_flags(thread);
    }
    if (thread->ipc_reply_token != 0
        && (thread->ipc_reply_token > registry->last_reply_token
            || !endpoint_reply_token_slot(thread->ipc_reply_token, &token_slot)
            || token_slot != handle.slot)) {
        return false;
    }
    if (thread->ipc_queue_kind == IPC_QUEUE_SENDER) {
        return endpoint_select(
            registry, objects, thread->ipc_send_destination, &peer
        ) == ENDPOINT_OK && endpoint_queue_member_is_valid(
            registry, objects, &peer, handle, IPC_QUEUE_SENDER, &thread
        );
    }
    if (thread->ipc_queue_kind == IPC_QUEUE_RECEIVER) {
        return endpoint_queue_member_is_valid(
            registry, objects, &owner, handle, IPC_QUEUE_RECEIVER, &thread
        );
    }
    if (thread->ipc_queue_kind != IPC_QUEUE_NONE) {
        return false;
    }
    if (thread->ipc_reply_token != 0) {
        return endpoint_select(
                registry, objects, thread->ipc_reply_callee, &peer
            ) == ENDPOINT_OK
            && endpoint_reply_wait_state_is_valid(registry, thread)
            && (thread->ipc_reply_phase != IPC_REPLY_PHASE_STAGED
                || endpoint_staged_request_matches(
                    registry, objects, thread->ipc_request_receiver, thread, owner.record
                ));
    }
    return endpoint_staged_error_state_is_valid(registry, thread)
        || endpoint_staged_no_message_success_state_is_valid(registry, thread)
        || endpoint_staged_delivery_selected_is_valid(registry, objects, handle, thread, &owner);
}

#if MICROS_ENABLE_KERNEL_VALIDATORS
static bool profile_table_is_canonical(const struct endpoint_registry *registry)
{
    uint32_t installed = 0U;
    size_t observed_count = 0U;

    for (size_t i = 1U; i < PRIVILEGE_PROFILE_CAPACITY; ++i) {
        const struct privilege_profile *profile = &registry->profiles[i];
        struct privilege_profile canonical;

        if (profile->id == 0U) {
            if (!endpoint_profile_is_zero(profile)) {
                return false;
            }
            continue;
        }
        if (
            profile->id != i
            || endpoint_canonicalize_profile(profile, &canonical) != ENDPOINT_OK
            || !endpoint_bytes_equal(profile, &canonical, sizeof(canonical))
        ) {
            return false;
        }
        for (size_t prev = 1U; prev < i; ++prev) {
            if (registry->profiles[prev].id != 0U
                && endpoint_names_equal(profile->name, registry->profiles[prev].name)) {
                return false;
            }
        }
        installed |= UINT32_C(1) << profile->id;
        ++observed_count;
    }
    if (observed_count != registry->profile_count) {
        return false;
    }
    for (size_t i = 1U; i < PRIVILEGE_PROFILE_CAPACITY; ++i) {
        const struct privilege_profile *profile = &registry->profiles[i];
        uint32_t targets;

        if (profile->id == 0U) {
            continue;
        }
        targets = profile->call_targets | profile->send_targets | profile->notify_targets;
        if ((targets & UINT32_C(1)) != 0U || (targets & ~installed) != 0U) {
            return false;
        }
    }
    return true;
}
#endif

#if MICROS_ENABLE_KERNEL_VALIDATORS
static bool endpoint_records_are_canonical(const struct endpoint_registry *registry)
{
    for (size_t i = 0U; i < PROCESS_CAPACITY; ++i) {
        const struct endpoint_record *endpoint = &registry->endpoints[i];
        endpoint_t expected_value;

        if (endpoint->state == ENDPOINT_STATE_FREE) {
            if (!endpoint_record_is_zero(endpoint)) {
                return false;
            }
            continue;
        }
        if (
            endpoint->state != ENDPOINT_STATE_RESERVED
            && endpoint->state != ENDPOINT_STATE_ACTIVE
            && endpoint->state != ENDPOINT_STATE_SOURCE_ONLY
        ) {
            return false;
        }
        if (endpoint->state == ENDPOINT_STATE_RESERVED && !endpoint_ipc_state_is_zero(endpoint)) {
            return false;
        }
        if (
            (endpoint->state == ENDPOINT_STATE_ACTIVE
                || endpoint->state == ENDPOINT_STATE_SOURCE_ONLY)
            && (
                (!endpoint_thread_handle_is_zero(endpoint->sender_head)
                    && (endpoint->sender_head.slot >= THREAD_CAPACITY
                        || endpoint->sender_head.generation == 0U))
                || !endpoint_queue_pair_is_shallow_valid(
                    endpoint->receiver_head, endpoint->receiver_tail
                )
                || !endpoint_pending_notification_state_is_shallow_valid(endpoint)
            )
        ) {
            return false;
        }
        if (
            endpoint->owner.slot != i
            || endpoint_pack(endpoint->owner, &expected_value) != ENDPOINT_OK
            || endpoint->value != expected_value
        ) {
            return false;
        }
    }
    return true;
}
#endif

enum endpoint_error endpoint_registry_validate(
    const struct endpoint_registry *registry
)
{
#if !MICROS_ENABLE_KERNEL_VALIDATORS
    return endpoint_require_initialized(registry);
#else
#if defined(MICROS_BUILD_IPC_SYSCALL_TEST) || defined(MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS)
    TEST_WORK_HIT("ipc01-target-registry", WORK_OWNER_KERNEL_ENDPOINT,
                         WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    enum endpoint_error error = endpoint_require_initialized(registry);

    if (error != ENDPOINT_OK) {
        return error;
    }
    if (
        registry->profile_count == 0U
        || registry->profile_count >= PRIVILEGE_PROFILE_CAPACITY
        || !endpoint_profile_is_zero(&registry->profiles[0])
        || !profile_table_is_canonical(registry)
        || !endpoint_records_are_canonical(registry)
    ) {
        return ENDPOINT_ERROR_INVARIANT;
    }
    return ENDPOINT_OK;
#endif
}

#if MICROS_ENABLE_KERNEL_VALIDATORS
static bool process_relationships_are_canonical(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    bool queued_threads[THREAD_CAPACITY],
    endpoint_message_filter_fn filter_fn,
    const void *filter_context
)
{
    size_t index;

    for (index = 0; index < PROCESS_CAPACITY; ++index) {
        const struct endpoint_record *endpoint =
            &registry->endpoints[index];
        const struct process *process =
            &objects->processes[index];
        const struct privilege_profile *unused_profile;

        if (endpoint->state == ENDPOINT_STATE_FREE) {
            if (
                process->slot_state
                    == KERNEL_OBJECT_SLOT_LIVE
                && (
                    process->primary_endpoint
                        != PROCESS_ENDPOINT_NONE
                    || process->privilege_profile != 0
                )
            ) {
                return false;
            }
            continue;
        }
        if (
            process->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || process->generation != endpoint->owner.generation
            || process->primary_endpoint != endpoint->value
            || !process->endpoint_lifecycle_consumed
        ) {
            return false;
        }
        if (process->privilege_profile != 0) {
            if (
                process->privilege_profile
                    >= PRIVILEGE_PROFILE_CAPACITY
                || privilege_profile_resolve(
                    registry,
                    (uint8_t)process->privilege_profile,
                    &unused_profile
                ) != ENDPOINT_OK
            ) {
                return false;
            }
        } else if (
            endpoint->state == ENDPOINT_STATE_ACTIVE
            || endpoint->state
                == ENDPOINT_STATE_SOURCE_ONLY
        ) {
            return false;
        }
        if (
            endpoint->state == ENDPOINT_STATE_SOURCE_ONLY
            && !endpoint_source_only_process_threads_are_valid(
                registry,
                objects,
                endpoint->owner
            )
        ) {
            return false;
        }
        if (
            (
                endpoint->state == ENDPOINT_STATE_ACTIVE
                || endpoint->state
                    == ENDPOINT_STATE_SOURCE_ONLY
            )
            && (
                !endpoint_queue_is_valid(
                    registry,
                    objects,
                    endpoint,
                    endpoint->sender_head,
                    (struct thread_handle){0, 0},
                    IPC_QUEUE_SENDER,
                    queued_threads
                )
                || !endpoint_queue_is_valid(
                    registry,
                    objects,
                    endpoint,
                    endpoint->receiver_head,
                    endpoint->receiver_tail,
                    IPC_QUEUE_RECEIVER,
                    queued_threads
                )
                || !endpoint_pending_notification_state_is_valid(
                    registry,
                    objects,
                    endpoint
                )
                || endpoint_has_matchable_work(
                    registry,
                    objects,
                    endpoint,
                    filter_fn,
                    filter_context
                )
            )
        ) {
            return false;
        }
    }
    return true;
}
#endif

#if MICROS_ENABLE_KERNEL_VALIDATORS
static bool thread_relationships_are_canonical(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    const bool queued_threads[THREAD_CAPACITY]
)
{
    size_t index;

    for (index = 0; index < THREAD_CAPACITY; ++index) {
        const struct thread *thread = &objects->threads[index];
        struct thread_handle handle = {(uint16_t)index, thread->generation};
        uint16_t token_slot;

        if (thread->slot_state != KERNEL_OBJECT_SLOT_LIVE) {
            continue;
        }
        if (thread->ipc_queue_kind == IPC_QUEUE_NONE) {
            if (
                queued_threads[index]
                || (
                    thread_ipc_state_is_clear(thread)
                        ? !thread_has_no_ipc_flags(thread)
                        : (
                            !endpoint_reply_wait_state_is_valid(
                                registry,
                                thread
                            )
                            && !endpoint_staged_delivery_state_is_valid(
                                registry,
                                objects,
                                handle,
                                thread
                            )
                            && !endpoint_staged_error_state_is_valid(
                                registry,
                                thread
                            )
                            && !endpoint_staged_no_message_success_state_is_valid(
                                registry,
                                thread
                            )
                        )
                )
            ) {
                return false;
            }
        } else if (
            (
                thread->ipc_queue_kind != IPC_QUEUE_SENDER
                && thread->ipc_queue_kind
                    != IPC_QUEUE_RECEIVER
            )
            || !queued_threads[index]
        ) {
            return false;
        }
        if (thread->ipc_reply_token == 0) {
            if (thread->ipc_reply_phase != IPC_REPLY_PHASE_NONE
                || !endpoint_thread_handle_is_zero(thread->ipc_request_receiver)) {
                return false;
            }
            continue;
        }
        if (
            registry->last_reply_token == 0
            || thread->ipc_reply_token
                > registry->last_reply_token
            || !endpoint_reply_token_slot(thread->ipc_reply_token, &token_slot)
            || token_slot != index
            || (thread->ipc_reply_phase == IPC_REPLY_PHASE_STAGED
                && !endpoint_staged_request_matches(
                    registry, objects, thread->ipc_request_receiver, thread,
                    &registry->endpoints[thread->owner.slot]
                ))
        ) {
            return false;
        }
    }
    return true;
}
#endif

enum endpoint_error
endpoint_registry_validate_objects_with_filter(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_message_filter_fn filter_fn,
    const void *filter_context
)
{
#if !MICROS_ENABLE_KERNEL_VALIDATORS
    (void)filter_fn;
    (void)filter_context;
    if (registry == NULL || objects == NULL) {
        return ENDPOINT_ERROR_ARGUMENT;
    }
    return endpoint_require_initialized(registry);
#else
#if defined(MICROS_BUILD_IPC_SYSCALL_TEST) || defined(MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS)
    TEST_WORK_HIT("ipc01-target-endpoints", WORK_OWNER_KERNEL_ENDPOINT,
                         WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    enum endpoint_error endpoint_error;
    bool queued_threads[THREAD_CAPACITY];
    size_t index;

    if (registry == NULL || objects == NULL) {
        return ENDPOINT_ERROR_ARGUMENT;
    }
    endpoint_error = endpoint_registry_validate(registry);
    if (endpoint_error != ENDPOINT_OK) {
        return endpoint_error;
    }
    if (
        kernel_objects_validate(objects)
            != KERNEL_OBJECT_OK
    ) {
        return ENDPOINT_ERROR_INVARIANT;
    }
    for (index = 0; index < THREAD_CAPACITY; ++index) {
        queued_threads[index] = false;
    }

    if (!process_relationships_are_canonical(
            registry, objects, queued_threads, filter_fn, filter_context
        )) {
        return ENDPOINT_ERROR_INVARIANT;
    }
    if (!thread_relationships_are_canonical(registry, objects, queued_threads)) {
        return ENDPOINT_ERROR_INVARIANT;
    }
    return ENDPOINT_OK;
#endif
}

static endpoint_message_filter_fn bound_runtime_filter_fn;
static const void *bound_runtime_filter_context;

void endpoint_bind_runtime_message_filter(
    endpoint_message_filter_fn filter_fn,
    const void *filter_context
)
{
    bound_runtime_filter_fn = filter_fn;
    bound_runtime_filter_context = filter_context;
}

enum endpoint_error endpoint_registry_validate_objects(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects
)
{
    return endpoint_registry_validate_objects_with_filter(
        registry, objects, bound_runtime_filter_fn, bound_runtime_filter_context
    );
}
