#include "kernel/vm/vm_handoff_internal.h"
#include "lib/vm/vm_keys.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static enum micros_vm_handoff_error fork_clone_frames_are_unique(
    const struct micros_vm_fork_clone_plan *request
)
{
    struct micros_vm_key_view keys;
    size_t duplicate;

    if (!micros_vm_keys_begin64(&keys)) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    for (
        size_t index = 0;
        index < (size_t)request->entry_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
        ++index
    ) {
        uint64_t physical = index < request->entry_count
            ? request->data_frames[index]
            : request->table_frames[index - request->entry_count];

        if (!micros_vm_keys_append_page(&keys, physical, index)) {
            (void)micros_vm_keys_end(&keys);
            return MICROS_VM_HANDOFF_ERROR_INVARIANT;
        }
    }
    if (!micros_vm_keys_finish_pages(&keys, &duplicate)) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    return duplicate == SIZE_MAX ? MICROS_VM_HANDOFF_OK : MICROS_VM_HANDOFF_ERROR_ARGUMENT;
}

static bool fork_clone_request_fields_are_valid(
    const struct micros_vm_fork_clone_plan *request
)
{
    size_t index;

    if (
        request->version != MICROS_VM_FORK_CLONE_PLAN_VERSION
        || request->size != MICROS_VM_FORK_CLONE_PLAN_SIZE
        || request->parent_endpoint == MICROS_ENDPOINT_NONE
        || request->parent_endpoint == MICROS_ENDPOINT_ANY
        || request->parent_load_token == 0
        || request->child_load_token == 0
        || request->entry_count < MICROS_APPLICATION_IMAGE_PAGE_MIN + 1
        || request->entry_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX
    ) {
        return false;
    }
    for (index = 0; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        if (!micros_vm_handoff_address_is_page_aligned(request->table_frames[index])) {
            return false;
        }
    }
    for (index = 0; index < request->entry_count; ++index) {
        if (!micros_vm_handoff_address_is_page_aligned(request->data_frames[index])) {
            return false;
        }
    }
    for (index = request->entry_count; index < MICROS_APPLICATION_RESIDENT_PAGE_MAX; ++index) {
        if (request->data_frames[index] != 0) {
            return false;
        }
    }
    return true;
}

enum micros_vm_handoff_error micros_vm_fork_clone_preflight(
    const struct micros_vm_handoff_state *state,
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle parent,
    const struct micros_vm_fork_clone_plan *request,
    struct micros_vm_fork_clone_state_plan *plan
)
{
    const struct micros_vm_kernel_mapping_record *child_record;
    const struct micros_vm_kernel_mapping_record *parent_record;
    enum micros_vm_handoff_error error;
    uint64_t mapping_generation;
    size_t index;

    if (
        request == NULL
        || plan == NULL
        || ownership == NULL
        || !micros_vm_handoff_pointer_is_aligned(
            request, _Alignof(struct micros_vm_fork_clone_plan)
        )
        || !micros_vm_handoff_pointer_is_aligned(
            plan, _Alignof(struct micros_vm_fork_clone_state_plan)
        )
    ) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    error = micros_vm_handoff_validate_load_plan(state);
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (!fork_clone_request_fields_are_valid(request)) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    if (
        state->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || state->load.phase != MICROS_VM_LOAD_PHASE_LOADING
        || state->load.scratch_phase != MICROS_VM_SCRATCH_CLEAR
        || state->load.load_token != request->child_load_token
        || !micros_vm_handoff_process_is_valid(parent)
        || micros_vm_handoff_process_handles_equal(parent, state->process)
        || parent.slot == state->load.process.slot
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    if (
        !micros_vm_handoff_selected_record_is_valid(state, state->load.process.slot)
        || !micros_vm_handoff_selected_record_is_valid(state, parent.slot)
    ) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    child_record = &state->mappings[state->load.process.slot];
    parent_record = &state->mappings[parent.slot];
    if (
        child_record->phase != MICROS_VM_KERNEL_MAPPING_LOADING
        || !micros_vm_handoff_process_handles_equal(child_record->process, state->load.process)
        || child_record->load_token != request->child_load_token
        || child_record->entry_count != 0
        || parent_record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_process_handles_equal(parent_record->process, parent)
        || parent_record->load_token != request->parent_load_token
        || parent_record->exit_token != 0
        || parent_record->file_page != 0
        || parent_record->entry_count != request->entry_count
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    if (state->last_mapping_generation == UINT64_MAX) {
        return MICROS_VM_HANDOFF_ERROR_CAPACITY;
    }
    error = fork_clone_frames_are_unique(request);
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (
        micros_frame_ownership_validate_metadata(ownership) != MICROS_FRAME_OWNERSHIP_OK
        || ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF
    ) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    for (index = 0; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        bool in_use = false;

        error = micros_vm_handoff_frame_membership_prevalidated(
            state, ownership, request->table_frames[index], &in_use
        );
        if (error != MICROS_VM_HANDOFF_OK) {
            return error;
        }
        if (in_use) {
            return MICROS_VM_HANDOFF_ERROR_STATE;
        }
    }
    for (index = 0; index < request->entry_count; ++index) {
        bool in_use = false;

        error = micros_vm_handoff_frame_membership_prevalidated(
            state, ownership, request->data_frames[index], &in_use
        );
        if (error != MICROS_VM_HANDOFF_OK) {
            return error;
        }
        if (in_use) {
            return MICROS_VM_HANDOFF_ERROR_STATE;
        }
    }

    mapping_generation = state->last_mapping_generation + 1;
    micros_vm_handoff_clear_bytes(plan, sizeof(*plan));
    plan->freeze.mapping_generation = mapping_generation;
    plan->freeze.action.process = state->load.process;
    plan->freeze.action.load_token = state->load.load_token;
    plan->freeze.action.mapping_generation = mapping_generation;
    plan->freeze.action.root_physical_address = request->table_frames[0];
    micros_vm_handoff_copy_bytes(
        plan->freeze.action.table_frames,
        request->table_frames,
        sizeof(plan->freeze.action.table_frames)
    );
    plan->freeze.action.entry = parent_record->entry;
    plan->freeze.action.stack_pointer = parent_record->stack_pointer;
    plan->freeze.action.entry_count = parent_record->entry_count;
    for (index = 0; index < parent_record->entry_count; ++index) {
        plan->freeze.action.entries[index] = (struct micros_vm_kernel_mapping_entry){
            .virtual_address = parent_record->entries[index].virtual_address,
            .physical_address = request->data_frames[index],
            .permissions = parent_record->entries[index].permissions,
            .reserved = 0,
        };
        plan->parent_source_frames[index] = parent_record->entries[index].physical_address;
    }
    plan->freeze.result.version = MICROS_VM_LOAD_FREEZE_RESULT_VERSION;
    plan->freeze.result.size = MICROS_VM_LOAD_FREEZE_RESULT_SIZE;
    plan->freeze.result.mapping_generation = mapping_generation;
    return MICROS_VM_HANDOFF_OK;
}

void micros_vm_fork_clone_commit_prevalidated(
    struct micros_vm_handoff_state *state,
    const struct micros_vm_fork_clone_state_plan *plan
)
{
    struct micros_vm_kernel_mapping_record *record =
        &state->mappings[state->load.process.slot];

    state->last_mapping_generation = plan->freeze.mapping_generation;
    state->load.phase = MICROS_VM_LOAD_PHASE_FROZEN;
    record->mapping_generation = plan->freeze.mapping_generation;
    record->root_physical_address = plan->freeze.action.root_physical_address;
    micros_vm_handoff_copy_bytes(
        record->table_frames,
        plan->freeze.action.table_frames,
        sizeof(record->table_frames)
    );
    record->entry = plan->freeze.action.entry;
    record->stack_pointer = plan->freeze.action.stack_pointer;
    record->entry_count = plan->freeze.action.entry_count;
    micros_vm_handoff_copy_bytes(
        record->entries,
        plan->freeze.action.entries,
        sizeof(record->entries)
    );
    record->phase = MICROS_VM_KERNEL_MAPPING_FROZEN;
}
