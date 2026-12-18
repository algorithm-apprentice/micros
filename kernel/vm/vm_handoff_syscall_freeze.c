#include "kernel/vm/vm_handoff_syscall_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/kernel_memory_map.h"
#include "micros/sv39.h"

/* ---- Load freeze syscall adapter ---- */

static enum vm_fixed_object_error prepare_freeze_fixed_objects(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_vm_handoff_state *state,
    const struct micros_vm_load_freeze_request *request,
    struct vm_freeze_command_plans *plans
)
{
    enum vm_fixed_object_error error;

    error = micros_vm_handoff_syscall_prepare_fixed_object(
        context->process,
        request->plan_address,
        sizeof(plans->request),
        MICROS_SV39_PERMISSION_READ,
        &plans->input
    );
    if (error != VM_FIXED_OBJECT_OK) {
        if (error == VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
            return error;
        }
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    micros_vm_handoff_syscall_read_fixed_object_prevalidated(
        &plans->input, &plans->request
    );
    error = micros_vm_handoff_syscall_prepare_fixed_object(
        context->process,
        request->output_address,
        sizeof(struct micros_vm_load_freeze_result),
        MICROS_SV39_PERMISSION_WRITE,
        &plans->output
    );
    if (error != VM_FIXED_OBJECT_OK && error != VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    return error;
}

static enum reservation_check_result prepare_freeze_resources(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_vm_handoff_state *state,
    const struct micros_pm_control_state *pm,
    struct vm_freeze_command_plans *plans
)
{
    struct micros_process_handle reserved_process;
    uint64_t data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    enum reservation_check_result reservation;

    micros_vm_handoff_syscall_clear_bytes(data_frames, sizeof(data_frames));
    reservation = micros_vm_handoff_syscall_check_reservation(
        pm,
        context->objects,
        state->load.process_reservation_token,
        &plans->state.action.process,
        true,
        &reserved_process
    );
    if (reservation != RESERVATION_CHECK_OK) {
        return reservation;
    }
    for (size_t index = 0U; index < plans->state.action.entry_count; ++index) {
        data_frames[index] = plans->state.action.entries[index].physical_address;
    }
    if (micros_frame_ownership_runtime_vm_freeze_preflight(
        reserved_process,
        data_frames,
        plans->state.action.entry_count,
        plans->state.action.table_frames,
        &plans->ownership
    ) != MICROS_FRAME_OWNERSHIP_OK) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    if (micros_user_address_space_prepare_vm_freeze(
        &plans->state.action,
        &plans->address
    ) != MICROS_USER_ADDRESS_SPACE_OK) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    return RESERVATION_CHECK_OK;
}

enum micros_syscall_return micros_vm_handoff_syscall_handle_load_freeze(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct micros_vm_handoff_state *state,
    const struct micros_pm_control_state *pm,
    const struct micros_vm_load_freeze_request *request
)
{
    struct vm_freeze_command_plans *plans = &micros_vm_handoff_syscall_plans()->freeze;
    enum vm_fixed_object_error object_error;
    enum micros_vm_handoff_error vm_error;
    enum reservation_check_result reservation;
    enum micros_syscall_abi_result result;

    micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    object_error = prepare_freeze_fixed_objects(
        hart, frame, context, state, request, plans
    );
    if (object_error == VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        return micros_vm_handoff_syscall_return_result(
            frame, MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    vm_error = micros_vm_load_freeze_preflight(
        state,
        micros_frame_ownership_runtime_ledger(),
        &plans->request,
        &plans->state
    );
    if (vm_error != MICROS_VM_HANDOFF_OK) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        if (micros_vm_handoff_syscall_map_error(vm_error, &result)) {
            return micros_vm_handoff_syscall_return_result(frame, result);
        }
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    reservation = prepare_freeze_resources(
        hart, frame, context, state, pm, plans
    );
    if (reservation == RESERVATION_CHECK_STATE) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        return micros_vm_handoff_syscall_return_result(
            frame, MICROS_SYSCALL_ABI_STATE
        );
    }
    if (reservation != RESERVATION_CHECK_OK) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    micros_user_address_space_construct_vm_freeze_prevalidated(&plans->address);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_frame_ownership_runtime_vm_freeze_commit_prevalidated(&plans->ownership);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    micros_user_address_space_install_vm_freeze_prevalidated(&plans->address);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_vm_load_freeze_commit_prevalidated(state, &plans->state);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    micros_vm_handoff_syscall_write_fixed_object_prevalidated(
        &plans->output, &plans->state.result
    );
    micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_OK);
}

/* ---- Exec swap syscall adapter ---- */

enum micros_syscall_return micros_vm_handoff_syscall_handle_exec_swap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    struct micros_vm_handoff_state *state,
    struct micros_pm_control_state *pm,
    const struct micros_vm_exec_swap_request *request
)
{
    struct vm_exec_swap_command_plans *plans = &micros_vm_handoff_syscall_plans()->exec_swap;
    enum micros_vm_handoff_error vm_error;
    enum vm_fixed_object_error output_error;
    enum micros_syscall_abi_result result;

    if (pm == NULL) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    if (
        pm->exec.phase != MICROS_PM_CONTROL_EXEC_ACTIVE
        || pm->active_transaction == 0U
        || pm->prepared.token != 0U
        || pm->exit.phase != MICROS_PM_CONTROL_EXIT_NONE
        || request->caller_endpoint != pm->exec.caller_endpoint
        || request->staging_load_token != pm->exec.staging_load_token
        || request->staging_mapping_generation != pm->exec.staging_mapping_generation
    ) {
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }

    micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));

    vm_error = micros_vm_exec_swap_preflight(
        state,
        pm->exec.caller,
        pm->exec.old_load_token,
        pm->exec.old_mapping_generation,
        pm->active_transaction,
        pm->reserved_process,
        request->staging_load_token,
        request->staging_mapping_generation,
        &plans->action
    );
    if (vm_error != MICROS_VM_HANDOFF_OK) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        if (micros_vm_handoff_syscall_map_error(vm_error, &result)) {
            return micros_vm_handoff_syscall_return_result(frame, result);
        }
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }

    output_error = micros_vm_handoff_syscall_prepare_fixed_object(
        state->process,
        request->output_address,
        MICROS_VM_EXEC_SWAP_RESULT_SIZE,
        MICROS_SV39_PERMISSION_WRITE,
        &plans->output_plan
    );
    if (output_error == VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        return micros_vm_handoff_syscall_return_result(
            frame, MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != VM_FIXED_OBJECT_OK) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }

    if (
        micros_user_address_space_prepare_vm_exec_swap(
            plans->action.caller,
            plans->action.old_root_physical_address,
            plans->action.old_table_frames,
            plans->action.old_entries,
            plans->action.old_entry_count,
            plans->action.staging,
            plans->action.new_root_physical_address,
            plans->action.new_table_frames,
            plans->action.new_entries,
            plans->action.new_entry_count,
            &plans->address_plan
        ) != MICROS_USER_ADDRESS_SPACE_OK
    ) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }

    for (size_t index = 0U; index < plans->action.old_entry_count; ++index) {
        plans->old_data_frames[index] = plans->action.old_entries[index].physical_address;
    }
    for (size_t index = 0U; index < plans->action.new_entry_count; ++index) {
        plans->new_data_frames[index] = plans->action.new_entries[index].physical_address;
    }

    if (
        micros_frame_ownership_runtime_vm_release_process_preflight(
            plans->action.caller,
            plans->old_data_frames,
            plans->action.old_entry_count,
            plans->action.old_table_frames,
            &plans->release_plan
        ) != MICROS_FRAME_OWNERSHIP_OK
        || micros_frame_ownership_runtime_vm_rebind_process_preflight(
            plans->action.staging,
            plans->action.caller,
            plans->action.old_entry_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT,
            plans->new_data_frames,
            plans->action.new_entry_count,
            plans->action.new_table_frames,
            &plans->rebind_plan
        ) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }

    micros_user_address_space_commit_vm_exec_swap_prevalidated(&plans->address_plan);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_frame_ownership_runtime_vm_release_process_commit_prevalidated(&plans->release_plan);
    micros_frame_ownership_runtime_vm_rebind_process_commit_prevalidated(&plans->rebind_plan);
    micros_vm_exec_swap_commit_prevalidated(state, &plans->action);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    micros_pm_control_exec_mark_swapped_prevalidated(pm, plans->action.final_load_token);
    micros_vm_handoff_syscall_write_fixed_object_prevalidated(
        &plans->output_plan, &plans->action.result
    );

    micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_OK);
}

/* ---- Fork static-image clone syscall adapter ---- */

static enum vm_fixed_object_error prepare_fork_clone_fixed_objects(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_vm_handoff_state *state,
    const struct micros_vm_fork_clone_request *request,
    struct vm_fork_clone_command_plans *plans
)
{
    enum vm_fixed_object_error error;

    error = micros_vm_handoff_syscall_prepare_fixed_object(
        context->process,
        request->plan_address,
        sizeof(plans->request),
        MICROS_SV39_PERMISSION_READ,
        &plans->input
    );
    if (error != VM_FIXED_OBJECT_OK) {
        if (error == VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
            return error;
        }
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    micros_vm_handoff_syscall_read_fixed_object_prevalidated(
        &plans->input, &plans->request
    );
    error = micros_vm_handoff_syscall_prepare_fixed_object(
        context->process,
        request->output_address,
        sizeof(struct micros_vm_load_freeze_result),
        MICROS_SV39_PERMISSION_WRITE,
        &plans->output
    );
    if (error != VM_FIXED_OBJECT_OK && error != VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    return error;
}

static bool resolve_fork_parent(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    const struct micros_pm_control_state *pm,
    micros_endpoint_t parent_endpoint,
    struct micros_process_handle *parent_out
)
{
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *process;
    struct micros_thread_handle parent_thread_handle = {0, 0};
    const struct micros_thread *thread;
    uint32_t flags;

    if (
        registry == NULL
        || objects == NULL
        || pm == NULL
        || micros_endpoint_resolve_active(registry, objects, parent_endpoint, &endpoint)
            != MICROS_ENDPOINT_OK
        || micros_process_resolve(objects, endpoint->owner, &process)
            != MICROS_KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
        || !micros_process_find_ipc_reply_thread(
               objects, endpoint->owner, pm->endpoint, &parent_thread_handle
           )
        || micros_thread_resolve(objects, parent_thread_handle, &thread)
            != MICROS_KERNEL_OBJECT_OK
        || !micros_vm_handoff_syscall_process_handles_equal(thread->owner, endpoint->owner)
    ) {
        return false;
    }
    flags = thread->runtime_flags
        & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP);
    if (
        flags != MICROS_THREAD_RTS_IPC_REPLY
        || thread->ipc_reply_callee != pm->endpoint
        || thread->ipc_reply_token == 0U
        || thread->ipc_reply_phase != MICROS_IPC_REPLY_PHASE_RETURNED
        || thread->ipc_delivery_pending
    ) {
        return false;
    }
    *parent_out = endpoint->owner;
    return true;
}

static enum reservation_check_result prepare_fork_clone_resources(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_vm_handoff_state *state,
    const struct micros_pm_control_state *pm,
    struct vm_fork_clone_command_plans *plans
)
{
    struct micros_process_handle reserved_process;
    enum reservation_check_result reservation;

    reservation = micros_vm_handoff_syscall_check_reservation(
        pm,
        context->objects,
        state->load.process_reservation_token,
        &plans->clone.freeze.action.process,
        true,
        &reserved_process
    );
    if (reservation != RESERVATION_CHECK_OK) {
        return reservation;
    }
    if (
        micros_frame_ownership_runtime_vm_fork_clone_preflight(
            reserved_process,
            plans->request.data_frames,
            plans->clone.freeze.action.entry_count,
            plans->clone.freeze.action.table_frames,
            &plans->ownership
        ) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    if (
        micros_user_address_space_prepare_vm_fork_clone(
            &plans->clone.freeze.action,
            &plans->address
        ) != MICROS_USER_ADDRESS_SPACE_OK
    ) {
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    return RESERVATION_CHECK_OK;
}

enum micros_syscall_return micros_vm_handoff_syscall_handle_fork_clone(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    struct micros_vm_handoff_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_pm_control_state *pm,
    const struct micros_vm_fork_clone_request *request
)
{
    struct vm_fork_clone_command_plans *plans = &micros_vm_handoff_syscall_plans()->fork_clone;
    struct micros_process_handle parent;
    enum vm_fixed_object_error object_error;
    enum micros_vm_handoff_error vm_error;
    enum reservation_check_result reservation;
    enum micros_syscall_abi_result result;

    micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    object_error = prepare_fork_clone_fixed_objects(
        hart, frame, context, state, request, plans
    );
    if (object_error == VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        return micros_vm_handoff_syscall_return_result(
            frame, MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (
        plans->request.version != MICROS_VM_FORK_CLONE_PLAN_VERSION
        || plans->request.size != MICROS_VM_FORK_CLONE_PLAN_SIZE
        || plans->request.parent_endpoint == MICROS_ENDPOINT_NONE
        || plans->request.parent_endpoint == MICROS_ENDPOINT_ANY
    ) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    if (!resolve_fork_parent(registry, context->objects, pm, plans->request.parent_endpoint, &parent)) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    vm_error = micros_vm_fork_clone_preflight(
        state,
        micros_frame_ownership_runtime_ledger(),
        parent,
        &plans->request,
        &plans->clone
    );
    if (vm_error != MICROS_VM_HANDOFF_OK) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        if (micros_vm_handoff_syscall_map_error(vm_error, &result)) {
            return micros_vm_handoff_syscall_return_result(frame, result);
        }
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }
    reservation = prepare_fork_clone_resources(
        hart, frame, context, state, pm, plans
    );
    if (reservation == RESERVATION_CHECK_STATE) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    if (reservation != RESERVATION_CHECK_OK) {
        micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
        micros_vm_handoff_syscall_fail(
            hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state
        );
    }

    for (size_t index = 0U; index < plans->clone.freeze.action.entry_count; ++index) {
        micros_vm_handoff_syscall_copy_bytes(
            micros_phys_to_virt(plans->clone.freeze.action.entries[index].physical_address),
            micros_phys_to_virt_const(plans->clone.parent_source_frames[index]),
            MICROS_SV39_PAGE_SIZE
        );
    }
    micros_user_address_space_construct_vm_freeze_prevalidated(&plans->address);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_frame_ownership_runtime_vm_fork_clone_commit_prevalidated(&plans->ownership);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    micros_user_address_space_install_vm_freeze_prevalidated(&plans->address);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_vm_fork_clone_commit_prevalidated(state, &plans->clone);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    micros_vm_handoff_syscall_write_fixed_object_prevalidated(
        &plans->output, &plans->clone.freeze.result
    );
    micros_vm_handoff_syscall_clear_bytes(plans, sizeof(*plans));
    return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_OK);
}
