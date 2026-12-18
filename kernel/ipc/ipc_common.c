#include "kernel/ipc/ipc_internal.h"
#include "micros/ipc_abi.h"

#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"

void ipc_copy_bytes(void *destination, const void *source, size_t size)
{
    unsigned char *dst = destination;
    const unsigned char *src = source;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if (((uintptr_t)dst & 7U) == 0U && ((uintptr_t)src & 7U) == 0U) {
        while (size - i >= 8U) {
            __builtin_memcpy_inline(
                (uint64_t *)__builtin_assume_aligned(dst + i, 8U),
                (const uint64_t *)__builtin_assume_aligned(src + i, 8U),
                8U
            );
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        *(volatile unsigned char *)(dst + i) = *(const volatile unsigned char *)(src + i);
    }
}

void ipc_clear_bytes(void *storage, size_t size)
{
    unsigned char *bytes = storage;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if (((uintptr_t)bytes & 7U) == 0U) {
        static const uint64_t zero = 0U;

        while (size - i >= 8U) {
            __builtin_memcpy_inline(
                (uint64_t *)__builtin_assume_aligned(bytes + i, 8U), &zero, 8U
            );
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        *(volatile unsigned char *)(bytes + i) = 0U;
    }
}

bool ipc_thread_handle_is_zero(struct micros_thread_handle handle)
{
    return handle.slot == 0U && handle.generation == 0U;
}

bool ipc_thread_handles_equal(
    struct micros_thread_handle left,
    struct micros_thread_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool ipc_process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool ipc_thread_is_current(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread
)
{
    return scheduler_core_thread_is_current(objects, thread);
}

enum micros_ipc_error ipc_endpoint_error_to_ipc(enum micros_endpoint_error error)
{
    switch (error) {
    case MICROS_ENDPOINT_OK:
        return MICROS_IPC_OK;
    case MICROS_ENDPOINT_ERROR_ARGUMENT:
    case MICROS_ENDPOINT_ERROR_ENDPOINT:
        return MICROS_IPC_ERROR_ARGUMENT;
    case MICROS_ENDPOINT_ERROR_STALE:
        return MICROS_IPC_ERROR_DEAD_ENDPOINT;
    case MICROS_ENDPOINT_ERROR_STATE:
        return MICROS_IPC_ERROR_STATE;
    case MICROS_ENDPOINT_ERROR_CLOSING:
        return MICROS_IPC_ERROR_ENDPOINT_CLOSING;
    case MICROS_ENDPOINT_ERROR_UNAUTHORIZED:
        return MICROS_IPC_ERROR_UNAUTHORIZED;
    case MICROS_ENDPOINT_ERROR_INVARIANT:
    default:
        return MICROS_IPC_ERROR_INVARIANT;
    }
}

enum micros_ipc_error ipc_scheduler_error_to_ipc(enum micros_kernel_object_error error)
{
    switch (error) {
    case MICROS_KERNEL_OBJECT_OK:
        return MICROS_IPC_OK;
    case MICROS_KERNEL_OBJECT_ERROR_ARGUMENT:
        return MICROS_IPC_ERROR_ARGUMENT;
    case MICROS_KERNEL_OBJECT_ERROR_STALE:
        return MICROS_IPC_ERROR_DEAD_ENDPOINT;
    case MICROS_KERNEL_OBJECT_ERROR_STATE:
        return MICROS_IPC_ERROR_STATE;
    case MICROS_KERNEL_OBJECT_ERROR_INVARIANT:
    default:
        return MICROS_IPC_ERROR_INVARIANT;
    }
}

void ipc_canonicalize_message(
    struct micros_ipc_message *destination,
    const struct micros_ipc_message *source,
    micros_endpoint_t source_endpoint,
    uint64_t reply_token
)
{
    destination->source = source_endpoint;
    destination->type = source->type;
    destination->reply_token = reply_token;
    ipc_copy_bytes(destination->payload, source->payload, sizeof(destination->payload));
}

void ipc_clear_message(struct micros_ipc_message *message)
{
    ipc_clear_bytes(message, sizeof(*message));
}

static bool thread_is_held_and_clear(const struct micros_thread *thread)
{
    return (
        thread->scheduler_assigned
        && thread->runtime_flags == MICROS_THREAD_RTS_INACTIVE
        && !thread->ready_linked
        && thread->ipc_queue_kind == MICROS_IPC_QUEUE_NONE
        && !thread->ipc_delivery_pending
        && thread->ipc_receive_buffer == 0U
        && thread->ipc_reply_token == 0U
    );
}

enum micros_ipc_error ipc_admit_active_endpoint(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    struct micros_endpoint_selection *selection
)
{
    struct micros_endpoint_selection candidate;
    enum micros_endpoint_error error =
        micros_endpoint_select(registry, objects, endpoint, &candidate);

    if (error != MICROS_ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(error);
    }
    if (candidate.record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return candidate.record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
            ? MICROS_IPC_ERROR_ENDPOINT_CLOSING
            : MICROS_IPC_ERROR_STATE;
    }
    *selection = candidate;
    return MICROS_IPC_OK;
}

enum micros_ipc_error ipc_admit_held_thread(
    const struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    struct ipc_participant *participant
)
{
    struct ipc_participant candidate;
    const struct micros_thread *thread;
    const struct micros_process *process;
    enum micros_endpoint_error endpoint_error = endpoint_preflight_registry(registry);
    enum micros_kernel_object_error object_error;

    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(endpoint_error);
    }
    object_error = scheduler_core_preflight_thread(objects, handle, &thread);
    if (object_error != MICROS_KERNEL_OBJECT_OK) {
        return object_error == MICROS_KERNEL_OBJECT_ERROR_STALE
            ? MICROS_IPC_ERROR_DEAD_ENDPOINT
            : MICROS_IPC_ERROR_INVARIANT;
    }
    if (!thread_is_held_and_clear(thread)) {
        return micros_endpoint_thread_ipc_state_is_valid(registry, objects, handle)
            ? MICROS_IPC_ERROR_STATE
            : MICROS_IPC_ERROR_INVARIANT;
    }
    process = &objects->processes[thread->owner.slot];
    if (process->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE) {
        return process->privilege_profile == 0U
            ? MICROS_IPC_ERROR_STATE
            : MICROS_IPC_ERROR_INVARIANT;
    }
    endpoint_error = micros_endpoint_select(
        registry, objects, process->primary_endpoint, &candidate.endpoint
    );
    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    if (
        candidate.endpoint.record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
        && !micros_endpoint_thread_ipc_state_is_valid(registry, objects, handle)
    ) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    candidate.handle = handle;
    candidate.thread = &objects->threads[handle.slot];
    *participant = candidate;
    return MICROS_IPC_OK;
}

enum micros_ipc_error ipc_admit_operation_thread(
    const struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    struct ipc_participant *participant
)
{
    struct ipc_participant candidate;
    enum micros_ipc_error error = ipc_admit_held_thread(registry, objects, handle, &candidate);

    if (error != MICROS_IPC_OK) {
        return error;
    }
    if (ipc_thread_is_current(objects, handle)) {
        return MICROS_IPC_ERROR_STATE;
    }
    if (candidate.endpoint.record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return candidate.endpoint.record->state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
            ? MICROS_IPC_ERROR_ENDPOINT_CLOSING
            : MICROS_IPC_ERROR_STATE;
    }
    *participant = candidate;
    return MICROS_IPC_OK;
}

bool micros_ipc_thread_has_staged_kernel_notification(
    const struct micros_thread *thread
)
{
    return (
        thread != NULL
        && thread->ipc_delivery_pending
        && thread->ipc_staged_result == MICROS_IPC_OK
        && thread->ipc_inbound_message.source == MICROS_ENDPOINT_NONE
        && (thread->ipc_inbound_message.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION
            || thread->ipc_inbound_message.type == MICROS_IPC_TYPE_KERNEL_ALARM)
    );
}

/* ---- Staged completion helpers ---- */

void ipc_stage_no_message_completion(
    struct micros_thread *thread,
    enum micros_ipc_error result
)
{
    thread->ipc_receive_buffer = 0U;
    thread->ipc_delivery_pending = true;
    ipc_clear_message(&thread->ipc_inbound_message);
    thread->ipc_staged_result = result;
}

void ipc_clear_delivered_sender(struct micros_thread *sender)
{
    bool completes_send = sender->ipc_reply_token == 0U;

    sender->ipc_queue_kind = MICROS_IPC_QUEUE_NONE;
    sender->ipc_next.slot = 0U;
    sender->ipc_next.generation = 0U;
    ipc_clear_message(&sender->ipc_outbound_message);
    sender->ipc_send_destination = 0U;
    if (completes_send) {
        ipc_stage_no_message_completion(sender, MICROS_IPC_OK);
    }
}

void ipc_stage_delivery(
    struct micros_thread *receiver,
    uintptr_t receive_buffer,
    const struct micros_ipc_message *message
)
{
    receiver->ipc_receive_buffer = receive_buffer;
    receiver->ipc_delivery_pending = true;
    ipc_copy_bytes(&receiver->ipc_inbound_message, message, sizeof(*message));
    receiver->ipc_staged_result = MICROS_IPC_OK;
}

enum micros_ipc_error micros_ipc_stage_no_message_completion(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    enum micros_ipc_error result
)
{
    const struct micros_thread *resolved;
    struct micros_thread *thread;
    const struct micros_endpoint_record *owner;
    enum micros_endpoint_error endpoint_error;
    enum micros_kernel_object_error object_error;

    if (
        registry == NULL
        || objects == NULL
        || (result != MICROS_IPC_OK && result != MICROS_IPC_ERROR_DEAD_ENDPOINT)
    ) {
        return MICROS_IPC_ERROR_ARGUMENT;
    }
    endpoint_error = endpoint_preflight_registry(registry);
    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(endpoint_error);
    }
    object_error = scheduler_core_preflight_thread(objects, thread_handle, &resolved);
    if (object_error == MICROS_KERNEL_OBJECT_ERROR_STALE) {
        return MICROS_IPC_ERROR_DEAD_ENDPOINT;
    }
    if (object_error != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    owner = &registry->endpoints[resolved->owner.slot];
    if (
        !resolved->scheduler_assigned
        || resolved->ipc_queue_kind != MICROS_IPC_QUEUE_NONE
        || resolved->ipc_delivery_pending
        || resolved->ipc_receive_buffer != 0U
        || resolved->ipc_reply_token != 0U
        || (resolved->runtime_flags & MICROS_THREAD_RTS_IPC_MASK) != 0U
        || owner->state != MICROS_ENDPOINT_STATE_ACTIVE
        || !ipc_process_handles_equal(owner->owner, resolved->owner)
    ) {
        return MICROS_IPC_ERROR_STATE;
    }
    thread = &objects->threads[thread_handle.slot];
    ipc_stage_no_message_completion(thread, result);
    return MICROS_IPC_OK;
}

/* ---- Reply-token resolution & commit ---- */

enum micros_ipc_error ipc_preflight_reply(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle replier_handle,
    uint64_t reply_token,
    micros_endpoint_t expected_caller_endpoint,
    const struct micros_ipc_message *message,
    uint32_t required_operation,
    struct ipc_reply_preflight *plan
)
{
    struct ipc_participant replier;
    struct micros_thread_handle caller_handle = {0U, 0U};
    struct micros_thread *caller = NULL;
    const struct micros_endpoint_record *caller_endpoint = NULL;
    struct micros_ipc_message snapshot;
    uint16_t slot;
    enum micros_ipc_error error;

    if (
        registry == NULL || objects == NULL || message == NULL || plan == NULL
        || (required_operation != MICROS_PRIVILEGE_OPERATION_REPLY
            && required_operation != MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE)
        || (uintptr_t)message % _Alignof(struct micros_ipc_message) != 0U
        || (message->type & MICROS_IPC_TYPE_KERNEL_MASK) != 0U
    ) {
        return MICROS_IPC_ERROR_ARGUMENT;
    }
    error = ipc_admit_operation_thread(registry, objects, replier_handle, &replier);
    if (error != MICROS_IPC_OK) {
        return error;
    }
    error = ipc_endpoint_error_to_ipc(micros_privilege_profile_allows_operation(
        registry, (uint8_t)replier.endpoint.process->privilege_profile, required_operation
    ));
    if (error != MICROS_IPC_OK) {
        return error;
    }
    if (reply_token == 0U) {
        return MICROS_IPC_ERROR_REPLY_TOKEN;
    }
    if (micros_endpoint_reply_token_slot(reply_token, &slot)) {
        struct micros_thread *candidate = &objects->threads[slot];

        if (candidate->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && candidate->ipc_reply_token == reply_token) {
            caller = candidate;
            caller_handle = (struct micros_thread_handle){slot, candidate->generation};
            caller_endpoint = &registry->endpoints[candidate->owner.slot];
        }
    }
    if (
        caller == NULL
        || caller->ipc_reply_phase != MICROS_IPC_REPLY_PHASE_RETURNED
        || caller->ipc_queue_kind != MICROS_IPC_QUEUE_NONE
        || (caller->runtime_flags & MICROS_THREAD_RTS_IPC_MASK) != MICROS_THREAD_RTS_IPC_REPLY
        || caller->ipc_reply_callee != replier.endpoint.record->value
        || caller_endpoint->state != MICROS_ENDPOINT_STATE_ACTIVE
        || (expected_caller_endpoint != MICROS_ENDPOINT_NONE
            && caller_endpoint->value != expected_caller_endpoint)
    ) {
        return MICROS_IPC_ERROR_REPLY_TOKEN;
    }
    ipc_canonicalize_message(&snapshot, message, replier.endpoint.record->value, 0U);
    plan->replier = replier;
    plan->caller_handle = caller_handle;
    plan->caller = caller;
    ipc_copy_bytes(&plan->message, &snapshot, sizeof(snapshot));
    plan->reply_buffer = caller->ipc_receive_buffer;
    return MICROS_IPC_OK;
}

void ipc_commit_reply_delivery(const struct ipc_reply_preflight *plan)
{
    ipc_stage_delivery(plan->caller, plan->reply_buffer, &plan->message);
    plan->caller->ipc_reply_token = 0U;
    plan->caller->ipc_reply_callee = 0U;
    plan->caller->ipc_reply_phase = MICROS_IPC_REPLY_PHASE_NONE;
    plan->caller->ipc_call_type = 0U;
    plan->caller->ipc_request_receiver = (struct micros_thread_handle){0U, 0U};
}

/* ---- IPC ABI error mapping ---- */

bool micros_ipc_abi_map_error(enum micros_ipc_error error, uint64_t *result)
{
    int64_t mapped;

    if (result == NULL) {
        return false;
    }
    switch (error) {
    case MICROS_IPC_OK:
        mapped = MICROS_IPC_ABI_OK;
        break;
    case MICROS_IPC_ERROR_ARGUMENT:
        mapped = MICROS_IPC_ABI_ARGUMENT;
        break;
    case MICROS_IPC_ERROR_DEAD_ENDPOINT:
        mapped = MICROS_IPC_ABI_DEAD_ENDPOINT;
        break;
    case MICROS_IPC_ERROR_UNAUTHORIZED:
        mapped = MICROS_IPC_ABI_UNAUTHORIZED;
        break;
    case MICROS_IPC_ERROR_STATE:
        mapped = MICROS_IPC_ABI_STATE;
        break;
    case MICROS_IPC_ERROR_DEADLOCK:
        mapped = MICROS_IPC_ABI_DEADLOCK;
        break;
    case MICROS_IPC_ERROR_MESSAGE_FAULT:
        mapped = MICROS_IPC_ABI_MESSAGE_FAULT;
        break;
    case MICROS_IPC_ERROR_REPLY_TOKEN:
        mapped = MICROS_IPC_ABI_REPLY_TOKEN;
        break;
    case MICROS_IPC_ERROR_REPLY_TOKEN_EXHAUSTED:
        mapped = MICROS_IPC_ABI_REPLY_TOKEN_EXHAUSTED;
        break;
    case MICROS_IPC_ERROR_ENDPOINT_CLOSING:
        mapped = MICROS_IPC_ABI_ENDPOINT_CLOSING;
        break;
    case MICROS_IPC_ERROR_CAPACITY:
        mapped = MICROS_IPC_ABI_CAPACITY;
        break;
    case MICROS_IPC_ERROR_WOULD_BLOCK:
        mapped = MICROS_IPC_ABI_WOULD_BLOCK;
        break;
    case MICROS_IPC_ERROR_TIMED_OUT:
        mapped = MICROS_IPC_ABI_TIMED_OUT;
        break;
    case MICROS_IPC_ERROR_NOT_READY:
    case MICROS_IPC_ERROR_INVARIANT:
        return false;
    }
    *result = (uint64_t)mapped;
    return true;
}
