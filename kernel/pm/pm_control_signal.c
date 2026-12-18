#include "kernel/pm/pm_control_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/vm/vm_handoff_core.h"
#include "kernel/vm/vm_handoff_internal.h"
#include "micros/endpoint.h"
#include "micros/pm.h"
#include "micros/scheduler_core.h"
#include "micros/user_address_space.h"

static bool user_pc_is_canonical(uint64_t pc)
{
    return pc >= MICROS_USER_VIRTUAL_BASE
        && pc < MICROS_USER_VIRTUAL_END
        && (pc % 2U) == 0;
}

static enum micros_pm_control_error resolve_active_application_mode(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint_value,
    bool require_sole_thread,
    bool prefer_pm_reply,
    struct micros_process_handle *process_handle,
    struct micros_thread_handle *thread_handle,
    const struct micros_thread **thread_out,
    const struct micros_vm_kernel_mapping_record **record_out
)
{
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *process;
    const struct micros_vm_kernel_mapping_record *record;
    const struct micros_thread *thread = NULL;
    const struct micros_hart *hart;
    struct micros_thread_handle selected = {0, 0};
    enum micros_endpoint_error endpoint_error;

    if (
        endpoint_value == MICROS_ENDPOINT_NONE
        || endpoint_value == MICROS_ENDPOINT_ANY
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    endpoint_error = micros_endpoint_resolve_active(registry, objects, endpoint_value, &endpoint);
    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return endpoint_error == MICROS_ENDPOINT_ERROR_INVARIANT
            ? MICROS_PM_CONTROL_ERROR_INVARIANT : MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (micros_pm_control_process_handles_equal(endpoint->owner, state->process)) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (micros_process_resolve(objects, endpoint->owner, &process) != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        process->live_thread_count == 0
        || (require_sole_thread && process->live_thread_count != 1)
        || process->address_space_root == 0
        || process->primary_endpoint != endpoint_value
        || !process->endpoint_lifecycle_consumed
        || !micros_vm_handoff_selected_record_is_valid(vm, endpoint->owner.slot)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    record = &vm->mappings[endpoint->owner.slot];
    if (
        record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_pm_control_process_handles_equal(record->process, endpoint->owner)
        || record->root_physical_address != process->address_space_root
        || record->load_token == 0
        || record->mapping_generation == 0
        || record->exit_token != 0
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (process->live_thread_count == 1) {
        selected = process->sole_thread;
    } else if (prefer_pm_reply) {
        if (!micros_process_find_ipc_reply_thread_by_type(
                objects, endpoint->owner, state->endpoint, MICROS_PM_MESSAGE_SIGRETURN, &selected
            )) {
            return MICROS_PM_CONTROL_ERROR_STATE;
        }
    } else if (
        vm->faults[endpoint->owner.slot].state == MICROS_VM_FAULT_STATE_PM_CLAIMED
        && vm->faults[endpoint->owner.slot].endpoint == endpoint_value
        && vm->faults[endpoint->owner.slot].fault_thread.generation != 0U
    ) {
        selected = vm->faults[endpoint->owner.slot].fault_thread;
    } else {
        struct micros_thread_handle candidates[MICROS_PROCESS_MAX_THREADS];
        size_t count = 0U;

        if (!micros_process_collect_live_threads(
                objects, endpoint->owner, candidates, MICROS_PROCESS_MAX_THREADS, &count
            ) || count == 0U) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        selected = candidates[0];
        for (size_t i = 0; i < count; ++i) {
            const struct micros_thread *cand;

            if (
                micros_thread_resolve(objects, candidates[i], &cand) == MICROS_KERNEL_OBJECT_OK
                && !cand->signal_frame_pending
                && (cand->runtime_flags & (MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE)) == 0
                && !(cand->ipc_queue_kind == MICROS_IPC_QUEUE_SENDER
                     && cand->ipc_send_destination == state->endpoint)
            ) {
                selected = candidates[i];
                break;
            }
        }
    }
    if (
        scheduler_core_preflight_thread(objects, selected, &thread)
            != MICROS_KERNEL_OBJECT_OK
        || !micros_pm_control_process_handles_equal(thread->owner, endpoint->owner)
        || !micros_endpoint_thread_ipc_state_is_valid(registry, objects, selected)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        !thread->context_attached
        || !thread->scheduler_assigned
        || !thread->scheduler_preemptible
        || thread->scheduler_priority >= MICROS_SCHEDULER_PRIORITY_COUNT
        || thread->scheduler_hart.slot >= MICROS_HART_CAPACITY
        || objects->harts[thread->scheduler_hart.slot].slot_state
            != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->scheduler_hart.generation
            != objects->harts[thread->scheduler_hart.slot].generation
        || thread->quantum_counter_ticks == 0
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        scheduler_core_preflight_hart(objects, thread->scheduler_hart, &hart)
            != MICROS_KERNEL_OBJECT_OK
        || objects->registered_hart_count == 0
        || (hart->current_thread.slot == selected.slot
            && hart->current_thread.generation == selected.generation)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    *process_handle = endpoint->owner;
    *thread_handle = selected;
    *thread_out = thread;
    if (record_out != NULL) {
        *record_out = record;
    }
    return MICROS_PM_CONTROL_OK;
}

static enum micros_pm_control_error resolve_active_application(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint_value,
    struct micros_process_handle *process_handle,
    struct micros_thread_handle *thread_handle,
    const struct micros_thread **thread_out,
    const struct micros_vm_kernel_mapping_record **record_out
)
{
    return resolve_active_application_mode(
        state, objects, registry, vm, endpoint_value,
        false, false, process_handle, thread_handle, thread_out, record_out
    );
}

static bool pm_claimed_fault_matches(
    const struct micros_vm_handoff_state *vm,
    uint16_t process_slot,
    uint32_t endpoint,
    const struct micros_thread *thread
)
{
    uint32_t flags = thread->runtime_flags
        & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP);

    return flags == (MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE)
        && thread->ipc_queue_kind == MICROS_IPC_QUEUE_NONE
        && !thread->ipc_delivery_pending
        && thread->ipc_receive_buffer == 0
        && thread->ipc_reply_token == 0
        && thread->ipc_reply_callee == 0
        && vm->faults[process_slot].state == MICROS_VM_FAULT_STATE_PM_CLAIMED
        && vm->faults[process_slot].endpoint == endpoint;
}

enum micros_pm_control_error micros_pm_control_signal_stage_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    const struct micros_pm_signal_delivery *delivery,
    struct micros_pm_control_signal_stage_plan *plan
)
{
    struct micros_pm_control_signal_stage_plan candidate;
    const struct micros_thread *thread;
    enum micros_pm_control_error error;

    if (
        state == NULL || objects == NULL || registry == NULL || vm == NULL
        || delivery == NULL || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_signal_stage_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        !micros_signal_is_valid(delivery->signo)
        || !micros_si_code_is_valid(delivery->si_code)
        || delivery->reserved != 0
        || (delivery->flags & ~MICROS_SA_DEFINED_MASK) != 0
        || (delivery->saved_mask & ~MICROS_SIGNAL_ALL_MASK) != 0
        || !user_pc_is_canonical(delivery->handler_pc)
        || !user_pc_is_canonical(delivery->restorer_pc)
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    error = resolve_active_application(
        state, objects, registry, vm, endpoint,
        &candidate.process, &candidate.thread, &thread, NULL
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    if (thread->signal_frame_pending) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        thread->ipc_queue_kind == MICROS_IPC_QUEUE_SENDER
        && thread->ipc_send_destination == state->endpoint
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if ((thread->runtime_flags & (MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE)) != 0) {
        if (!pm_claimed_fault_matches(vm, candidate.process.slot, endpoint, thread)) {
            return MICROS_PM_CONTROL_ERROR_STATE;
        }
        candidate.clear_fault = true;
    }
    micros_pm_control_copy_bytes(
        &candidate.delivery, delivery, sizeof(candidate.delivery)
    );
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_signal_stage_commit_prevalidated(
    struct micros_kernel_objects *objects,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_signal_stage_plan *plan
)
{
    struct micros_thread *thread = &objects->threads[plan->thread.slot];

    thread->signal_frame_pending = true;
    micros_pm_control_copy_bytes(
        &thread->signal_delivery, &plan->delivery, sizeof(thread->signal_delivery)
    );
    thread->syscall_trace_flags &= (uint8_t)~(
        MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP
        | MICROS_THREAD_TRACE_SYSCALL_IN_CALL
    );
    if (plan->clear_fault) {
        struct micros_thread_handle siblings[MICROS_PROCESS_MAX_THREADS];
        size_t sibling_count = 0U;

        thread->syscall_trace_flags &= (uint8_t)~MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING;
        micros_pm_control_clear_bytes(
            &vm->faults[plan->process.slot], sizeof(vm->faults[plan->process.slot])
        );
        (void)micros_thread_runtime_flags_unset(
            objects, plan->thread, MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
        );
        if (micros_process_collect_live_threads(
                objects, plan->process, siblings, MICROS_PROCESS_MAX_THREADS, &sibling_count
            )) {
            for (size_t i = 0; i < sibling_count; ++i) {
                const struct micros_thread *sib = &objects->threads[siblings[i].slot];

                if (
                    (siblings[i].slot != plan->thread.slot
                        || siblings[i].generation != plan->thread.generation)
                    && (sib->runtime_flags & MICROS_THREAD_RTS_PAGEFAULT) != 0U
                ) {
                    uint32_t clear = MICROS_THREAD_RTS_PAGEFAULT
                        | (sib->runtime_flags & MICROS_THREAD_RTS_INACTIVE);

                    (void)micros_thread_runtime_flags_unset(objects, siblings[i], clear);
                }
            }
        }
    }
}

enum micros_pm_control_error micros_pm_control_signal_stop_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    bool stop,
    struct micros_pm_control_signal_stop_plan *plan
)
{
    struct micros_pm_control_signal_stop_plan candidate;
    const struct micros_thread *thread;
    enum micros_pm_control_error error;

    if (
        state == NULL || objects == NULL || registry == NULL || vm == NULL || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_signal_stop_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    error = resolve_active_application(
        state, objects, registry, vm, endpoint,
        &candidate.process, &candidate.thread, &thread, NULL
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    if ((thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) != 0) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    candidate.stop = stop;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_signal_stop_commit_prevalidated(
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_signal_stop_plan *plan
)
{
    struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
    size_t count = 0U;

    if (
        !micros_process_collect_live_threads(
            objects, plan->process, threads, MICROS_PROCESS_MAX_THREADS, &count
        )
    ) {
        threads[0] = plan->thread;
        count = 1U;
    }
    for (size_t i = 0; i < count; ++i) {
        const struct micros_thread *thread = &objects->threads[threads[i].slot];

        if (plan->stop) {
            if ((thread->runtime_flags & MICROS_THREAD_RTS_SIGNAL_STOP) == 0) {
                (void)micros_thread_runtime_flags_set(
                    objects, threads[i], MICROS_THREAD_RTS_SIGNAL_STOP
                );
            }
        } else if ((thread->runtime_flags & MICROS_THREAD_RTS_SIGNAL_STOP) != 0) {
            (void)micros_thread_runtime_flags_unset(
                objects, threads[i], MICROS_THREAD_RTS_SIGNAL_STOP
            );
        }
    }
}

enum micros_pm_control_error micros_pm_control_signal_return_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    const struct micros_signal_frame *frame,
    struct micros_pm_control_signal_return_plan *plan
)
{
    struct micros_pm_control_signal_return_plan candidate;
    const struct micros_thread *thread;
    uint32_t flags;
    uint64_t canonical_sstatus;
    enum micros_pm_control_error error;

    if (
        state == NULL || objects == NULL || registry == NULL || vm == NULL
        || frame == NULL || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_signal_return_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    error = resolve_active_application_mode(
        state, objects, registry, vm, endpoint,
        false, true, &candidate.process, &candidate.thread, &thread, NULL
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    flags = thread->runtime_flags
        & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP);
    if (
        flags != MICROS_THREAD_RTS_IPC_REPLY
        || thread->ready_linked
        || thread->ipc_queue_kind != MICROS_IPC_QUEUE_NONE
        || thread->ipc_delivery_pending
        || thread->ipc_reply_token == 0
        || thread->ipc_reply_phase != MICROS_IPC_REPLY_PHASE_RETURNED
        || !micros_pm_control_thread_handle_is_zero(thread->ipc_request_receiver)
        || thread->ipc_reply_callee != state->endpoint
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        frame->magic != MICROS_SIGNAL_FRAME_MAGIC
        || frame->version != MICROS_SIGNAL_FRAME_VERSION
        || !micros_signal_is_valid(frame->signo)
        || (frame->saved_mask & ~MICROS_SIGNAL_ALL_MASK) != 0
        || (frame->flags & ~MICROS_SA_DEFINED_MASK) != 0
        || !micros_si_code_is_valid(frame->si_code)
        || frame->reserved != 0
        || !user_pc_is_canonical(frame->saved_context.sepc)
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    canonical_sstatus = micros_pm_control_derive_user_sstatus(thread->user_context.sstatus);
    if (!micros_pm_control_sstatus_is_canonical(canonical_sstatus)) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_copy_bytes(
        &candidate.restored_context, &frame->saved_context, sizeof(candidate.restored_context)
    );
    candidate.restored_context.sstatus = canonical_sstatus;
    candidate.result.version = MICROS_PM_SIGNAL_RETURN_VERSION;
    candidate.result.size = MICROS_PM_SIGNAL_RETURN_SIZE;
    candidate.result.saved_mask = frame->saved_mask;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_signal_return_commit_prevalidated(
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_signal_return_plan *plan
)
{
    struct micros_thread *thread = &objects->threads[plan->thread.slot];

    thread->ipc_receive_buffer = 0;
    thread->ipc_reply_token = 0;
    thread->ipc_reply_callee = 0;
    thread->ipc_reply_phase = MICROS_IPC_REPLY_PHASE_NONE;
    thread->ipc_call_type = 0;
    thread->ipc_request_receiver = (struct micros_thread_handle){0, 0};
    micros_pm_control_copy_bytes(
        &thread->user_context, &plan->restored_context, sizeof(thread->user_context)
    );
    (void)micros_scheduler_commit_ipc_wake(
        objects, plan->thread, MICROS_THREAD_RTS_IPC_REPLY
    );
}

enum micros_pm_control_error micros_pm_control_kill_begin_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    struct micros_pm_control_exit_begin_plan *plan
)
{
    struct micros_pm_control_exit_begin_plan candidate;
    const struct micros_thread *thread;
    const struct micros_vm_kernel_mapping_record *record;
    enum micros_pm_control_error error;
    enum micros_endpoint_error endpoint_error;

    if (
        state == NULL || objects == NULL || registry == NULL || vm == NULL || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_exit_begin_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
        || state->last_exit_token == UINT64_MAX
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (
        state->active_transaction != 0
        || state->prepared.token != 0
        || state->exit.phase != MICROS_PM_CONTROL_EXIT_NONE
        || state->exec.phase != MICROS_PM_CONTROL_EXEC_NONE
        || vm->load.phase != MICROS_VM_LOAD_PHASE_IDLE
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    error = resolve_active_application_mode(
        state, objects, registry, vm, endpoint,
        true, false, &candidate.process, &candidate.thread, &thread, &record
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    if (
        thread->ipc_queue_kind != MICROS_IPC_QUEUE_NONE
        || thread->ipc_reply_phase == MICROS_IPC_REPLY_PHASE_STAGED
        || !micros_pm_control_thread_handle_is_zero(thread->ipc_request_receiver)
        || (thread->ipc_delivery_pending && thread->ipc_inbound_message.reply_token != 0)
        || (thread->ipc_reply_token != 0 && thread->ipc_reply_callee == vm->endpoint)
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if ((thread->runtime_flags & (MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE)) != 0) {
        if (!pm_claimed_fault_matches(vm, candidate.process.slot, endpoint, thread)) {
            return MICROS_PM_CONTROL_ERROR_STATE;
        }
    }
    endpoint_error = micros_endpoint_preflight_source_only_for_teardown(registry, objects, endpoint);
    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return endpoint_error == MICROS_ENDPOINT_ERROR_INVARIANT
            ? MICROS_PM_CONTROL_ERROR_INVARIANT : MICROS_PM_CONTROL_ERROR_STATE;
    }
    candidate.endpoint = endpoint;
    candidate.load_token = record->load_token;
    candidate.mapping_generation = record->mapping_generation;
    candidate.exit_token = state->last_exit_token + 1;
    candidate.result.version = MICROS_PM_EXIT_BEGIN_VERSION;
    candidate.result.size = MICROS_PM_EXIT_BEGIN_SIZE;
    candidate.result.exit_token = candidate.exit_token;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_kill_begin_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_exit_begin_plan *plan
)
{
    struct micros_thread *thread = &objects->threads[plan->thread.slot];

    micros_endpoint_commit_source_only_prevalidated(registry, plan->endpoint);
    if ((thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) == 0) {
        (void)micros_thread_runtime_flags_set(objects, plan->thread, MICROS_THREAD_RTS_INACTIVE);
    }
    thread->runtime_flags =
        (thread->runtime_flags
         & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_PREEMPTED
             | MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_SIGNAL_STOP
             | MICROS_THREAD_RTS_FUTEX))
        | MICROS_THREAD_RTS_INACTIVE;
    thread->signal_frame_pending = false;
    thread->syscall_trace_flags = 0U;
    micros_pm_control_clear_bytes(&thread->signal_delivery, sizeof(thread->signal_delivery));
    if (thread->ipc_delivery_pending) {
        thread->ipc_delivery_pending = false;
        thread->ipc_receive_buffer = 0;
        micros_pm_control_clear_bytes(
            &thread->ipc_inbound_message, sizeof(thread->ipc_inbound_message)
        );
        thread->ipc_staged_result = MICROS_IPC_OK;
    }
    if (vm->faults[plan->process.slot].state == MICROS_VM_FAULT_STATE_PM_CLAIMED) {
        micros_pm_control_clear_bytes(
            &vm->faults[plan->process.slot], sizeof(vm->faults[plan->process.slot])
        );
    }
    thread->sched_managed = false;
    thread->sched_event_queued = false;
    state->last_exit_token = plan->exit_token;
    state->exit.phase = MICROS_PM_CONTROL_EXIT_STOPPED;
    state->exit.token = plan->exit_token;
    state->exit.load_token = plan->load_token;
    state->exit.mapping_generation = plan->mapping_generation;
    state->exit.process = plan->process;
    state->exit.thread = plan->thread;
    state->exit.endpoint = plan->endpoint;
}
