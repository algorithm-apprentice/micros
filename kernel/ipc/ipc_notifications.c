#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_internal.h"

#include "kernel/scheduler/scheduler_core_internal.h"

static void canonicalize_notification(
    struct ipc_message *message,
    endpoint_t source,
    uint64_t event_mask
)
{
    size_t index;

    ipc_clear_message(message);
    message->source = source;
    message->type = IPC_TYPE_KERNEL_NOTIFICATION;
    for (index = 0; index < sizeof(event_mask); ++index) {
        message->payload[index] =
            (uint8_t)(event_mask >> (index * 8));
    }
}

enum micros_ipc_error ipc_find_pending_notification_filtered(
    const struct micros_endpoint_registry *registry,
    const struct ipc_filter_registry *filter_reg,
    const struct micros_kernel_objects *objects,
    const struct endpoint_record *destination,
    endpoint_t source_filter,
    struct ipc_pending_notification_plan *plan
)
{
    const struct endpoint_record *source = NULL;
    const struct endpoint_record *resolved_source;
    size_t source_slot = PROCESS_CAPACITY;
    bool source_pending;
    enum micros_endpoint_error endpoint_error;

    if (
        registry == NULL
        || objects == NULL
        || destination == NULL
        || plan == NULL
        || source_filter == ENDPOINT_NONE
    ) {
        return IPC_ERROR_ARGUMENT;
    }
    if (source_filter != ENDPOINT_ANY) {
        endpoint_error = endpoint_resolve_active(
            registry,
            objects,
            source_filter,
            &resolved_source
        );
        if (endpoint_error != ENDPOINT_OK) {
            return ipc_endpoint_error_to_ipc(endpoint_error);
        }
        source_slot = resolved_source->owner.slot;
        source_pending =
            (destination->pending_notification_sources & (UINT64_C(1) << source_slot)) != 0;
        if (source_pending != (destination->pending_events[source_slot] != 0)) {
            return IPC_ERROR_INVARIANT;
        }
        if (!source_pending) {
            return IPC_ERROR_NOT_READY;
        }
        if (filter_reg != NULL && !ipc_filter_allows(
                filter_reg,
                destination->owner.slot,
                destination->value,
                resolved_source->value,
                IPC_TYPE_KERNEL_NOTIFICATION
            )) {
            return IPC_ERROR_NOT_READY;
        }
        source = resolved_source;
    } else {
        if (
            destination->pending_kernel_events != 0
            && (
                filter_reg == NULL
                || ipc_filter_allows(
                    filter_reg,
                    destination->owner.slot,
                    destination->value,
                    ENDPOINT_NONE,
                    IPC_TYPE_KERNEL_NOTIFICATION
                )
            )
        ) {
            plan->kernel_origin = true;
            plan->source_slot = PROCESS_CAPACITY;
            plan->source_endpoint = ENDPOINT_NONE;
            plan->event_mask =
                destination->pending_kernel_events;
            canonicalize_notification(
                &plan->message,
                plan->source_endpoint,
                plan->event_mask
            );
            return IPC_OK;
        }
        for (
            size_t slot = 0;
            slot < PROCESS_CAPACITY;
            ++slot
        ) {
            const struct endpoint_record *candidate;

            if (
                (
                    destination->pending_notification_sources
                    & (UINT64_C(1) << slot)
                ) == 0
            ) {
                continue;
            }
            candidate = &registry->endpoints[slot];
            endpoint_error = endpoint_resolve_active(
                registry,
                objects,
                candidate->value,
                &resolved_source
            );
            if (
                endpoint_error != ENDPOINT_OK
                || resolved_source != candidate
                || resolved_source->owner.slot != slot
                || destination->pending_events[slot] == 0
            ) {
                return IPC_ERROR_INVARIANT;
            }
            if (filter_reg != NULL && !ipc_filter_allows(
                    filter_reg,
                    destination->owner.slot,
                    destination->value,
                    candidate->value,
                    IPC_TYPE_KERNEL_NOTIFICATION
                )) {
                continue;
            }
            source_slot = slot;
            source = candidate;
            break;
        }
        if (source == NULL || source_slot == PROCESS_CAPACITY) {
            return IPC_ERROR_NOT_READY;
        }
    }
    if (
        destination->pending_events[source_slot] == 0
        || source->state != ENDPOINT_STATE_ACTIVE
        || source->owner.slot != source_slot
        || (
            source_filter != ENDPOINT_ANY
            && source->value != source_filter
        )
    ) {
        return IPC_ERROR_INVARIANT;
    }

    plan->kernel_origin = false;
    plan->source_slot = source_slot;
    plan->source_endpoint = source->value;
    plan->event_mask = destination->pending_events[source_slot];
    canonicalize_notification(
        &plan->message,
        plan->source_endpoint,
        plan->event_mask
    );
    return IPC_OK;
}

enum micros_ipc_error ipc_find_pending_notification(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct endpoint_record *destination,
    endpoint_t source_filter,
    struct ipc_pending_notification_plan *plan
)
{
    return ipc_find_pending_notification_filtered(
        registry, NULL, objects, destination, source_filter, plan
    );
}

void ipc_consume_pending_notification(
    struct endpoint_record *destination,
    const struct ipc_pending_notification_plan *plan
)
{
    if (plan->kernel_origin) {
        destination->pending_kernel_events = 0;
    } else {
        destination->pending_events[plan->source_slot] = 0;
        destination->pending_notification_sources &=
            ~(UINT64_C(1) << plan->source_slot);
    }
}

static enum micros_ipc_error resolve_notification_destination(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle notifier_handle,
    endpoint_t destination_endpoint,
    struct ipc_participant *notifier,
    struct endpoint_selection *destination
)
{
    enum micros_ipc_error error;

    error = ipc_admit_operation_thread(registry, objects, notifier_handle, notifier);
    if (error != IPC_OK) {
        return error;
    }
    error = ipc_admit_active_endpoint(registry, objects, destination_endpoint, destination);
    if (error != IPC_OK) {
        return error;
    }
    return ipc_endpoint_error_to_ipc(privilege_profile_allows_target(
        registry, (uint8_t)notifier->endpoint.process->privilege_profile,
        MICROS_PRIVILEGE_OPERATION_NOTIFY, (uint8_t)destination->process->privilege_profile
    ));
}

static enum micros_ipc_error deliver_notification_to_receiver(
    struct micros_kernel_objects *objects,
    struct endpoint_record *destination,
    struct micros_thread_handle notifier_handle,
    struct micros_thread_handle previous,
    struct micros_thread_handle receiver_handle,
    struct micros_thread *receiver,
    const struct ipc_message *notification
)
{
    enum kernel_object_error scheduler_error;

    if (
        (
            receiver->runtime_flags
            & THREAD_RTS_IPC_MASK
        ) != THREAD_RTS_IPC_RECEIVE
    ) {
        return IPC_ERROR_STATE;
    }
    scheduler_error = scheduler_commit_ipc_wake_pair(
        objects,
        notifier_handle,
        THREAD_RTS_INACTIVE,
        receiver_handle,
        THREAD_RTS_IPC_RECEIVE
    );
    if (scheduler_error != KERNEL_OBJECT_OK) {
        return ipc_scheduler_error_to_ipc(scheduler_error);
    }

    ipc_unlink_thread(
        objects,
        previous,
        receiver_handle,
        &destination->receiver_head,
        &destination->receiver_tail
    );
    receiver->ipc_queue_kind = IPC_QUEUE_NONE;
    receiver->ipc_next.slot = 0;
    receiver->ipc_next.generation = 0;
    receiver->ipc_receive_source = 0;
    ipc_stage_delivery(receiver, receiver->ipc_receive_buffer, notification);
    return IPC_OK;
}

static enum micros_ipc_error coalesce_notification(
    struct micros_kernel_objects *objects,
    struct endpoint_record *destination,
    struct micros_thread_handle notifier_handle,
    size_t source_slot,
    uint64_t event_mask
)
{
    enum kernel_object_error scheduler_error =
        scheduler_commit_ipc_wake(
            objects,
            notifier_handle,
            THREAD_RTS_INACTIVE
        );
    if (scheduler_error != KERNEL_OBJECT_OK) {
        return ipc_scheduler_error_to_ipc(scheduler_error);
    }
    destination->pending_events[source_slot] |= event_mask;
    destination->pending_notification_sources |=
        UINT64_C(1) << source_slot;
    return IPC_OK;
}

enum micros_ipc_error ipc_notify_with_filter(
    struct micros_endpoint_registry *registry,
    const struct ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle notifier_handle,
    endpoint_t destination_endpoint,
    uint64_t event_mask
)
{
    struct endpoint_record *destination;
    struct endpoint_selection target;
    struct ipc_participant notifier;
    struct ipc_queue_selection receiver;
    struct ipc_message notification;
    size_t source_slot;
    enum micros_ipc_error error;

    if (
        registry == NULL
        || objects == NULL
        || event_mask == 0
    ) {
        return IPC_ERROR_ARGUMENT;
    }
    error = resolve_notification_destination(
        registry,
        objects,
        notifier_handle,
        destination_endpoint,
        &notifier,
        &target
    );
    if (error != IPC_OK) {
        return error;
    }
    destination = &registry->endpoints[target.record->owner.slot];
    source_slot = notifier.endpoint.record->owner.slot;
    canonicalize_notification(&notification, notifier.endpoint.record->value, event_mask);
    error = ipc_select_queue_filtered(
        registry, filter_reg, objects, &target, IPC_QUEUE_RECEIVER,
        notifier.endpoint.record->value, IPC_TYPE_KERNEL_NOTIFICATION, &receiver
    );
    if (error == IPC_OK) {
        return deliver_notification_to_receiver(
            objects,
            destination,
            notifier_handle,
            receiver.previous,
            receiver.handle,
            &objects->threads[receiver.handle.slot],
            &notification
        );
    }
    if (error != IPC_ERROR_NOT_READY) {
        return error;
    }
    if (
        ((destination->pending_notification_sources & (UINT64_C(1) << source_slot)) != 0)
            != (destination->pending_events[source_slot] != 0)
    ) {
        return IPC_ERROR_INVARIANT;
    }
    return coalesce_notification(
        objects,
        destination,
        notifier_handle,
        source_slot,
        event_mask
    );
}

enum micros_ipc_error ipc_notify(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle notifier_handle,
    endpoint_t destination_endpoint,
    uint64_t event_mask
)
{
    return ipc_notify_with_filter(
        registry,
        ipc_filter_bound_runtime_registry(),
        objects,
        notifier_handle,
        destination_endpoint,
        event_mask
    );
}

enum micros_ipc_error ipc_inject_kernel_notification(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    endpoint_t destination_endpoint,
    uint64_t event_mask
)
{
    struct ipc_kernel_notification_plan plan;
    enum micros_ipc_error error;

    error = ipc_prepare_kernel_notification(
        registry,
        objects,
        destination_endpoint,
        event_mask,
        &plan
    );
    if (error != IPC_OK) {
        return error;
    }
    ipc_commit_kernel_notification_prevalidated(
        registry,
        objects,
        &plan
    );
    return IPC_OK;
}

enum micros_ipc_error ipc_prepare_kernel_notification_with_filter(
    const struct micros_endpoint_registry *registry,
    const struct ipc_filter_registry *filter_reg,
    const struct micros_kernel_objects *objects,
    endpoint_t destination_endpoint,
    uint64_t event_mask,
    struct ipc_kernel_notification_plan *plan
)
{
    struct ipc_kernel_notification_plan candidate;
    struct endpoint_selection destination;
    struct ipc_queue_selection receiver;
    enum micros_ipc_error error;
    enum kernel_object_error scheduler_error;

    if (
        registry == NULL
        || objects == NULL
        || plan == NULL
        || destination_endpoint == ENDPOINT_NONE
        || destination_endpoint == ENDPOINT_ANY
        || event_mask == 0
    ) {
        return IPC_ERROR_ARGUMENT;
    }
    ipc_clear_bytes(&candidate, sizeof(candidate));
    error = ipc_admit_active_endpoint(registry, objects, destination_endpoint, &destination);
    if (error != IPC_OK) {
        return error;
    }
    candidate.destination_slot = destination.record->owner.slot;
    candidate.event_mask = event_mask;
    canonicalize_notification(
        &candidate.notification,
        ENDPOINT_NONE,
        event_mask
    );
    error = ipc_select_queue_filtered(
        registry, filter_reg, objects, &destination, IPC_QUEUE_RECEIVER,
        ENDPOINT_NONE, IPC_TYPE_KERNEL_NOTIFICATION, &receiver
    );
    if (error == IPC_OK) {
        scheduler_error = scheduler_prepare_ipc_wake(
            objects,
            receiver.handle,
            THREAD_RTS_IPC_RECEIVE,
            &candidate.wake
        );
        if (scheduler_error != KERNEL_OBJECT_OK) {
            return ipc_scheduler_error_to_ipc(scheduler_error);
        }
        candidate.deliver_to_receiver = true;
        candidate.previous_receiver = receiver.previous;
        candidate.receiver = receiver.handle;
        candidate.receive_buffer = receiver.thread->ipc_receive_buffer;
    } else if (error != IPC_ERROR_NOT_READY) {
        return error;
    }
    candidate.active = true;
    ipc_copy_bytes(plan, &candidate, sizeof(*plan));
    return IPC_OK;
}

enum micros_ipc_error ipc_prepare_kernel_notification(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t destination_endpoint,
    uint64_t event_mask,
    struct ipc_kernel_notification_plan *plan
)
{
    return ipc_prepare_kernel_notification_with_filter(
        registry,
        ipc_filter_bound_runtime_registry(),
        objects,
        destination_endpoint,
        event_mask,
        plan
    );
}

void ipc_commit_kernel_notification_prevalidated(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct ipc_kernel_notification_plan *plan
)
{
    struct endpoint_record *destination =
        &registry->endpoints[plan->destination_slot];

    if (plan->deliver_to_receiver) {
        struct micros_thread *receiver =
            &objects->threads[plan->receiver.slot];

        scheduler_commit_ipc_wake_prevalidated(
            objects,
            &plan->wake
        );
        ipc_unlink_thread(
            objects,
            plan->previous_receiver,
            plan->receiver,
            &destination->receiver_head,
            &destination->receiver_tail
        );
        receiver->ipc_queue_kind = IPC_QUEUE_NONE;
        receiver->ipc_next.slot = 0;
        receiver->ipc_next.generation = 0;
        receiver->ipc_receive_source = 0;
        ipc_stage_delivery(
            receiver,
            plan->receive_buffer,
            &plan->notification
        );
    } else {
        destination->pending_kernel_events |= plan->event_mask;
    }
    ipc_clear_bytes(plan, sizeof(*plan));
}
