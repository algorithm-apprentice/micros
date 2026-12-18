#include "kernel/objects/kernel_object_private.h"

enum micros_kernel_object_error micros_hart_resolve(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle handle,
    const struct micros_hart **hart
)
{
    const struct micros_hart *candidate;
    enum micros_kernel_object_error error;

    if (hart == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (!kernel_object_hart_handle_is_valid(handle)) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->harts[handle.slot];
    if (
        candidate->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    *hart = candidate;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_hart_register(
    struct micros_kernel_objects *objects,
    uintptr_t hardware_id,
    struct micros_hart_handle *handle
)
{
    enum micros_kernel_object_error error;

    if (handle == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        const struct micros_hart *hart = &objects->harts[i];

        if (hart->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE && hart->hardware_id == hardware_id) {
            return MICROS_KERNEL_OBJECT_ERROR_DUPLICATE_HART;
        }
    }
    if (objects->registered_hart_count >= objects->max_harts) {
        return MICROS_KERNEL_OBJECT_ERROR_POLICY;
    }
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        struct micros_hart *hart = &objects->harts[i];
        uint32_t generation;

        if (hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_FREE) {
            continue;
        }
        error = micros_thread_next_generation(hart->generation, &generation);
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
        hart->slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
        hart->generation = generation;
        hart->hardware_id = hardware_id;
        ++objects->registered_hart_count;
        handle->slot = (uint16_t)i;
        handle->generation = generation;
        return MICROS_KERNEL_OBJECT_OK;
    }
    return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
}

enum micros_kernel_object_error micros_hart_resolve_context(
    const struct micros_kernel_objects *objects,
    uintptr_t hart_context,
    const struct micros_hart **hart
)
{
    const struct micros_hart *candidate;
    enum micros_kernel_object_error error;
    uintptr_t base;
    uintptr_t offset;

    if (hart == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    base = (uintptr_t)objects->harts;
    if (hart_context < base) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    offset = hart_context - base;
    if (offset >= sizeof(objects->harts) || (offset % sizeof(*candidate)) != 0U) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->harts[offset / sizeof(*candidate)];
    if (candidate->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    if (candidate->generation == 0U) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    *hart = candidate;
    return MICROS_KERNEL_OBJECT_OK;
}

static bool hart_stacks_avoid_existing(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *hart,
    uintptr_t primary_bottom,
    uintptr_t primary_top,
    uintptr_t emergency_bottom,
    uintptr_t emergency_top
)
{
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        const struct micros_hart *other = &objects->harts[i];

        if (other == hart || other->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || !other->trap_installed) {
            continue;
        }
        if (
            kernel_object_ranges_overlap(primary_bottom, primary_top, other->trap.primary_stack_bottom, other->trap.primary_stack_top)
            || kernel_object_ranges_overlap(primary_bottom, primary_top, other->idle_primary_stack_bottom, other->idle_primary_stack_top)
            || kernel_object_ranges_overlap(primary_bottom, primary_top, other->trap.emergency_stack_bottom, other->trap.emergency_stack_top)
            || kernel_object_ranges_overlap(emergency_bottom, emergency_top, other->trap.primary_stack_bottom, other->trap.primary_stack_top)
            || kernel_object_ranges_overlap(emergency_bottom, emergency_top, other->idle_primary_stack_bottom, other->idle_primary_stack_top)
            || kernel_object_ranges_overlap(emergency_bottom, emergency_top, other->trap.emergency_stack_bottom, other->trap.emergency_stack_top)
        ) {
            return false;
        }
    }
    for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || !thread->context_attached) {
            continue;
        }
        if (
            kernel_object_ranges_overlap(primary_bottom, primary_top, thread->kernel_stack_bottom, thread->kernel_stack_top)
            || kernel_object_ranges_overlap(emergency_bottom, emergency_top, thread->kernel_stack_bottom, thread->kernel_stack_top)
        ) {
            return false;
        }
    }
    return true;
}

enum micros_kernel_object_error micros_hart_install_trap_stacks(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle handle,
    uintptr_t primary_stack_bottom,
    uintptr_t primary_stack_top,
    uintptr_t emergency_stack_bottom,
    uintptr_t emergency_stack_top
)
{
    struct micros_hart *hart;
    enum micros_kernel_object_error error;

    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_hart_mutable(objects, handle, &hart);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (hart->trap_installed) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    if (
        !kernel_object_stack_range_is_valid(
            primary_stack_bottom, primary_stack_top, MICROS_PRIMARY_TRAP_STACK_MIN_SIZE
        )
        || !kernel_object_stack_range_is_valid(
            emergency_stack_bottom, emergency_stack_top, MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE
        )
        || kernel_object_ranges_overlap(
            primary_stack_bottom, primary_stack_top, emergency_stack_bottom, emergency_stack_top
        )
        || !hart_stacks_avoid_existing(
            objects, hart, primary_stack_bottom, primary_stack_top,
            emergency_stack_bottom, emergency_stack_top
        )
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STACK;
    }

    hart->trap.primary_stack_top = primary_stack_top;
    hart->trap.primary_stack_bottom = primary_stack_bottom;
    hart->trap.emergency_stack_top = emergency_stack_top;
    hart->trap.emergency_stack_bottom = emergency_stack_bottom;
    hart->trap.entry_t0 = 0U;
    hart->trap.entry_t1 = 0U;
    hart->trap.entry_t2 = 0U;
    hart->idle_primary_stack_bottom = primary_stack_bottom;
    hart->idle_primary_stack_top = primary_stack_top;
    hart->trap_installed = true;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_hart_current_thread(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle,
    struct micros_thread_handle *thread
)
{
    const struct micros_hart *hart;
    const struct micros_thread *current;
    enum micros_kernel_object_error error;

    if (thread == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (!kernel_object_hart_handle_is_valid(hart_handle)) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    hart = &objects->harts[hart_handle.slot];
    if (hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || hart->generation != hart_handle.generation) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    if (hart->current_thread.generation == 0U) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    if (!kernel_object_thread_handle_is_valid(hart->current_thread)) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    current = &objects->threads[hart->current_thread.slot];
    if (
        current->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || current->generation != hart->current_thread.generation
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    *thread = hart->current_thread;
    return MICROS_KERNEL_OBJECT_OK;
}
