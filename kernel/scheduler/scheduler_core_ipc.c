#include "kernel/scheduler/scheduler_core_private.h"

struct scheduler_ipc_transition_candidate {
    uint32_t resulting_flags;
    uint16_t hart_slot;
};

static bool current_ipc_guard_is_zero(
    const struct micros_scheduler_current_ipc_guard *guard
)
{
    return (
        guard != NULL
        && !guard->active
        && guard->hart.slot == 0U
        && guard->hart.generation == 0U
        && guard->thread.slot == 0U
        && guard->thread.generation == 0U
        && guard->priority == 0U
        && guard->thread_stack_bottom == 0U
        && guard->thread_stack_top == 0U
    );
}

static void clear_current_ipc_guard(
    struct micros_scheduler_current_ipc_guard *guard
)
{
    guard->active = false;
    guard->hart = (struct micros_hart_handle){0U, 0U};
    guard->thread = scheduler_core_null_thread_handle();
    guard->priority = 0U;
    guard->thread_stack_bottom = 0U;
    guard->thread_stack_top = 0U;
}

static bool ipc_blocked_flags_are_valid(uint32_t flags)
{
    return (
        flags == MICROS_THREAD_RTS_IPC_SEND
        || flags == MICROS_THREAD_RTS_IPC_RECEIVE
        || flags == MICROS_THREAD_RTS_IPC_REPLY
        || flags == (MICROS_THREAD_RTS_IPC_SEND | MICROS_THREAD_RTS_IPC_REPLY)
    );
}

static bool thread_has_no_active_ipc(const struct micros_thread *thread)
{
    return (
        thread->ipc_queue_kind == MICROS_IPC_QUEUE_NONE
        && !thread->ipc_delivery_pending
        && thread->ipc_receive_buffer == 0U
        && thread->ipc_reply_token == 0U
    );
}

enum micros_kernel_object_error micros_scheduler_preflight_current_ipc(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle
)
{
    const struct micros_hart *hart;
    const struct micros_thread *thread;
    struct micros_thread_handle current;
    enum micros_kernel_object_error error;

    if (objects == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = micros_hart_resolve(objects, hart_handle, &hart);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    current = hart->current_thread;
    if (
        hart->accounting_owner != MICROS_SCHEDULER_ACCOUNTING_KERNEL
        || scheduler_core_thread_handle_is_null(current)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    error = micros_thread_resolve(objects, current, &thread);
    if (
        error != MICROS_KERNEL_OBJECT_OK
        || !thread->scheduler_assigned
        || !thread->context_attached
        || thread->runtime_flags != 0U
        || !thread->ready_linked
        || thread->scheduler_priority >= MICROS_SCHEDULER_PRIORITY_COUNT
        || !scheduler_core_thread_handles_equal(
            hart->ready_head[thread->scheduler_priority], current
        )
        || hart->trap.primary_stack_bottom != thread->kernel_stack_bottom
        || hart->trap.primary_stack_top != thread->kernel_stack_top
        || hart->idle_primary_stack_bottom == 0U
        || hart->idle_primary_stack_top <= hart->idle_primary_stack_bottom
        || !thread_has_no_active_ipc(thread)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_begin_current_ipc(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_scheduler_current_ipc_guard *guard
)
{
    struct micros_hart *hart;
    struct micros_thread *thread;
    struct micros_thread_handle current;
    uint8_t priority;
    enum micros_kernel_object_error error;

    if (objects == NULL || !current_ipc_guard_is_zero(guard)) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = micros_scheduler_preflight_current_ipc(objects, hart_handle);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    hart = &objects->harts[hart_handle.slot];
    current = hart->current_thread;
    thread = &objects->threads[current.slot];
    priority = thread->scheduler_priority;

    hart->ready_head[priority] = thread->ready_next;
    if (scheduler_core_thread_handles_equal(hart->ready_tail[priority], current)) {
        hart->ready_tail[priority] = scheduler_core_null_thread_handle();
    }
    thread->ready_linked = false;
    thread->ready_next = scheduler_core_null_thread_handle();
    if (hart->ready_count > 0U) {
        --hart->ready_count;
    }

    guard->active = true;
    guard->hart = hart_handle;
    guard->thread = current;
    guard->priority = priority;
    guard->thread_stack_bottom = thread->kernel_stack_bottom;
    guard->thread_stack_top = thread->kernel_stack_top;
    thread->runtime_flags = MICROS_THREAD_RTS_INACTIVE;
    hart->current_thread = scheduler_core_null_thread_handle();
    hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
    hart->trap.primary_stack_top = hart->idle_primary_stack_top;
    return MICROS_KERNEL_OBJECT_OK;
}

static bool current_ipc_guard_matches(
    const struct micros_hart *hart,
    const struct micros_thread *thread,
    const struct micros_scheduler_current_ipc_guard *guard
)
{
    return (
        scheduler_core_thread_handle_is_null(hart->current_thread)
        && hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_KERNEL
        && hart->trap.primary_stack_bottom == hart->idle_primary_stack_bottom
        && hart->trap.primary_stack_top == hart->idle_primary_stack_top
        && thread->scheduler_assigned
        && scheduler_core_hart_handles_equal(thread->scheduler_hart, guard->hart)
        && thread->scheduler_priority == guard->priority
        && thread->kernel_stack_bottom == guard->thread_stack_bottom
        && thread->kernel_stack_top == guard->thread_stack_top
    );
}

enum micros_kernel_object_error micros_scheduler_rollback_current_ipc(
    struct micros_kernel_objects *objects,
    struct micros_scheduler_current_ipc_guard *guard
)
{
    struct micros_hart *hart;
    struct micros_thread *thread;
    enum micros_kernel_object_error error;

    if (objects == NULL || guard == NULL || !guard->active) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_hart_mutable(objects, guard->hart, &hart);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = scheduler_core_resolve_thread_mutable(objects, guard->thread, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error == MICROS_KERNEL_OBJECT_ERROR_STALE ? MICROS_KERNEL_OBJECT_ERROR_STATE : error;
    }
    if (
        !current_ipc_guard_matches(hart, thread, guard)
        || thread->runtime_flags != MICROS_THREAD_RTS_INACTIVE
        || thread->ready_linked
        || !thread_has_no_active_ipc(thread)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }

    thread->runtime_flags = 0U;
    scheduler_core_queue_enqueue_head_prevalidated(objects, hart, guard->thread);
    hart->current_thread = guard->thread;
    hart->trap.primary_stack_bottom = guard->thread_stack_bottom;
    hart->trap.primary_stack_top = guard->thread_stack_top;
    clear_current_ipc_guard(guard);
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_commit_current_ipc(
    struct micros_kernel_objects *objects,
    struct micros_scheduler_current_ipc_guard *guard
)
{
    struct micros_hart *hart;
    struct micros_thread *thread;
    enum micros_kernel_object_error error;

    if (objects == NULL || guard == NULL || !guard->active) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    error = scheduler_core_resolve_hart_mutable(objects, guard->hart, &hart);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = scheduler_core_resolve_thread_mutable(objects, guard->thread, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error == MICROS_KERNEL_OBJECT_ERROR_STALE ? MICROS_KERNEL_OBJECT_ERROR_STATE : error;
    }
    if (!current_ipc_guard_matches(hart, thread, guard)) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    if (thread->runtime_flags == 0U) {
        if (!thread->ready_linked) {
            return MICROS_KERNEL_OBJECT_ERROR_STATE;
        }
        error = scheduler_core_queue_dequeue(objects, hart, guard->thread);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
        scheduler_core_queue_enqueue_head_prevalidated(objects, hart, guard->thread);
    } else if (!ipc_blocked_flags_are_valid(thread->runtime_flags) || thread->ready_linked) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    } else if (thread->voluntary_switches < UINT32_MAX) {
        ++thread->voluntary_switches;
    }
    clear_current_ipc_guard(guard);
    return MICROS_KERNEL_OBJECT_OK;
}

/* ---- Atomic multi-thread IPC scheduler transitions ---- */

static bool ipc_transition_clear_flags_are_valid(uint32_t flags)
{
    return (
        flags != 0U
        && (flags & ~(MICROS_THREAD_RTS_INACTIVE | MICROS_THREAD_RTS_IPC_MASK)) == 0U
    );
}

static bool ipc_transition_set_flags_are_valid(uint32_t flags)
{
    return (
        flags == 0U
        || flags == MICROS_THREAD_RTS_IPC_RECEIVE
        || flags == MICROS_THREAD_RTS_IPC_REPLY
    );
}

static enum micros_kernel_object_error preflight_transition_shapes(
    const struct micros_scheduler_ipc_transition *requests,
    size_t request_count
)
{
    uint64_t seen_slots[(MICROS_THREAD_CAPACITY + 63U) / 64U];
    bool has_slot_collision = false;

    scheduler_core_bitmap_clear(seen_slots);
    for (size_t index = 0U; index < request_count; ++index) {
        if (
            !ipc_transition_clear_flags_are_valid(requests[index].clear_flags)
            || !ipc_transition_set_flags_are_valid(requests[index].set_flags)
            || (requests[index].clear_flags & requests[index].set_flags) != 0U
        ) {
            return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
        }
        if (requests[index].handle.slot >= MICROS_THREAD_CAPACITY) {
            has_slot_collision = true;
        } else if (scheduler_core_bitmap_test(seen_slots, requests[index].handle.slot)) {
            has_slot_collision = true;
        } else {
            scheduler_core_bitmap_set(seen_slots, requests[index].handle.slot);
        }
    }
    if (!has_slot_collision) {
        return MICROS_KERNEL_OBJECT_OK;
    }
    for (size_t index = 0U; index < request_count; ++index) {
        for (size_t other = 0U; other < index; ++other) {
            if (scheduler_core_thread_handles_equal(
                    requests[index].handle, requests[other].handle
                )) {
                return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
            }
        }
    }
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_commit_ipc_transitions(
    struct micros_kernel_objects *objects,
    const struct micros_scheduler_ipc_transition *requests,
    size_t request_count
)
{
    struct scheduler_ipc_transition_candidate transitions[MICROS_THREAD_CAPACITY];
    enum micros_kernel_object_error error;

    if (
        objects == NULL
        || requests == NULL
        || request_count < 1U
        || request_count > MICROS_THREAD_CAPACITY
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = preflight_transition_shapes(requests, request_count);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = scheduler_core_preflight_registry(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    for (size_t index = 0U; index < request_count; ++index) {
        const struct micros_thread *thread;
        const struct micros_hart *hart;
        uint32_t resulting_flags;

        error = micros_thread_resolve(objects, requests[index].handle, &thread);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
        if (
            !thread->scheduler_assigned
            || (thread->runtime_flags & requests[index].clear_flags) != requests[index].clear_flags
            || (thread->runtime_flags & requests[index].set_flags) != 0U
        ) {
            return MICROS_KERNEL_OBJECT_ERROR_STATE;
        }
        resulting_flags =
            (thread->runtime_flags & ~requests[index].clear_flags) | requests[index].set_flags;
        transitions[index].resulting_flags = resulting_flags;
        transitions[index].hart_slot = 0U;
        if (resulting_flags != 0U) {
            continue;
        }
        error = micros_hart_resolve(objects, thread->scheduler_hart, &hart);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
        if (scheduler_core_thread_handles_equal(hart->current_thread, requests[index].handle)) {
            return MICROS_KERNEL_OBJECT_ERROR_STATE;
        }
        error = scheduler_core_preflight_tail_enqueue(
            objects, hart, requests[index].handle, thread->scheduler_priority
        );
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
        transitions[index].hart_slot = thread->scheduler_hart.slot;
    }
    for (size_t index = 0U; index < request_count; ++index) {
        struct micros_thread *thread = &objects->threads[requests[index].handle.slot];

        thread->runtime_flags = transitions[index].resulting_flags;
        if (transitions[index].resulting_flags == 0U) {
            scheduler_core_queue_enqueue_tail_prevalidated(
                objects, &objects->harts[transitions[index].hart_slot], requests[index].handle
            );
        }
    }
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_prepare_ipc_wake(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uint32_t clear_flag,
    struct micros_scheduler_ipc_wake_plan *plan
)
{
    struct micros_scheduler_ipc_wake_plan candidate;
    const struct micros_thread *thread;
    const struct micros_hart *hart;
    enum micros_kernel_object_error error;

    if (
        objects == NULL
        || plan == NULL
        || !ipc_transition_clear_flags_are_valid(clear_flag)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = micros_thread_resolve(objects, thread_handle, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (!thread->scheduler_assigned || (thread->runtime_flags & clear_flag) != clear_flag) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    scheduler_core_clear_bytes(&candidate, sizeof(candidate));
    candidate.resulting_flags = thread->runtime_flags & ~clear_flag;
    if (candidate.resulting_flags == 0U) {
        error = micros_hart_resolve(objects, thread->scheduler_hart, &hart);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
        if (scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)) {
            return MICROS_KERNEL_OBJECT_ERROR_STATE;
        }
        error = scheduler_core_preflight_tail_enqueue(
            objects, hart, thread_handle, thread->scheduler_priority
        );
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
        candidate.hart = thread->scheduler_hart;
    }
    candidate.active = true;
    candidate.thread = thread_handle;
    scheduler_core_copy_bytes(plan, &candidate, sizeof(*plan));
    return MICROS_KERNEL_OBJECT_OK;
}

void micros_scheduler_commit_ipc_wake_prevalidated(
    struct micros_kernel_objects *objects,
    struct micros_scheduler_ipc_wake_plan *plan
)
{
    struct micros_thread *thread = &objects->threads[plan->thread.slot];

    thread->runtime_flags = plan->resulting_flags;
    if (plan->resulting_flags == 0U) {
        scheduler_core_queue_enqueue_tail_prevalidated(
            objects, &objects->harts[plan->hart.slot], plan->thread
        );
    }
    scheduler_core_clear_bytes(plan, sizeof(*plan));
}

enum micros_kernel_object_error micros_scheduler_commit_ipc_wake(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    uint32_t clear_flag
)
{
    struct micros_scheduler_ipc_wake_plan plan;
    enum micros_kernel_object_error error =
        micros_scheduler_prepare_ipc_wake(objects, thread, clear_flag, &plan);

    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    micros_scheduler_commit_ipc_wake_prevalidated(objects, &plan);
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_scheduler_commit_ipc_wake_pair(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle first_thread_handle,
    uint32_t first_clear_flag,
    struct micros_thread_handle second_thread_handle,
    uint32_t second_clear_flag
)
{
    const struct micros_scheduler_ipc_transition requests[2] = {
        {.handle = first_thread_handle, .clear_flags = first_clear_flag, .set_flags = 0U},
        {.handle = second_thread_handle, .clear_flags = second_clear_flag, .set_flags = 0U},
    };

    return micros_scheduler_commit_ipc_transitions(objects, requests, 2U);
}

enum micros_kernel_object_error micros_scheduler_commit_ipc_call_delivery(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle caller,
    struct micros_thread_handle receiver
)
{
    const struct micros_scheduler_ipc_transition requests[2] = {
        {
            .handle = caller,
            .clear_flags = MICROS_THREAD_RTS_INACTIVE,
            .set_flags = MICROS_THREAD_RTS_IPC_REPLY,
        },
        {
            .handle = receiver,
            .clear_flags = MICROS_THREAD_RTS_IPC_RECEIVE,
            .set_flags = 0U,
        },
    };

    return micros_scheduler_commit_ipc_transitions(objects, requests, 2U);
}

enum micros_kernel_object_error micros_scheduler_commit_ipc_reply_receive_wait(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle caller,
    struct micros_thread_handle replier
)
{
    const struct micros_scheduler_ipc_transition requests[2] = {
        {
            .handle = caller,
            .clear_flags = MICROS_THREAD_RTS_IPC_REPLY,
            .set_flags = 0U,
        },
        {
            .handle = replier,
            .clear_flags = MICROS_THREAD_RTS_INACTIVE,
            .set_flags = MICROS_THREAD_RTS_IPC_RECEIVE,
        },
    };

    return micros_scheduler_commit_ipc_transitions(objects, requests, 2U);
}

enum micros_kernel_object_error micros_scheduler_commit_ipc_reply_receive_delivery(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle caller,
    struct micros_thread_handle replier,
    struct micros_thread_handle sender
)
{
    const struct micros_scheduler_ipc_transition requests[3] = {
        {
            .handle = caller,
            .clear_flags = MICROS_THREAD_RTS_IPC_REPLY,
            .set_flags = 0U,
        },
        {
            .handle = replier,
            .clear_flags = MICROS_THREAD_RTS_INACTIVE,
            .set_flags = 0U,
        },
        {
            .handle = sender,
            .clear_flags = MICROS_THREAD_RTS_IPC_SEND,
            .set_flags = 0U,
        },
    };

    return micros_scheduler_commit_ipc_transitions(objects, requests, 3U);
}
