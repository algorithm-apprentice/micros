#include "frame_ownership_test_internal.h"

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
        enum frame_ownership_error actual_error = (expression); \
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
static bool expect_handoff_plan_failure(
    struct frame_ownership_test_context *context,
    uint64_t physical_address,
    struct frame_owner expected_owner,
    enum frame_handoff_target target,
    enum frame_ownership_error expected_error
)
{
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        expected_error,
        frame_ownership_prepare_handoff(
            &context->ownership,
            physical_address,
            expected_owner,
            target
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    return true;
}

static bool expect_handoff_completion_failure(
    struct frame_ownership_test_context *context,
    enum frame_ownership_error expected_error
)
{
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        expected_error,
        frame_ownership_complete_handoff(&context->ownership)
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    return true;
}

static bool expect_wired_set_failure(
    struct frame_ownership_test_context *context,
    size_t word_count,
    enum frame_ownership_error expected_error
)
{
    struct frame_selection *selection = frame_ownership_test_selection_input(context);

    if (word_count != FRAME_ALLOCATOR_BITMAP_WORDS) {
        selection->word_count = FRAME_ALLOCATOR_BITMAP_WORDS + 1;
    }
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        expected_error,
        frame_ownership_prepare_wired_process_user_set(
            &context->ownership,
            selection
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    return true;
}

struct handoff_fixture {
    struct frame_owner process_table;
    struct frame_owner process_user_one;
    struct frame_owner process_user_two;
    struct frame_owner retained;
    struct frame_owner temporary;
    uint64_t frames[5];
};

static bool initialize_handoff_fixture(
    struct frame_ownership_test_context *context,
    struct handoff_fixture *fixture
)
{
    fixture->process_table = frame_ownership_test_raw_process_owner(
        FRAME_OWNER_PROCESS_PAGE_TABLE,
        1,
        2
    );
    fixture->process_user_one = frame_ownership_test_raw_process_owner(
        FRAME_OWNER_PROCESS_USER,
        1,
        2
    );
    fixture->process_user_two = frame_ownership_test_raw_process_owner(
        FRAME_OWNER_PROCESS_USER,
        2,
        1
    );
    fixture->retained = frame_ownership_test_raw_kernel_owner(
        FRAME_OWNER_KERNEL_RETAINED
    );
    fixture->temporary = frame_ownership_test_raw_kernel_owner(
        FRAME_OWNER_KERNEL_TEMPORARY
    );

    EXPECT_TRUE(frame_ownership_test_initialize_fixture(context, TEST_FRAME_COUNT));
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->process_table,
            &fixture->frames[0]
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->process_user_one,
            &fixture->frames[1]
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->process_user_two,
            &fixture->frames[2]
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->retained,
            &fixture->frames[3]
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->temporary,
            &fixture->frames[4]
        )
    );
    return true;
}

static bool forbidden_handoff_plans_are_rejected(
    struct frame_ownership_test_context *context,
    const struct handoff_fixture *fixture
)
{
    EXPECT_TRUE(
        expect_handoff_plan_failure(
            context,
            fixture->frames[0],
            fixture->process_table,
            FRAME_HANDOFF_VM_WIRED,
            FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );
    EXPECT_TRUE(
        expect_handoff_plan_failure(
            context,
            fixture->frames[0],
            fixture->process_table,
            FRAME_HANDOFF_VM_TRANSFERABLE,
            FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );
    EXPECT_TRUE(
        expect_handoff_plan_failure(
            context,
            fixture->frames[4],
            fixture->temporary,
            FRAME_HANDOFF_VM_WIRED,
            FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );
    EXPECT_TRUE(
        expect_handoff_plan_failure(
            context,
            fixture->frames[4],
            fixture->temporary,
            FRAME_HANDOFF_VM_TRANSFERABLE,
            FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );
    EXPECT_TRUE(
        expect_handoff_plan_failure(
            context,
            fixture->frames[3],
            fixture->retained,
            FRAME_HANDOFF_VM_WIRED,
            FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );
    EXPECT_TRUE(
        expect_handoff_plan_failure(
            context,
            fixture->frames[1],
            fixture->process_user_two,
            FRAME_HANDOFF_VM_WIRED,
            FRAME_OWNERSHIP_ERROR_WRONG_OWNER
        )
    );
    EXPECT_TRUE(
        expect_handoff_plan_failure(
            context,
            TEST_BASE + (5 * FRAME_SIZE),
        fixture->process_user_one,
            FRAME_HANDOFF_VM_WIRED,
            FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED
        )
    );
    EXPECT_TRUE(
        expect_handoff_plan_failure(
        context,
        fixture->frames[1],
        fixture->process_user_one,
        (enum frame_handoff_target)
            FRAME_HANDOFF_TARGET_COUNT,
        FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );
    return true;
}

static bool incomplete_handoff_is_rejected(
    struct frame_ownership_test_context *context,
    const struct handoff_fixture *fixture
)
{
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_prepare_handoff(
        &context->ownership,
        fixture->frames[1],
        fixture->process_user_one,
        FRAME_HANDOFF_VM_WIRED
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_prepare_handoff(
            &context->ownership,
            fixture->frames[3],
            fixture->retained,
            FRAME_HANDOFF_VM_TRANSFERABLE
        )
    );
    EXPECT_TRUE(
        expect_handoff_completion_failure(
            context,
            FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );

    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_release(
            &context->ownership,
            fixture->temporary,
            fixture->frames[4]
        )
    );
    EXPECT_TRUE(
        expect_handoff_completion_failure(
            context,
            FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );
    return true;
}

static bool complete_handoff_plan(
    struct frame_ownership_test_context *context,
    const struct handoff_fixture *fixture
)
{
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_prepare_handoff(
            &context->ownership,
            fixture->frames[2],
            fixture->process_user_two,
            FRAME_HANDOFF_VM_TRANSFERABLE
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_prepare_handoff(
            &context->ownership,
            fixture->frames[1],
            fixture->process_user_one,
            FRAME_HANDOFF_NONE
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_prepare_handoff(
            &context->ownership,
            fixture->frames[1],
            fixture->process_user_one,
            FRAME_HANDOFF_VM_WIRED
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_complete_handoff(&context->ownership)
    );
    EXPECT_TRUE(
        context->ownership.phase == FRAME_OWNERSHIP_PHASE_HANDED_OFF
    );
    return true;
}

static bool completed_handoff_frame_owners_are_exact(
    struct frame_ownership_test_context *context,
    const struct handoff_fixture *fixture
)
{
    struct frame_owner observed;

    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_lookup(
            &context->ownership,
            fixture->frames[0],
            &observed
        )
    );
    EXPECT_TRUE(
        frame_ownership_test_owners_equal(
            observed,
            fixture->process_table
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_lookup(
            &context->ownership,
            fixture->frames[1],
            &observed
        )
    );
    EXPECT_TRUE(
        frame_ownership_test_owners_equal(
            observed,
            frame_ownership_test_raw_process_owner(
                FRAME_OWNER_VM_WIRED,
                1,
                2
            )
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_lookup(
            &context->ownership,
            fixture->frames[2],
            &observed
        )
    );
    EXPECT_TRUE(
        frame_ownership_test_owners_equal(
            observed,
            frame_ownership_test_raw_kernel_owner(
                FRAME_OWNER_VM_TRANSFERABLE
            )
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_lookup(
            &context->ownership,
            fixture->frames[3],
            &observed
        )
    );
    EXPECT_TRUE(
        frame_ownership_test_owners_equal(
            observed,
            frame_ownership_test_raw_kernel_owner(
                FRAME_OWNER_VM_TRANSFERABLE
            )
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_lookup(
            &context->ownership,
            fixture->frames[4],
            &observed
        )
    );
    EXPECT_TRUE(
        frame_ownership_test_owners_equal(
            observed,
            frame_ownership_test_raw_kernel_owner(FRAME_OWNER_FREE)
        )
    );
    return true;
}

static bool completed_handoff_counts_are_exact(
    struct frame_ownership_test_context *context
)
{
    uint64_t count = UINT64_MAX;
    uint64_t expected_counts[FRAME_OWNER_KIND_COUNT] = {0};
    size_t index;

    for (index = 0; index < TEST_FRAME_COUNT; ++index) {
        EXPECT_TRUE(
            context->ownership.handoff_targets[index]
                == FRAME_HANDOFF_NONE
        );
    }
    expected_counts[FRAME_OWNER_PROCESS_PAGE_TABLE] = 1;
    expected_counts[FRAME_OWNER_VM_WIRED] = 1;
    expected_counts[FRAME_OWNER_VM_TRANSFERABLE] = 2;
    EXPECT_TRUE(context->ownership.owned_frame_count == 4);
    EXPECT_TRUE(context->allocator.free_frame_count == TEST_FRAME_COUNT - 4);
    for (
        index = 0;
        index < FRAME_OWNER_KIND_COUNT;
        ++index
    ) {
        EXPECT_TRUE(
            context->ownership.owner_counts[index] == expected_counts[index]
        );
    }
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_count_process(
            &context->ownership,
            (struct micros_process_handle){1, 2},
            &count
        )
    );
    EXPECT_TRUE(count == 2);
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_count_process(
            &context->ownership,
            (struct micros_process_handle){2, 1},
            &count
        )
    );
    EXPECT_TRUE(count == 0);
    return true;
}

static bool post_handoff_bootstrap_operations_are_rejected(
    struct frame_ownership_test_context *context,
    const struct handoff_fixture *fixture
)
{
    uint64_t unchanged = UINT64_C(0xa5a5a5a5a5a5a5a5);

    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        FRAME_OWNERSHIP_ERROR_PHASE,
        frame_ownership_allocate(
            &context->ownership,
            fixture->temporary,
            &unchanged
        )
    );
    EXPECT_TRUE(unchanged == UINT64_C(0xa5a5a5a5a5a5a5a5));
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        FRAME_OWNERSHIP_ERROR_PHASE,
        frame_ownership_release(
            &context->ownership,
            fixture->process_table,
            fixture->frames[0]
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    EXPECT_TRUE(
        expect_handoff_plan_failure(
            context,
            fixture->frames[0],
            fixture->process_table,
            FRAME_HANDOFF_NONE,
            FRAME_OWNERSHIP_ERROR_PHASE
        )
    );
    EXPECT_TRUE(
        expect_handoff_completion_failure(
            context,
            FRAME_OWNERSHIP_ERROR_PHASE
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_validate(&context->ownership)
    );
    return true;
}

bool frame_ownership_test_stages_and_atomically_commits_handoff(
    struct frame_ownership_test_context *context
)
{
    struct handoff_fixture fixture;

    return (
        initialize_handoff_fixture(context, &fixture)
        && forbidden_handoff_plans_are_rejected(context, &fixture)
        && incomplete_handoff_is_rejected(context, &fixture)
        && complete_handoff_plan(context, &fixture)
        && completed_handoff_frame_owners_are_exact(context, &fixture)
        && completed_handoff_counts_are_exact(context)
        && post_handoff_bootstrap_operations_are_rejected(
            context,
            &fixture
        )
    );
}

struct wired_set_fixture {
    struct frame_owner process_user_one;
    struct frame_owner process_user_two;
    struct frame_owner process_table;
    struct frame_owner retained;
    uint64_t frames[4];
};

static bool initialize_wired_set_fixture(
    struct frame_ownership_test_context *context,
    struct wired_set_fixture *fixture
)
{
    fixture->process_user_one = frame_ownership_test_raw_process_owner(
        FRAME_OWNER_PROCESS_USER,
        1,
        2
    );
    fixture->process_user_two = frame_ownership_test_raw_process_owner(
        FRAME_OWNER_PROCESS_USER,
        2,
        3
    );
    fixture->process_table = frame_ownership_test_raw_process_owner(
        FRAME_OWNER_PROCESS_PAGE_TABLE,
        1,
        2
    );
    fixture->retained = frame_ownership_test_raw_kernel_owner(
        FRAME_OWNER_KERNEL_RETAINED
    );

    EXPECT_TRUE(frame_ownership_test_initialize_fixture(context, TEST_FRAME_COUNT));
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->process_user_one,
            &fixture->frames[0]
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->process_user_two,
            &fixture->frames[1]
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->process_table,
            &fixture->frames[2]
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_allocate(
            &context->ownership,
            fixture->retained,
            &fixture->frames[3]
        )
    );
    return true;
}

static bool invalid_wired_sets_are_rejected(
    struct frame_ownership_test_context *context
)
{
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        FRAME_OWNERSHIP_ERROR_ARGUMENT,
        frame_ownership_prepare_wired_process_user_set(
            &context->ownership,
            NULL
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    frame_ownership_test_clear_release_bitmap(context);
    frame_ownership_test_select_release_index(context, 0);
    EXPECT_TRUE(
        expect_wired_set_failure(
            context,
            FRAME_ALLOCATOR_BITMAP_WORDS,
            FRAME_OWNERSHIP_ERROR_WRONG_OWNER
        )
    );
    frame_ownership_test_select_release_index(context, 1);
    frame_ownership_test_select_release_index(context, 2);
    EXPECT_TRUE(
        expect_wired_set_failure(
            context,
            FRAME_ALLOCATOR_BITMAP_WORDS,
            FRAME_OWNERSHIP_ERROR_WRONG_OWNER
        )
    );
    frame_ownership_test_clear_release_bitmap(context);
    frame_ownership_test_select_release_index(context, 0);
    frame_ownership_test_select_release_index(context, 1);
    frame_ownership_test_select_release_index(context, 4);
    EXPECT_TRUE(
        expect_wired_set_failure(
            context,
            FRAME_ALLOCATOR_BITMAP_WORDS,
            FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED
        )
    );
    frame_ownership_test_clear_release_bitmap(context);
    frame_ownership_test_select_release_index(context, 0);
    frame_ownership_test_select_release_index(context, 1);
    frame_ownership_test_select_release_index(context, TEST_FRAME_COUNT);
    EXPECT_TRUE(
        expect_wired_set_failure(
            context,
            FRAME_ALLOCATOR_BITMAP_WORDS,
            FRAME_OWNERSHIP_ERROR_UNMANAGED
        )
    );
    frame_ownership_test_clear_release_bitmap(context);
    frame_ownership_test_select_release_index(context, 0);
    frame_ownership_test_select_release_index(context, 1);
    EXPECT_TRUE(
        expect_wired_set_failure(
            context,
            FRAME_ALLOCATOR_BITMAP_WORDS - 1,
            FRAME_OWNERSHIP_ERROR_ARGUMENT
        )
    );
    return true;
}

static bool existing_wired_plan_is_rejected(
    struct frame_ownership_test_context *context,
    const struct wired_set_fixture *fixture
)
{
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_prepare_handoff(
            &context->ownership,
            fixture->frames[0],
            fixture->process_user_one,
            FRAME_HANDOFF_VM_TRANSFERABLE
        )
    );
    EXPECT_TRUE(
        expect_wired_set_failure(
            context,
            FRAME_ALLOCATOR_BITMAP_WORDS,
            FRAME_OWNERSHIP_ERROR_TRANSITION
        )
    );
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_prepare_handoff(
            &context->ownership,
            fixture->frames[0],
            fixture->process_user_one,
            FRAME_HANDOFF_NONE
        )
    );
    return true;
}

static bool complete_wired_set_is_staged(
    struct frame_ownership_test_context *context
)
{
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_prepare_wired_process_user_set(
            &context->ownership,
            frame_ownership_test_selection_input(context)
        )
    );
    EXPECT_TRUE(
        context->ownership.handoff_targets[0]
            == FRAME_HANDOFF_VM_WIRED
        && context->ownership.handoff_targets[1]
            == FRAME_HANDOFF_VM_WIRED
        && context->ownership.handoff_targets[2]
            == FRAME_HANDOFF_NONE
        && context->ownership.handoff_targets[3]
            == FRAME_HANDOFF_NONE
        && frame_ownership_validate(&context->ownership)
            == FRAME_OWNERSHIP_OK
    );
    return true;
}

static bool repeated_and_post_handoff_wired_sets_are_rejected(
    struct frame_ownership_test_context *context
)
{
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        FRAME_OWNERSHIP_ERROR_TRANSITION,
        frame_ownership_prepare_wired_process_user_set(
            &context->ownership,
            frame_ownership_test_selection_input(context)
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    EXPECT_ERROR(
        FRAME_OWNERSHIP_OK,
        frame_ownership_complete_handoff(&context->ownership)
    );
    frame_ownership_test_snapshot(context);
    EXPECT_ERROR(
        FRAME_OWNERSHIP_ERROR_PHASE,
        frame_ownership_prepare_wired_process_user_set(
            &context->ownership,
            frame_ownership_test_selection_input(context)
        )
    );
    EXPECT_TRUE(frame_ownership_test_snapshot_matches(context));
    return true;
}

bool frame_ownership_test_atomically_stages_complete_wired_set(
    struct frame_ownership_test_context *context
)
{
    struct wired_set_fixture fixture;

    return (
        initialize_wired_set_fixture(context, &fixture)
        && invalid_wired_sets_are_rejected(context)
        && existing_wired_plan_is_rejected(context, &fixture)
        && complete_wired_set_is_staged(context)
        && repeated_and_post_handoff_wired_sets_are_rejected(context)
    );
}
