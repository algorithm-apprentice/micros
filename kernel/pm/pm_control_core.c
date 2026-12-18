#include "kernel/pm/pm_control_internal.h"
#include "lib/runtime/memory.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/endpoint.h"
#include "micros/scheduler_core.h"
#include "micros/spawn.h"

_Static_assert(sizeof(struct micros_pm_control_state) == 280, "PM control state includes exec transaction metadata");

bool micros_pm_control_bytes_are_zero(
    const void *storage,
    size_t size
)
{
    const unsigned char *bytes = storage;

    for (size_t index = 0U; index < size; ++index) {
        if (bytes[index] != 0U) {
            return false;
        }
    }
    return true;
}

void micros_pm_control_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

void micros_pm_control_copy_bytes(
    void *destination,
    const void *source,
    size_t size
)
{
    (void)micros_runtime_memcpy(destination, source, size);
}

bool micros_pm_control_pointer_is_aligned(
    const void *pointer,
    size_t alignment
)
{
    return (uintptr_t)pointer % alignment == 0U;
}

bool micros_pm_control_process_handle_is_valid(
    struct micros_process_handle process
)
{
    return (
        process.slot < MICROS_PROCESS_CAPACITY
        && process.generation != 0U
        && process.generation <= MICROS_PROCESS_GENERATION_MAX
    );
}

bool micros_pm_control_process_handle_is_zero(
    struct micros_process_handle process
)
{
    return process.slot == 0U && process.generation == 0U;
}

bool micros_pm_control_process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool micros_pm_control_hart_handles_equal(
    struct micros_hart_handle left,
    struct micros_hart_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool micros_pm_control_thread_handle_is_valid(
    struct micros_thread_handle thread
)
{
    return thread.slot < MICROS_THREAD_CAPACITY && thread.generation != 0U;
}

bool micros_pm_control_thread_handle_is_zero(
    struct micros_thread_handle thread
)
{
    return thread.slot == 0U && thread.generation == 0U;
}

bool micros_pm_control_hart_handle_is_valid(
    struct micros_hart_handle hart
)
{
    return hart.slot < MICROS_HART_CAPACITY && hart.generation != 0U;
}

bool micros_pm_control_endpoint_matches_process(
    uint32_t endpoint,
    struct micros_process_handle process
)
{
    return (
        micros_pm_control_process_handle_is_valid(process)
        && endpoint == ((process.generation << MICROS_ENDPOINT_SLOT_BITS) | process.slot)
        && endpoint != MICROS_ENDPOINT_NONE
        && endpoint != MICROS_ENDPOINT_ANY
    );
}

bool micros_pm_control_process_is_empty(
    const struct micros_process *process
)
{
    return (
        process->live_thread_count == 0U
        && micros_pm_control_thread_handle_is_zero(process->sole_thread)
        && process->address_space_root == 0U
        && process->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE
        && process->privilege_profile == 0U
        && !process->endpoint_lifecycle_consumed
    );
}

enum micros_pm_control_error micros_pm_control_state_prepare(
    struct micros_pm_control_state *state,
    uint32_t service_id,
    uint32_t endpoint,
    uint32_t profile_id,
    struct micros_process_handle process,
    struct micros_thread_handle thread
)
{
    struct micros_pm_control_state candidate;

    if (
        state == NULL
        || !micros_pm_control_pointer_is_aligned(
            state, _Alignof(struct micros_pm_control_state)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (!micros_pm_control_bytes_are_zero(state, sizeof(*state))) {
        return MICROS_PM_CONTROL_ERROR_STORAGE;
    }
    if (
        service_id != 3U
        || process.slot != 2U
        || profile_id != MICROS_PRIVILEGE_PROFILE_PM
        || !micros_pm_control_endpoint_matches_process(endpoint, process)
        || !micros_pm_control_thread_handle_is_valid(thread)
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    candidate.initialization_magic = MICROS_PM_CONTROL_MAGIC;
    candidate.service_id = service_id;
    candidate.endpoint = endpoint;
    candidate.profile_id = profile_id;
    candidate.process = process;
    candidate.thread = thread;
    candidate.reservation_origin = 0U;
    micros_pm_control_copy_bytes(state, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

/* ---- Process slot reservation & abort ---- */

static bool inspect_process_slot(
    const struct micros_process *process,
    uint16_t slot,
    uint32_t *generation
)
{
    uint32_t next;
    enum micros_kernel_object_error error;

    *generation = 0U;
    if (process->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE) {
        return micros_pm_control_process_handle_is_valid(
            (struct micros_process_handle){slot, process->generation}
        );
    }
    if (
        (process->slot_state != MICROS_KERNEL_OBJECT_SLOT_FREE
            && process->slot_state != MICROS_KERNEL_OBJECT_SLOT_QUARANTINED)
        || !micros_pm_control_process_is_empty(process)
    ) {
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
    return process->generation != 0U && error == MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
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
            plan, _Alignof(struct micros_pm_control_reserve_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        state->active_transaction != 0U
        || state->prepared.token != 0U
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
    for (
        size_t inspected = 0U;
        inspected < MICROS_PROCESS_CAPACITY;
        ++inspected, index = (index + 1U) % MICROS_PROCESS_CAPACITY
    ) {
        uint32_t generation;

        if (!inspect_process_slot(&objects->processes[index], (uint16_t)index, &generation)) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        if (generation == 0U) {
            continue;
        }
        if (objects->live_process_count >= MICROS_PROCESS_CAPACITY) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        candidate.process.slot = (uint16_t)index;
        candidate.process.generation = generation;
        break;
    }
    if (candidate.process.generation == 0U) {
        return MICROS_PM_CONTROL_ERROR_CAPACITY;
    }
    candidate.transaction = state->last_transaction + 1U;
    candidate.result.version = MICROS_PM_RESERVATION_VERSION;
    candidate.result.size = MICROS_PM_RESERVATION_SIZE;
    candidate.result.transaction = candidate.transaction;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_reserve_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_reserve_plan *plan
)
{
    struct micros_process *process = &objects->processes[plan->process.slot];

    process->slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    process->generation = plan->process.generation;
    process->live_thread_count = 0U;
    process->sole_thread = (struct micros_thread_handle){0U, 0U};
    process->address_space_root = 0U;
    process->primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    process->privilege_profile = 0U;
    process->endpoint_lifecycle_consumed = false;
    process->exited_thread_cpu_ticks = 0U;
    process->default_cpu_affinity = 0U;
    ++objects->live_process_count;
    state->last_transaction = plan->transaction;
    state->active_transaction = plan->transaction;
    state->reserved_process = plan->process;
    state->reservation_origin = (plan->process.slot + 1U) % MICROS_PROCESS_CAPACITY;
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
        transaction == 0U
        || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_abort_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        state->active_transaction != transaction
        || state->prepared.token != 0U
        || state->exit.phase != MICROS_PM_CONTROL_EXIT_NONE
        || state->exec.phase != MICROS_PM_CONTROL_EXEC_NONE
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        objects->live_thread_count
        > (objects->live_process_count - 1U) * objects->max_threads_per_process
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    generation_error = micros_process_next_generation(
        state->reserved_process.slot,
        state->reserved_process.generation,
        &unused_generation
    );
    if (
        generation_error != MICROS_KERNEL_OBJECT_OK
        && generation_error != MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    candidate.process = state->reserved_process;
    candidate.transaction = transaction;
    candidate.quarantine = generation_error == MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_abort_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_abort_plan *plan
)
{
    struct micros_process *process = &objects->processes[plan->process.slot];

    process->slot_state = plan->quarantine
        ? MICROS_KERNEL_OBJECT_SLOT_QUARANTINED
        : MICROS_KERNEL_OBJECT_SLOT_FREE;
    process->live_thread_count = 0U;
    process->sole_thread = (struct micros_thread_handle){0U, 0U};
    process->address_space_root = 0U;
    process->primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    process->privilege_profile = 0U;
    process->endpoint_lifecycle_consumed = false;
    process->exited_thread_cpu_ticks = 0U;
    process->default_cpu_affinity = 0U;
    --objects->live_process_count;
    state->active_transaction = 0U;
    state->reserved_process = (struct micros_process_handle){0U, 0U};
}

/* ---- Prepared process activation ---- */

enum micros_pm_control_error micros_pm_control_activate_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint64_t reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t prepared_token,
    struct micros_pm_control_activate_plan *plan
)
{
    struct micros_pm_control_activate_plan candidate;
    enum micros_pm_control_error shape_error;

    if (
        plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_activate_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    shape_error = micros_pm_control_validate_prepared_shape(
        state,
        objects,
        registry,
        vm,
        reservation_token,
        load_token,
        mapping_generation,
        prepared_token
    );
    if (shape_error != MICROS_PM_CONTROL_OK) {
        return shape_error;
    }
    if (
        scheduler_core_preflight_queue_endpoints(
            objects, &objects->harts[state->prepared.hart.slot],
            MICROS_APPLICATION_SCHEDULER_PRIORITY
        ) != MICROS_KERNEL_OBJECT_OK
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    candidate.process = state->prepared.process;
    candidate.thread = state->prepared.thread;
    candidate.hart = state->prepared.hart;
    candidate.endpoint = state->prepared.endpoint;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_activate_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_activate_plan *plan
)
{
    struct micros_thread *thread = &objects->threads[plan->thread.slot];
    struct micros_hart *hart = &objects->harts[plan->hart.slot];
    struct micros_thread_handle *head =
        &hart->ready_head[MICROS_APPLICATION_SCHEDULER_PRIORITY];
    struct micros_thread_handle *tail =
        &hart->ready_tail[MICROS_APPLICATION_SCHEDULER_PRIORITY];

    registry->endpoints[plan->process.slot].state = MICROS_ENDPOINT_STATE_ACTIVE;
    __atomic_store_n(
        &vm->mappings[plan->process.slot].phase,
        MICROS_VM_KERNEL_MAPPING_ACTIVATED_PENDING_COMMIT,
        __ATOMIC_RELEASE
    );
    thread->runtime_flags = 0U;
    thread->ready_linked = true;
    ++hart->ready_count;
    if (micros_pm_control_thread_handle_is_zero(*head)) {
        *head = plan->thread;
    } else {
        objects->threads[tail->slot].ready_next = plan->thread;
    }
    *tail = plan->thread;
    state->active_transaction = 0U;
    state->reserved_process = (struct micros_process_handle){0U, 0U};
    micros_pm_control_clear_bytes(&state->prepared, sizeof(state->prepared));
}
