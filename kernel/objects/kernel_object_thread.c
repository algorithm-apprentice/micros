#include "kernel/objects/kernel_object_private.h"
#include "micros/stack_observation.h"

enum micros_kernel_object_error micros_thread_resolve(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    const struct micros_thread **thread
)
{
    const struct micros_thread *candidate;
    enum micros_kernel_object_error error;

    if (thread == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (!kernel_object_thread_handle_is_valid(handle)) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->threads[handle.slot];
    if (
        candidate->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    *thread = candidate;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_thread_create(
    struct micros_kernel_objects *objects,
    struct micros_process_handle owner,
    struct micros_thread_handle *handle
)
{
    struct micros_process *process;
    enum micros_kernel_object_error error;

    if (handle == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_process_mutable(objects, owner, &process);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (process->live_thread_count >= objects->max_threads_per_process) {
        return MICROS_KERNEL_OBJECT_ERROR_THREAD_LIMIT;
    }

    for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
        struct micros_thread *thread = &objects->threads[i];
        uint32_t generation;

        if (thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_FREE) {
            continue;
        }
        error = micros_thread_next_generation(thread->generation, &generation);
        if (error == MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED) {
            continue;
        }
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
        thread->slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
        thread->generation = generation;
        thread->owner = owner;
        kernel_object_clear_thread_scheduler_metadata(thread);
        kernel_object_clear_thread_ipc_state(thread);
        thread->cpu_affinity_mask = process->default_cpu_affinity;
        thread->runtime_flags = MICROS_THREAD_RTS_INACTIVE;
        ++process->live_thread_count;
        ++objects->live_thread_count;
        process->sole_thread = process->live_thread_count == 1U
            ? (struct micros_thread_handle){(uint16_t)i, generation}
            : (struct micros_thread_handle){0U, 0U};
        handle->slot = (uint16_t)i;
        handle->generation = generation;
        return MICROS_KERNEL_OBJECT_OK;
    }
    return MICROS_KERNEL_OBJECT_ERROR_EXHAUSTED;
}

static bool select_release_survivor(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle owner,
    struct micros_thread_handle removed,
    struct micros_thread_handle *survivor
)
{
    struct micros_thread_handle selected = {0U, 0U};

    for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (
            i == removed.slot
            || thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
            || thread->owner.slot != owner.slot
            || thread->owner.generation != owner.generation
        ) {
            continue;
        }
        if (thread->generation == 0U || selected.generation != 0U) {
            return false;
        }
        selected = (struct micros_thread_handle){(uint16_t)i, thread->generation};
    }
    if (selected.generation == 0U) {
        return false;
    }
    *survivor = selected;
    return true;
}

enum micros_kernel_object_error micros_thread_release(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle
)
{
    struct micros_thread *thread;
    struct micros_process *owner;
    struct micros_thread_handle survivor = {0U, 0U};
    enum micros_kernel_object_error error;
    uint32_t unused_generation;

    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_thread_mutable(objects, handle, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        thread->runtime_flags != MICROS_THREAD_RTS_INACTIVE
        || thread->scheduler_assigned
        || thread->context_attached
        || !micros_thread_ipc_state_is_clear(thread)
        || thread->signal_frame_pending
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        const struct micros_hart *hart = &objects->harts[i];

        if (
            hart->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && kernel_object_thread_handles_equal(hart->current_thread, handle)
        ) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
    }
    error = kernel_object_resolve_process_mutable(objects, thread->owner, &owner);
    if (error != MICROS_KERNEL_OBJECT_OK || owner->live_thread_count == 0U) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (
        owner->live_thread_count == 2U
        && !select_release_survivor(objects, thread->owner, handle, &survivor)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    error = micros_thread_next_generation(thread->generation, &unused_generation);
    if (error == MICROS_KERNEL_OBJECT_OK) {
        thread->slot_state = MICROS_KERNEL_OBJECT_SLOT_FREE;
    } else if (error == MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED) {
        thread->slot_state = MICROS_KERNEL_OBJECT_SLOT_QUARANTINED;
    } else {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    owner->exited_thread_cpu_ticks =
        UINT64_MAX - owner->exited_thread_cpu_ticks < thread->cpu_counter_ticks
            ? UINT64_MAX
            : owner->exited_thread_cpu_ticks + thread->cpu_counter_ticks;
    thread->owner = (struct micros_process_handle){0U, 0U};
    kernel_object_clear_thread_scheduler_metadata(thread);
    kernel_object_clear_thread_ipc_state(thread);
    thread->context_attached = false;
    thread->kernel_stack_bottom = 0U;
    thread->kernel_stack_top = 0U;
    kernel_object_clear_user_context(&thread->user_context);
    --owner->live_thread_count;
    --objects->live_thread_count;
    owner->sole_thread = survivor;
    if (owner->live_thread_count == 1U && survivor.generation != 0U) {
        owner->default_cpu_affinity = objects->threads[survivor.slot].cpu_affinity_mask;
    }
    return MICROS_KERNEL_OBJECT_OK;
}

static bool stack_avoids_threads_and_harts(
    const struct micros_kernel_objects *objects,
    const struct micros_thread *thread,
    uintptr_t bottom,
    uintptr_t top
)
{
    for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *other = &objects->threads[i];

        if (
            other != thread
            && other->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && other->context_attached
            && kernel_object_ranges_overlap(
                bottom, top, other->kernel_stack_bottom, other->kernel_stack_top
            )
        ) {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        const struct micros_hart *hart = &objects->harts[i];

        if (hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || !hart->trap_installed) {
            continue;
        }
        if (
            kernel_object_ranges_overlap(
                bottom, top, hart->idle_primary_stack_bottom, hart->idle_primary_stack_top
            )
            || kernel_object_ranges_overlap(
                bottom, top, hart->trap.emergency_stack_bottom, hart->trap.emergency_stack_top
            )
        ) {
            return false;
        }
    }
    return true;
}

enum micros_kernel_object_error micros_thread_attach_execution_context(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    uintptr_t kernel_stack_bottom,
    uintptr_t kernel_stack_top,
    const struct micros_user_context *context
)
{
    struct micros_thread *thread;
    enum micros_kernel_object_error error;

    if (context == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_thread_mutable(objects, thread_handle, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        thread->runtime_flags != MICROS_THREAD_RTS_INACTIVE
        || thread->scheduler_assigned
        || thread->context_attached
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    if (
        !kernel_object_stack_range_is_valid(
            kernel_stack_bottom, kernel_stack_top, MICROS_THREAD_KERNEL_STACK_SIZE
        )
        || !stack_avoids_threads_and_harts(objects, thread, kernel_stack_bottom, kernel_stack_top)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STACK;
    }
    thread->context_attached = true;
    thread->kernel_stack_bottom = kernel_stack_bottom;
    thread->kernel_stack_top = kernel_stack_top;
    kernel_object_copy_user_context(&thread->user_context, context);
    MICROS_TEST_STACK_ATTACHED(objects, thread_handle);
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_thread_capture_execution_context(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    const struct micros_user_context *context
)
{
    struct micros_thread *thread;
    struct micros_hart *hart;
    enum micros_kernel_object_error error;

    if (context == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_thread_mutable(objects, thread_handle, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (!thread->context_attached || !thread->scheduler_assigned) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    if (kernel_object_resolve_hart_mutable(objects, thread->scheduler_hart, &hart)
        != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (!kernel_object_thread_handles_equal(hart->current_thread, thread_handle)) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    kernel_object_copy_user_context(&thread->user_context, context);
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_thread_inspect_execution_context(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    struct micros_user_context *context,
    uintptr_t *kernel_stack_bottom,
    uintptr_t *kernel_stack_top
)
{
    const struct micros_thread *thread;
    enum micros_kernel_object_error error;

    if (context == NULL || kernel_stack_bottom == NULL || kernel_stack_top == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = micros_thread_resolve(objects, thread_handle, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (!thread->context_attached) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    kernel_object_copy_user_context(context, &thread->user_context);
    *kernel_stack_bottom = thread->kernel_stack_bottom;
    *kernel_stack_top = thread->kernel_stack_top;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_thread_detach_execution_context(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
)
{
    struct micros_thread *thread;
    enum micros_kernel_object_error error;

    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_thread_mutable(objects, thread_handle, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        !thread->context_attached
        || thread->runtime_flags != MICROS_THREAD_RTS_INACTIVE
        || thread->scheduler_assigned
        || !micros_thread_ipc_state_is_clear(thread)
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        const struct micros_hart *hart = &objects->harts[i];

        if (
            hart->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && kernel_object_thread_handles_equal(hart->current_thread, thread_handle)
        ) {
            return MICROS_KERNEL_OBJECT_ERROR_STATE;
        }
    }
    MICROS_TEST_STACK_DETACHING(objects, thread_handle);
    thread->context_attached = false;
    thread->kernel_stack_bottom = 0U;
    thread->kernel_stack_top = 0U;
    kernel_object_clear_user_context(&thread->user_context);
    return MICROS_KERNEL_OBJECT_OK;
}
