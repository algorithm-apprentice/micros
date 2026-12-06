#include "servers/vm/vm_internal.h"
#include "lib/vm/vm_load_token.h"

enum micros_vm_core_error micros_vm_exit_release_begin(
    struct micros_vm_state *state,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t semantic_pid,
    struct micros_vm_exit_action *action
)
{
    struct micros_vm_exit_action candidate;
    enum micros_vm_core_error error = vm_core_validate_selected_state(state);
    const struct micros_vm_mapping_record *record;
    size_t slot;

    if (action == NULL) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_IDLE
        || load_token == 0
        || mapping_generation == 0
        || semantic_pid == 0
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    slot = micros_vm_load_token_slot(load_token);
    if (!vm_core_record_header_is_valid(state, slot)) {
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    record = &state->mapping_records[slot];
    if (record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || state->file_pages[slot] != 0
        || record->load_token != load_token
        || record->mapping_generation != mapping_generation
        || record->semantic_pid != semantic_pid) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (!vm_core_selected_record_is_valid(state, slot)) {
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    vm_core_zero_bytes(&candidate, sizeof(candidate));
    candidate.load_token = load_token;
    candidate.mapping_generation = mapping_generation;
    candidate.semantic_pid = semantic_pid;
    candidate.process_generation =
        record->process_generation;
    candidate.process_slot = (uint16_t)slot;

    state->mapping_records[slot].phase =
        MICROS_VM_MAPPING_RECORD_EXIT_RELEASING;
    state->phase = MICROS_VM_LOADER_EXIT_RELEASING;
    *action = candidate;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_exit_release_complete(
    struct micros_vm_state *state,
    const struct micros_vm_exit_action *action
)
{
    enum micros_vm_core_error error = vm_core_validate_selected_state(state);
    struct micros_vm_mapping_record *record;
    size_t entry_index;

    if (action == NULL) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_EXIT_RELEASING
        || action->reserved != 0
        || action->process_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    record = &state->mapping_records[action->process_slot];
    if (!vm_core_record_header_is_valid(state, action->process_slot)) {
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    if (
        record->phase
            != MICROS_VM_MAPPING_RECORD_EXIT_RELEASING
        || record->load_token != action->load_token
        || record->mapping_generation
            != action->mapping_generation
        || record->semantic_pid != action->semantic_pid
        || record->process_generation
            != action->process_generation
        || record->process_slot != action->process_slot
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (!vm_core_selected_record_is_valid(state, action->process_slot)) {
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    for (
        entry_index = 0;
        entry_index < record->entry_count;
        ++entry_index
    ) {
        uint64_t frame_index;

        (void)vm_core_physical_to_frame_index(
            state, record->entries[entry_index].physical_address, &frame_index
        );
        vm_core_release_frame_prevalidated(state, frame_index);
    }
    vm_core_zero_bytes(record, sizeof(*record));
    state->phase = MICROS_VM_LOADER_IDLE;
    return MICROS_VM_CORE_OK;
}
