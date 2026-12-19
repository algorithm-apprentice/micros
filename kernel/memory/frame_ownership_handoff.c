#include "kernel/memory/frame_ownership_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Bootstrap-to-VM handoff ---- */

static struct micros_frame_owner resulting_owner(
    struct micros_frame_owner owner,
    uint8_t target
)
{
    if (target == MICROS_FRAME_HANDOFF_VM_WIRED) {
        owner.kind = MICROS_FRAME_OWNER_VM_WIRED;
    } else if (target == MICROS_FRAME_HANDOFF_VM_TRANSFERABLE) {
        owner = (struct micros_frame_owner){
            0,
            0,
            MICROS_FRAME_OWNER_VM_TRANSFERABLE,
            0,
        };
    }
    return owner;
}

enum micros_frame_ownership_error
micros_frame_ownership_prepare_handoff(
    struct micros_frame_ownership *ownership,
    uint64_t physical_address,
    struct micros_frame_owner expected_owner,
    enum micros_frame_handoff_target target
)
{
    struct micros_frame_owner stored_owner;
    uint64_t frame_index;
    enum micros_frame_ownership_error error;

    error = micros_frame_ownership_require_initialized(ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return MICROS_FRAME_OWNERSHIP_ERROR_PHASE;
    }
    if (!micros_frame_owner_is_valid(expected_owner)) {
        return MICROS_FRAME_OWNERSHIP_ERROR_OWNER;
    }
    error = micros_frame_ownership_validate_metadata(ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = micros_frame_ownership_physical_address_to_index(
        ownership,
        physical_address,
        &frame_index
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = micros_frame_ownership_selected_record_prevalidated(
        ownership, frame_index, &stored_owner
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (stored_owner.kind == MICROS_FRAME_OWNER_FREE) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED;
    }
    if (!micros_frame_owner_is_valid(stored_owner)) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    if (!micros_frame_owner_is_equal(stored_owner, expected_owner)) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    if (
        target >= MICROS_FRAME_HANDOFF_TARGET_COUNT
        || !micros_frame_ownership_handoff_target_is_valid(stored_owner, (uint8_t)target)
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION;
    }
    ownership->handoff_targets[frame_index] = (uint8_t)target;
    return MICROS_FRAME_OWNERSHIP_OK;
}

enum micros_frame_ownership_error
micros_frame_ownership_prepare_wired_process_user_set(
    struct micros_frame_ownership *ownership,
    const struct micros_frame_selection *selection
)
{
    uint64_t selected_count = 0U;
    struct micros_frame_owner owner;
    uint64_t frame_index;
    uint64_t word;
    size_t position;
    size_t word_index;
    unsigned bit_index;
    enum micros_frame_ownership_error error;

    error = micros_frame_ownership_require_initialized(ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return MICROS_FRAME_OWNERSHIP_ERROR_PHASE;
    }
    if (
        selection == NULL
        || selection->word_count > MICROS_FRAME_ALLOCATOR_BITMAP_WORDS
        || selection->frame_count > MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES
        || (selection->word_count == 0U) != (selection->frame_count == 0U)
        || selection->word_count > selection->frame_count
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    error = micros_frame_ownership_validate_active(ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = micros_frame_ownership_check_selection(selection, ownership->managed_frame_count);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }

    for (position = 0U; position < selection->word_count; ++position) {
        word_index = selection->words[position];
        word = selection->bitmap[word_index];
        for (bit_index = 0U; bit_index < 64U; ++bit_index) {
            if ((word & (UINT64_C(1) << bit_index)) == 0U) {
                continue;
            }
            frame_index = (uint64_t)word_index * 64U + bit_index;
            owner = ownership->owners[frame_index];
            if (owner.kind == MICROS_FRAME_OWNER_FREE) {
                return MICROS_FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED;
            }
            if (owner.kind != MICROS_FRAME_OWNER_PROCESS_USER) {
                return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
            }
            if (ownership->handoff_targets[frame_index] != MICROS_FRAME_HANDOFF_NONE) {
                return MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION;
            }
            ++selected_count;
        }
    }
    if (selected_count != ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_USER]) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }

    for (position = 0U; position < selection->word_count; ++position) {
        word_index = selection->words[position];
        word = selection->bitmap[word_index];
        for (bit_index = 0U; bit_index < 64U; ++bit_index) {
            if ((word & (UINT64_C(1) << bit_index)) == 0U) {
                continue;
            }
            frame_index = (uint64_t)word_index * 64U + bit_index;
            ownership->handoff_targets[frame_index] = MICROS_FRAME_HANDOFF_VM_WIRED;
        }
    }
    return MICROS_FRAME_OWNERSHIP_OK;
}

enum micros_frame_ownership_error
micros_frame_ownership_complete_handoff(
    struct micros_frame_ownership *ownership
)
{
    uint64_t resulting_counts[MICROS_FRAME_OWNER_KIND_COUNT];
    uint64_t resulting_owned_count = 0U;
    uint64_t frame_index;
    enum micros_frame_ownership_error error;

    micros_frame_ownership_clear_bytes(resulting_counts, sizeof(resulting_counts));
    error = micros_frame_ownership_require_initialized(ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return MICROS_FRAME_OWNERSHIP_ERROR_PHASE;
    }
    error = micros_frame_ownership_validate_active(ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }

    for (frame_index = 0U; frame_index < ownership->managed_frame_count; ++frame_index) {
        struct micros_frame_owner owner = ownership->owners[frame_index];
        uint8_t target = ownership->handoff_targets[frame_index];
        struct micros_frame_owner result;

        if (
            owner.kind == MICROS_FRAME_OWNER_KERNEL_TEMPORARY
            || (owner.kind == MICROS_FRAME_OWNER_PROCESS_USER
                && target == MICROS_FRAME_HANDOFF_NONE)
        ) {
            return MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION;
        }
        result = resulting_owner(owner, target);
        if (!micros_frame_owner_is_valid(result)) {
            return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
        }
        if (result.kind != MICROS_FRAME_OWNER_FREE) {
            if (
                resulting_owned_count == ownership->managed_frame_count
                || resulting_counts[result.kind] == ownership->managed_frame_count
            ) {
                return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
            }
            ++resulting_owned_count;
            ++resulting_counts[result.kind];
        }
    }
    if (resulting_owned_count != ownership->owned_frame_count) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }

    for (frame_index = 0U; frame_index < ownership->managed_frame_count; ++frame_index) {
        if (micros_frame_owner_kind_is_process_bound(ownership->owners[frame_index].kind)
            && ownership->handoff_targets[frame_index] == MICROS_FRAME_HANDOFF_VM_TRANSFERABLE) {
            micros_frame_ownership_index_remove_prevalidated(ownership, frame_index);
        }
        ownership->owners[frame_index] = resulting_owner(
            ownership->owners[frame_index],
            ownership->handoff_targets[frame_index]
        );
        ownership->handoff_targets[frame_index] = MICROS_FRAME_HANDOFF_NONE;
    }
    for (frame_index = 0U; frame_index < MICROS_FRAME_OWNER_KIND_COUNT; ++frame_index) {
        ownership->owner_counts[frame_index] = resulting_counts[frame_index];
    }
    ownership->owned_frame_count = resulting_owned_count;
    ownership->phase = MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF;
    return MICROS_FRAME_OWNERSHIP_OK;
}

/* ---- VM transferable claim ---- */

enum micros_frame_ownership_error
micros_frame_ownership_vm_claim_preflight(
    const struct micros_frame_ownership *ownership,
    uint64_t physical_address,
    struct micros_frame_vm_claim_plan *plan
)
{
    struct micros_frame_vm_claim_plan candidate;
    struct micros_frame_owner owner;
    uint64_t frame_index;
    enum micros_frame_ownership_error error;

    if (plan == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    error = micros_frame_ownership_vm_transition_preflight(ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = micros_frame_ownership_physical_address_to_index(
        ownership, physical_address, &frame_index
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = micros_frame_ownership_selected_record_prevalidated(ownership, frame_index, &owner);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (owner.kind != MICROS_FRAME_OWNER_FREE) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    if (
        ownership->allocator->free_frame_count == 0U
        || ownership->owned_frame_count == ownership->managed_frame_count
        || ownership->owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE]
            == ownership->managed_frame_count
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    if (!micros_frame_ownership_index_can_remove(ownership, frame_index)) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    candidate.frame_index = frame_index;
    micros_frame_ownership_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_vm_claim_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct micros_frame_vm_claim_plan *plan
)
{
    const struct micros_frame_owner transferable = {
        0,
        0,
        MICROS_FRAME_OWNER_VM_TRANSFERABLE,
        0,
    };

    micros_frame_ownership_allocator_mark_allocated(
        ownership->allocator, plan->frame_index
    );
    ownership->owners[plan->frame_index] = transferable;
    ownership->handoff_targets[plan->frame_index] = MICROS_FRAME_HANDOFF_NONE;
    --ownership->allocator->free_frame_count;
    ++ownership->owned_frame_count;
    ++ownership->owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE];
}

/* ---- VM freeze & fork clone ---- */

enum micros_frame_ownership_error
micros_frame_ownership_vm_freeze_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_freeze_plan *plan
)
{
    struct micros_frame_vm_freeze_plan candidate;
    enum micros_frame_ownership_error error;

    if (plan == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    micros_frame_ownership_clear_bytes(&candidate, sizeof(candidate));
    error = micros_frame_ownership_vm_process_set_preflight(
        ownership,
        process,
        data_physical_addresses,
        data_physical_address_count,
        table_physical_addresses,
        MICROS_FRAME_OWNER_VM_TRANSFERABLE,
        MICROS_FRAME_OWNER_FREE,
        candidate.data_frame_indices,
        candidate.table_frame_indices
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (
        data_physical_address_count
            > ownership->owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE]
        || MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT > ownership->allocator->free_frame_count
        || MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
            > ownership->managed_frame_count - ownership->owned_frame_count
        || data_physical_address_count
            > ownership->managed_frame_count - ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED]
        || MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
            > ownership->managed_frame_count
                - ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE]
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    candidate.process = process;
    candidate.data_frame_count = (uint32_t)data_physical_address_count;
    micros_frame_ownership_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_vm_freeze_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct micros_frame_vm_freeze_plan *plan
)
{
    const struct micros_frame_owner wired = {
        plan->process.generation,
        plan->process.slot,
        MICROS_FRAME_OWNER_VM_WIRED,
        0,
    };
    const struct micros_frame_owner table = {
        plan->process.generation,
        plan->process.slot,
        MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE,
        0,
    };

    for (size_t index = 0U; index < plan->data_frame_count; ++index) {
        uint64_t frame_index = plan->data_frame_indices[index];

        ownership->owners[frame_index] = wired;
        micros_frame_ownership_index_insert_prevalidated(ownership, frame_index);
    }
    for (size_t index = 0U; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        uint64_t frame_index = plan->table_frame_indices[index];

        micros_frame_ownership_allocator_mark_allocated(ownership->allocator, frame_index);
        ownership->owners[frame_index] = table;
        ownership->handoff_targets[frame_index] = MICROS_FRAME_HANDOFF_NONE;
        micros_frame_ownership_index_insert_prevalidated(ownership, frame_index);
    }
    ownership->allocator->free_frame_count -= MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
    ownership->owned_frame_count += MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
    ownership->owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE] -= plan->data_frame_count;
    ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED] += plan->data_frame_count;
    ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE] +=
        MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
}

enum micros_frame_ownership_error
micros_frame_ownership_vm_fork_clone_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_freeze_plan *plan
)
{
    struct micros_frame_vm_freeze_plan candidate;
    enum micros_frame_ownership_error error;
    size_t total_frames;

    if (plan == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    micros_frame_ownership_clear_bytes(&candidate, sizeof(candidate));
    error = micros_frame_ownership_vm_process_set_preflight(
        ownership,
        process,
        data_physical_addresses,
        data_physical_address_count,
        table_physical_addresses,
        MICROS_FRAME_OWNER_FREE,
        MICROS_FRAME_OWNER_FREE,
        candidate.data_frame_indices,
        candidate.table_frame_indices
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    total_frames = data_physical_address_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
    if (
        total_frames > ownership->allocator->free_frame_count
        || total_frames > ownership->managed_frame_count - ownership->owned_frame_count
        || data_physical_address_count
            > ownership->managed_frame_count - ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED]
        || MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
            > ownership->managed_frame_count
                - ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE]
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    candidate.process = process;
    candidate.data_frame_count = (uint32_t)data_physical_address_count;
    micros_frame_ownership_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_vm_fork_clone_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct micros_frame_vm_freeze_plan *plan
)
{
    const struct micros_frame_owner wired = {
        plan->process.generation,
        plan->process.slot,
        MICROS_FRAME_OWNER_VM_WIRED,
        0,
    };
    const struct micros_frame_owner table = {
        plan->process.generation,
        plan->process.slot,
        MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE,
        0,
    };
    size_t total_frames = plan->data_frame_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;

    for (size_t index = 0U; index < plan->data_frame_count; ++index) {
        uint64_t frame_index = plan->data_frame_indices[index];

        micros_frame_ownership_allocator_mark_allocated(ownership->allocator, frame_index);
        ownership->owners[frame_index] = wired;
        ownership->handoff_targets[frame_index] = MICROS_FRAME_HANDOFF_NONE;
        micros_frame_ownership_index_insert_prevalidated(ownership, frame_index);
    }
    for (size_t index = 0U; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        uint64_t frame_index = plan->table_frame_indices[index];

        micros_frame_ownership_allocator_mark_allocated(ownership->allocator, frame_index);
        ownership->owners[frame_index] = table;
        ownership->handoff_targets[frame_index] = MICROS_FRAME_HANDOFF_NONE;
        micros_frame_ownership_index_insert_prevalidated(ownership, frame_index);
    }
    ownership->allocator->free_frame_count -= total_frames;
    ownership->owned_frame_count += total_frames;
    ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED] += plan->data_frame_count;
    ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE] +=
        MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
}

/* ---- VM release & exec rebind ---- */

enum micros_frame_ownership_error
micros_frame_ownership_vm_release_transferable_preflight(
    const struct micros_frame_ownership *ownership,
    const uint64_t *physical_addresses,
    size_t physical_address_count,
    struct micros_frame_vm_transferable_release_plan *plan
)
{
    struct micros_frame_vm_transferable_release_plan candidate;
    enum micros_frame_ownership_error error;
    size_t first_duplicate;

    if (
        plan == NULL
        || physical_address_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX
        || (physical_address_count != 0U && physical_addresses == NULL)
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    micros_frame_ownership_clear_bytes(&candidate, sizeof(candidate));
    error = micros_frame_ownership_vm_transition_preflight(ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (!micros_frame_ownership_first_duplicate_page(
            physical_addresses, physical_address_count, NULL, 0U, &first_duplicate
        )) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    for (size_t index = 0U; index < physical_address_count; ++index) {
        uint64_t frame_index;
        struct micros_frame_owner owner;

        error = micros_frame_ownership_physical_address_to_index(
            ownership, physical_addresses[index], &frame_index
        );
        if (error != MICROS_FRAME_OWNERSHIP_OK) {
            return error;
        }
        if (index == first_duplicate) {
            return MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION;
        }
        error = micros_frame_ownership_selected_record_prevalidated(ownership, frame_index, &owner);
        if (error != MICROS_FRAME_OWNERSHIP_OK) {
            return error;
        }
        if (owner.kind == MICROS_FRAME_OWNER_FREE) {
            return MICROS_FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED;
        }
        if (
            !micros_frame_owner_is_equal(
                owner,
                (struct micros_frame_owner){0, 0, MICROS_FRAME_OWNER_VM_TRANSFERABLE, 0}
            )
        ) {
            return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
        }
        if (!micros_frame_ownership_index_can_remove(ownership, frame_index)) {
            return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
        }
        candidate.frame_indices[index] = frame_index;
    }
    if (
        physical_address_count > ownership->owned_frame_count
        || physical_address_count > ownership->owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE]
        || physical_address_count
            > ownership->managed_frame_count - ownership->allocator->free_frame_count
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    candidate.frame_count = (uint32_t)physical_address_count;
    micros_frame_ownership_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_vm_release_transferable_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct micros_frame_vm_transferable_release_plan *plan
)
{
    for (size_t index = 0U; index < plan->frame_count; ++index) {
        uint64_t frame_index = plan->frame_indices[index];

        micros_frame_ownership_allocator_mark_free(ownership->allocator, frame_index);
        ownership->owners[frame_index] = (struct micros_frame_owner){0, 0, 0, 0};
        ownership->handoff_targets[frame_index] = MICROS_FRAME_HANDOFF_NONE;
    }
    ownership->allocator->free_frame_count += plan->frame_count;
    ownership->owned_frame_count -= plan->frame_count;
    ownership->owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE] -= plan->frame_count;
}

enum micros_frame_ownership_error
micros_frame_ownership_vm_release_process_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_process_release_plan *plan
)
{
    struct micros_frame_vm_process_release_plan candidate;
    enum micros_frame_ownership_error error;
    size_t release_count;

    if (plan == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    micros_frame_ownership_clear_bytes(&candidate, sizeof(candidate));
    error = micros_frame_ownership_vm_process_set_preflight(
        ownership,
        process,
        data_physical_addresses,
        data_physical_address_count,
        table_physical_addresses,
        MICROS_FRAME_OWNER_VM_WIRED,
        MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE,
        candidate.data_frame_indices,
        candidate.table_frame_indices
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    release_count = data_physical_address_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
    if (
        data_physical_address_count > ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED]
        || MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
            > ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE]
        || release_count > ownership->owned_frame_count
        || release_count > ownership->managed_frame_count - ownership->allocator->free_frame_count
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    candidate.process = process;
    candidate.data_frame_count = (uint32_t)data_physical_address_count;
    micros_frame_ownership_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_vm_release_process_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct micros_frame_vm_process_release_plan *plan
)
{
    size_t release_count = plan->data_frame_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;

    for (size_t index = 0U; index < plan->data_frame_count; ++index) {
        uint64_t frame_index = plan->data_frame_indices[index];

        micros_frame_ownership_index_remove_prevalidated(ownership, frame_index);
        micros_frame_ownership_allocator_mark_free(ownership->allocator, frame_index);
        ownership->owners[frame_index] = (struct micros_frame_owner){0, 0, 0, 0};
        ownership->handoff_targets[frame_index] = MICROS_FRAME_HANDOFF_NONE;
    }
    for (size_t index = 0U; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        uint64_t frame_index = plan->table_frame_indices[index];

        micros_frame_ownership_index_remove_prevalidated(ownership, frame_index);
        micros_frame_ownership_allocator_mark_free(ownership->allocator, frame_index);
        ownership->owners[frame_index] = (struct micros_frame_owner){0, 0, 0, 0};
        ownership->handoff_targets[frame_index] = MICROS_FRAME_HANDOFF_NONE;
    }
    ownership->allocator->free_frame_count += release_count;
    ownership->owned_frame_count -= release_count;
    ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED] -= plan->data_frame_count;
    ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE] -=
        MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
}

enum micros_frame_ownership_error
micros_frame_ownership_vm_rebind_process_preflight(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle from_process,
    struct micros_process_handle to_process,
    uint32_t expected_to_frame_count,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_process_rebind_plan *plan
)
{
    struct micros_frame_vm_process_rebind_plan candidate;
    enum micros_frame_ownership_error error;

    if (plan == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    if (
        !micros_frame_process_handle_is_valid(from_process)
        || !micros_frame_process_handle_is_valid(to_process)
        || from_process.slot == to_process.slot
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_OWNER;
    }
    micros_frame_ownership_clear_bytes(&candidate, sizeof(candidate));
    error = micros_frame_ownership_vm_process_set_preflight(
        ownership,
        from_process,
        data_physical_addresses,
        data_physical_address_count,
        table_physical_addresses,
        MICROS_FRAME_OWNER_VM_WIRED,
        MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE,
        candidate.data_frame_indices,
        candidate.table_frame_indices
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (
        ownership->process_frames[to_process.slot].count != expected_to_frame_count
        || (expected_to_frame_count == 0U
            ? ownership->process_frames[to_process.slot].head != 0U
            : ownership->process_frames[to_process.slot].head == 0U
                || ownership->process_frames[to_process.slot].head
                    > ownership->managed_frame_count)
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION;
    }
    candidate.from_process = from_process;
    candidate.to_process = to_process;
    candidate.data_frame_count = (uint32_t)data_physical_address_count;
    micros_frame_ownership_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_vm_rebind_process_commit_prevalidated(
    struct micros_frame_ownership *ownership,
    const struct micros_frame_vm_process_rebind_plan *plan
)
{
    for (size_t index = 0U; index < plan->data_frame_count; ++index) {
        uint64_t frame_index = plan->data_frame_indices[index];

        micros_frame_ownership_index_remove_prevalidated(ownership, frame_index);
        ownership->owners[frame_index] = (struct micros_frame_owner){
            .generation = plan->to_process.generation,
            .slot = plan->to_process.slot,
            .kind = MICROS_FRAME_OWNER_VM_WIRED,
            .reserved = 0,
        };
        micros_frame_ownership_index_insert_prevalidated(ownership, frame_index);
    }
    for (size_t index = 0U; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        uint64_t frame_index = plan->table_frame_indices[index];

        micros_frame_ownership_index_remove_prevalidated(ownership, frame_index);
        ownership->owners[frame_index] = (struct micros_frame_owner){
            .generation = plan->to_process.generation,
            .slot = plan->to_process.slot,
            .kind = MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE,
            .reserved = 0,
        };
        micros_frame_ownership_index_insert_prevalidated(ownership, frame_index);
    }
}
