#include "kernel/scheduler/scheduler_core_private.h"

enum kernel_object_error micros_thread_scheduler_admit_preflight(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_thread_handle thread_handle,
    uint8_t priority,
    uint64_t quantum_counter_ticks
)
{
    const struct micros_thread *thread;
    const struct micros_hart *hart;
    enum kernel_object_error error;

    if (objects == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (priority >= MICROS_SCHEDULER_PRIORITY_COUNT || quantum_counter_ticks == 0U) {
        return KERNEL_OBJECT_ERROR_POLICY;
    }
    error = micros_thread_resolve(objects, thread_handle, &thread);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    error = hart_resolve(objects, hart_handle, &hart);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        thread->scheduler_assigned
        || !thread->context_attached
        || thread->runtime_flags != MICROS_THREAD_RTS_INACTIVE
        || scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)
        || !micros_thread_ipc_state_is_clear(thread)
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    return scheduler_core_preflight_tail_enqueue(objects, hart, thread_handle, priority);
}

void micros_thread_scheduler_commit_admit_prevalidated(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_thread_handle thread_handle,
    uint8_t priority,
    uint64_t quantum_counter_ticks,
    bool preemptible
)
{
    struct micros_thread *thread = &objects->threads[thread_handle.slot];
    struct micros_hart *hart = &objects->harts[hart_handle.slot];

    thread->scheduler_assigned = true;
    thread->scheduler_preemptible = preemptible;
    thread->scheduler_priority = priority;
    thread->scheduler_hart = hart_handle;
    thread->quantum_counter_ticks = quantum_counter_ticks;
    thread->remaining_counter_ticks = quantum_counter_ticks;
    thread->runtime_flags = 0U;
    scheduler_core_queue_enqueue_tail_prevalidated(objects, hart, thread_handle);
}

enum kernel_object_error micros_thread_scheduler_admit(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_thread_handle thread_handle,
    uint8_t priority,
    uint64_t quantum_counter_ticks,
    bool preemptible
)
{
    enum kernel_object_error error = micros_thread_scheduler_admit_preflight(
        objects, hart_handle, thread_handle, priority, quantum_counter_ticks
    );

    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    micros_thread_scheduler_commit_admit_prevalidated(
        objects, hart_handle, thread_handle, priority, quantum_counter_ticks, preemptible
    );
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_thread_scheduler_hold(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
)
{
    struct micros_thread *thread;
    struct micros_hart *hart;
    enum kernel_object_error error =
        scheduler_core_resolve_thread_mutable(objects, thread_handle, &thread);

    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (!thread->scheduler_assigned || (thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) != 0U) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_hart_mutable(objects, thread->scheduler_hart, &hart);
    if (error != KERNEL_OBJECT_OK) {
        return KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (
        scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)
        && hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_THREAD
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    if (thread->runtime_flags == 0U) {
        error = scheduler_core_queue_dequeue(objects, hart, thread_handle);
        if (error != KERNEL_OBJECT_OK) {
            return error;
        }
    }
    thread->runtime_flags |= MICROS_THREAD_RTS_INACTIVE;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_thread_scheduler_remove(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
)
{
    struct micros_thread *thread;
    enum kernel_object_error error =
        scheduler_core_resolve_thread_mutable(objects, thread_handle, &thread);

    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        !thread->scheduler_assigned
        || thread->runtime_flags != MICROS_THREAD_RTS_INACTIVE
        || thread->ready_linked
        || scheduler_core_thread_is_current(objects, thread_handle)
        || !micros_thread_ipc_state_is_clear(thread)
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    thread->scheduler_assigned = false;
    thread->scheduler_preemptible = false;
    thread->sched_managed = false;
    thread->sched_event_queued = false;
    thread->scheduler_priority = 0U;
    thread->scheduler_hart = (struct micros_hart_handle){0U, 0U};
    thread->quantum_counter_ticks = 0U;
    thread->remaining_counter_ticks = 0U;
    thread->ready_next = scheduler_core_null_thread_handle();
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_thread_runtime_flags_set(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uint32_t flags
)
{
    struct micros_thread *thread;
    struct micros_hart *hart;
    enum kernel_object_error error;

    if (
        flags == 0U
        || (flags & ~MICROS_THREAD_RTS_DEFINED_MASK) != 0U
        || (flags & MICROS_THREAD_RTS_PREEMPTED) != 0U
        || (flags & MICROS_THREAD_RTS_IPC_MASK) != 0U
    ) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = scheduler_core_resolve_thread_mutable(objects, thread_handle, &thread);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (!thread->scheduler_assigned) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    if ((thread->runtime_flags & flags) == flags) {
        return KERNEL_OBJECT_OK;
    }
    error = scheduler_core_resolve_hart_mutable(objects, thread->scheduler_hart, &hart);
    if (error != KERNEL_OBJECT_OK) {
        return KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (
        scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)
        && hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_THREAD
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    if (thread->runtime_flags == 0U) {
        error = scheduler_core_queue_dequeue(objects, hart, thread_handle);
        if (error != KERNEL_OBJECT_OK) {
            return error;
        }
    }
    thread->runtime_flags |= flags;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_thread_runtime_flags_unset(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uint32_t flags
)
{
    struct micros_thread *thread;
    struct micros_hart *hart;
    uint32_t resulting_flags;
    enum kernel_object_error error;

    if (
        flags == 0U
        || (flags & ~MICROS_THREAD_RTS_DEFINED_MASK) != 0U
        || (flags & MICROS_THREAD_RTS_PREEMPTED) != 0U
        || (flags & MICROS_THREAD_RTS_IPC_MASK) != 0U
    ) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = scheduler_core_resolve_thread_mutable(objects, thread_handle, &thread);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (!thread->scheduler_assigned || (thread->runtime_flags & flags) != flags) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_hart_mutable(objects, thread->scheduler_hart, &hart);
    if (error != KERNEL_OBJECT_OK) {
        return KERNEL_OBJECT_ERROR_INVARIANT;
    }
    resulting_flags = thread->runtime_flags & ~flags;
    if (resulting_flags == 0U) {
        if (scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)) {
            return KERNEL_OBJECT_ERROR_STATE;
        }
        error = scheduler_core_preflight_tail_enqueue(
            objects, hart, thread_handle, thread->scheduler_priority
        );
        if (error != KERNEL_OBJECT_OK) {
            return error;
        }
    }
    thread->runtime_flags = resulting_flags;
    if (resulting_flags == 0U) {
        scheduler_core_queue_enqueue_tail_prevalidated(objects, hart, thread_handle);
    }
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_thread_install_policy(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uint8_t priority,
    uint64_t quantum_counter_ticks
)
{
    struct micros_thread *thread;
    struct micros_hart *hart;
    uint32_t resulting_flags;
    enum kernel_object_error error;

    if (priority >= MICROS_SCHEDULER_PRIORITY_COUNT || quantum_counter_ticks == 0U) {
        return KERNEL_OBJECT_ERROR_POLICY;
    }
    error = scheduler_core_resolve_thread_mutable(objects, thread_handle, &thread);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (!thread->scheduler_assigned) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_hart_mutable(objects, thread->scheduler_hart, &hart);
    if (error != KERNEL_OBJECT_OK) {
        return KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    resulting_flags = thread->runtime_flags & ~MICROS_THREAD_RTS_NO_QUANTUM;
    if (resulting_flags == 0U) {
        error = scheduler_core_preflight_tail_enqueue(objects, hart, thread_handle, priority);
        if (error != KERNEL_OBJECT_OK) {
            return error;
        }
    }
    if (thread->runtime_flags == 0U) {
        error = scheduler_core_queue_dequeue(objects, hart, thread_handle);
        if (error != KERNEL_OBJECT_OK) {
            return error;
        }
    }
    thread->scheduler_priority = priority;
    thread->quantum_counter_ticks = quantum_counter_ticks;
    thread->remaining_counter_ticks = quantum_counter_ticks;
    thread->runtime_flags = resulting_flags;
    if (resulting_flags == 0U) {
        scheduler_core_queue_enqueue_tail_prevalidated(objects, hart, thread_handle);
    }
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_thread_set_priority(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uint8_t priority
)
{
    struct micros_thread *thread;
    struct micros_hart *hart;
    enum kernel_object_error error;

    if (priority >= MICROS_SCHEDULER_PRIORITY_COUNT) {
        return KERNEL_OBJECT_ERROR_POLICY;
    }
    error = scheduler_core_resolve_thread_mutable(objects, thread_handle, &thread);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (!thread->scheduler_assigned) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_hart_mutable(objects, thread->scheduler_hart, &hart);
    if (error != KERNEL_OBJECT_OK) {
        return KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    if (thread->scheduler_priority == priority) {
        return KERNEL_OBJECT_OK;
    }
    if (thread->runtime_flags == 0U) {
        error = scheduler_core_preflight_tail_enqueue(objects, hart, thread_handle, priority);
        if (error != KERNEL_OBJECT_OK) {
            return error;
        }
        error = scheduler_core_queue_dequeue(objects, hart, thread_handle);
        if (error != KERNEL_OBJECT_OK) {
            return error;
        }
        thread->scheduler_priority = priority;
        scheduler_core_queue_enqueue_tail_prevalidated(objects, hart, thread_handle);
    } else {
        thread->scheduler_priority = priority;
    }
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error hart_pick_ready(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_thread_handle *thread
)
{
    const struct micros_hart *hart;
    struct micros_thread_handle selected;
    enum kernel_object_error error;

    if (thread == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = hart_resolve(objects, hart_handle, &hart);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    error = scheduler_core_queue_pick(objects, hart, &selected);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    *thread = selected;
    return KERNEL_OBJECT_OK;
}
