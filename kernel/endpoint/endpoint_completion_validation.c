#include "kernel/endpoint/endpoint_private.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "micros/bootstrap_control.h"

bool endpoint_delivery_state_is_clear(
    const struct micros_thread *thread
)
{
    return (
        !thread->ipc_delivery_pending
        && endpoint_bytes_are_zero(
            &thread->ipc_inbound_message,
            sizeof(thread->ipc_inbound_message)
        )
        && thread->ipc_staged_result == IPC_OK
    );
}

bool endpoint_reply_wait_state_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_thread *thread
)
{
    const struct endpoint_record *caller =
        &registry->endpoints[thread->owner.slot];
    const struct endpoint_record *callee;

    if (
        thread->ipc_queue_kind != IPC_QUEUE_NONE
        || !endpoint_thread_handle_is_zero(thread->ipc_next)
        || (
            thread->runtime_flags
            & THREAD_RTS_IPC_MASK
        ) != THREAD_RTS_IPC_REPLY
        || !endpoint_bytes_are_zero(
            &thread->ipc_outbound_message,
            sizeof(thread->ipc_outbound_message)
        )
        || thread->ipc_send_destination != 0
        || thread->ipc_receive_source != 0
        || thread->ipc_receive_buffer == 0
        || thread->ipc_receive_buffer % 8 != 0
        || !endpoint_delivery_state_is_clear(thread)
        || thread->ipc_reply_token == 0
        || (thread->ipc_reply_phase == IPC_REPLY_PHASE_STAGED
            ? thread->ipc_request_receiver.slot >= THREAD_CAPACITY
                || thread->ipc_request_receiver.generation == 0
            : thread->ipc_reply_phase != IPC_REPLY_PHASE_RETURNED
                || !endpoint_thread_handle_is_zero(thread->ipc_request_receiver))
        || (
            caller->state != ENDPOINT_STATE_ACTIVE
            && !(
                caller->state
                    == ENDPOINT_STATE_SOURCE_ONLY
                && thread->runtime_flags
                    == (
                        THREAD_RTS_INACTIVE
                        | THREAD_RTS_IPC_REPLY
                    )
            )
        )
        || !endpoint_process_handles_equal(caller->owner, thread->owner)
        || endpoint_record_resolve_validated(
            registry,
            thread->ipc_reply_callee,
            &callee
        ) != ENDPOINT_OK
    ) {
        return false;
    }
    return (
        callee->state == ENDPOINT_STATE_ACTIVE
        || callee->state == ENDPOINT_STATE_SOURCE_ONLY
    );
}

bool endpoint_source_only_process_threads_are_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process
)
{
    size_t index;

    if (endpoint_process_has_current_thread(objects, process)) {
        return false;
    }
    for (index = 0; index < THREAD_CAPACITY; ++index) {
        const struct micros_thread *thread = &objects->threads[index];

        if (
            thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || !endpoint_process_handles_equal(thread->owner, process)
        ) {
            continue;
        }
        if (
            (
                thread->runtime_flags == THREAD_RTS_INACTIVE
                && thread_ipc_state_is_clear(thread)
            )
            || (
                thread->runtime_flags
                    == (
                        THREAD_RTS_INACTIVE
                        | THREAD_RTS_IPC_REPLY
                    )
                && endpoint_reply_wait_state_is_valid(registry, thread)
            )
        ) {
            continue;
        }
        return false;
    }
    return true;
}

static bool staged_reply_token_binding_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle receiver_handle,
    const struct micros_thread *receiver,
    const struct endpoint_record *receiver_endpoint,
    const struct endpoint_record *source,
    struct micros_thread_handle *selected_caller
)
{
    const struct micros_thread *caller;
    struct micros_thread_handle caller_handle;
    uint64_t reply_token =
        receiver->ipc_inbound_message.reply_token;
    uint16_t slot;

    if (reply_token == 0) {
        return true;
    }
    if (reply_token > registry->last_reply_token
        || source == NULL || source->state != ENDPOINT_STATE_ACTIVE
        || !endpoint_reply_token_slot(reply_token, &slot)) {
        return false;
    }
    caller_handle = (struct micros_thread_handle){slot, objects->threads[slot].generation};
    if (
        scheduler_core_preflight_thread(objects, caller_handle, &caller)
            != KERNEL_OBJECT_OK
        || caller->ipc_reply_token != reply_token
        || caller->ipc_reply_phase != IPC_REPLY_PHASE_STAGED
        || !endpoint_thread_handles_equal(caller->ipc_request_receiver, receiver_handle)
        || !endpoint_process_handles_equal(caller->owner, source->owner)
        || caller->ipc_reply_callee != receiver_endpoint->value
        || !endpoint_reply_wait_state_is_valid(registry, caller)
        || receiver->ipc_inbound_message.source != source->value
    ) {
        return false;
    }
    if (selected_caller != NULL) {
        *selected_caller = caller_handle;
    }
    return true;
}

static bool notification_message_is_valid(
    const struct ipc_message *message
)
{
    bool event_mask_is_nonzero = false;
    size_t index;

    if (
        (
            message->type != IPC_TYPE_KERNEL_NOTIFICATION
            && message->type != IPC_TYPE_KERNEL_ALARM
        )
        || message->reply_token != 0
    ) {
        return false;
    }
    for (index = 0; index < sizeof(uint64_t); ++index) {
        if (message->payload[index] != 0) {
            event_mask_is_nonzero = true;
        }
    }
    for (
        index = sizeof(uint64_t);
        index < sizeof(message->payload);
        ++index
    ) {
        if (message->payload[index] != 0) {
            return false;
        }
    }
    return event_mask_is_nonzero;
}

static uint32_t read_u32_le(const uint8_t *bytes)
{
    return (
        (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24
    );
}

static bool source_only_message_is_valid(
    const struct ipc_message *message
)
{
    size_t index;

    if (
        message->type != BOOTSTRAP_MESSAGE_READY_ACK
        || message->reply_token != 0
        || read_u32_le(&message->payload[0])
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || read_u32_le(&message->payload[4]) == 0
        || read_u32_le(&message->payload[8])
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || read_u32_le(&message->payload[12]) != 0
        || read_u32_le(&message->payload[16])
            == ENDPOINT_NONE
        || read_u32_le(&message->payload[16])
            == ENDPOINT_ANY
    ) {
        return false;
    }
    for (index = 20; index < sizeof(message->payload); ++index) {
        if (message->payload[index] != 0) {
            return false;
        }
    }
    return true;
}

static bool staged_delivery_fields_are_valid(
    const struct micros_thread *thread,
    const struct endpoint_record *owner,
    const struct endpoint_record *source
)
{
    if (
        thread->ipc_queue_kind != IPC_QUEUE_NONE
        || !endpoint_thread_handle_is_zero(thread->ipc_next)
        || (
            thread->runtime_flags
            & THREAD_RTS_IPC_MASK
        ) != 0
        || !endpoint_bytes_are_zero(
            &thread->ipc_outbound_message,
            sizeof(thread->ipc_outbound_message)
        )
        || thread->ipc_send_destination != 0
        || thread->ipc_receive_source != 0
        || thread->ipc_receive_buffer == 0
        || thread->ipc_receive_buffer % 8 != 0
        || !thread->ipc_delivery_pending
        || thread->ipc_staged_result != IPC_OK
        || thread->ipc_reply_token != 0
        || thread->ipc_reply_callee != 0
        || thread->ipc_reply_phase != IPC_REPLY_PHASE_NONE
        || !endpoint_thread_handle_is_zero(thread->ipc_request_receiver)
        || owner->state != ENDPOINT_STATE_ACTIVE
        || !endpoint_process_handles_equal(owner->owner, thread->owner)
    ) {
        return false;
    }
    if (
        thread->ipc_inbound_message.type
            == IPC_TYPE_KERNEL_NOTIFICATION
        || thread->ipc_inbound_message.type
            == IPC_TYPE_KERNEL_ALARM
    ) {
        if (
            !notification_message_is_valid(
                &thread->ipc_inbound_message
            )
        ) {
            return false;
        }
        if (
            thread->ipc_inbound_message.source
                == ENDPOINT_NONE
        ) {
            return true;
        }
        if (thread->ipc_inbound_message.type == IPC_TYPE_KERNEL_ALARM) {
            return false;
        }
        return (
            source != NULL
            && source->value == thread->ipc_inbound_message.source
            && source->state == ENDPOINT_STATE_ACTIVE
        );
    }
    if (
        thread->ipc_inbound_message.source
            == ENDPOINT_NONE
        || source == NULL
        || source->value != thread->ipc_inbound_message.source
    ) {
        return false;
    }
    return (
        (
            source->state == ENDPOINT_STATE_ACTIVE
            || (
                source->state
                    == ENDPOINT_STATE_SOURCE_ONLY
                && source_only_message_is_valid(
                    &thread->ipc_inbound_message
                )
            )
        )
        && (
            thread->ipc_inbound_message.type
            & IPC_TYPE_KERNEL_MASK
        ) == 0
    );
}

bool endpoint_staged_delivery_selected_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    const struct micros_thread *thread,
    const struct endpoint_selection *owner
)
{
    struct endpoint_selection source;
    const struct endpoint_record *record = NULL;

    if (!thread->ipc_delivery_pending || thread->ipc_receive_buffer == 0) {
        return false;
    }
    if (thread->ipc_inbound_message.source != ENDPOINT_NONE) {
        if (endpoint_select(
            registry, objects, thread->ipc_inbound_message.source, &source
        ) != ENDPOINT_OK) {
            return false;
        }
        record = source.record;
    }
    return staged_delivery_fields_are_valid(thread, owner->record, record)
        && staged_reply_token_binding_is_valid(
            registry, objects, handle, thread, owner->record, record, NULL
        );
}

bool endpoint_staged_delivery_state_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    const struct micros_thread *thread
)
{
    struct endpoint_selection owner = {
        .record = &registry->endpoints[thread->owner.slot],
        .process = &objects->processes[thread->owner.slot],
    };

    return endpoint_staged_delivery_selected_is_valid(registry, objects, handle, thread, &owner);
}

bool endpoint_select_staged_request(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle receiver_handle,
    struct micros_thread_handle *caller_handle
)
{
    const struct micros_thread *receiver;
    struct endpoint_selection owner;
    struct endpoint_selection source;

    if (
        caller_handle == NULL
        || scheduler_core_preflight_thread(objects, receiver_handle, &receiver) != KERNEL_OBJECT_OK
        || receiver->ipc_inbound_message.reply_token == 0
        || endpoint_select(
            registry, objects, objects->processes[receiver->owner.slot].primary_endpoint, &owner
        ) != ENDPOINT_OK
        || endpoint_select(
            registry, objects, receiver->ipc_inbound_message.source, &source
        ) != ENDPOINT_OK
        || !staged_delivery_fields_are_valid(receiver, owner.record, source.record)
    ) {
        return false;
    }
    return staged_reply_token_binding_is_valid(
        registry, objects, receiver_handle, receiver, owner.record, source.record, caller_handle
    );
}

bool endpoint_staged_request_matches(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle receiver_handle,
    const struct micros_thread *caller,
    const struct endpoint_record *caller_endpoint
)
{
    const struct micros_thread *receiver;
    struct endpoint_selection owner;

    if (
        caller == NULL || caller_endpoint == NULL
        || caller->ipc_reply_phase != IPC_REPLY_PHASE_STAGED
        || !endpoint_thread_handles_equal(caller->ipc_request_receiver, receiver_handle)
        || scheduler_core_preflight_thread(objects, receiver_handle, &receiver)
            != KERNEL_OBJECT_OK
        || endpoint_select(
            registry, objects, objects->processes[receiver->owner.slot].primary_endpoint, &owner
        ) != ENDPOINT_OK
    ) {
        return false;
    }
    return caller_endpoint->state == ENDPOINT_STATE_ACTIVE
        && caller->ipc_queue_kind == IPC_QUEUE_NONE
        && (caller->runtime_flags & THREAD_RTS_IPC_MASK) == THREAD_RTS_IPC_REPLY
        && caller->ipc_reply_token != 0
        && receiver->ipc_inbound_message.reply_token == caller->ipc_reply_token
        && caller->ipc_reply_callee == owner.record->value
        && staged_delivery_fields_are_valid(receiver, owner.record, caller_endpoint);
}

bool endpoint_staged_error_state_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_thread *thread
)
{
    const struct endpoint_record *owner =
        &registry->endpoints[thread->owner.slot];

    return (
        thread->ipc_queue_kind == IPC_QUEUE_NONE
        && endpoint_thread_handle_is_zero(thread->ipc_next)
        && (
            thread->runtime_flags
            & THREAD_RTS_IPC_MASK
        ) == 0
        && endpoint_bytes_are_zero(
            &thread->ipc_outbound_message,
            sizeof(thread->ipc_outbound_message)
        )
        && thread->ipc_send_destination == 0
        && thread->ipc_receive_source == 0
        && thread->ipc_receive_buffer == 0
        && thread->ipc_delivery_pending
        && endpoint_bytes_are_zero(
            &thread->ipc_inbound_message,
            sizeof(thread->ipc_inbound_message)
        )
        && thread->ipc_staged_result
            == IPC_ERROR_DEAD_ENDPOINT
        && thread->ipc_reply_token == 0
        && thread->ipc_reply_callee == 0
        && thread->ipc_reply_phase == IPC_REPLY_PHASE_NONE
        && endpoint_thread_handle_is_zero(thread->ipc_request_receiver)
        && owner->state == ENDPOINT_STATE_ACTIVE
        && endpoint_process_handles_equal(owner->owner, thread->owner)
    );
}

bool endpoint_staged_no_message_success_state_is_valid(
    const struct micros_endpoint_registry *registry,
    const struct micros_thread *thread
)
{
    const struct endpoint_record *owner =
        &registry->endpoints[thread->owner.slot];

    return (
        thread->ipc_queue_kind == IPC_QUEUE_NONE
        && endpoint_thread_handle_is_zero(thread->ipc_next)
        && (
            thread->runtime_flags
            & THREAD_RTS_IPC_MASK
        ) == 0
        && endpoint_bytes_are_zero(
            &thread->ipc_outbound_message,
            sizeof(thread->ipc_outbound_message)
        )
        && thread->ipc_send_destination == 0
        && thread->ipc_receive_source == 0
        && thread->ipc_receive_buffer == 0
        && thread->ipc_delivery_pending
        && endpoint_bytes_are_zero(
            &thread->ipc_inbound_message,
            sizeof(thread->ipc_inbound_message)
        )
        && thread->ipc_staged_result == IPC_OK
        && thread->ipc_reply_token == 0
        && thread->ipc_reply_callee == 0
        && thread->ipc_reply_phase == IPC_REPLY_PHASE_NONE
        && endpoint_thread_handle_is_zero(thread->ipc_request_receiver)
        && owner->state == ENDPOINT_STATE_ACTIVE
        && endpoint_process_handles_equal(owner->owner, thread->owner)
    );
}
