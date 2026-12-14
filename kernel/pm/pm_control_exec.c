#include "kernel/pm/pm_control_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/objects/kernel_object_private.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/vm/vm_handoff_core.h"
#include "kernel/vm/vm_handoff_internal.h"
#include "micros/endpoint.h"
#include "micros/scheduler_core.h"
#include "micros/spawn.h"

static bool exec_caller_thread_is_valid(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_thread *thread
)
{
    uint32_t flags;

    if (
        thread == NULL
        || !thread->context_attached
        || !thread->scheduler_assigned
        || !thread->scheduler_preemptible
        || thread->scheduler_priority >= MICROS_SCHEDULER_PRIORITY_COUNT
        || thread->scheduler_hart.slot >= MICROS_HART_CAPACITY
        || objects->harts[thread->scheduler_hart.slot].slot_state
            != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->scheduler_hart.generation
            != objects->harts[thread->scheduler_hart.slot].generation
        || thread->quantum_counter_ticks == 0
        || thread->ready_linked
        || !micros_pm_control_thread_handle_is_zero(thread->ready_next)
        || thread->ipc_queue_kind != MICROS_IPC_QUEUE_NONE
        || !micros_pm_control_thread_handle_is_zero(thread->ipc_next)
        || !micros_pm_control_bytes_are_zero(
            &thread->ipc_outbound_message, sizeof(thread->ipc_outbound_message)
        )
        || thread->ipc_send_destination != 0
        || thread->ipc_receive_source != 0
        || thread->ipc_delivery_pending
        || !micros_pm_control_bytes_are_zero(
            &thread->ipc_inbound_message, sizeof(thread->ipc_inbound_message)
        )
        || thread->ipc_staged_result != MICROS_IPC_OK
    ) {
        return false;
    }
    flags = thread->runtime_flags
        & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP);
    return flags == MICROS_THREAD_RTS_IPC_REPLY
        && thread->ipc_receive_buffer != 0
        && thread->ipc_receive_buffer % 8 == 0
        && thread->ipc_reply_token != 0
        && thread->ipc_reply_phase == MICROS_IPC_REPLY_PHASE_RETURNED
        && micros_pm_control_thread_handle_is_zero(thread->ipc_request_receiver)
        && thread->ipc_reply_callee == state->endpoint
        && micros_pm_control_sstatus_is_canonical(
            micros_pm_control_derive_user_sstatus(thread->user_context.sstatus)
        );
}

enum micros_pm_control_error micros_pm_control_exec_begin_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t caller_endpoint,
    uint64_t reservation_token,
    uint64_t staging_load_token,
    uint64_t staging_mapping_generation,
    struct micros_pm_control_exec_begin_plan *plan
)
{
    struct micros_pm_control_exec_begin_plan candidate;
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *staging;
    const struct micros_process *caller;
    const struct micros_thread *thread;
    const struct micros_hart *hart;
    const struct micros_vm_kernel_mapping_record *staging_record;
    const struct micros_vm_kernel_mapping_record *caller_record;
    enum micros_endpoint_error endpoint_error;

    if (
        state == NULL
        || objects == NULL
        || registry == NULL
        || vm == NULL
        || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan,
            _Alignof(struct micros_pm_control_exec_begin_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_state_validate(state) != MICROS_PM_CONTROL_OK
        || scheduler_core_preflight_registry(objects) != MICROS_KERNEL_OBJECT_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        state->active_transaction == 0
        || state->active_transaction != reservation_token
        || state->prepared.token != 0
        || state->exit.phase != MICROS_PM_CONTROL_EXIT_NONE
        || state->exec.phase != MICROS_PM_CONTROL_EXEC_NONE
        || caller_endpoint == MICROS_ENDPOINT_NONE
        || caller_endpoint == MICROS_ENDPOINT_ANY
        || reservation_token == 0
        || staging_load_token == 0
        || staging_mapping_generation == 0
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || vm->load.phase != MICROS_VM_LOAD_PHASE_FROZEN
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        vm->load.process_reservation_token != state->active_transaction
        || !micros_pm_control_process_handles_equal(vm->load.process, state->reserved_process)
        || micros_process_resolve(objects, state->reserved_process, &staging)
            != MICROS_KERNEL_OBJECT_OK
        || !micros_vm_handoff_selected_record_is_valid(vm, state->reserved_process.slot)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    staging_record = &vm->mappings[state->reserved_process.slot];
    if (
        vm->load.load_token != staging_load_token
        || staging_record->mapping_generation != staging_mapping_generation
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        staging_record->phase != MICROS_VM_KERNEL_MAPPING_FROZEN
        || staging_record->load_token != vm->load.load_token
        || !micros_pm_control_process_handles_equal(
            staging_record->process,
            state->reserved_process
        )
        || staging_record->root_physical_address == 0
        || staging_record->file_page != 0
        || staging_record->dynamic_page_count != 0
        || staging_record->dynamic_table_count != 0
        || staging_record->hidden_page_count != 0
        || staging_record->shared_mapped_count != 0
        || staging_record->shared_hidden_count != 0
        || staging_record->exit_token != 0
        || staging->live_thread_count != 0
        || !micros_pm_control_thread_handle_is_zero(staging->sole_thread)
        || staging->address_space_root != staging_record->root_physical_address
        || staging->primary_endpoint != MICROS_PROCESS_ENDPOINT_NONE
        || staging->privilege_profile != 0
        || staging->endpoint_lifecycle_consumed
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    endpoint_error = micros_endpoint_resolve_active(
        registry, objects, caller_endpoint, &endpoint
    );
    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return endpoint_error == MICROS_ENDPOINT_ERROR_INVARIANT
            ? MICROS_PM_CONTROL_ERROR_INVARIANT : MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        micros_pm_control_process_handles_equal(endpoint->owner, state->process)
        || micros_pm_control_process_handles_equal(endpoint->owner, state->reserved_process)
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (micros_process_resolve(objects, endpoint->owner, &caller) != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (caller->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        caller->live_thread_count != 1
        || caller->address_space_root == 0
        || caller->primary_endpoint != caller_endpoint
        || !caller->endpoint_lifecycle_consumed
        || !micros_vm_handoff_selected_record_is_valid(vm, endpoint->owner.slot)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    caller_record = &vm->mappings[endpoint->owner.slot];
    if (
        caller_record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_pm_control_process_handles_equal(caller_record->process, endpoint->owner)
        || caller_record->root_physical_address != caller->address_space_root
        || caller_record->load_token == 0
        || caller_record->mapping_generation == 0
        || caller_record->exit_token != 0
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (vm->faults[endpoint->owner.slot].state != MICROS_VM_FAULT_STATE_NONE) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        scheduler_core_preflight_thread(objects, caller->sole_thread, &thread)
            != MICROS_KERNEL_OBJECT_OK
        || !micros_pm_control_process_handles_equal(thread->owner, endpoint->owner)
        || !micros_endpoint_thread_ipc_state_is_valid(registry, objects, caller->sole_thread)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (!exec_caller_thread_is_valid(state, objects, thread)) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        scheduler_core_preflight_hart(objects, thread->scheduler_hart, &hart)
            != MICROS_KERNEL_OBJECT_OK
        || objects->registered_hart_count == 0
        || (hart->current_thread.slot == caller->sole_thread.slot
            && hart->current_thread.generation == caller->sole_thread.generation)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }

    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    candidate.caller = endpoint->owner;
    candidate.caller_thread = caller->sole_thread;
    candidate.staging = state->reserved_process;
    candidate.caller_endpoint = caller_endpoint;
    candidate.reservation_token = reservation_token;
    candidate.old_load_token = caller_record->load_token;
    candidate.old_mapping_generation = caller_record->mapping_generation;
    candidate.staging_load_token = staging_load_token;
    candidate.staging_mapping_generation = staging_mapping_generation;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_exec_begin_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_exec_begin_plan *plan
)
{
    struct micros_thread *thread = &objects->threads[plan->caller_thread.slot];

    kernel_object_clear_thread_ipc_state(thread);
    thread->signal_frame_pending = false;
    thread->syscall_trace_flags = 0;
    micros_pm_control_clear_bytes(&thread->signal_delivery, sizeof(thread->signal_delivery));
    thread->runtime_flags = MICROS_THREAD_RTS_INACTIVE;
    thread->sched_event_queued = false;
    micros_pm_control_clear_bytes(&state->exec, sizeof(state->exec));
    state->exec.phase = MICROS_PM_CONTROL_EXEC_ACTIVE;
    state->exec.caller_endpoint = plan->caller_endpoint;
    state->exec.caller = plan->caller;
    state->exec.caller_thread = plan->caller_thread;
    state->exec.old_load_token = plan->old_load_token;
    state->exec.old_mapping_generation = plan->old_mapping_generation;
    state->exec.staging_load_token = plan->staging_load_token;
    state->exec.staging_mapping_generation = plan->staging_mapping_generation;
    state->exec.final_load_token = 0;
}

void micros_pm_control_exec_mark_swapped_prevalidated(
    struct micros_pm_control_state *state,
    uint64_t final_load_token
)
{
    state->exec.phase = MICROS_PM_CONTROL_EXEC_SWAPPED;
    state->exec.final_load_token = final_load_token;
}

enum micros_pm_control_error micros_pm_control_exec_finish_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t caller_endpoint,
    uint64_t reservation_token,
    uint64_t final_load_token,
    uint64_t staging_mapping_generation,
    bool stop_on_entry,
    struct micros_pm_control_exec_finish_plan *plan
)
{
    struct micros_pm_control_exec_finish_plan candidate;
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *caller;
    const struct micros_process *staging;
    const struct micros_thread *thread;
    const struct micros_vm_kernel_mapping_record *caller_record;
    enum micros_kernel_object_error generation_error;
    uint32_t unused_generation;
    uint64_t new_sstatus;

    if (
        state == NULL
        || objects == NULL
        || registry == NULL
        || vm == NULL
        || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan,
            _Alignof(struct micros_pm_control_exec_finish_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects)
            != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        state->exec.phase != MICROS_PM_CONTROL_EXEC_SWAPPED
        || state->active_transaction == 0
        || state->active_transaction != reservation_token
        || state->exec.caller_endpoint != caller_endpoint
        || state->exec.final_load_token != final_load_token
        || state->exec.staging_mapping_generation != staging_mapping_generation
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        micros_endpoint_resolve_active(registry, objects, caller_endpoint, &endpoint)
            != MICROS_ENDPOINT_OK
        || !micros_pm_control_process_handles_equal(endpoint->owner, state->exec.caller)
        || micros_process_resolve(objects, state->exec.caller, &caller)
            != MICROS_KERNEL_OBJECT_OK
        || micros_process_resolve(objects, state->reserved_process, &staging)
            != MICROS_KERNEL_OBJECT_OK
        || !micros_pm_control_process_is_empty(staging)
        || micros_thread_resolve(objects, state->exec.caller_thread, &thread)
            != MICROS_KERNEL_OBJECT_OK
        || !micros_endpoint_thread_ipc_state_is_valid(
            registry, objects, state->exec.caller_thread
        )
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || vm->load.phase != MICROS_VM_LOAD_PHASE_IDLE
        || !micros_vm_handoff_mapping_record_is_zero(
            &vm->mappings[state->reserved_process.slot]
        )
        || !micros_vm_handoff_selected_record_is_valid(vm, state->exec.caller.slot)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    caller_record = &vm->mappings[state->exec.caller.slot];
    if (
        caller_record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_pm_control_process_handles_equal(
            caller_record->process,
            state->exec.caller
        )
        || caller_record->load_token != final_load_token
        || caller_record->mapping_generation != staging_mapping_generation
        || caller_record->root_physical_address != caller->address_space_root
        || caller_record->exit_token != 0
        || caller_record->file_page != 0
        || caller_record->dynamic_page_count != 0
        || caller_record->dynamic_table_count != 0
        || caller_record->hidden_page_count != 0
        || caller_record->shared_mapped_count != 0
        || caller_record->shared_hidden_count != 0
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        objects->live_thread_count
            > (objects->live_process_count - 1) * objects->max_threads_per_process
        || scheduler_core_preflight_queue_endpoints(
            objects,
            &objects->harts[thread->scheduler_hart.slot],
            thread->scheduler_priority
        ) != MICROS_KERNEL_OBJECT_OK
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    new_sstatus = micros_pm_control_derive_user_sstatus(thread->user_context.sstatus);
    if (!micros_pm_control_sstatus_is_canonical(new_sstatus)) {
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
    candidate.caller = state->exec.caller;
    candidate.caller_thread = state->exec.caller_thread;
    candidate.caller_hart = thread->scheduler_hart;
    candidate.staging = state->reserved_process;
    candidate.caller_endpoint = caller_endpoint;
    candidate.priority = thread->scheduler_priority;
    candidate.quarantine_staging =
        generation_error == MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    candidate.stop_on_entry = stop_on_entry;
    candidate.new_context.sp = caller_record->stack_pointer;
    candidate.new_context.sepc = caller_record->entry;
    candidate.new_context.sstatus = new_sstatus;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_exec_finish_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_exec_finish_plan *plan
)
{
    struct micros_process *staging = &objects->processes[plan->staging.slot];
    struct micros_thread *thread = &objects->threads[plan->caller_thread.slot];
    struct micros_hart *hart = &objects->harts[plan->caller_hart.slot];
    struct micros_thread_handle *head = &hart->ready_head[plan->priority];
    struct micros_thread_handle *tail = &hart->ready_tail[plan->priority];

    staging->slot_state = plan->quarantine_staging
        ? MICROS_KERNEL_OBJECT_SLOT_QUARANTINED
        : MICROS_KERNEL_OBJECT_SLOT_FREE;
    staging->live_thread_count = 0;
    staging->sole_thread = (struct micros_thread_handle){0, 0};
    staging->address_space_root = 0;
    staging->primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    staging->privilege_profile = 0;
    staging->endpoint_lifecycle_consumed = false;
    staging->exited_thread_cpu_ticks = 0;
    staging->default_cpu_affinity = 0;
    --objects->live_process_count;

    kernel_object_clear_thread_ipc_state(thread);
    micros_pm_control_copy_bytes(
        &thread->user_context,
        &plan->new_context,
        sizeof(thread->user_context)
    );
    thread->remaining_counter_ticks = thread->quantum_counter_ticks;
    if (plan->stop_on_entry) {
        thread->runtime_flags = MICROS_THREAD_RTS_SIGNAL_STOP;
        thread->ready_linked = false;
        thread->ready_next = (struct micros_thread_handle){0, 0};
    } else {
        thread->runtime_flags = 0;
        thread->ready_linked = true;
        ++hart->ready_count;
        thread->ready_next = (struct micros_thread_handle){0, 0};
        if (micros_pm_control_thread_handle_is_zero(*head)) {
            *head = plan->caller_thread;
        } else {
            objects->threads[tail->slot].ready_next = plan->caller_thread;
        }
        *tail = plan->caller_thread;
    }

    state->active_transaction = 0;
    state->reserved_process = (struct micros_process_handle){0, 0};
    micros_pm_control_clear_bytes(&state->exec, sizeof(state->exec));
}
