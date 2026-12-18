#include "kernel/objects/kernel_object_private.h"
#include "micros/work_observation.h"

#include "kernel/scheduler/scheduler_core_internal.h"

static bool stack_range_at(
    const struct micros_kernel_objects *objects,
    size_t index,
    uintptr_t *bottom,
    uintptr_t *top
)
{
    if (index < MICROS_THREAD_CAPACITY) {
        const struct micros_thread *thread = &objects->threads[index];

        if (thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || !thread->context_attached) {
            return false;
        }
        *bottom = thread->kernel_stack_bottom;
        *top = thread->kernel_stack_top;
        return true;
    }
    size_t hart_offset = index - MICROS_THREAD_CAPACITY;
    const struct micros_hart *hart = &objects->harts[hart_offset % MICROS_HART_CAPACITY];

    if (hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || !hart->trap_installed) {
        return false;
    }
    if (hart_offset < MICROS_HART_CAPACITY) {
        *bottom = hart->idle_primary_stack_bottom;
        *top = hart->idle_primary_stack_top;
    } else {
        *bottom = hart->trap.emergency_stack_bottom;
        *top = hart->trap.emergency_stack_top;
    }
    return true;
}

static bool stacks_are_disjoint(const struct micros_kernel_objects *objects)
{
    const size_t total = MICROS_THREAD_CAPACITY + 2U * MICROS_HART_CAPACITY;

    for (size_t i = 0U; i < total; ++i) {
        uintptr_t b0;
        uintptr_t t0;

        if (!stack_range_at(objects, i, &b0, &t0)) {
            continue;
        }
        for (size_t j = i + 1U; j < total; ++j) {
            uintptr_t b1;
            uintptr_t t1;

            if (stack_range_at(objects, j, &b1, &t1) && kernel_object_ranges_overlap(b0, t0, b1, t1)) {
                return false;
            }
        }
    }
    return true;
}

static bool process_slots_match(
    const struct micros_kernel_objects *objects,
    size_t *observed_process_count
)
{
    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        const struct micros_process *process = &objects->processes[i];
        uint32_t unused_generation;

        if (process->generation > MICROS_PROCESS_GENERATION_MAX) {
            return false;
        }
        switch (process->slot_state) {
        case MICROS_KERNEL_OBJECT_SLOT_FREE:
        case MICROS_KERNEL_OBJECT_SLOT_QUARANTINED: {
            enum micros_kernel_object_error expected =
                process->slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE
                    ? MICROS_KERNEL_OBJECT_OK
                    : MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;

            if (
                (process->slot_state == MICROS_KERNEL_OBJECT_SLOT_QUARANTINED
                    && process->generation == 0U)
                || process->live_thread_count != 0U
                || process->sole_thread.slot != 0U
                || process->sole_thread.generation != 0U
                || process->address_space_root != 0U
                || process->primary_endpoint != MICROS_PROCESS_ENDPOINT_NONE
                || process->privilege_profile != 0U
                || process->endpoint_lifecycle_consumed
                || process->exited_thread_cpu_ticks != 0U
                || process->default_cpu_affinity != 0U
                || micros_process_next_generation((uint16_t)i, process->generation, &unused_generation)
                    != expected
            ) {
                return false;
            }
            break;
        }
        case MICROS_KERNEL_OBJECT_SLOT_LIVE:
            if (
                process->generation == 0U
                || process->live_thread_count > objects->max_threads_per_process
            ) {
                return false;
            }
            ++(*observed_process_count);
            break;
        default:
            return false;
        }
    }
    return true;
}

static bool thread_slots_match(
    const struct micros_kernel_objects *objects,
    size_t process_thread_counts[MICROS_PROCESS_CAPACITY],
    size_t *observed_thread_count
)
{
    for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];
        uint32_t unused_generation;

        switch (thread->slot_state) {
        case MICROS_KERNEL_OBJECT_SLOT_FREE:
        case MICROS_KERNEL_OBJECT_SLOT_QUARANTINED: {
            enum micros_kernel_object_error expected =
                thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE
                    ? MICROS_KERNEL_OBJECT_OK
                    : MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;

            if (
                (thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_QUARANTINED
                    && thread->generation == 0U)
                || !kernel_object_thread_resources_are_clear(thread)
                || micros_thread_next_generation(thread->generation, &unused_generation) != expected
            ) {
                return false;
            }
            break;
        }
        case MICROS_KERNEL_OBJECT_SLOT_LIVE:
            if (
                thread->generation == 0U
                || (thread->runtime_flags & ~MICROS_THREAD_RTS_DEFINED_MASK) != 0U
                || !kernel_object_process_handle_is_valid(thread->owner)
                || objects->processes[thread->owner.slot].slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
                || objects->processes[thread->owner.slot].generation != thread->owner.generation
            ) {
                return false;
            }
            if (
                !thread->scheduler_assigned
                && (
                    thread->runtime_flags != MICROS_THREAD_RTS_INACTIVE
                    || thread->scheduler_preemptible
                    || thread->sched_managed
                    || thread->sched_event_queued
                    || thread->scheduler_priority != 0U
                    || thread->scheduler_hart.generation != 0U
                    || thread->quantum_counter_ticks != 0U
                    || thread->remaining_counter_ticks != 0U
                    || thread->ready_linked
                    || thread->ready_next.generation != 0U
                )
            ) {
                return false;
            }
            if (thread->context_attached) {
                if (!kernel_object_stack_range_is_valid(
                    thread->kernel_stack_bottom, thread->kernel_stack_top,
                    MICROS_THREAD_KERNEL_STACK_SIZE
                )) {
                    return false;
                }
            } else if (
                thread->kernel_stack_bottom != 0U
                || thread->kernel_stack_top != 0U
                || !kernel_object_user_context_is_zero(&thread->user_context)
            ) {
                return false;
            }
            ++process_thread_counts[thread->owner.slot];
            ++(*observed_thread_count);
            break;
        default:
            return false;
        }
    }
    return true;
}

static bool process_counts_match(
    const struct micros_kernel_objects *objects,
    const size_t process_thread_counts[MICROS_PROCESS_CAPACITY]
)
{
    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        const struct micros_process *process = &objects->processes[i];

        if (
            process->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && (
                process->live_thread_count != process_thread_counts[i]
                || process_thread_counts[i] > objects->max_threads_per_process
                || !kernel_object_process_thread_index_is_valid(
                    objects, process, (struct micros_process_handle){(uint16_t)i, process->generation}
                )
            )
        ) {
            return false;
        }
    }
    return true;
}

static bool free_hart_is_clear(const struct micros_hart *hart)
{
    if (
        hart->generation != 0U
        || hart->hardware_id != 0U
        || hart->trap_installed
        || hart->idle_primary_stack_bottom != 0U
        || hart->idle_primary_stack_top != 0U
        || !kernel_object_trap_anchor_is_zero(&hart->trap)
        || hart->current_thread.generation != 0U
        || hart->accounting_owner != MICROS_SCHEDULER_ACCOUNTING_NONE
        || hart->accounting_started_at != 0U
        || hart->accounted_thread.generation != 0U
        || hart->kernel_counter_ticks != 0U
        || hart->idle_counter_ticks != 0U
        || hart->interrupt_depth != 0U
        || hart->preempt_disable_count != 0U
        || hart->reschedule_pending
        || !kernel_object_timer_state_is_initial(&hart->timer)
        || hart->ready_count != 0U
    ) {
        return false;
    }
    for (size_t p = 0U; p < MICROS_SCHEDULER_PRIORITY_COUNT; ++p) {
        if (hart->ready_head[p].generation != 0U || hart->ready_tail[p].generation != 0U) {
            return false;
        }
    }
    return true;
}

static bool current_binding_matches(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *hart,
    bool current_threads[MICROS_THREAD_CAPACITY]
)
{
    if (hart->current_thread.generation != 0U) {
        const struct micros_thread *thread;
        bool primary_is_idle;
        bool primary_is_thread;

        if (
            !kernel_object_thread_handle_is_valid(hart->current_thread)
            || current_threads[hart->current_thread.slot]
        ) {
            return false;
        }
        thread = &objects->threads[hart->current_thread.slot];
        if (
            thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
            || thread->generation != hart->current_thread.generation
            || !thread->context_attached
        ) {
            return false;
        }
        primary_is_idle = (
            hart->trap.primary_stack_bottom == hart->idle_primary_stack_bottom
            && hart->trap.primary_stack_top == hart->idle_primary_stack_top
        );
        primary_is_thread = (
            hart->trap.primary_stack_bottom == thread->kernel_stack_bottom
            && hart->trap.primary_stack_top == thread->kernel_stack_top
        );
        if (primary_is_idle || !primary_is_thread) {
            return false;
        }
        current_threads[hart->current_thread.slot] = true;
    } else if (
        hart->trap_installed
        && (
            hart->trap.primary_stack_bottom != hart->idle_primary_stack_bottom
            || hart->trap.primary_stack_top != hart->idle_primary_stack_top
        )
    ) {
        return false;
    }
    return true;
}

static bool hart_slots_match(
    const struct micros_kernel_objects *objects,
    bool current_threads[MICROS_THREAD_CAPACITY],
    size_t *observed_hart_count
)
{
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        const struct micros_hart *hart = &objects->harts[i];

        if (hart->slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE) {
            if (!free_hart_is_clear(hart)) {
                return false;
            }
            continue;
        }
        if (
            hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
            || hart->generation == 0U
            || hart->interrupt_depth != 0U
            || hart->preempt_disable_count != 0U
        ) {
            return false;
        }
        for (size_t prev = 0U; prev < i; ++prev) {
            if (
                objects->harts[prev].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
                && objects->harts[prev].hardware_id == hart->hardware_id
            ) {
                return false;
            }
        }
        if (hart->trap_installed) {
            if (
                !kernel_object_trap_anchor_stacks_are_valid(&hart->trap)
                || !kernel_object_stack_range_is_valid(
                    hart->idle_primary_stack_bottom, hart->idle_primary_stack_top,
                    MICROS_PRIMARY_TRAP_STACK_MIN_SIZE
                )
                || kernel_object_ranges_overlap(
                    hart->idle_primary_stack_bottom, hart->idle_primary_stack_top,
                    hart->trap.emergency_stack_bottom, hart->trap.emergency_stack_top
                )
                || (
                    objects->registered_hart_count == 1U
                    && (hart->trap.entry_t0 != 0U || hart->trap.entry_t1 != 0U || hart->trap.entry_t2 != 0U)
                )
            ) {
                return false;
            }
        } else if (
            !kernel_object_trap_anchor_is_zero(&hart->trap)
            || hart->idle_primary_stack_bottom != 0U
            || hart->idle_primary_stack_top != 0U
        ) {
            return false;
        }
        if (!hart->timer.initialized) {
            if (!kernel_object_timer_state_is_initial(&hart->timer)) {
                return false;
            }
        } else if (hart->timer.active && (hart->timer.interval == 0U || hart->timer.deadline == UINT64_MAX)) {
            return false;
        }
        if (!current_binding_matches(objects, hart, current_threads)) {
            return false;
        }
        ++(*observed_hart_count);
    }
    return true;
}

enum micros_kernel_object_error micros_kernel_objects_validate_base(
    const struct micros_kernel_objects *objects
)
{
    size_t observed_process_count = 0U;
    size_t observed_thread_count = 0U;
    size_t observed_hart_count = 0U;
    size_t process_thread_counts[MICROS_PROCESS_CAPACITY];
    bool current_threads[MICROS_THREAD_CAPACITY];
    enum micros_kernel_object_error error;

#if defined(MICROS_BUILD_IPC_SYSCALL_TEST) || defined(MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS)
    MICROS_TEST_WORK_HIT("ipc01-target-object-base", MICROS_WORK_OWNER_KERNEL_OBJECTS,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        process_thread_counts[i] = 0U;
    }
    for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
        current_threads[i] = false;
    }
    if (
        objects->max_threads_per_process == 0U
        || objects->max_threads_per_process > MICROS_THREAD_CAPACITY
        || objects->max_harts == 0U
        || objects->max_harts > MICROS_HART_CAPACITY
        || !process_slots_match(objects, &observed_process_count)
        || !thread_slots_match(objects, process_thread_counts, &observed_thread_count)
        || !process_counts_match(objects, process_thread_counts)
        || !hart_slots_match(objects, current_threads, &observed_hart_count)
        || observed_process_count != objects->live_process_count
        || observed_thread_count != objects->live_thread_count
        || observed_hart_count != objects->registered_hart_count
        || observed_hart_count > objects->max_harts
        || !stacks_are_disjoint(objects)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    return MICROS_KERNEL_OBJECT_OK;
}
