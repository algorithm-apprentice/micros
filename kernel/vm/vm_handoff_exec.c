#include "kernel/vm/vm_handoff_internal.h"

#include <stddef.h>
#include <stdint.h>

enum micros_vm_handoff_error micros_vm_exec_swap_preflight(
    const struct micros_vm_handoff_state *state,
    struct micros_process_handle caller,
    uint64_t old_load_token,
    uint64_t old_mapping_generation,
    uint64_t staging_reservation_token,
    struct micros_process_handle staging,
    uint64_t staging_load_token,
    uint64_t staging_mapping_generation,
    struct micros_vm_exec_swap_action *action
)
{
    struct micros_vm_exec_swap_action candidate;
    const struct micros_vm_kernel_mapping_record *caller_record;
    const struct micros_vm_kernel_mapping_record *staging_record;
    enum micros_vm_handoff_error error;
    uint64_t final_load_token;

    if (
        action == NULL
        || !micros_vm_handoff_pointer_is_aligned(
            action,
            _Alignof(struct micros_vm_exec_swap_action)
        )
    ) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    error = micros_vm_handoff_validate_load_plan(state);
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || state->load.phase != MICROS_VM_LOAD_PHASE_FROZEN
        || old_load_token == 0
        || old_mapping_generation == 0
        || staging_reservation_token == 0
        || staging_load_token == 0
        || staging_mapping_generation == 0
        || !micros_vm_handoff_process_is_valid(caller)
        || !micros_vm_handoff_process_is_valid(staging)
        || caller.slot == staging.slot
        || micros_vm_handoff_process_handles_equal(caller, state->process)
        || micros_vm_handoff_process_handles_equal(staging, state->process)
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    if (
        state->load.process_reservation_token != staging_reservation_token
        || !micros_vm_handoff_process_handles_equal(state->load.process, staging)
        || state->load.load_token != staging_load_token
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    if (
        !micros_vm_handoff_selected_record_is_valid(state, caller.slot)
        || !micros_vm_handoff_selected_record_is_valid(state, staging.slot)
    ) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    caller_record = &state->mappings[caller.slot];
    staging_record = &state->mappings[staging.slot];
    if (
        staging_record->phase != MICROS_VM_KERNEL_MAPPING_FROZEN
        || !micros_vm_handoff_process_handles_equal(staging_record->process, staging)
        || staging_record->load_token != staging_load_token
        || staging_record->mapping_generation != staging_mapping_generation
        || staging_record->exit_token != 0
        || staging_record->file_page != 0
        || staging_record->dynamic_page_count != 0
        || staging_record->dynamic_table_count != 0
        || staging_record->hidden_page_count != 0
        || staging_record->shared_mapped_count != 0
        || staging_record->shared_hidden_count != 0
        || caller_record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_process_handles_equal(caller_record->process, caller)
        || caller_record->load_token != old_load_token
        || caller_record->mapping_generation != old_mapping_generation
        || caller_record->exit_token != 0
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    if (
        caller_record->file_page != 0
        || caller_record->dynamic_page_count != 0
        || caller_record->dynamic_table_count != 0
        || caller_record->hidden_page_count != 0
        || caller_record->shared_mapped_count != 0
        || caller_record->shared_hidden_count != 0
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    final_load_token = micros_vm_handoff_next_load_token(
        state->last_load_token,
        caller.slot
    );
    if (final_load_token == 0) {
        return MICROS_VM_HANDOFF_ERROR_CAPACITY;
    }

    micros_vm_handoff_clear_bytes(&candidate, sizeof(candidate));
    candidate.caller = caller;
    candidate.staging = staging;
    candidate.old_root_physical_address = caller_record->root_physical_address;
    candidate.new_root_physical_address = staging_record->root_physical_address;
    candidate.final_load_token = final_load_token;
    candidate.staging_mapping_generation = staging_record->mapping_generation;
    candidate.old_entry_count = caller_record->entry_count;
    candidate.new_entry_count = staging_record->entry_count;
    micros_vm_handoff_copy_bytes(
        candidate.old_table_frames,
        caller_record->table_frames,
        sizeof(candidate.old_table_frames)
    );
    micros_vm_handoff_copy_bytes(
        candidate.new_table_frames,
        staging_record->table_frames,
        sizeof(candidate.new_table_frames)
    );
    micros_vm_handoff_copy_bytes(
        candidate.old_entries,
        caller_record->entries,
        sizeof(candidate.old_entries)
    );
    micros_vm_handoff_copy_bytes(
        candidate.new_entries,
        staging_record->entries,
        sizeof(candidate.new_entries)
    );
    candidate.result.version = MICROS_VM_EXEC_SWAP_RESULT_VERSION;
    candidate.result.size = MICROS_VM_EXEC_SWAP_RESULT_SIZE;
    candidate.result.final_load_token = final_load_token;
    micros_vm_handoff_copy_bytes(action, &candidate, sizeof(candidate));
    return MICROS_VM_HANDOFF_OK;
}

void micros_vm_exec_swap_commit_prevalidated(
    struct micros_vm_handoff_state *state,
    const struct micros_vm_exec_swap_action *action
)
{
    struct micros_vm_kernel_mapping_record *caller_record =
        &state->mappings[action->caller.slot];
    struct micros_vm_kernel_mapping_record *staging_record =
        &state->mappings[action->staging.slot];

    micros_vm_handoff_copy_bytes(
        caller_record,
        staging_record,
        sizeof(*caller_record)
    );
    caller_record->process = action->caller;
    caller_record->load_token = action->final_load_token;
    caller_record->phase = MICROS_VM_KERNEL_MAPPING_ACTIVE;
    caller_record->exit_token = 0;
    caller_record->file_page = 0;
    caller_record->dynamic_page_count = 0;
    caller_record->dynamic_table_count = 0;
    caller_record->hidden_page_count = 0;
    caller_record->shared_mapped_count = 0;
    caller_record->shared_hidden_count = 0;

    state->last_load_token = action->final_load_token;
    micros_vm_handoff_clear_bytes(staging_record, sizeof(*staging_record));
    micros_vm_handoff_clear_bytes(&state->load, sizeof(state->load));
}
