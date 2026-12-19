#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_internal.h"

static bool resolve_queue_member(
    const struct kernel_objects *objects,
    struct thread_handle handle,
    enum ipc_queue_kind kind,
    const struct thread **out
)
{
    const struct thread *thread;

    if (
        thread_resolve(objects, handle, &thread) != KERNEL_OBJECT_OK
        || thread->ipc_queue_kind != kind
    ) {
        return false;
    }
    *out = thread;
    return true;
}

static enum ipc_error resolve_queue_endpoints(
    const struct kernel_objects *objects,
    const struct endpoint_selection *destination,
    enum ipc_queue_kind kind,
    const struct thread **head,
    const struct thread **tail
)
{
    struct thread_handle first = kind == IPC_QUEUE_SENDER
        ? destination->record->sender_head
        : destination->record->receiver_head;
    struct thread_handle last = kind == IPC_QUEUE_SENDER
        ? (struct thread_handle){0U, 0U}
        : destination->record->receiver_tail;

    if (ipc_thread_handle_is_zero(first)) {
        if (!ipc_thread_handle_is_zero(last)) {
            return IPC_ERROR_INVARIANT;
        }
        *head = NULL;
        *tail = NULL;
        return IPC_OK;
    }
    if (!resolve_queue_member(objects, first, kind, head)) {
        return IPC_ERROR_INVARIANT;
    }
    if (kind == IPC_QUEUE_SENDER) {
        *tail = NULL;
        return IPC_OK;
    }
    if (ipc_thread_handles_equal(first, last)) {
        *tail = *head;
    } else if (!resolve_queue_member(objects, last, kind, tail)) {
        return IPC_ERROR_INVARIANT;
    }
    return ipc_thread_handle_is_zero((*tail)->ipc_next)
        ? IPC_OK
        : IPC_ERROR_INVARIANT;
}

enum ipc_error ipc_prepare_queue_append(
    const struct endpoint_registry *registry,
    struct kernel_objects *objects,
    const struct endpoint_selection *destination,
    enum ipc_queue_kind kind,
    struct thread **tail
)
{
    const struct thread *first;
    const struct thread *last;
    struct thread_handle handle = kind == IPC_QUEUE_SENDER
        ? destination->record->sender_head
        : destination->record->receiver_tail;
    enum ipc_error error =
        resolve_queue_endpoints(objects, destination, kind, &first, &last);

    (void)registry;
    if (error != IPC_OK) {
        return error;
    }
    if (kind != IPC_QUEUE_SENDER || first == NULL) {
        *tail = last == NULL ? NULL : &objects->threads[handle.slot];
        return IPC_OK;
    }
    for (size_t steps = 0U; steps < THREAD_CAPACITY; ++steps) {
        const struct thread *thread = first;

        if (steps != 0U && !resolve_queue_member(objects, handle, kind, &thread)) {
            return IPC_ERROR_INVARIANT;
        }
        if (ipc_thread_handle_is_zero(thread->ipc_next)) {
            *tail = &objects->threads[handle.slot];
            return IPC_OK;
        }
        handle = thread->ipc_next;
    }
    return IPC_ERROR_INVARIANT;
}

enum ipc_error ipc_select_queue_filtered(
    const struct endpoint_registry *registry,
    const struct ipc_filter_registry *filter_reg,
    const struct kernel_objects *objects,
    const struct endpoint_selection *destination,
    enum ipc_queue_kind kind,
    endpoint_t source,
    uint32_t message_type,
    struct ipc_queue_selection *selection
)
{
    struct thread_handle first = kind == IPC_QUEUE_SENDER
        ? destination->record->sender_head
        : destination->record->receiver_head;
    struct thread_handle last = kind == IPC_QUEUE_SENDER
        ? (struct thread_handle){0U, 0U}
        : destination->record->receiver_tail;
    struct thread_handle current = first;
    struct thread_handle previous = {0U, 0U};
    const struct thread *head;
    const struct thread *tail;
    enum ipc_error error =
        resolve_queue_endpoints(objects, destination, kind, &head, &tail);

    (void)registry;
    if (error != IPC_OK || head == NULL) {
        return error != IPC_OK ? error : IPC_ERROR_NOT_READY;
    }
    if (
        kind == IPC_QUEUE_RECEIVER
        && filter_reg != NULL
        && !ipc_filter_allows(
            filter_reg,
            destination->record->owner.slot,
            destination->record->value,
            source,
            message_type
        )
    ) {
        return IPC_ERROR_NOT_READY;
    }
    for (size_t steps = 0U; steps < THREAD_CAPACITY; ++steps) {
        const struct thread *thread;
        bool matches;

        if (steps == 0U) {
            thread = head;
        } else if (kind == IPC_QUEUE_RECEIVER && ipc_thread_handles_equal(current, last)) {
            thread = tail;
        } else if (!resolve_queue_member(objects, current, kind, &thread)) {
            return IPC_ERROR_INVARIANT;
        }
        matches = kind == IPC_QUEUE_SENDER
            ? (
                (source == ENDPOINT_ANY || thread->ipc_outbound_message.source == source)
                && (filter_reg == NULL
                    || ipc_filter_allows(
                        filter_reg,
                        destination->record->owner.slot,
                        destination->record->value,
                        thread->ipc_outbound_message.source,
                        thread->ipc_outbound_message.type
                    ))
            )
            : (thread->ipc_receive_source == ENDPOINT_ANY
                || thread->ipc_receive_source == source);
        if (matches) {
            selection->previous = previous;
            selection->handle = current;
            selection->thread = thread;
            return IPC_OK;
        }
        if (
            kind == IPC_QUEUE_SENDER
                ? ipc_thread_handle_is_zero(thread->ipc_next)
                : ipc_thread_handles_equal(current, last)
        ) {
            return IPC_ERROR_NOT_READY;
        }
        previous = current;
        current = thread->ipc_next;
    }
    return IPC_ERROR_INVARIANT;
}

enum ipc_error ipc_select_queue(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    const struct endpoint_selection *destination,
    enum ipc_queue_kind kind,
    endpoint_t source,
    struct ipc_queue_selection *selection
)
{
    return ipc_select_queue_filtered(
        registry, NULL, objects, destination, kind, source, 0U, selection
    );
}

void ipc_append_thread(
    struct thread_handle thread_handle,
    struct thread *previous_tail,
    struct thread_handle *head,
    struct thread_handle *tail
)
{
    if (previous_tail == NULL) {
        *head = thread_handle;
    } else {
        previous_tail->ipc_next = thread_handle;
    }
    if (tail != NULL) {
        *tail = thread_handle;
    }
}

void ipc_unlink_thread(
    struct kernel_objects *objects,
    struct thread_handle previous,
    struct thread_handle matched,
    struct thread_handle *head,
    struct thread_handle *tail
)
{
    struct thread *thread = &objects->threads[matched.slot];

    if (ipc_thread_handle_is_zero(previous)) {
        *head = thread->ipc_next;
    } else {
        objects->threads[previous.slot].ipc_next = thread->ipc_next;
    }
    if (tail != NULL && ipc_thread_handles_equal(*tail, matched)) {
        *tail = previous;
    }
}
