#include "kernel/ipc/ipc_async.h"
#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_internal.h"

#include "kernel/scheduler/scheduler_core_internal.h"

static enum micros_ipc_error resolve_sender_destination(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t destination,
    struct ipc_participant *sender,
    struct endpoint_selection *target
)
{
    enum micros_ipc_error error = ipc_admit_held_thread(registry, objects, handle, sender);

    if (error != IPC_OK) {
        return error;
    }
    error = ipc_admit_active_endpoint(registry, objects, destination, target);
    if (error != IPC_OK) {
        return error;
    }
    return sender->endpoint.record->state == ENDPOINT_STATE_ACTIVE
        ? IPC_OK : IPC_ERROR_STATE;
}

static enum micros_ipc_error resolve_receive_destination(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    struct ipc_participant *receiver
)
{
    enum micros_ipc_error error = ipc_admit_held_thread(registry, objects, handle, receiver);

    if (error != IPC_OK) {
        return error;
    }
    return receiver->endpoint.record->state == ENDPOINT_STATE_ACTIVE
        ? IPC_OK : IPC_ERROR_STATE;
}

void ipc_publish_sender_wait(
    struct micros_endpoint_registry *registry,
    const struct ipc_participant *sender,
    const struct endpoint_selection *destination,
    struct micros_thread *tail,
    const struct ipc_message *message,
    uint64_t reply_token,
    uintptr_t reply_buffer
)
{
    struct endpoint_record *target =
        &registry->endpoints[destination->record->owner.slot];
    struct micros_thread *thread = sender->thread;

    thread->runtime_flags = THREAD_RTS_IPC_SEND
        | (reply_token == 0 ? 0 : THREAD_RTS_IPC_REPLY);
    thread->ipc_queue_kind = IPC_QUEUE_SENDER;
    thread->ipc_next = (struct micros_thread_handle){0, 0};
    ipc_copy_bytes(&thread->ipc_outbound_message, message, sizeof(*message));
    thread->ipc_send_destination = destination->record->value;
    thread->ipc_receive_buffer = reply_buffer;
    thread->ipc_reply_token = reply_token;
    thread->ipc_reply_callee = reply_token == 0 ? 0 : destination->record->value;
    thread->ipc_reply_phase = reply_token == 0 ? IPC_REPLY_PHASE_NONE : IPC_REPLY_PHASE_QUEUED;
    thread->ipc_call_type = reply_token == 0 ? 0 : message->type;
    thread->ipc_request_receiver = (struct micros_thread_handle){0, 0};
    ipc_append_thread(sender->handle, tail, &target->sender_head, NULL);
}

enum micros_ipc_error ipc_deliver_selected_sender(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    const struct ipc_participant *sender,
    const struct endpoint_selection *destination,
    const struct ipc_queue_selection *selected,
    const struct ipc_message *message,
    uint64_t reply_token,
    uintptr_t reply_buffer
)
{
    struct endpoint_record *target =
        &registry->endpoints[destination->record->owner.slot];
    struct micros_thread *receiver = &objects->threads[selected->handle.slot];
    uintptr_t receive_buffer = receiver->ipc_receive_buffer;
    enum kernel_object_error error = reply_token == 0
        ? scheduler_commit_ipc_wake_pair(
            objects, sender->handle, THREAD_RTS_INACTIVE,
            selected->handle, THREAD_RTS_IPC_RECEIVE
        )
        : scheduler_commit_ipc_call_delivery(objects, sender->handle, selected->handle);

    if (error != KERNEL_OBJECT_OK) {
        return ipc_scheduler_error_to_ipc(error);
    }
    ipc_unlink_thread(
        objects, selected->previous, selected->handle, &target->receiver_head, &target->receiver_tail
    );
    receiver->ipc_queue_kind = IPC_QUEUE_NONE;
    receiver->ipc_next = (struct micros_thread_handle){0, 0};
    receiver->ipc_receive_source = 0;
    ipc_stage_delivery(receiver, receive_buffer, message);
    if (reply_token != 0) {
        sender->thread->ipc_receive_buffer = reply_buffer;
        sender->thread->ipc_reply_token = reply_token;
        sender->thread->ipc_reply_callee = destination->record->value;
        sender->thread->ipc_reply_phase = IPC_REPLY_PHASE_STAGED;
        sender->thread->ipc_call_type = message->type;
        sender->thread->ipc_request_receiver = selected->handle;
    }
    return IPC_OK;
}

enum micros_ipc_error ipc_sender_enqueue(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t destination,
    const struct ipc_message *message,
    uint64_t reply_token,
    uintptr_t reply_buffer
)
{
    struct ipc_participant sender;
    struct endpoint_selection target;
    struct ipc_queue_selection receiver;
    struct micros_thread *tail;
    struct ipc_message snapshot;
    enum micros_ipc_error error;

    if (registry == NULL || objects == NULL || message == NULL
        || (message->type & IPC_TYPE_KERNEL_MASK) != 0
        || (reply_token == 0 ? reply_buffer != 0 : reply_buffer == 0 || reply_buffer % 8 != 0)) {
        return IPC_ERROR_ARGUMENT;
    }
    error = resolve_sender_destination(registry, objects, handle, destination, &sender, &target);
    if (error != IPC_OK) {
        return error;
    }
    if (reply_token != 0) {
        return IPC_ERROR_REPLY_TOKEN;
    }
    error = ipc_select_queue_filtered(
        registry, ipc_filter_bound_runtime_registry(), objects, &target,
        IPC_QUEUE_RECEIVER, sender.endpoint.record->value, message->type, &receiver
    );
    if (error != IPC_ERROR_NOT_READY) {
        return error == IPC_OK ? IPC_ERROR_NOT_READY : error;
    }
    error = ipc_prepare_queue_append(registry, objects, &target, IPC_QUEUE_SENDER, &tail);
    if (error != IPC_OK) {
        return error;
    }
    ipc_canonicalize_message(&snapshot, message, sender.endpoint.record->value, 0);
    ipc_publish_sender_wait(registry, &sender, &target, tail, &snapshot, 0, 0);
    return IPC_OK;
}

enum micros_ipc_error ipc_sender_commit_delivery(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t destination,
    const struct ipc_message *message,
    struct micros_thread_handle *matched_receiver
)
{
    struct ipc_participant sender;
    struct endpoint_selection target;
    struct ipc_queue_selection receiver;
    struct ipc_message snapshot;
    enum micros_ipc_error error;

    if (registry == NULL || objects == NULL || message == NULL || matched_receiver == NULL
        || (message->type & IPC_TYPE_KERNEL_MASK) != 0) {
        return IPC_ERROR_ARGUMENT;
    }
    error = resolve_sender_destination(registry, objects, handle, destination, &sender, &target);
    if (error != IPC_OK) {
        return error;
    }
    error = ipc_select_queue_filtered(
        registry, ipc_filter_bound_runtime_registry(), objects, &target,
        IPC_QUEUE_RECEIVER, sender.endpoint.record->value, message->type, &receiver
    );
    if (error != IPC_OK) {
        return error;
    }
    ipc_canonicalize_message(&snapshot, message, sender.endpoint.record->value, 0);
    error = ipc_deliver_selected_sender(registry, objects, &sender, &target, &receiver, &snapshot, 0, 0);
    if (error == IPC_OK) {
        *matched_receiver = receiver.handle;
    }
    return error;
}

enum micros_ipc_error ipc_select_receive_with_async_and_filter(
    const struct micros_endpoint_registry *registry,
    const struct ipc_async_registry *async_reg,
    const struct ipc_filter_registry *filter_reg,
    const struct micros_kernel_objects *objects,
    const struct ipc_participant *receiver,
    endpoint_t source,
    uintptr_t receive_buffer,
    struct ipc_receive_selection *selection
)
{
    struct ipc_receive_selection candidate;
    enum micros_ipc_error error;

    ipc_clear_bytes(&candidate, sizeof(candidate));
    candidate.receiver = *receiver;
    candidate.source = source;
    candidate.receive_buffer = receive_buffer;
    error = ipc_filter_find_pending_alarm(
        filter_reg,
        receiver->endpoint.record->owner.slot,
        receiver->endpoint.record->value,
        source,
        &candidate.notification.message
    );
    if (error == IPC_OK) {
        candidate.choice = IPC_RECEIVE_ALARM;
        candidate.notification.source_slot = receiver->endpoint.record->owner.slot;
    } else if (error == IPC_ERROR_NOT_READY) {
        error = ipc_find_pending_notification_filtered(
            registry, filter_reg, objects, receiver->endpoint.record, source, &candidate.notification
        );
        if (error == IPC_OK) {
            candidate.choice = IPC_RECEIVE_NOTIFICATION;
        } else if (error == IPC_ERROR_NOT_READY) {
            error = ipc_select_queue_filtered(
                registry, filter_reg, objects, &receiver->endpoint,
                IPC_QUEUE_SENDER, source, 0, &candidate.sender
            );
            if (error == IPC_OK) {
                candidate.choice = IPC_RECEIVE_SENDER;
            } else if (error == IPC_ERROR_NOT_READY) {
                uint16_t slot_ref = 0;

                error = ipc_async_find_pending_with_filter(
                    async_reg,
                    filter_reg,
                    registry,
                    objects,
                    receiver->endpoint.record->value,
                    source,
                    &slot_ref,
                    &candidate.notification.message
                );
                if (error == IPC_OK) {
                    candidate.choice = IPC_RECEIVE_ASYNC;
                    candidate.notification.async_slot_ref = slot_ref;
                } else if (error != IPC_ERROR_NOT_READY) {
                    return error;
                }
            } else {
                return error;
            }
        } else {
            return error;
        }
    } else {
        return error;
    }
    ipc_copy_bytes(selection, &candidate, sizeof(*selection));
    return IPC_OK;
}

enum micros_ipc_error ipc_select_receive_with_async(
    const struct micros_endpoint_registry *registry,
    const struct ipc_async_registry *async_reg,
    const struct micros_kernel_objects *objects,
    const struct ipc_participant *receiver,
    endpoint_t source,
    uintptr_t receive_buffer,
    struct ipc_receive_selection *selection
)
{
    return ipc_select_receive_with_async_and_filter(
        registry, async_reg, ipc_filter_bound_runtime_registry(),
        objects, receiver, source, receive_buffer, selection
    );
}

enum micros_ipc_error ipc_select_receive(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct ipc_participant *receiver,
    endpoint_t source,
    uintptr_t receive_buffer,
    struct ipc_receive_selection *selection
)
{
    return ipc_select_receive_with_async(
        registry, NULL, objects, receiver, source, receive_buffer, selection
    );
}

void ipc_publish_receive_wait(
    struct micros_endpoint_registry *registry,
    const struct ipc_receive_selection *selection,
    struct micros_thread *tail
)
{
    struct endpoint_record *endpoint =
        &registry->endpoints[selection->receiver.endpoint.record->owner.slot];
    struct micros_thread *receiver = selection->receiver.thread;

    receiver->runtime_flags = THREAD_RTS_IPC_RECEIVE;
    receiver->ipc_queue_kind = IPC_QUEUE_RECEIVER;
    receiver->ipc_next = (struct micros_thread_handle){0, 0};
    receiver->ipc_receive_source = selection->source;
    receiver->ipc_receive_buffer = selection->receive_buffer;
    ipc_append_thread(selection->receiver.handle, tail, &endpoint->receiver_head, &endpoint->receiver_tail);
}

enum micros_ipc_error ipc_deliver_selected_receive_with_async_and_filter(
    struct micros_endpoint_registry *registry,
    struct ipc_async_registry *async_reg,
    struct ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    const struct ipc_receive_selection *selection
)
{
    struct endpoint_record *endpoint =
        &registry->endpoints[selection->receiver.endpoint.record->owner.slot];
    enum kernel_object_error error;

    if (selection->choice == IPC_RECEIVE_ALARM) {
        error = scheduler_commit_ipc_wake(
            objects, selection->receiver.handle, THREAD_RTS_INACTIVE
        );
        if (error != KERNEL_OBJECT_OK) {
            return ipc_scheduler_error_to_ipc(error);
        }
        ipc_filter_consume_pending_alarm(
            filter_reg, (uint16_t)selection->notification.source_slot
        );
        ipc_stage_delivery(
            selection->receiver.thread, selection->receive_buffer, &selection->notification.message
        );
    } else if (selection->choice == IPC_RECEIVE_NOTIFICATION) {
        error = scheduler_commit_ipc_wake(
            objects, selection->receiver.handle, THREAD_RTS_INACTIVE
        );
        if (error != KERNEL_OBJECT_OK) {
            return ipc_scheduler_error_to_ipc(error);
        }
        ipc_consume_pending_notification(endpoint, &selection->notification);
        ipc_stage_delivery(
            selection->receiver.thread, selection->receive_buffer, &selection->notification.message
        );
    } else if (selection->choice == IPC_RECEIVE_ASYNC) {
        error = scheduler_commit_ipc_wake(
            objects, selection->receiver.handle, THREAD_RTS_INACTIVE
        );
        if (error != KERNEL_OBJECT_OK) {
            return ipc_scheduler_error_to_ipc(error);
        }
        ipc_async_consume_pending(async_reg, selection->notification.async_slot_ref);
        ipc_stage_delivery(
            selection->receiver.thread, selection->receive_buffer, &selection->notification.message
        );
    } else {
        struct micros_thread *sender = &objects->threads[selection->sender.handle.slot];
        struct ipc_message message;

        ipc_copy_bytes(&message, &sender->ipc_outbound_message, sizeof(message));

        error = scheduler_commit_ipc_wake_pair(
            objects, selection->receiver.handle, THREAD_RTS_INACTIVE,
            selection->sender.handle, THREAD_RTS_IPC_SEND
        );
        if (error != KERNEL_OBJECT_OK) {
            return ipc_scheduler_error_to_ipc(error);
        }
        ipc_unlink_thread(
            objects, selection->sender.previous, selection->sender.handle,
            &endpoint->sender_head, NULL
        );
        ipc_clear_delivered_sender(sender);
        ipc_stage_delivery(selection->receiver.thread, selection->receive_buffer, &message);
        if (message.reply_token != 0) {
            sender->ipc_reply_phase = IPC_REPLY_PHASE_STAGED;
            sender->ipc_request_receiver = selection->receiver.handle;
        }
    }
    return IPC_OK;
}

enum micros_ipc_error ipc_deliver_selected_receive_with_async(
    struct micros_endpoint_registry *registry,
    struct ipc_async_registry *async_reg,
    struct micros_kernel_objects *objects,
    const struct ipc_receive_selection *selection
)
{
    return ipc_deliver_selected_receive_with_async_and_filter(
        registry, async_reg, ipc_filter_bound_runtime_registry(), objects, selection
    );
}

enum micros_ipc_error ipc_deliver_selected_receive(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    const struct ipc_receive_selection *selection
)
{
    return ipc_deliver_selected_receive_with_async_and_filter(
        registry, NULL, ipc_filter_bound_runtime_registry(), objects, selection
    );
}

enum micros_ipc_error ipc_receiver_commit_delivery(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t source,
    uintptr_t receive_buffer,
    struct micros_thread_handle *matched_sender
)
{
    struct ipc_participant receiver;
    struct ipc_receive_selection selection;
    enum micros_ipc_error error;

    if (registry == NULL || objects == NULL || matched_sender == NULL
        || receive_buffer == 0 || receive_buffer % 8 != 0 || source == ENDPOINT_NONE) {
        return IPC_ERROR_ARGUMENT;
    }
    error = resolve_receive_destination(registry, objects, handle, &receiver);
    if (error != IPC_OK) {
        return error;
    }
    error = ipc_select_receive(registry, objects, &receiver, source, receive_buffer, &selection);
    if (error != IPC_OK) {
        return error;
    }
    if (selection.choice == IPC_RECEIVE_WAIT) {
        return IPC_ERROR_NOT_READY;
    }
    error = ipc_deliver_selected_receive(registry, objects, &selection);
    if (error == IPC_OK) {
        *matched_sender = selection.choice == IPC_RECEIVE_SENDER
            ? selection.sender.handle : (struct micros_thread_handle){0, 0};
    }
    return error;
}

enum micros_ipc_error ipc_receiver_enqueue(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t source,
    uintptr_t receive_buffer
)
{
    struct ipc_participant receiver;
    struct ipc_receive_selection selection;
    struct micros_thread *tail;
    enum micros_ipc_error error;

    if (registry == NULL || objects == NULL || receive_buffer == 0
        || receive_buffer % 8 != 0 || source == ENDPOINT_NONE) {
        return IPC_ERROR_ARGUMENT;
    }
    error = resolve_receive_destination(registry, objects, handle, &receiver);
    if (error != IPC_OK) {
        return error;
    }
    error = ipc_select_receive(registry, objects, &receiver, source, receive_buffer, &selection);
    if (error != IPC_OK) {
        return error;
    }
    if (selection.choice != IPC_RECEIVE_WAIT) {
        return IPC_ERROR_NOT_READY;
    }
    error = ipc_prepare_queue_append(
        registry, objects, &receiver.endpoint, IPC_QUEUE_RECEIVER, &tail
    );
    if (error != IPC_OK) {
        return error;
    }
    ipc_publish_receive_wait(registry, &selection, tail);
    return IPC_OK;
}
