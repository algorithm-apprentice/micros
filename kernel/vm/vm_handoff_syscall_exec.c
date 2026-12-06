#include "kernel/vm/vm_handoff_syscall_internal.h"

#include <stddef.h>
#include <stdint.h>

enum micros_syscall_return micros_vm_handoff_syscall_handle_exec_swap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    struct micros_vm_handoff_state *state,
    struct micros_pm_control_state *pm,
    const struct micros_vm_exec_swap_request *request
)
{
    struct micros_vm_exec_swap_action action;
    struct vm_fixed_object_plan output_plan;
    struct micros_user_address_space_vm_exec_swap_plan address_plan;
    struct micros_frame_vm_process_release_plan release_plan;
    struct micros_frame_vm_process_rebind_plan rebind_plan;
    uint64_t old_data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    uint64_t new_data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    enum micros_vm_handoff_error vm_error;
    enum vm_fixed_object_error output_error;
    enum micros_syscall_abi_result result;
    size_t index;

    if (
        pm == NULL
        || micros_pm_control_state_validate(pm) != MICROS_PM_CONTROL_OK
    ) {
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }
    if (
        pm->exec.phase != MICROS_PM_CONTROL_EXEC_ACTIVE
        || pm->active_transaction == 0
        || pm->prepared.token != 0
        || pm->exit.phase != MICROS_PM_CONTROL_EXIT_NONE
        || request->caller_endpoint != pm->exec.caller_endpoint
        || request->staging_load_token != pm->exec.staging_load_token
        || request->staging_mapping_generation != pm->exec.staging_mapping_generation
    ) {
        return micros_vm_handoff_syscall_return_result(
            frame,
            MICROS_SYSCALL_ABI_STATE
        );
    }

    micros_vm_handoff_syscall_clear_bytes(&action, sizeof(action));
    micros_vm_handoff_syscall_clear_bytes(&output_plan, sizeof(output_plan));
    micros_vm_handoff_syscall_clear_bytes(&address_plan, sizeof(address_plan));
    micros_vm_handoff_syscall_clear_bytes(&release_plan, sizeof(release_plan));
    micros_vm_handoff_syscall_clear_bytes(&rebind_plan, sizeof(rebind_plan));
    micros_vm_handoff_syscall_clear_bytes(old_data_frames, sizeof(old_data_frames));
    micros_vm_handoff_syscall_clear_bytes(new_data_frames, sizeof(new_data_frames));

    vm_error = micros_vm_exec_swap_preflight(
        state,
        pm->exec.caller,
        pm->exec.old_load_token,
        pm->exec.old_mapping_generation,
        pm->active_transaction,
        pm->reserved_process,
        request->staging_load_token,
        request->staging_mapping_generation,
        &action
    );
    if (vm_error != MICROS_VM_HANDOFF_OK) {
        if (micros_vm_handoff_syscall_map_error(vm_error, &result)) {
            return micros_vm_handoff_syscall_return_result(frame, result);
        }
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }

    output_error = micros_vm_handoff_syscall_prepare_fixed_object(
        state->process,
        request->output_address,
        MICROS_VM_EXEC_SWAP_RESULT_SIZE,
        MICROS_SV39_PERMISSION_WRITE,
        &output_plan
    );
    if (output_error == VM_FIXED_OBJECT_ERROR_MEMORY_FAULT) {
        return micros_vm_handoff_syscall_return_result(
            frame,
            MICROS_SYSCALL_ABI_MEMORY_FAULT
        );
    }
    if (output_error != VM_FIXED_OBJECT_OK) {
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }

    if (
        micros_user_address_space_prepare_vm_exec_swap(
            action.caller,
            action.old_root_physical_address,
            action.old_table_frames,
            action.old_entries,
            action.old_entry_count,
            action.staging,
            action.new_root_physical_address,
            action.new_table_frames,
            action.new_entries,
            action.new_entry_count,
            &address_plan
        ) != MICROS_USER_ADDRESS_SPACE_OK
    ) {
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }

    for (index = 0; index < action.old_entry_count; ++index) {
        old_data_frames[index] = action.old_entries[index].physical_address;
    }
    for (index = 0; index < action.new_entry_count; ++index) {
        new_data_frames[index] = action.new_entries[index].physical_address;
    }

    if (
        micros_frame_ownership_runtime_vm_release_process_preflight(
            action.caller,
            old_data_frames,
            action.old_entry_count,
            action.old_table_frames,
            &release_plan
        ) != MICROS_FRAME_OWNERSHIP_OK
        || micros_frame_ownership_runtime_vm_rebind_process_preflight(
            action.staging,
            action.caller,
            action.old_entry_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT,
            new_data_frames,
            action.new_entry_count,
            action.new_table_frames,
            &rebind_plan
        ) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        micros_vm_handoff_syscall_fail(
            hart,
            frame,
            MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            state
        );
    }

    micros_user_address_space_commit_vm_exec_swap_prevalidated(&address_plan);
    micros_frame_ownership_runtime_vm_release_process_commit_prevalidated(&release_plan);
    micros_frame_ownership_runtime_vm_rebind_process_commit_prevalidated(&rebind_plan);
    micros_vm_exec_swap_commit_prevalidated(state, &action);
    micros_pm_control_exec_mark_swapped_prevalidated(pm, action.final_load_token);
    micros_vm_handoff_syscall_write_fixed_object_prevalidated(&output_plan, &action.result);

    return micros_vm_handoff_syscall_return_result(
        frame,
        MICROS_SYSCALL_ABI_OK
    );
}
