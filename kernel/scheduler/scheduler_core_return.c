#include "kernel/scheduler/scheduler_core_private.h"

struct scheduler_return_cursor {
    struct micros_scheduler_return_queue *queue;
    struct micros_thread_handle initial_head;
    struct micros_thread_handle initial_tail;
    struct micros_thread_handle rotated_last;
    bool tail_reached;
    bool wrapped;
};

static struct scheduler_return_cursor *return_queue_at_priority(
    const struct micros_scheduler_return_plan *candidate,
    struct scheduler_return_cursor cursors[2],
    uint8_t priority
)
{
    if (candidate->queue_count > 0U && candidate->queues[0].priority == priority) {
        return &cursors[0];
    }
    if (candidate->queue_count > 1U && candidate->queues[1].priority == priority) {
        return &cursors[1];
    }
    return NULL;
}

static enum micros_kernel_object_error prepare_return_queue(
    const struct micros_hart *hart,
    uint8_t priority,
    struct micros_scheduler_return_plan *candidate,
    struct scheduler_return_cursor cursors[2],
    struct scheduler_return_cursor **result
)
{
    struct scheduler_return_cursor *cursor = return_queue_at_priority(candidate, cursors, priority);
    struct micros_scheduler_return_queue *queue;

    if (cursor != NULL) {
        *result = cursor;
        return MICROS_KERNEL_OBJECT_OK;
    }
    if (candidate->queue_count >= 2U || priority >= MICROS_SCHEDULER_PRIORITY_COUNT) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    cursor = &cursors[candidate->queue_count];
    queue = &candidate->queues[candidate->queue_count];
    queue->priority = priority;
    queue->before_head = hart->ready_head[priority];
    queue->before_tail = hart->ready_tail[priority];
    queue->after_head = queue->before_head;
    queue->after_tail = queue->before_tail;
    cursor->queue = queue;
    cursor->initial_head = queue->before_head;
    cursor->initial_tail = queue->before_tail;
    cursor->rotated_last = scheduler_core_null_thread_handle();
    cursor->tail_reached = scheduler_core_thread_handle_is_null(queue->before_head);
    cursor->wrapped = false;
    ++candidate->queue_count;
    *result = cursor;
    return MICROS_KERNEL_OBJECT_OK;
}

static enum micros_kernel_object_error pick_return_queue(
    const struct micros_hart *hart,
    struct micros_scheduler_return_plan *candidate,
    struct scheduler_return_cursor cursors[2],
    struct scheduler_return_cursor **result
)
{
    for (size_t priority = 0U; priority < MICROS_SCHEDULER_PRIORITY_COUNT; ++priority) {
        struct scheduler_return_cursor *cursor =
            return_queue_at_priority(candidate, cursors, (uint8_t)priority);
        struct micros_thread_handle head =
            cursor != NULL ? cursor->queue->after_head : hart->ready_head[priority];

        if (head.generation != 0U) {
            return prepare_return_queue(hart, (uint8_t)priority, candidate, cursors, result);
        }
    }
    *result = NULL;
    return MICROS_KERNEL_OBJECT_OK;
}

static enum micros_kernel_object_error repair_preempted_candidate(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *hart,
    struct micros_scheduler_return_plan *candidate,
    struct scheduler_return_cursor cursors[2]
)
{
    const struct micros_thread *current;
    struct scheduler_return_cursor *cursor;
    struct micros_scheduler_return_queue *queue;
    enum micros_kernel_object_error error;
    uint32_t resulting;

    if (scheduler_core_thread_handle_is_null(candidate->outgoing)) {
        return MICROS_KERNEL_OBJECT_OK;
    }
    current = &objects->threads[candidate->outgoing.slot];
    candidate->repair_preempted = (current->runtime_flags & MICROS_THREAD_RTS_PREEMPTED) != 0U;
    resulting = current->runtime_flags & ~MICROS_THREAD_RTS_PREEMPTED;
    if (resulting != 0U) {
        return MICROS_KERNEL_OBJECT_OK;
    }
    error = prepare_return_queue(hart, current->scheduler_priority, candidate, cursors, &cursor);
    if (error != MICROS_KERNEL_OBJECT_OK || !candidate->repair_preempted) {
        return error;
    }
    candidate->publish_current = true;
    queue = cursor->queue;
    if (scheduler_core_thread_handle_is_null(queue->before_head)) {
        queue->after_head = candidate->outgoing;
        queue->after_tail = candidate->outgoing;
    } else if (current->remaining_counter_ticks == 0U) {
        queue->after_tail = candidate->outgoing;
    } else {
        queue->after_head = candidate->outgoing;
    }
    cursor->initial_head = queue->after_head;
    cursor->initial_tail = queue->after_tail;
    return MICROS_KERNEL_OBJECT_OK;
}

static enum micros_kernel_object_error rotate_return_head(
    const struct micros_kernel_objects *objects,
    const struct micros_scheduler_return_plan *candidate,
    struct scheduler_return_cursor *cursor,
    struct micros_thread_handle selected,
    const struct micros_thread *thread
)
{
    struct micros_scheduler_return_queue *queue = cursor->queue;
    struct micros_thread_handle next;
    bool inserted = candidate->publish_current
        && scheduler_core_thread_handles_equal(selected, candidate->outgoing);

    if (!scheduler_core_thread_handles_equal(selected, queue->after_head)) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (inserted) {
        next = thread->remaining_counter_ticks == 0U
            ? scheduler_core_null_thread_handle()
            : queue->before_head;
    } else {
        next = thread->ready_next;
        if (scheduler_core_thread_handles_equal(selected, queue->before_tail)) {
            if (!scheduler_core_thread_handle_is_null(next)) {
                return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
            }
            cursor->tail_reached = true;
            if (candidate->publish_current) {
                const struct micros_thread *outgoing = &objects->threads[candidate->outgoing.slot];

                if (outgoing->scheduler_priority == queue->priority
                    && outgoing->remaining_counter_ticks == 0U) {
                    next = candidate->outgoing;
                }
            }
        } else if (
            scheduler_core_thread_handle_is_null(next)
            || scheduler_core_thread_handles_equal(next, selected)
            || scheduler_core_thread_handles_equal(next, candidate->outgoing)
        ) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
    }
    if (scheduler_core_thread_handle_is_null(next)) {
        if (!cursor->tail_reached) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
        next = cursor->initial_head;
        cursor->wrapped = true;
    }
    queue->after_head = next;
    queue->after_tail = selected;
    cursor->rotated_last = selected;
    return MICROS_KERNEL_OBJECT_OK;
}

static enum micros_kernel_object_error select_and_renew_candidate(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *hart,
    struct micros_scheduler_return_plan *candidate,
    struct scheduler_return_cursor cursors[2]
)
{
    struct scheduler_return_cursor *cursor = NULL;
    size_t renew_count = 0U;
    enum micros_kernel_object_error error;

    if (
        !scheduler_core_thread_handle_is_null(candidate->outgoing)
        && objects->threads[candidate->outgoing.slot].runtime_flags == 0U
        && !(
            hart->reschedule_pending
            && objects->threads[candidate->outgoing.slot].scheduler_preemptible
        )
    ) {
        cursor = return_queue_at_priority(
            candidate, cursors, objects->threads[candidate->outgoing.slot].scheduler_priority
        );
    } else {
        error = pick_return_queue(hart, candidate, cursors, &cursor);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
    }
    while (cursor != NULL) {
        struct micros_scheduler_return_queue *queue = cursor->queue;
        struct micros_thread_handle selected = queue->after_head;
        const struct micros_thread *thread;
        bool current = scheduler_core_thread_handles_equal(selected, candidate->outgoing);

        if (selected.slot >= MICROS_THREAD_CAPACITY) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
        thread = &objects->threads[selected.slot];
        if (thread->remaining_counter_ticks != 0U) {
            break;
        }
        if (
            (current && candidate->renew_current)
            || (queue->renew_count != 0U
                && scheduler_core_thread_handles_equal(selected, queue->renew_first))
        ) {
            if (!cursor->wrapped) {
                return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
            }
            break;
        }
        if (++renew_count > MICROS_THREAD_CAPACITY) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
        if (current) {
            candidate->renew_current = true;
        } else {
            if (queue->renew_count == 0U) {
                queue->renew_first = selected;
            }
            ++queue->renew_count;
        }
        candidate->renew_quantum = true;
        if (!thread->scheduler_preemptible) {
            break;
        }
        error = rotate_return_head(objects, candidate, cursor, selected, thread);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
        error = pick_return_queue(hart, candidate, cursors, &cursor);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
    }
    candidate->selected = cursor == NULL
        ? scheduler_core_null_thread_handle()
        : cursor->queue->after_head;
    return MICROS_KERNEL_OBJECT_OK;
}

static enum micros_kernel_object_error set_return_patch(
    struct micros_scheduler_return_queue *queue,
    struct micros_thread_handle thread,
    struct micros_thread_handle next
)
{
    for (size_t index = 0U; index < queue->patch_count; ++index) {
        if (scheduler_core_thread_handles_equal(queue->patches[index].thread, thread)) {
            queue->patches[index].next = next;
            return MICROS_KERNEL_OBJECT_OK;
        }
    }
    if (queue->patch_count >= 3U) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    queue->patches[queue->patch_count].thread = thread;
    queue->patches[queue->patch_count].next = next;
    ++queue->patch_count;
    return MICROS_KERNEL_OBJECT_OK;
}

static enum micros_kernel_object_error finish_return_queue(
    const struct micros_kernel_objects *objects,
    const struct micros_scheduler_return_plan *candidate,
    struct scheduler_return_cursor *cursor
)
{
    struct micros_scheduler_return_queue *queue = cursor->queue;
    enum micros_kernel_object_error error;

    if (candidate->publish_current) {
        const struct micros_thread *current = &objects->threads[candidate->outgoing.slot];

        if (current->scheduler_priority == queue->priority) {
            if (current->remaining_counter_ticks == 0U
                && !scheduler_core_thread_handle_is_null(queue->before_head)) {
                error = set_return_patch(queue, queue->before_tail, candidate->outgoing);
                if (error != MICROS_KERNEL_OBJECT_OK) {
                    return error;
                }
            }
            error = set_return_patch(
                queue, candidate->outgoing,
                current->remaining_counter_ticks == 0U
                    ? scheduler_core_null_thread_handle()
                    : queue->before_head
            );
            if (error != MICROS_KERNEL_OBJECT_OK) {
                return error;
            }
        }
    }
    if (!scheduler_core_thread_handle_is_null(cursor->rotated_last)) {
        error = set_return_patch(queue, cursor->initial_tail, cursor->initial_head);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
        error = set_return_patch(queue, cursor->rotated_last, scheduler_core_null_thread_handle());
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
    }
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_hart_plan_user_return(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_scheduler_return_plan *plan
)
{
    const struct micros_hart *hart;
    struct micros_scheduler_return_plan candidate;
    struct scheduler_return_cursor cursors[2];
    enum micros_kernel_object_error error;

    if (plan == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = micros_hart_resolve(objects, hart_handle, &hart);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_THREAD
        || hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_IDLE
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    scheduler_core_clear_bytes(&candidate, sizeof(candidate));
    candidate.hart = hart_handle;
    candidate.outgoing = hart->current_thread;
    error = repair_preempted_candidate(objects, hart, &candidate, cursors);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = select_and_renew_candidate(objects, hart, &candidate, cursors);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    for (size_t index = 0U; index < candidate.queue_count; ++index) {
        error = finish_return_queue(objects, &candidate, &cursors[index]);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return error;
        }
    }
    candidate.action = scheduler_core_thread_handle_is_null(candidate.selected)
        ? MICROS_SCHEDULER_RETURN_ENTER_IDLE
        : scheduler_core_thread_handles_equal(candidate.selected, candidate.outgoing)
            ? MICROS_SCHEDULER_RETURN_KEEP_CURRENT
            : MICROS_SCHEDULER_RETURN_SELECT_THREAD;
    scheduler_core_copy_bytes(plan, &candidate, sizeof(*plan));
    return MICROS_KERNEL_OBJECT_OK;
}

static bool queue_deltas_equal(
    const struct micros_scheduler_return_queue *left,
    const struct micros_scheduler_return_queue *right
)
{
    if (
        left->priority != right->priority
        || left->patch_count != right->patch_count
        || left->renew_count != right->renew_count
        || !scheduler_core_thread_handles_equal(left->before_head, right->before_head)
        || !scheduler_core_thread_handles_equal(left->before_tail, right->before_tail)
        || !scheduler_core_thread_handles_equal(left->after_head, right->after_head)
        || !scheduler_core_thread_handles_equal(left->after_tail, right->after_tail)
        || !scheduler_core_thread_handles_equal(left->renew_first, right->renew_first)
    ) {
        return false;
    }
    for (size_t index = 0U; index < 3U; ++index) {
        if (
            !scheduler_core_thread_handles_equal(
                left->patches[index].thread, right->patches[index].thread
            )
            || !scheduler_core_thread_handles_equal(
                left->patches[index].next, right->patches[index].next
            )
        ) {
            return false;
        }
    }
    return true;
}

static bool plans_equal(
    const struct micros_scheduler_return_plan *left,
    const struct micros_scheduler_return_plan *right
)
{
    if (
        !scheduler_core_hart_handles_equal(left->hart, right->hart)
        || !scheduler_core_thread_handles_equal(left->outgoing, right->outgoing)
        || !scheduler_core_thread_handles_equal(left->selected, right->selected)
        || left->action != right->action
        || left->repair_preempted != right->repair_preempted
        || left->renew_quantum != right->renew_quantum
        || left->renew_current != right->renew_current
        || left->publish_current != right->publish_current
        || left->queue_count != right->queue_count
        || left->queue_count > 2U
    ) {
        return false;
    }
    for (size_t index = 0U; index < 2U; ++index) {
        if (!queue_deltas_equal(&left->queues[index], &right->queues[index])) {
            return false;
        }
    }
    return true;
}

enum micros_kernel_object_error micros_hart_commit_user_return(
    struct micros_kernel_objects *objects,
    const struct micros_scheduler_return_plan *plan
)
{
    struct micros_scheduler_return_plan expected;
    enum micros_kernel_object_error error;

    if (objects == NULL || plan == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = micros_hart_plan_user_return(objects, plan->hart, &expected);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (!plans_equal(plan, &expected)) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    micros_scheduler_apply_return_plan(objects, plan);
    return MICROS_KERNEL_OBJECT_OK;
}

static void renew_return_thread(struct micros_thread *thread)
{
    thread->runtime_flags |= MICROS_THREAD_RTS_NO_QUANTUM;
    thread->remaining_counter_ticks = thread->quantum_counter_ticks;
    thread->runtime_flags &= ~MICROS_THREAD_RTS_NO_QUANTUM;
}

void micros_scheduler_apply_return_plan(
    struct micros_kernel_objects *objects,
    const struct micros_scheduler_return_plan *plan
)
{
    struct micros_hart *hart = &objects->harts[plan->hart.slot];

    if (plan->repair_preempted) {
        objects->threads[plan->outgoing.slot].runtime_flags &= ~MICROS_THREAD_RTS_PREEMPTED;
    }
    if (plan->renew_current) {
        renew_return_thread(&objects->threads[plan->outgoing.slot]);
    }
    for (size_t index = 0U; index < plan->queue_count; ++index) {
        const struct micros_scheduler_return_queue *queue = &plan->queues[index];
        struct micros_thread_handle cursor = queue->renew_first;

        for (size_t renewed = 0U; renewed < queue->renew_count; ++renewed) {
            struct micros_thread *thread = &objects->threads[cursor.slot];

            cursor = thread->ready_next;
            renew_return_thread(thread);
        }
    }
    if (plan->publish_current) {
        objects->threads[plan->outgoing.slot].ready_linked = true;
        ++hart->ready_count;
    }
    for (size_t index = 0U; index < plan->queue_count; ++index) {
        const struct micros_scheduler_return_queue *queue = &plan->queues[index];

        for (size_t patch = 0U; patch < queue->patch_count; ++patch) {
            objects->threads[queue->patches[patch].thread.slot].ready_next =
                queue->patches[patch].next;
        }
        hart->ready_head[queue->priority] = queue->after_head;
        hart->ready_tail[queue->priority] = queue->after_tail;
    }
    hart->current_thread = plan->selected;
    hart->reschedule_pending = false;
    if (scheduler_core_thread_handle_is_null(plan->selected)) {
        hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
        hart->trap.primary_stack_top = hart->idle_primary_stack_top;
    } else {
        const struct micros_thread *selected = &objects->threads[plan->selected.slot];

        hart->trap.primary_stack_bottom = selected->kernel_stack_bottom;
        hart->trap.primary_stack_top = selected->kernel_stack_top;
    }
}
