#include "kernel/tests/memory/frame_ownership_test_internal.h"

bool frame_ownership_test_verify_handoff_rejections(
    struct micros_frame_ownership_test_context *context
)
{
    size_t kind;

    context->owned_before = context->ledger->owned_frame_count;
    for (kind = 0; kind < FRAME_OWNER_KIND_COUNT; ++kind) {
        context->counts_before[kind] =
            context->ledger->owner_counts[kind];
    }
    return (
        frame_ownership_runtime_prepare_handoff(
            context->replacement_user_frame,
            context->second_user,
            FRAME_HANDOFF_VM_WIRED
        ) == FRAME_OWNERSHIP_ERROR_WRONG_OWNER
        && frame_ownership_test_frame_state_matches(
            context->ledger,
            context->replacement_user_index,
            context->replacement_user,
            FRAME_HANDOFF_NONE,
            context->owned_before,
            context->counts_before
        )
        && frame_ownership_runtime_prepare_handoff(
            context->replacement_table_frame,
            context->replacement_table,
            FRAME_HANDOFF_VM_WIRED
        ) == FRAME_OWNERSHIP_ERROR_TRANSITION
        && frame_ownership_test_frame_state_matches(
            context->ledger,
            context->replacement_table_index,
            context->replacement_table,
            FRAME_HANDOFF_NONE,
            context->owned_before,
            context->counts_before
        )
    );
}

bool frame_ownership_test_commit_handoff(
    struct micros_frame_ownership_test_context *context
)
{
    if (
        frame_ownership_runtime_prepare_handoff(
            context->replacement_user_frame,
            context->replacement_user,
            FRAME_HANDOFF_VM_WIRED
        ) != FRAME_OWNERSHIP_OK
        || frame_ownership_runtime_prepare_handoff(
            context->second_user_frame,
            context->second_user,
            FRAME_HANDOFF_VM_TRANSFERABLE
        ) != FRAME_OWNERSHIP_OK
        || frame_ownership_runtime_validate(context->objects)
            != FRAME_OWNERSHIP_OK
    ) {
        return false;
    }

    frame_ownership_test_copy_bytes(
        &context->substitute_state_snapshot,
        &context->substitute_objects,
        sizeof(context->substitute_state_snapshot)
    );
    return (
        frame_ownership_test_snapshot_runtime_state(context)
        && frame_ownership_runtime_complete_handoff(
            &context->substitute_objects
        ) == FRAME_OWNERSHIP_ERROR_ARGUMENT
        && frame_ownership_test_runtime_state_matches_snapshot(
            context
        )
        && frame_ownership_test_bytes_equal(
            &context->substitute_objects,
            &context->substitute_state_snapshot,
            sizeof(context->substitute_objects)
        )
        && frame_ownership_runtime_complete_handoff(
            context->objects
        ) == FRAME_OWNERSHIP_OK
    );
}

static bool handoff_frame_owners_are_exact(
    struct micros_frame_ownership_test_context *context
)
{
    return (
        frame_ownership_lookup(
            context->ledger,
            context->replacement_table_frame,
            &context->observed
        ) == FRAME_OWNERSHIP_OK
        && micros_frame_ownership_test_owners_equal(
            context->observed,
            context->replacement_table
        )
        && frame_ownership_lookup(
            context->ledger,
            context->second_table_frame,
            &context->observed
        ) == FRAME_OWNERSHIP_OK
        && micros_frame_ownership_test_owners_equal(
            context->observed,
            context->second_table
        )
        && frame_ownership_lookup(
            context->ledger,
            context->replacement_user_frame,
            &context->observed
        ) == FRAME_OWNERSHIP_OK
        && micros_frame_ownership_test_owners_equal(
            context->observed,
            (struct frame_owner){
                context->replacement_process.generation,
                context->replacement_process.slot,
                FRAME_OWNER_VM_WIRED,
                0,
            }
        )
        && frame_ownership_lookup(
            context->ledger,
            context->second_user_frame,
            &context->observed
        ) == FRAME_OWNERSHIP_OK
        && micros_frame_ownership_test_owners_equal(
            context->observed,
            (struct frame_owner){
                0,
                0,
                FRAME_OWNER_VM_TRANSFERABLE,
                0,
            }
        )
    );
}

bool frame_ownership_test_verify_handoff_state(
    struct micros_frame_ownership_test_context *context
)
{
    return (
        handoff_frame_owners_are_exact(context)
        && context->ledger->phase
            == FRAME_OWNERSHIP_PHASE_HANDED_OFF
        && context->ledger->handoff_targets[
            context->replacement_table_index
        ] == FRAME_HANDOFF_NONE
        && context->ledger->handoff_targets[
            context->replacement_user_index
        ] == FRAME_HANDOFF_NONE
        && context->ledger->handoff_targets[
            context->second_table_index
        ] == FRAME_HANDOFF_NONE
        && context->ledger->handoff_targets[
            context->second_user_index
        ] == FRAME_HANDOFF_NONE
        && context->address_space->table_count
            == context->baseline_table_count
        && context->ledger->owner_counts[
            FRAME_OWNER_KERNEL_PAGE_TABLE
        ] == context->baseline_table_count
        && context->ledger->owner_counts[
            FRAME_OWNER_PROCESS_PAGE_TABLE
        ] == 2
        && context->ledger->owner_counts[
            FRAME_OWNER_VM_WIRED
        ] == 1
        && context->ledger->owner_counts[
            FRAME_OWNER_VM_TRANSFERABLE
        ] == 1
        && context->ledger->owned_frame_count
            == context->baseline_table_count + 4
    );
}

static bool sealed_frame_mutations_are_rejected(
    struct micros_frame_ownership_test_context *context
)
{
    context->unchanged = UINT64_C(0xfeedfacefeedface);
    if (
        !frame_ownership_test_snapshot_runtime_state(context)
        || frame_ownership_runtime_allocate(
            context->replacement_user,
            &context->unchanged
        ) != FRAME_OWNERSHIP_ERROR_PHASE
        || context->unchanged != UINT64_C(0xfeedfacefeedface)
        || !frame_ownership_test_runtime_state_matches_snapshot(
            context
        )
    ) {
        return false;
    }
    if (
        !frame_ownership_test_snapshot_runtime_state(context)
        || frame_ownership_runtime_release(
            context->replacement_table,
            context->replacement_table_frame
        ) != FRAME_OWNERSHIP_ERROR_PHASE
        || !frame_ownership_test_runtime_state_matches_snapshot(
            context
        )
    ) {
        return false;
    }
    return (
        frame_ownership_test_snapshot_runtime_state(context)
        && frame_ownership_runtime_prepare_handoff(
            context->replacement_table_frame,
            context->replacement_table,
            FRAME_HANDOFF_NONE
        ) == FRAME_OWNERSHIP_ERROR_PHASE
        && frame_ownership_test_runtime_state_matches_snapshot(
            context
        )
    );
}

static bool sealed_handoff_and_process_release_are_rejected(
    struct micros_frame_ownership_test_context *context
)
{
    if (
        !frame_ownership_test_snapshot_runtime_state(context)
        || frame_ownership_runtime_complete_handoff(
            context->objects
        ) != FRAME_OWNERSHIP_ERROR_PHASE
        || !frame_ownership_test_runtime_state_matches_snapshot(
            context
        )
    ) {
        return false;
    }
    if (
        !frame_ownership_test_snapshot_runtime_state(context)
        || frame_ownership_runtime_release_process(
            context->objects,
            context->replacement_process
        ) != KERNEL_OBJECT_ERROR_STATE
        || !frame_ownership_test_runtime_state_matches_snapshot(
            context
        )
    ) {
        return false;
    }
    return (
        frame_ownership_test_snapshot_runtime_state(context)
        && frame_ownership_runtime_release_process(
            context->objects,
            context->second_process
        ) == KERNEL_OBJECT_ERROR_STATE
        && frame_ownership_test_runtime_state_matches_snapshot(
            context
        )
    );
}

bool frame_ownership_test_verify_sealed_rejections(
    struct micros_frame_ownership_test_context *context
)
{
    return (
        sealed_frame_mutations_are_rejected(context)
        && sealed_handoff_and_process_release_are_rejected(context)
    );
}

bool frame_ownership_test_verify_final_state(
    struct micros_frame_ownership_test_context *context
)
{
    return (
        kernel_objects_validate(context->objects)
            == KERNEL_OBJECT_OK
        && frame_ownership_runtime_validate(context->objects)
            == FRAME_OWNERSHIP_OK
    );
}
