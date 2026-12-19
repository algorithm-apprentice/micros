#include "kernel/ipc/ipc_async.h"
#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_internal.h"

static enum micros_ipc_error prepare_authorized_sender(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t destination,
    uint32_t operation,
    struct ipc_participant *sender,
    struct endpoint_selection *target
)
{
    enum micros_ipc_error error = ipc_admit_operation_thread(registry, objects, handle, sender);

    if (error != IPC_OK) {
        return error;
    }
    error = ipc_admit_active_endpoint(registry, objects, destination, target);
    if (error != IPC_OK) {
        return error;
    }
    return ipc_endpoint_error_to_ipc(privilege_profile_allows_target(
        registry, (uint8_t)sender->endpoint.process->privilege_profile, operation,
        (uint8_t)target->process->privilege_profile
    ));
}

static enum micros_ipc_error send_selected(
    struct micros_endpoint_registry *registry,
    const struct ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    const struct ipc_participant *sender,
    const struct endpoint_selection *destination,
    const struct ipc_message *message,
    uint64_t reply_token,
    uintptr_t reply_buffer
)
{
    struct ipc_queue_selection receiver;
    struct micros_thread *tail;
    enum micros_ipc_error error = ipc_select_queue_filtered(
        registry, filter_reg, objects, destination, IPC_QUEUE_RECEIVER,
        sender->endpoint.record->value, message->type, &receiver
    );

    if (error == IPC_OK) {
        return ipc_deliver_selected_sender(
            registry, objects, sender, destination, &receiver, message, reply_token, reply_buffer
        );
    }
    if (error != IPC_ERROR_NOT_READY) {
        return error;
    }
    error = ipc_preflight_deadlock(
        registry, objects, sender->handle, destination->record->value,
        (struct micros_thread_handle){0, 0}
    );
    if (error != IPC_OK) {
        return error;
    }
    error = ipc_prepare_queue_append(registry, objects, destination, IPC_QUEUE_SENDER, &tail);
    if (error != IPC_OK) {
        return error;
    }
    ipc_publish_sender_wait(registry, sender, destination, tail, message, reply_token, reply_buffer);
    return IPC_OK;
}

enum micros_ipc_error ipc_send_with_filter(
    struct micros_endpoint_registry *registry,
    const struct ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t destination,
    const struct ipc_message *message
)
{
    struct ipc_participant sender;
    struct endpoint_selection target;
    struct ipc_message snapshot;
    enum micros_ipc_error error;

    if (registry == NULL || objects == NULL || message == NULL
        || (uintptr_t)message % _Alignof(struct ipc_message) != 0
        || (message->type & IPC_TYPE_KERNEL_MASK) != 0) {
        return IPC_ERROR_ARGUMENT;
    }
    error = prepare_authorized_sender(
        registry, objects, handle, destination, MICROS_PRIVILEGE_OPERATION_SEND, &sender, &target
    );
    if (error != IPC_OK) {
        return error;
    }
    ipc_canonicalize_message(&snapshot, message, sender.endpoint.record->value, 0);
    return send_selected(registry, filter_reg, objects, &sender, &target, &snapshot, 0, 0);
}

enum micros_ipc_error ipc_send(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t destination,
    const struct ipc_message *message
)
{
    return ipc_send_with_filter(
        registry, ipc_filter_bound_runtime_registry(), objects, handle, destination, message
    );
}

enum micros_ipc_error ipc_receive_with_async_and_filter(
    struct micros_endpoint_registry *registry,
    struct ipc_async_registry *async_reg,
    struct ipc_filter_registry *filter_reg,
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
    error = ipc_admit_operation_thread(registry, objects, handle, &receiver);
    if (error != IPC_OK) {
        return error;
    }
    error = ipc_endpoint_error_to_ipc(privilege_profile_allows_operation(
        registry, (uint8_t)receiver.endpoint.process->privilege_profile, MICROS_PRIVILEGE_OPERATION_RECEIVE
    ));
    if (error != IPC_OK) {
        return error;
    }
    error = ipc_select_receive_with_async_and_filter(
        registry, async_reg, filter_reg, objects, &receiver, source, receive_buffer, &selection
    );
    if (error != IPC_OK) {
        return error;
    }
    if (selection.choice != IPC_RECEIVE_WAIT) {
        return ipc_deliver_selected_receive_with_async_and_filter(
            registry, async_reg, filter_reg, objects, &selection
        );
    }
    error = ipc_preflight_deadlock(registry, objects, handle, source, (struct micros_thread_handle){0, 0});
    if (error != IPC_OK) {
        return error;
    }
    error = ipc_prepare_queue_append(registry, objects, &receiver.endpoint, IPC_QUEUE_RECEIVER, &tail);
    if (error != IPC_OK) {
        return error;
    }
    ipc_publish_receive_wait(registry, &selection, tail);
    return IPC_OK;
}

enum micros_ipc_error ipc_receive_with_async(
    struct micros_endpoint_registry *registry,
    struct ipc_async_registry *async_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t source,
    uintptr_t receive_buffer
)
{
    return ipc_receive_with_async_and_filter(
        registry, async_reg, ipc_filter_bound_runtime_registry(),
        objects, handle, source, receive_buffer
    );
}

enum micros_ipc_error ipc_receive(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t source,
    uintptr_t receive_buffer
)
{
    return ipc_receive_with_async_and_filter(
        registry, NULL, ipc_filter_bound_runtime_registry(),
        objects, handle, source, receive_buffer
    );
}

enum micros_ipc_error ipc_call_with_filter(
    struct micros_endpoint_registry *registry,
    const struct ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t destination,
    const struct ipc_message *request,
    uintptr_t reply_buffer
)
{
    struct ipc_participant caller;
    struct endpoint_selection target;
    struct ipc_message snapshot;
    uint64_t reply_token;
    enum micros_ipc_error error;

    if (registry == NULL || objects == NULL || request == NULL
        || (uintptr_t)request % _Alignof(struct ipc_message) != 0
        || reply_buffer == 0 || reply_buffer % _Alignof(struct ipc_message) != 0
        || (request->type & IPC_TYPE_KERNEL_MASK) != 0) {
        return IPC_ERROR_ARGUMENT;
    }
    error = prepare_authorized_sender(
        registry, objects, handle, destination, MICROS_PRIVILEGE_OPERATION_CALL, &caller, &target
    );
    if (error != IPC_OK) {
        return error;
    }
    if (!endpoint_next_reply_token(registry->last_reply_token, caller.handle.slot, &reply_token)) {
        return IPC_ERROR_REPLY_TOKEN_EXHAUSTED;
    }
    ipc_canonicalize_message(&snapshot, request, caller.endpoint.record->value, reply_token);
    error = send_selected(
        registry, filter_reg, objects, &caller, &target, &snapshot, reply_token, reply_buffer
    );
    if (error == IPC_OK) {
        registry->last_reply_token = reply_token;
    }
    return error;
}

enum micros_ipc_error ipc_call(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    endpoint_t destination,
    const struct ipc_message *request,
    uintptr_t reply_buffer
)
{
    return ipc_call_with_filter(
        registry, ipc_filter_bound_runtime_registry(),
        objects, handle, destination, request, reply_buffer
    );
}
