#include "kernel/objects/kernel_object_private.h"

enum kernel_object_error micros_process_resolve(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle handle,
    const struct micros_process **process
)
{
    const struct micros_process *candidate;
    enum kernel_object_error error;

    if (process == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (!kernel_object_process_handle_is_valid(handle)) {
        return KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->processes[handle.slot];
    if (
        candidate->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return KERNEL_OBJECT_ERROR_STALE;
    }
    *process = candidate;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_process_create(
    struct micros_kernel_objects *objects,
    struct micros_process_handle *handle
)
{
    enum kernel_object_error error;

    if (handle == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        enum kernel_object_error create_error;

        if (objects->processes[i].slot_state != KERNEL_OBJECT_SLOT_FREE) {
            continue;
        }
        create_error = micros_process_create_at(objects, (uint16_t)i, handle);
        if (create_error == KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED) {
            continue;
        }
        return create_error;
    }
    return KERNEL_OBJECT_ERROR_EXHAUSTED;
}

enum kernel_object_error micros_process_create_at(
    struct micros_kernel_objects *objects,
    uint16_t slot,
    struct micros_process_handle *handle
)
{
    struct micros_process *process;
    uint32_t generation;
    enum kernel_object_error error;

    if (handle == NULL || slot >= MICROS_PROCESS_CAPACITY) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    process = &objects->processes[slot];
    if (process->slot_state == KERNEL_OBJECT_SLOT_QUARANTINED) {
        return KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    }
    if (process->slot_state != KERNEL_OBJECT_SLOT_FREE) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    error = micros_process_next_generation(slot, process->generation, &generation);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    process->slot_state = KERNEL_OBJECT_SLOT_LIVE;
    process->generation = generation;
    process->live_thread_count = 0U;
    process->address_space_root = 0U;
    process->primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    process->privilege_profile = 0U;
    process->endpoint_lifecycle_consumed = false;
    process->sole_thread = (struct micros_thread_handle){0U, 0U};
    process->exited_thread_cpu_ticks = 0U;
    process->default_cpu_affinity = 0U;
    ++objects->live_process_count;
    handle->slot = slot;
    handle->generation = generation;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_process_release(
    struct micros_kernel_objects *objects,
    struct micros_process_handle handle
)
{
    struct micros_process *process;
    enum kernel_object_error error;
    uint32_t unused_generation;

    error = kernel_object_require_initialized(objects);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_process_mutable(objects, handle, &process);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        process->live_thread_count != 0U
        || process->address_space_root != 0U
        || process->primary_endpoint != MICROS_PROCESS_ENDPOINT_NONE
        || process->privilege_profile != 0U
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    error = micros_process_next_generation(handle.slot, process->generation, &unused_generation);
    if (error == KERNEL_OBJECT_OK) {
        process->slot_state = KERNEL_OBJECT_SLOT_FREE;
    } else if (error == KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED) {
        process->slot_state = KERNEL_OBJECT_SLOT_QUARANTINED;
    } else {
        return KERNEL_OBJECT_ERROR_INVARIANT;
    }
    process->live_thread_count = 0U;
    process->address_space_root = 0U;
    process->primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    process->privilege_profile = 0U;
    process->endpoint_lifecycle_consumed = false;
    process->sole_thread = (struct micros_thread_handle){0U, 0U};
    process->exited_thread_cpu_ticks = 0U;
    process->default_cpu_affinity = 0U;
    --objects->live_process_count;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_process_attach_address_space(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    uintptr_t root
)
{
    struct micros_process *process;
    enum kernel_object_error error;

    if (root == 0U) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_process_mutable(objects, process_handle, &process);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (process->address_space_root != 0U) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    process->address_space_root = root;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_process_detach_address_space(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    uintptr_t expected_root
)
{
    struct micros_process *process;
    enum kernel_object_error error;

    error = kernel_object_require_initialized(objects);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_process_mutable(objects, process_handle, &process);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        expected_root == 0U
        || process->live_thread_count != 0U
        || process->address_space_root != expected_root
    ) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    process->address_space_root = 0U;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error micros_process_replace_address_space(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process_handle,
    uintptr_t expected_old_root,
    uintptr_t new_root
)
{
    struct micros_process *process;
    enum kernel_object_error error;

    if (expected_old_root == 0U || new_root == 0U || expected_old_root == new_root) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    error = kernel_object_resolve_process_mutable(objects, process_handle, &process);
    if (error != KERNEL_OBJECT_OK) {
        return error;
    }
    if (process->live_thread_count != 1U || process->address_space_root != expected_old_root) {
        return KERNEL_OBJECT_ERROR_STATE;
    }
    process->address_space_root = new_root;
    return KERNEL_OBJECT_OK;
}
