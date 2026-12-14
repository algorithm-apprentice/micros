#include "kernel/pm/pm_control_internal.h"

#include <stddef.h>
#include <stdint.h>

static bool inspect_process_slot(
    const struct micros_process *process, uint16_t slot, uint32_t *generation
)
{
    uint32_t next;
    enum micros_kernel_object_error error;

    *generation = 0;
    if (process->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE) {
        return micros_pm_control_process_handle_is_valid(
            (struct micros_process_handle){slot, process->generation}
        );
    }
    if ((process->slot_state != MICROS_KERNEL_OBJECT_SLOT_FREE
         && process->slot_state != MICROS_KERNEL_OBJECT_SLOT_QUARANTINED)
        || !micros_pm_control_process_is_empty(process)) {
        return false;
    }
    error = micros_process_next_generation(slot, process->generation, &next);
    if (process->slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE) {
        if (error != MICROS_KERNEL_OBJECT_OK) {
            return false;
        }
        *generation = next;
        return true;
    }
    return process->generation != 0 && error == MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
}

enum micros_pm_control_error micros_pm_control_reserve_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    struct micros_pm_control_reserve_plan *plan
)
{
    struct micros_pm_control_reserve_plan candidate;
    size_t index;

    if (
        plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan,
            _Alignof(struct micros_pm_control_reserve_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects)
            != MICROS_PM_CONTROL_OK
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        state->active_transaction != 0
        || state->prepared.token != 0
        || state->exit.phase != MICROS_PM_CONTROL_EXIT_NONE
        || state->exec.phase != MICROS_PM_CONTROL_EXEC_NONE
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (state->last_transaction == UINT64_MAX) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    index = (size_t)state->reservation_origin;
    for (size_t inspected = 0; inspected < MICROS_PROCESS_CAPACITY;
         ++inspected, index = (index + 1) % MICROS_PROCESS_CAPACITY) {
        uint32_t generation;

        if (!inspect_process_slot(&objects->processes[index], (uint16_t)index, &generation)) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        if (generation == 0) {
            continue;
        }
        candidate.process.slot = (uint16_t)index;
        if (objects->live_process_count >= MICROS_PROCESS_CAPACITY) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        candidate.process.generation = generation;
        break;
    }
    if (candidate.process.generation == 0) {
        return MICROS_PM_CONTROL_ERROR_CAPACITY;
    }
    candidate.transaction = state->last_transaction + 1;
    candidate.result.version = MICROS_PM_RESERVATION_VERSION;
    candidate.result.size = MICROS_PM_RESERVATION_SIZE;
    candidate.result.transaction = candidate.transaction;
    micros_pm_control_copy_bytes(
        plan,
        &candidate,
        sizeof(candidate)
    );
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_reserve_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_reserve_plan *plan
)
{
    struct micros_process *process =
        &objects->processes[plan->process.slot];

    process->slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    process->generation = plan->process.generation;
    process->live_thread_count = 0;
    process->sole_thread = (struct micros_thread_handle){0, 0};
    process->address_space_root = 0;
    process->primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    process->privilege_profile = 0;
    process->endpoint_lifecycle_consumed = false;
    process->exited_thread_cpu_ticks = 0;
    process->default_cpu_affinity = 0;
    ++objects->live_process_count;
    state->last_transaction = plan->transaction;
    state->active_transaction = plan->transaction;
    state->reserved_process = plan->process;
    state->reservation_origin = (plan->process.slot + 1) % MICROS_PROCESS_CAPACITY;
}

enum micros_pm_control_error micros_pm_control_abort_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t transaction,
    struct micros_pm_control_abort_plan *plan
)
{
    struct micros_pm_control_abort_plan candidate;
    uint32_t unused_generation;
    enum micros_kernel_object_error generation_error;

    if (
        transaction == 0
        || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan,
            _Alignof(struct micros_pm_control_abort_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects)
            != MICROS_PM_CONTROL_OK
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (state->active_transaction != transaction || state->prepared.token != 0
        || state->exit.phase != MICROS_PM_CONTROL_EXIT_NONE
        || state->exec.phase != MICROS_PM_CONTROL_EXEC_NONE) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (objects->live_thread_count
        > (objects->live_process_count - 1) * objects->max_threads_per_process) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    generation_error = micros_process_next_generation(
        state->reserved_process.slot,
        state->reserved_process.generation,
        &unused_generation
    );
    if (
        generation_error != MICROS_KERNEL_OBJECT_OK
        && generation_error
            != MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    candidate.process = state->reserved_process;
    candidate.transaction = transaction;
    candidate.quarantine = generation_error
        == MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    micros_pm_control_copy_bytes(
        plan,
        &candidate,
        sizeof(candidate)
    );
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_abort_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_abort_plan *plan
)
{
    struct micros_process *process =
        &objects->processes[plan->process.slot];

    process->slot_state = plan->quarantine
        ? MICROS_KERNEL_OBJECT_SLOT_QUARANTINED
        : MICROS_KERNEL_OBJECT_SLOT_FREE;
    process->live_thread_count = 0;
    process->sole_thread = (struct micros_thread_handle){0, 0};
    process->address_space_root = 0;
    process->primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    process->privilege_profile = 0;
    process->endpoint_lifecycle_consumed = false;
    process->exited_thread_cpu_ticks = 0;
    process->default_cpu_affinity = 0;
    --objects->live_process_count;
    state->active_transaction = 0;
    state->reserved_process.slot = 0;
    state->reserved_process.generation = 0;
}
