#include "frame_ownership_test_internal.h"
#include "lib/vm/vm_keys.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>


#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

#define EXPECT_ERROR(expected, expression) \
    do { \
        enum micros_frame_ownership_error actual_error = (expression); \
        if (actual_error != (expected)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected error %d, got %d\n", \
                __FILE__, \
                __LINE__, \
                (int)(expected), \
                (int)actual_error \
            ); \
            return false; \
        } \
    } while (false)
enum {
    VM_TEST_FRAME_COUNT = MICROS_APPLICATION_RESIDENT_PAGE_MAX + 16,
};

struct vm_lifecycle_fixture {
    struct micros_process_handle process;
    uint64_t data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    uint64_t table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT];
    uint64_t rollback_frame;
};

static bool initialize_vm_lifecycle_fixture(
    struct frame_ownership_test_context *context,
    struct vm_lifecycle_fixture *fixture
)
{
    size_t index;

    fixture->process = (struct micros_process_handle){3, 5};
    fixture->rollback_frame =
        TEST_BASE
        + (
            MICROS_APPLICATION_RESIDENT_PAGE_MAX
            + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
        ) * MICROS_FRAME_SIZE;

    EXPECT_TRUE(frame_ownership_test_initialize_fixture(context, VM_TEST_FRAME_COUNT));
    for (
        index = 0;
        index < MICROS_APPLICATION_RESIDENT_PAGE_MAX;
        ++index
    ) {
        fixture->data_frames[index] =
            TEST_BASE + index * MICROS_FRAME_SIZE;
    }
    for (
        index = 0;
        index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
        ++index
    ) {
        fixture->table_frames[index] = TEST_BASE
            + (
                MICROS_APPLICATION_RESIDENT_PAGE_MAX
                + index
            ) * MICROS_FRAME_SIZE;
    }
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_complete_handoff(&context->ownership)
    );
    return true;
}

static bool claim_and_release_rollback_frame(
    struct frame_ownership_test_context *context,
    const struct vm_lifecycle_fixture *fixture
)
{
    struct micros_frame_vm_claim_plan claim;
    struct micros_frame_vm_transferable_release_plan rollback;

    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_claim_preflight(
            &context->ownership,
            fixture->rollback_frame,
            &claim
        )
    );
    micros_frame_ownership_vm_claim_commit_prevalidated(
        &context->ownership,
        &claim
    );
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_release_transferable_preflight(
            &context->ownership,
            &fixture->rollback_frame,
            1,
            &rollback
        )
    );
    micros_frame_ownership_vm_release_transferable_commit_prevalidated(
        &context->ownership,
        &rollback
    );
    return true;
}

static bool claim_vm_data_frames(
    struct frame_ownership_test_context *context,
    const struct vm_lifecycle_fixture *fixture
)
{
    struct micros_frame_vm_claim_plan claim;
    size_t index;

    for (
        index = 0;
        index < MICROS_APPLICATION_RESIDENT_PAGE_MAX;
        ++index
    ) {
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_OK,
            micros_frame_ownership_vm_claim_preflight(
                &context->ownership,
                fixture->data_frames[index],
                &claim
            )
        );
        micros_frame_ownership_vm_claim_commit_prevalidated(
            &context->ownership,
            &claim
        );
    }
    EXPECT_TRUE(
        context->allocator.free_frame_count
            == VM_TEST_FRAME_COUNT
                - MICROS_APPLICATION_RESIDENT_PAGE_MAX
        && context->ownership.owned_frame_count
            == MICROS_APPLICATION_RESIDENT_PAGE_MAX
        && context->ownership.owner_counts[
            MICROS_FRAME_OWNER_VM_TRANSFERABLE
        ] == MICROS_APPLICATION_RESIDENT_PAGE_MAX
    );
    return true;
}

static bool freeze_vm_process_frames(
    struct frame_ownership_test_context *context,
    const struct vm_lifecycle_fixture *fixture
)
{
    struct micros_frame_vm_freeze_plan freeze;

    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_freeze_preflight(
            &context->ownership,
            fixture->process,
            fixture->data_frames,
            MICROS_APPLICATION_RESIDENT_PAGE_MAX,
            fixture->table_frames,
            &freeze
        )
    );
    micros_frame_ownership_vm_freeze_commit_prevalidated(
        &context->ownership,
        &freeze
    );
    EXPECT_TRUE(
        context->allocator.free_frame_count
            == VM_TEST_FRAME_COUNT
                - MICROS_APPLICATION_RESIDENT_PAGE_MAX
                - MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
        && context->ownership.owned_frame_count
            == MICROS_APPLICATION_RESIDENT_PAGE_MAX
                + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
        && context->ownership.owner_counts[
            MICROS_FRAME_OWNER_VM_TRANSFERABLE
        ] == 0
        && context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_WIRED]
            == MICROS_APPLICATION_RESIDENT_PAGE_MAX
        && context->ownership.owner_counts[
            MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE
        ] == 4
        && micros_frame_ownership_validate(&context->ownership)
            == MICROS_FRAME_OWNERSHIP_OK
    );
    return true;
}

static bool frozen_vm_frame_owners_are_exact(
    struct frame_ownership_test_context *context,
    const struct vm_lifecycle_fixture *fixture
)
{
    struct micros_frame_owner observed;
    size_t index;

    for (
        index = 0;
        index < MICROS_APPLICATION_RESIDENT_PAGE_MAX;
        ++index
    ) {
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_OK,
            micros_frame_ownership_lookup(
                &context->ownership,
                fixture->data_frames[index],
                &observed
            )
        );
        EXPECT_TRUE(
            frame_ownership_test_owners_equal(
                observed,
                frame_ownership_test_raw_process_owner(
                    MICROS_FRAME_OWNER_VM_WIRED,
                    fixture->process.slot,
                    fixture->process.generation
                )
            )
        );
    }
    for (
        index = 0;
        index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
        ++index
    ) {
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_OK,
            micros_frame_ownership_lookup(
                &context->ownership,
                fixture->table_frames[index],
                &observed
            )
        );
        EXPECT_TRUE(
            frame_ownership_test_owners_equal(
                observed,
                frame_ownership_test_raw_process_owner(
                    MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE,
                    fixture->process.slot,
                    fixture->process.generation
                )
            )
        );
    }
    return true;
}

static bool release_vm_process_frames(
    struct frame_ownership_test_context *context,
    const struct vm_lifecycle_fixture *fixture
)
{
    struct micros_frame_vm_process_release_plan release;

    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_release_process_preflight(
            &context->ownership,
            fixture->process,
            fixture->data_frames,
            MICROS_APPLICATION_RESIDENT_PAGE_MAX,
            fixture->table_frames,
            &release
        )
    );
    micros_frame_ownership_vm_release_process_commit_prevalidated(
        &context->ownership,
        &release
    );
    EXPECT_TRUE(
        context->allocator.free_frame_count == VM_TEST_FRAME_COUNT
        && context->ownership.owned_frame_count == 0
        && micros_frame_ownership_validate(&context->ownership)
            == MICROS_FRAME_OWNERSHIP_OK
    );
    return true;
}

bool frame_ownership_test_commits_post_handoff_vm_ownership_lifecycle(
    struct frame_ownership_test_context *context
)
{
    struct vm_lifecycle_fixture fixture;

    return (
        initialize_vm_lifecycle_fixture(context, &fixture)
        && claim_and_release_rollback_frame(context, &fixture)
        && claim_vm_data_frames(context, &fixture)
        && freeze_vm_process_frames(context, &fixture)
        && frozen_vm_frame_owners_are_exact(context, &fixture)
        && release_vm_process_frames(context, &fixture)
    );
}

struct vm_atomic_fixture {
    struct micros_process_handle process;
    struct micros_process_handle wrong_process;
    uint64_t data_frames[2];
    uint64_t duplicate_frames[2];
    uint64_t table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT];
};

static bool initialize_vm_atomic_fixture(
    struct frame_ownership_test_context *context,
    struct vm_atomic_fixture *fixture
)
{
    struct micros_frame_vm_claim_plan claim;
    struct micros_frame_vm_claim_plan claim_sentinel;
    size_t index;

    fixture->process = (struct micros_process_handle){4, 7};
    fixture->wrong_process = (struct micros_process_handle){4, 8};
    fixture->data_frames[0] = TEST_BASE;
    fixture->data_frames[1] = TEST_BASE + MICROS_FRAME_SIZE;
    fixture->duplicate_frames[0] = TEST_BASE;
    fixture->duplicate_frames[1] = TEST_BASE;
    fixture->table_frames[0] =
        TEST_BASE + (2 * MICROS_FRAME_SIZE);
    fixture->table_frames[1] =
        TEST_BASE + (3 * MICROS_FRAME_SIZE);
    fixture->table_frames[2] =
        TEST_BASE + (4 * MICROS_FRAME_SIZE);
    fixture->table_frames[3] =
        TEST_BASE + (5 * MICROS_FRAME_SIZE);

    EXPECT_TRUE(frame_ownership_test_initialize_fixture(context, VM_TEST_FRAME_COUNT));
    memset(&claim_sentinel, 0xa5, sizeof(claim_sentinel));
    claim = claim_sentinel;
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_PHASE,
        micros_frame_ownership_vm_claim_preflight(
            &context->ownership,
            fixture->data_frames[0],
            &claim
        )
    );
    EXPECT_TRUE(
        memcmp(&claim, &claim_sentinel, sizeof(claim)) == 0
    );
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_complete_handoff(&context->ownership)
    );
    for (
        index = 0;
        index < sizeof(fixture->data_frames)
            / sizeof(fixture->data_frames[0]);
        ++index
    ) {
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_OK,
            micros_frame_ownership_vm_claim_preflight(
                &context->ownership,
                fixture->data_frames[index],
                &claim
            )
        );
        micros_frame_ownership_vm_claim_commit_prevalidated(
            &context->ownership,
            &claim
        );
    }
    return true;
}

static bool duplicate_transferable_release_is_rejected(
    struct frame_ownership_test_context *context,
    const struct vm_atomic_fixture *fixture
)
{
    struct micros_frame_vm_transferable_release_plan rollback;

    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION,
        micros_frame_ownership_vm_release_transferable_preflight(
            &context->ownership,
            fixture->duplicate_frames,
            2,
            &rollback
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    return true;
}

static bool duplicate_freeze_frames_are_rejected(
    struct frame_ownership_test_context *context,
    struct vm_atomic_fixture *fixture
)
{
    struct micros_frame_vm_freeze_plan freeze;

    fixture->table_frames[3] = fixture->table_frames[2];
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION,
        micros_frame_ownership_vm_freeze_preflight(
            &context->ownership,
            fixture->process,
            fixture->data_frames,
            sizeof(fixture->data_frames)
                / sizeof(fixture->data_frames[0]),
            fixture->table_frames,
            &freeze
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    fixture->table_frames[3] =
        TEST_BASE + (5 * MICROS_FRAME_SIZE);
    return true;
}

static bool wrong_process_release_is_rejected(
    struct frame_ownership_test_context *context,
    const struct vm_atomic_fixture *fixture
)
{
    struct micros_frame_vm_freeze_plan freeze;
    struct micros_frame_vm_process_release_plan release;

    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_freeze_preflight(
            &context->ownership,
            fixture->process,
            fixture->data_frames,
            sizeof(fixture->data_frames)
                / sizeof(fixture->data_frames[0]),
            fixture->table_frames,
            &freeze
        )
    );
    micros_frame_ownership_vm_freeze_commit_prevalidated(
        &context->ownership,
        &freeze
    );
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER,
        micros_frame_ownership_vm_release_process_preflight(
            &context->ownership,
            fixture->wrong_process,
            fixture->data_frames,
            sizeof(fixture->data_frames)
                / sizeof(fixture->data_frames[0]),
            fixture->table_frames,
            &release
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    return true;
}

static bool ordered_frame_failures_are_atomic(
    struct frame_ownership_test_context *context,
    const struct vm_atomic_fixture *fixture
)
{
    struct micros_frame_vm_transferable_release_plan plan, sentinel;
    struct micros_vm_key_view keys;
    enum micros_frame_ownership_error error;
    uint64_t addresses[3] = {
        fixture->table_frames[0], fixture->table_frames[0], fixture->data_frames[1] + 1,
    };

    memset(&sentinel, 0xa5, sizeof(sentinel));
    plan = sentinel;
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED,
        micros_frame_ownership_vm_release_transferable_preflight(
            &context->ownership, addresses, 3, &plan));
    EXPECT_TRUE(memcmp(&plan, &sentinel, sizeof(plan)) == 0);
    addresses[0] = fixture->data_frames[0];
    addresses[1] = fixture->data_frames[0];
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION,
        micros_frame_ownership_vm_release_transferable_preflight(
            &context->ownership, addresses, 3, &plan));
    EXPECT_TRUE(memcmp(&plan, &sentinel, sizeof(plan)) == 0);
    EXPECT_TRUE(micros_vm_keys_begin64(&keys));
    error = micros_frame_ownership_vm_release_transferable_preflight(
        &context->ownership, fixture->data_frames, 2, &plan);
    EXPECT_TRUE(micros_vm_keys_end(&keys));
    EXPECT_TRUE(error == MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT);
    EXPECT_TRUE(memcmp(&plan, &sentinel, sizeof(plan)) == 0);
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_release_transferable_preflight(
            &context->ownership, fixture->data_frames, 2, &plan));
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    return true;
}

static bool selected_reference_checks_its_index(
    struct frame_ownership_test_context *context,
    const struct vm_atomic_fixture *fixture
)
{
    struct micros_frame_reference reference, sentinel;
    struct micros_frame_owner owner;

    memset(&sentinel, 0xa5, sizeof(sentinel));
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_validate_metadata(&context->ownership));
    /* Bootstrap phase rejects VM_SHARED in both metadata header and selected_record. */
    {
        enum micros_frame_ownership_phase saved_phase = context->ownership.phase;
        struct micros_frame_owner saved_owner = context->ownership.owners[0];
        uint64_t saved_transferable =
            context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE];

        context->ownership.phase = MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP;
        context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE] =
            saved_transferable - 1;
        context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_SHARED] = 1;
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT,
            micros_frame_ownership_validate_metadata(&context->ownership)
        );
        context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_SHARED] = 0;
        context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE] =
            saved_transferable;
        context->ownership.owners[0] = (struct micros_frame_owner){
            .generation = 1, .slot = 0, .kind = MICROS_FRAME_OWNER_VM_SHARED, .reserved = 0
        };
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT,
            micros_frame_ownership_lookup_prevalidated(
                &context->ownership, fixture->data_frames[0], &reference
            )
        );
        context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE] =
            saved_transferable - 1;
        context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_SHARED_RW] = 1;
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT,
            micros_frame_ownership_validate_metadata(&context->ownership)
        );
        context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_SHARED_RW] = 0;
        context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE] =
            saved_transferable;
        context->ownership.owners[0] = (struct micros_frame_owner){
            .generation = 1, .slot = 0, .kind = MICROS_FRAME_OWNER_VM_SHARED_RW, .reserved = 0
        };
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT,
            micros_frame_ownership_lookup_prevalidated(
                &context->ownership, fixture->data_frames[0], &reference
            )
        );
        context->ownership.owners[0] = saved_owner;
        context->ownership.phase = saved_phase;
    }
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_lookup_prevalidated(&context->ownership, fixture->data_frames[0], &reference));
    EXPECT_TRUE(reference.frame_index == 0 && reference.owner.kind == MICROS_FRAME_OWNER_VM_TRANSFERABLE);
    context->ownership.owner_links[0].next = 1;
    reference = sentinel;
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_lookup(&context->ownership, fixture->data_frames[0], &owner));
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT,
        micros_frame_ownership_lookup_prevalidated(&context->ownership, fixture->data_frames[0], &reference));
    EXPECT_TRUE(memcmp(&reference, &sentinel, sizeof(reference)) == 0);
    context->ownership.owner_links[0].next = 0;
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_ERROR_UNALIGNED,
        micros_frame_ownership_lookup_prevalidated(&context->ownership, fixture->data_frames[0] + 1, &reference));
    EXPECT_TRUE(memcmp(&reference, &sentinel, sizeof(reference)) == 0);
    EXPECT_ERROR(MICROS_FRAME_OWNERSHIP_ERROR_UNMANAGED,
        micros_frame_ownership_lookup_prevalidated(&context->ownership, UINT64_MAX - 4095, &reference));
    EXPECT_TRUE(memcmp(&reference, &sentinel, sizeof(reference)) == 0);
    return true;
}

static bool rebind_vm_process_frames(
    struct frame_ownership_test_context *context,
    const struct vm_atomic_fixture *fixture
)
{
    struct micros_frame_vm_process_rebind_plan rebind;
    struct micros_frame_vm_process_release_plan release;
    struct micros_process_handle target = {
        .slot = (uint16_t)(fixture->process.slot + 1U),
        .generation = 3,
    };
    struct micros_frame_owner observed;
    uint64_t from_count = 0;
    uint64_t to_count = 0;
    size_t index;

    /* Reject same-process/same-slot rebind and wrong expected_to_frame_count. */
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_OWNER,
        micros_frame_ownership_vm_rebind_process_preflight(
            &context->ownership,
            fixture->process,
            fixture->process,
            0,
            fixture->data_frames,
            sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]),
            fixture->table_frames,
            &rebind
        )
    );
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION,
        micros_frame_ownership_vm_rebind_process_preflight(
            &context->ownership,
            fixture->process,
            target,
            1,
            fixture->data_frames,
            sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]),
            fixture->table_frames,
            &rebind
        )
    );
    /* Corrupt target.head while count==0 must be rejected. */
    context->ownership.process_frames[target.slot].head = 1;
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION,
        micros_frame_ownership_vm_rebind_process_preflight(
            &context->ownership,
            fixture->process,
            target,
            0,
            fixture->data_frames,
            sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]),
            fixture->table_frames,
            &rebind
        )
    );
    context->ownership.process_frames[target.slot].head = 0;
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));

    /* Rebind from fixture->process to target (which owns 0 frames). */
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_rebind_process_preflight(
            &context->ownership,
            fixture->process,
            target,
            0,
            fixture->data_frames,
            sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]),
            fixture->table_frames,
            &rebind
        )
    );
    micros_frame_ownership_vm_rebind_process_commit_prevalidated(
        &context->ownership,
        &rebind
    );
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_validate(&context->ownership)
    );
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_count_process(&context->ownership, fixture->process, &from_count)
    );
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_count_process(&context->ownership, target, &to_count)
    );
    EXPECT_TRUE(
        from_count == 0
        && to_count == (sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]))
            + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
    );
    for (index = 0; index < sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]); ++index) {
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_OK,
            micros_frame_ownership_lookup(&context->ownership, fixture->data_frames[index], &observed)
        );
        EXPECT_TRUE(
            frame_ownership_test_owners_equal(
                observed,
                frame_ownership_test_raw_process_owner(
                    MICROS_FRAME_OWNER_VM_WIRED,
                    target.slot,
                    target.generation
                )
            )
        );
    }
    for (index = 0; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_OK,
            micros_frame_ownership_lookup(&context->ownership, fixture->table_frames[index], &observed)
        );
        EXPECT_TRUE(
            frame_ownership_test_owners_equal(
                observed,
                frame_ownership_test_raw_process_owner(
                    MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE,
                    target.slot,
                    target.generation
                )
            )
        );
    }
    /* Release under the new owner and verify full baseline restoration. */
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_release_process_preflight(
            &context->ownership,
            target,
            fixture->data_frames,
            sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]),
            fixture->table_frames,
            &release
        )
    );
    micros_frame_ownership_vm_release_process_commit_prevalidated(
        &context->ownership,
        &release
    );
    EXPECT_TRUE(
        context->allocator.free_frame_count == VM_TEST_FRAME_COUNT
        && context->ownership.owned_frame_count == 0
        && micros_frame_ownership_validate(&context->ownership) == MICROS_FRAME_OWNERSHIP_OK
    );

    /* Fork clone allocates directly from FREE into VM_WIRED + PROCESS_PAGE_TABLE. */
    {
        struct micros_frame_vm_freeze_plan fork_clone;
        uint64_t free_before = context->allocator.free_frame_count;
        uint64_t owned_before = context->ownership.owned_frame_count;
        size_t total = (sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]))
            + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;

        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_OK,
            micros_frame_ownership_vm_fork_clone_preflight(
                &context->ownership,
                target,
                fixture->data_frames,
                sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]),
                fixture->table_frames,
                &fork_clone
            )
        );
        micros_frame_ownership_vm_fork_clone_commit_prevalidated(
            &context->ownership,
            &fork_clone
        );
        EXPECT_TRUE(
            context->allocator.free_frame_count == free_before - total
            && context->ownership.owned_frame_count == owned_before + total
            && micros_frame_ownership_validate(&context->ownership)
                == MICROS_FRAME_OWNERSHIP_OK
        );
        /* Reject fork clone when frames are already owned (non-FREE). */
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER,
            micros_frame_ownership_vm_fork_clone_preflight(
                &context->ownership,
                fixture->process,
                fixture->data_frames,
                sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]),
                fixture->table_frames,
                &fork_clone
            )
        );
        /* Release cloned frames cleanly back to baseline. */
        EXPECT_ERROR(
            MICROS_FRAME_OWNERSHIP_OK,
            micros_frame_ownership_vm_release_process_preflight(
                &context->ownership,
                target,
                fixture->data_frames,
                sizeof(fixture->data_frames) / sizeof(fixture->data_frames[0]),
                fixture->table_frames,
                &release
            )
        );
        micros_frame_ownership_vm_release_process_commit_prevalidated(
            &context->ownership,
            &release
        );
        EXPECT_TRUE(
            context->allocator.free_frame_count == VM_TEST_FRAME_COUNT
            && context->ownership.owned_frame_count == 0
            && micros_frame_ownership_validate(&context->ownership) == MICROS_FRAME_OWNERSHIP_OK
        );
    }
    return true;
}

bool frame_ownership_test_post_handoff_vm_ownership_preflight_is_atomic(
    struct frame_ownership_test_context *context
)
{
    struct vm_atomic_fixture fixture;

    return (
        initialize_vm_atomic_fixture(context, &fixture)
        && duplicate_transferable_release_is_rejected(
            context,
            &fixture
        )
        && duplicate_freeze_frames_are_rejected(context, &fixture)
        && ordered_frame_failures_are_atomic(context, &fixture)
        && selected_reference_checks_its_index(context, &fixture)
        && wrong_process_release_is_rejected(context, &fixture)
        && rebind_vm_process_frames(context, &fixture)
    );
}

bool frame_ownership_test_rotates_process_generation_preserving_counts(
    struct frame_ownership_test_context *context
)
{
    struct vm_atomic_fixture fixture;
    struct micros_frame_vm_freeze_plan freeze;
    struct micros_process_handle proc = {.slot = 7, .generation = 1};
    struct micros_process_handle rotated = {.slot = 7, .generation = 2};
    uint64_t owned_before;
    uint64_t free_before;
    uint64_t pt_before;
    uint64_t wired_before;
    uint64_t count = 0;

    if (!initialize_vm_atomic_fixture(context, &fixture)) {
        return false;
    }
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_vm_freeze_preflight(
            &context->ownership,
            proc,
            fixture.data_frames,
            sizeof(fixture.data_frames) / sizeof(fixture.data_frames[0]),
            fixture.table_frames,
            &freeze
        )
    );
    micros_frame_ownership_vm_freeze_commit_prevalidated(&context->ownership, &freeze);

    owned_before = context->ownership.owned_frame_count;
    free_before = context->allocator.free_frame_count;
    pt_before = context->ownership.owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE];
    wired_before = context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_WIRED];

    /* Non-increasing generation and wrong generation must be rejected without mutation. */
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT,
        micros_frame_ownership_rotate_process_generation(&context->ownership, proc, 1U)
    );
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT,
        micros_frame_ownership_rotate_process_generation(&context->ownership, rotated, 3U)
    );

    /* Valid generation rotation updates all table + wired frames in place with zero count drift. */
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_rotate_process_generation(&context->ownership, proc, 2U)
    );
    EXPECT_TRUE(
        context->ownership.owned_frame_count == owned_before
        && context->allocator.free_frame_count == free_before
        && context->ownership.owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE] == pt_before
        && context->ownership.owner_counts[MICROS_FRAME_OWNER_VM_WIRED] == wired_before
        && micros_frame_ownership_validate(&context->ownership) == MICROS_FRAME_OWNERSHIP_OK
    );
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_count_process(&context->ownership, proc, &count)
    );
    EXPECT_TRUE(count == 0U);
    EXPECT_ERROR(
        MICROS_FRAME_OWNERSHIP_OK,
        micros_frame_ownership_count_process(&context->ownership, rotated, &count)
    );
    EXPECT_TRUE(
        count == (sizeof(fixture.data_frames) / sizeof(fixture.data_frames[0]))
            + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT
    );
    return true;
}
