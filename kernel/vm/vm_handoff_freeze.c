#include "kernel/vm/vm_handoff_internal.h"
#include "lib/vm/vm_keys.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Load freeze ---- */

static bool table_frames_are_unique(const uint64_t table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT])
{
    for (size_t i = 0U; i < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++i) {
        for (size_t j = i + 1U; j < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++j) {
            if (table_frames[i] == table_frames[j]) {
                return false;
            }
        }
    }
    return true;
}

static enum micros_vm_handoff_error freeze_frames_are_unique(
    const struct micros_vm_kernel_mapping_record *record,
    const struct micros_vm_load_freeze_plan *request
)
{
    struct micros_vm_key_view keys;
    size_t data_count = record->entry_count;
    size_t duplicate;

    if (!micros_vm_keys_begin64(&keys)) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    for (size_t index = 0U; index < data_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        uint64_t physical = index < data_count
            ? record->entries[index].physical_address : request->table_frames[index - data_count];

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

static bool freeze_request_fields_are_valid(
    const struct micros_vm_load_freeze_plan *request
)
{
    if (
        request->version != MICROS_VM_LOAD_FREEZE_PLAN_VERSION
        || request->size != MICROS_VM_LOAD_FREEZE_PLAN_SIZE
        || request->reserved[0] != 0U
        || request->reserved[1] != 0U
        || request->entry != MICROS_APPLICATION_ENTRY
        || !micros_vm_handoff_stack_pointer_is_valid(request->stack_pointer)
        || request->image_page_count < MICROS_APPLICATION_IMAGE_PAGE_MIN
        || request->image_page_count > MICROS_APPLICATION_IMAGE_PAGE_MAX
        || request->data_page_count != request->image_page_count + 1U
    ) {
        return false;
    }
    for (size_t table_index = 0U; table_index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++table_index) {
        if (!micros_vm_handoff_address_is_page_aligned(request->table_frames[table_index])) {
            return false;
        }
    }
    return true;
}

enum micros_vm_handoff_error micros_vm_load_freeze_preflight(
    const struct micros_vm_handoff_state *state,
    const struct micros_frame_ownership *ownership,
    const struct micros_vm_load_freeze_plan *request,
    struct micros_vm_load_freeze_state_plan *plan
)
{
    struct micros_vm_load_freeze_state_plan candidate;
    const struct micros_vm_kernel_mapping_record *record;
    enum micros_vm_handoff_error error;
    uint64_t mapping_generation;

    if (
        request == NULL
        || plan == NULL
        || !micros_vm_handoff_pointer_is_aligned(
            request, _Alignof(struct micros_vm_load_freeze_plan)
        )
        || !micros_vm_handoff_pointer_is_aligned(
            plan, _Alignof(struct micros_vm_load_freeze_state_plan)
        )
    ) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    error = micros_vm_handoff_validate_load_plan(state);
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (!freeze_request_fields_are_valid(request) || !table_frames_are_unique(request->table_frames)) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    if (
        state->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || state->load.phase != MICROS_VM_LOAD_PHASE_LOADING
        || state->load.scratch_phase != MICROS_VM_SCRATCH_CLEAR
        || request->load_token != state->load.load_token
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    record = &state->mappings[state->load.process.slot];
    if (
        request->data_page_count != record->entry_count
        || !micros_vm_handoff_record_entries_are_frozen_shape(record)
    ) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    error = freeze_frames_are_unique(record, request);
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (micros_frame_ownership_validate_metadata(ownership) != MICROS_FRAME_OWNERSHIP_OK
        || ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    for (size_t index = 0U; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        bool present;

        error = micros_vm_handoff_frame_membership_prevalidated(
            state, ownership, request->table_frames[index], &present
        );
        if (error != MICROS_VM_HANDOFF_OK) {
            return error;
        }
        if (present) {
            return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
        }
    }
    if (
        request->page_plan_digest
        != micros_vm_load_page_plan_digest(
            request->image_page_count,
            request->data_page_count,
            record->entries
        )
    ) {
        return MICROS_VM_HANDOFF_ERROR_SUMMARY;
    }
    mapping_generation = micros_vm_handoff_next_nonzero_token(state->last_mapping_generation);
    if (mapping_generation == 0U) {
        return MICROS_VM_HANDOFF_ERROR_CAPACITY;
    }

    micros_vm_handoff_clear_bytes(&candidate, sizeof(candidate));
    candidate.mapping_generation = mapping_generation;
    candidate.action.process = state->load.process;
    candidate.action.load_token = state->load.load_token;
    candidate.action.mapping_generation = mapping_generation;
    candidate.action.root_physical_address = request->table_frames[0];
    micros_vm_handoff_copy_bytes(
        candidate.action.table_frames,
        request->table_frames,
        sizeof(candidate.action.table_frames)
    );
    candidate.action.entry = request->entry;
    candidate.action.stack_pointer = request->stack_pointer;
    candidate.action.entry_count = record->entry_count;
    micros_vm_handoff_copy_bytes(
        candidate.action.entries,
        record->entries,
        sizeof(candidate.action.entries)
    );
    candidate.result.version = MICROS_VM_LOAD_FREEZE_RESULT_VERSION;
    candidate.result.size = MICROS_VM_LOAD_FREEZE_RESULT_SIZE;
    candidate.result.mapping_generation = mapping_generation;
    micros_vm_handoff_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_VM_HANDOFF_OK;
}

void micros_vm_load_freeze_commit_prevalidated(
    struct micros_vm_handoff_state *state,
    const struct micros_vm_load_freeze_state_plan *plan
)
{
    struct micros_vm_kernel_mapping_record *record =
        &state->mappings[state->load.process.slot];

    state->last_mapping_generation = plan->mapping_generation;
    state->load.phase = MICROS_VM_LOAD_PHASE_FROZEN;
    record->mapping_generation = plan->mapping_generation;
    record->root_physical_address = plan->action.root_physical_address;
    micros_vm_handoff_copy_bytes(
        record->table_frames,
        plan->action.table_frames,
        sizeof(record->table_frames)
    );
    record->entry = plan->action.entry;
    record->stack_pointer = plan->action.stack_pointer;
    record->phase = MICROS_VM_KERNEL_MAPPING_FROZEN;
}

/* ---- Exec address-space swap ---- */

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
    const struct micros_vm_kernel_mapping_record *caller_record;
    const struct micros_vm_kernel_mapping_record *staging_record;
    enum micros_vm_handoff_error error;
    uint64_t final_load_token;

    if (
        action == NULL
        || !micros_vm_handoff_pointer_is_aligned(
            action, _Alignof(struct micros_vm_exec_swap_action)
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
        || old_load_token == 0U
        || old_mapping_generation == 0U
        || staging_reservation_token == 0U
        || staging_load_token == 0U
        || staging_mapping_generation == 0U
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
        || staging_record->exit_token != 0U
        || staging_record->file_page != 0U
        || staging_record->dynamic_page_count != 0U
        || staging_record->dynamic_table_count != 0U
        || staging_record->hidden_page_count != 0U
        || staging_record->shared_mapped_count != 0U
        || staging_record->shared_hidden_count != 0U
        || caller_record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_process_handles_equal(caller_record->process, caller)
        || caller_record->load_token != old_load_token
        || caller_record->mapping_generation != old_mapping_generation
        || caller_record->exit_token != 0U
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    if (
        caller_record->file_page != 0U
        || caller_record->dynamic_page_count != 0U
        || caller_record->dynamic_table_count != 0U
        || caller_record->hidden_page_count != 0U
        || caller_record->shared_mapped_count != 0U
        || caller_record->shared_hidden_count != 0U
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    final_load_token = micros_vm_handoff_next_load_token(
        state->last_load_token,
        caller.slot
    );
    if (final_load_token == 0U) {
        return MICROS_VM_HANDOFF_ERROR_CAPACITY;
    }

    micros_vm_handoff_clear_bytes(action, sizeof(*action));
    action->caller = caller;
    action->staging = staging;
    action->old_root_physical_address = caller_record->root_physical_address;
    action->new_root_physical_address = staging_record->root_physical_address;
    action->final_load_token = final_load_token;
    action->staging_mapping_generation = staging_record->mapping_generation;
    action->old_entry_count = caller_record->entry_count;
    action->new_entry_count = staging_record->entry_count;
    micros_vm_handoff_copy_bytes(
        action->old_table_frames,
        caller_record->table_frames,
        sizeof(action->old_table_frames)
    );
    micros_vm_handoff_copy_bytes(
        action->new_table_frames,
        staging_record->table_frames,
        sizeof(action->new_table_frames)
    );
    micros_vm_handoff_copy_bytes(
        action->old_entries,
        caller_record->entries,
        sizeof(action->old_entries)
    );
    micros_vm_handoff_copy_bytes(
        action->new_entries,
        staging_record->entries,
        sizeof(action->new_entries)
    );
    action->result.version = MICROS_VM_EXEC_SWAP_RESULT_VERSION;
    action->result.size = MICROS_VM_EXEC_SWAP_RESULT_SIZE;
    action->result.final_load_token = final_load_token;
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
    caller_record->exit_token = 0U;
    caller_record->file_page = 0U;
    caller_record->dynamic_page_count = 0U;
    caller_record->dynamic_table_count = 0U;
    caller_record->hidden_page_count = 0U;
    caller_record->shared_mapped_count = 0U;
    caller_record->shared_hidden_count = 0U;

    state->last_load_token = action->final_load_token;
    micros_vm_handoff_clear_bytes(staging_record, sizeof(*staging_record));
    micros_vm_handoff_clear_bytes(&state->load, sizeof(state->load));
}

/* ---- Fork static-image clone ---- */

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
        size_t index = 0U;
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
        || request->parent_load_token == 0U
        || request->child_load_token == 0U
        || request->entry_count < MICROS_APPLICATION_IMAGE_PAGE_MIN + 1U
        || request->entry_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX
    ) {
        return false;
    }
    for (index = 0U; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        if (!micros_vm_handoff_address_is_page_aligned(request->table_frames[index])) {
            return false;
        }
    }
    for (index = 0U; index < request->entry_count; ++index) {
        if (!micros_vm_handoff_address_is_page_aligned(request->data_frames[index])) {
            return false;
        }
    }
    for (index = request->entry_count; index < MICROS_APPLICATION_RESIDENT_PAGE_MAX; ++index) {
        if (request->data_frames[index] != 0U) {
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
        || child_record->entry_count != 0U
        || parent_record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_process_handles_equal(parent_record->process, parent)
        || parent_record->load_token != request->parent_load_token
        || parent_record->exit_token != 0U
        || parent_record->file_page != 0U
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
    for (index = 0U; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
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
    for (index = 0U; index < request->entry_count; ++index) {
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

    mapping_generation = state->last_mapping_generation + 1U;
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
    for (index = 0U; index < parent_record->entry_count; ++index) {
        struct micros_vm_kernel_mapping_entry *entry = &plan->freeze.action.entries[index];

        entry->virtual_address = parent_record->entries[index].virtual_address;
        entry->physical_address = request->data_frames[index];
        entry->permissions = parent_record->entries[index].permissions;
        entry->reserved = 0U;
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
