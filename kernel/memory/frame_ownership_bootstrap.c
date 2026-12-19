#include "kernel/memory/frame_ownership_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static bool owner_is_allocatable(struct frame_owner owner)
{
    if (!frame_owner_is_valid(owner)) {
        return false;
    }
    return (
        owner.kind == FRAME_OWNER_KERNEL_RETAINED
        || owner.kind == FRAME_OWNER_KERNEL_PAGE_TABLE
        || owner.kind == FRAME_OWNER_KERNEL_TEMPORARY
        || owner.kind == FRAME_OWNER_PROCESS_PAGE_TABLE
        || owner.kind == FRAME_OWNER_PROCESS_USER
    );
}
enum frame_ownership_error frame_ownership_allocate(
    struct micros_frame_ownership *ownership,
    struct frame_owner owner,
    uint64_t *physical_address
)
{
    uint64_t allocated_address;
    uint64_t frame_index;
    uint64_t saved_cursor;
    enum frame_allocator_error allocator_error;
    enum frame_ownership_error error;

    if (physical_address == NULL) {
        return FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    error = frame_ownership_require_initialized(ownership);
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (ownership->phase != FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return FRAME_OWNERSHIP_ERROR_PHASE;
    }
    if (!owner_is_allocatable(owner)) {
        return FRAME_OWNERSHIP_ERROR_OWNER;
    }
    error = frame_ownership_validate_metadata(ownership);
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }

    saved_cursor = ownership->allocator->allocation_cursor;
    allocator_error = frame_allocator_allocate(
        ownership->allocator,
        &allocated_address
    );
    if (allocator_error == FRAME_ALLOCATOR_ERROR_EXHAUSTED) {
        return FRAME_OWNERSHIP_ERROR_EXHAUSTED;
    }
    if (allocator_error != FRAME_ALLOCATOR_OK) {
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    error = frame_ownership_physical_address_to_index(
        ownership,
        allocated_address,
        &frame_index
    );
    if (
        error != FRAME_OWNERSHIP_OK
        || frame_index >= ownership->managed_frame_count
        || ownership->owners[frame_index].kind
            != FRAME_OWNER_FREE
        || !frame_owner_is_valid(ownership->owners[frame_index])
        || ownership->handoff_targets[frame_index]
            != FRAME_HANDOFF_NONE
        || ownership->owned_frame_count
            >= ownership->managed_frame_count
        || ownership->owner_counts[owner.kind]
            >= ownership->managed_frame_count
    ) {
        allocator_error = frame_allocator_release(
            ownership->allocator,
            allocated_address
        );
        if (allocator_error == FRAME_ALLOCATOR_OK) {
            ownership->allocator->allocation_cursor = saved_cursor;
        }
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }

    if (
        !frame_ownership_index_can_remove(ownership, frame_index)
        || (
            frame_owner_kind_is_process_bound(owner.kind)
            && !frame_ownership_index_can_insert(ownership, owner.slot, frame_index, 1)
        )
    ) {
        allocator_error = frame_allocator_release(ownership->allocator, allocated_address);
        if (allocator_error == FRAME_ALLOCATOR_OK) {
            ownership->allocator->allocation_cursor = saved_cursor;
        }
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    ownership->owners[frame_index] = owner;
    ownership->handoff_targets[frame_index] =
        FRAME_HANDOFF_NONE;
    if (frame_owner_kind_is_process_bound(owner.kind)) {
        frame_ownership_index_insert_prevalidated(ownership, frame_index);
    }
    ++ownership->owned_frame_count;
    ++ownership->owner_counts[owner.kind];
    *physical_address = allocated_address;
    return FRAME_OWNERSHIP_OK;
}

enum frame_ownership_error frame_ownership_release(
    struct micros_frame_ownership *ownership,
    struct frame_owner expected_owner,
    uint64_t physical_address
)
{
    struct frame_owner stored_owner;
    uint64_t frame_index;
    enum frame_allocator_error allocator_error;
    enum frame_ownership_error error;

    error = frame_ownership_require_initialized(ownership);
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (ownership->phase != FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return FRAME_OWNERSHIP_ERROR_PHASE;
    }
    if (!frame_owner_is_valid(expected_owner)) {
        return FRAME_OWNERSHIP_ERROR_OWNER;
    }
    error = frame_ownership_validate_metadata(ownership);
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = frame_ownership_physical_address_to_index(
        ownership,
        physical_address,
        &frame_index
    );
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = frame_ownership_selected_record_prevalidated(ownership, frame_index, &stored_owner);
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (stored_owner.kind == FRAME_OWNER_FREE) {
        return FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED;
    }
    if (!frame_owner_is_valid(stored_owner)) {
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    if (!frame_owner_is_equal(stored_owner, expected_owner)) {
        return FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    if (
        ownership->owned_frame_count == 0
        || ownership->owner_counts[stored_owner.kind] == 0
    ) {
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }

    if (!frame_ownership_index_can_remove(ownership, frame_index)) {
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    allocator_error = frame_allocator_release(
        ownership->allocator,
        physical_address
    );
    if (allocator_error != FRAME_ALLOCATOR_OK) {
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    frame_ownership_index_remove_prevalidated(ownership, frame_index);
    ownership->owners[frame_index] =
        (struct frame_owner){0, 0, 0, 0};
    ownership->handoff_targets[frame_index] =
        FRAME_HANDOFF_NONE;
    --ownership->owned_frame_count;
    --ownership->owner_counts[stored_owner.kind];
    return FRAME_OWNERSHIP_OK;
}
struct process_release_summary {
    uint64_t frame_count;
    uint64_t owner_counts[FRAME_OWNER_KIND_COUNT];
};

static enum frame_ownership_error
collect_process_release_summary(
    const struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const struct frame_selection *selection,
    struct process_release_summary *summary,
    uint32_t *slot_count
)
{
    struct micros_process_frame_index process_index;
    struct frame_owner owner;
    enum frame_ownership_error error;
    uint64_t frame_index;
    uint64_t word;
    size_t position;
    size_t word_index;
    unsigned bit_index;

    process_index = ownership->process_frames[process.slot];
    if (
        (process_index.head == 0) != (process_index.count == 0)
        || process_index.head > ownership->managed_frame_count
        || process_index.count > ownership->managed_frame_count
        || process_index.count > ownership->owned_frame_count
    ) {
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    for (position = 0; position < selection->word_count; ++position) {
        word_index = selection->words[position];
        word = selection->bitmap[word_index];
        for (bit_index = 0; bit_index < 64; ++bit_index) {
            if ((word & (UINT64_C(1) << bit_index)) == 0) {
                continue;
            }
            frame_index = (uint64_t)word_index * 64 + bit_index;
            error = frame_ownership_selected_record_prevalidated(ownership, frame_index, &owner);
            if (error != FRAME_OWNERSHIP_OK) {
                return error;
            }
            if (owner.kind == FRAME_OWNER_FREE) {
                return FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED;
            }
            if (
                (owner.kind != FRAME_OWNER_PROCESS_PAGE_TABLE && owner.kind != FRAME_OWNER_PROCESS_USER)
                || owner.slot != process.slot || owner.generation != process.generation
            ) {
                return FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
            }
            if (!frame_ownership_index_can_remove(ownership, frame_index)) {
                return FRAME_OWNERSHIP_ERROR_INVARIANT;
            }
            ++summary->frame_count;
            ++summary->owner_counts[owner.kind];
        }
    }
    *slot_count = process_index.count;
    return FRAME_OWNERSHIP_OK;
}

static bool process_release_counts_are_valid(
    const struct micros_frame_ownership *ownership,
    const struct process_release_summary *summary,
    uint32_t slot_count
)
{
    uint64_t owner_kind;

    if (
        summary->frame_count > slot_count
        || summary->frame_count > ownership->owned_frame_count
        || summary->frame_count
            > ownership->managed_frame_count
                - ownership->allocator->free_frame_count
    ) {
        return false;
    }
    for (
        owner_kind = 0;
        owner_kind < FRAME_OWNER_KIND_COUNT;
        ++owner_kind
    ) {
        if (
            summary->owner_counts[owner_kind]
                > ownership->owner_counts[owner_kind]
        ) {
            return false;
        }
    }
    return true;
}

static void commit_process_release(
    struct micros_frame_ownership *ownership,
    const struct frame_selection *selection,
    const struct process_release_summary *summary
)
{
    uint64_t frame_index;
    uint64_t word;
    size_t position;
    size_t word_index;
    unsigned bit_index;

    for (position = 0; position < selection->word_count; ++position) {
        word_index = selection->words[position];
        word = selection->bitmap[word_index];
        for (bit_index = 0; bit_index < 64; ++bit_index) {
            if ((word & (UINT64_C(1) << bit_index)) == 0) {
                continue;
            }
            frame_index = (uint64_t)word_index * 64 + bit_index;
            frame_ownership_index_remove_prevalidated(ownership, frame_index);
            frame_ownership_allocator_mark_free(ownership->allocator, frame_index);
            ownership->owners[frame_index] = (struct frame_owner){0, 0, 0, 0};
            ownership->handoff_targets[frame_index] = FRAME_HANDOFF_NONE;
        }
    }
    ownership->allocator->free_frame_count += summary->frame_count;
    ownership->owned_frame_count -= summary->frame_count;
    for (
        frame_index = 0;
        frame_index < FRAME_OWNER_KIND_COUNT;
        ++frame_index
    ) {
        ownership->owner_counts[frame_index] -=
            summary->owner_counts[frame_index];
    }
}

enum frame_ownership_error
frame_ownership_release_process_set(
    struct micros_frame_ownership *ownership,
    struct micros_process_handle process,
    const struct frame_selection *selection
)
{
    struct process_release_summary summary;
    uint32_t slot_count;
    enum frame_ownership_error error;

    frame_ownership_clear_bytes(&summary, sizeof(summary));
    error = frame_ownership_require_initialized(ownership);
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (ownership->phase != FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return FRAME_OWNERSHIP_ERROR_PHASE;
    }
    if (
        selection == NULL
        || selection->word_count > FRAME_ALLOCATOR_BITMAP_WORDS
        || selection->frame_count > FRAME_ALLOCATOR_MAX_MANAGED_FRAMES
        || (selection->word_count == 0) != (selection->frame_count == 0)
        || selection->word_count > selection->frame_count
    ) {
        return FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    if (!frame_process_handle_is_valid(process)) {
        return FRAME_OWNERSHIP_ERROR_OWNER;
    }
    error = frame_ownership_validate_metadata(ownership);
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = frame_ownership_check_selection(selection, ownership->managed_frame_count);
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = collect_process_release_summary(
        ownership,
        process,
        selection,
        &summary,
        &slot_count
    );
    if (error != FRAME_OWNERSHIP_OK) {
        return error;
    }
    if (!process_release_counts_are_valid(ownership, &summary, slot_count)) {
        return FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    commit_process_release(ownership, selection, &summary);
    return FRAME_OWNERSHIP_OK;
}
