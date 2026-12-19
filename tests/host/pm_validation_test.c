#include "tests/host/pm_test_internal.h"

bool test_orphaned_lifecycle_is_invalid(void)
{
    struct pm_table table;
    struct pm_process_handle init;
    struct pm_process_handle child;
    struct pm_wait_outcomes outcomes;
    uint64_t pid;

    EXPECT_TRUE(
        pm_test_initialize_running_init(&table, &init)
        && pm_test_spawn_running_child(
            &table,
            init,
            UINT32_C(0x00002001),
            &child,
            &pid
        )
        && pm_test_complete_exit(&table, child, 901, 9, &outcomes)
        && outcomes.count == 0
    );
    table.records[child.slot].load_token = 13;
    EXPECT_TRUE(
        pm_table_validate(&table) == PM_MODEL_ERROR_INVARIANT
    );
    table.records[child.slot].load_token = 0;
    table.records[child.slot].mapping_generation = 14;
    EXPECT_TRUE(
        pm_table_validate(&table) == PM_MODEL_ERROR_INVARIANT
    );
    table.records[child.slot].mapping_generation = 0;
    memset(
        &table.records[child.slot].parent,
        0,
        sizeof(table.records[child.slot].parent)
    );
    EXPECT_TRUE(
        pm_table_validate(&table)
            == PM_MODEL_ERROR_INVARIANT
    );
    return true;
}

struct failure_preservation_case {
    struct pm_table table;
    struct pm_table snapshot;
    struct pm_process_handle init;
    struct pm_process_handle child;
    struct pm_process_handle found;
    struct pm_process_handle found_sentinel;
    struct pm_exit_effects effects;
    struct pm_exit_effects effects_sentinel;
    struct pm_spawn_rollback_action rollback;
    struct pm_spawn_rollback_action rollback_sentinel;
    struct pm_wait_outcome outcome;
    struct pm_wait_outcome outcome_sentinel;
    uint64_t pid;
    uint64_t found_pid;
    uint64_t found_pid_sentinel;
};

static bool check_endpoint_identity(struct failure_preservation_case *context)
{
    EXPECT_TRUE(
        pm_test_initialize_running_init(&context->table, &context->init)
        && pm_find_running_by_endpoint(
            &context->table,
            UINT32_C(0x00001000),
            &context->found,
            &context->found_pid
        ) == PM_MODEL_OK
        && context->found.slot == context->init.slot
        && context->found.generation == context->init.generation
        && context->found_pid == 1
        && pm_begin_spawn(
            &context->table,
            context->init,
            800,
            &context->child,
            &context->pid
        )
            == PM_MODEL_OK
        && pm_spawn_reserve_kernel(&context->table, context->child, 801)
            == PM_MODEL_OK
    );

    memset(&context->found_sentinel, 0xa5, sizeof(context->found_sentinel));
    context->found = context->found_sentinel;
    context->found_pid = context->found_pid_sentinel;
    EXPECT_TRUE(
        pm_find_running_by_endpoint(
            &context->table,
            UINT32_C(0x00002001),
            &context->found,
            &context->found_pid
        ) == PM_MODEL_ERROR_STALE
        && memcmp(&context->found, &context->found_sentinel, sizeof(context->found)) == 0
        && context->found_pid == context->found_pid_sentinel
    );
    return true;
}

static bool check_spawn_failure_preservation(struct failure_preservation_case *context)
{
    context->snapshot = context->table;
    memset(&context->rollback_sentinel, 0xa5, sizeof(context->rollback_sentinel));
    context->rollback = context->rollback_sentinel;
    EXPECT_TRUE(
        pm_spawn_rollback_begin(
            &context->table,
            context->child,
            PM_SPAWN_VFS_IMAGE_PREPARED,
            800,
            false,
            &context->rollback
        ) == PM_MODEL_ERROR_STATE
        && memcmp(
            &context->rollback,
            &context->rollback_sentinel,
            sizeof(context->rollback)
        ) == 0
        && memcmp(&context->table, &context->snapshot, sizeof(context->table)) == 0
    );
    EXPECT_TRUE(
        pm_spawn_prepare_image(&context->table, context->child, 0)
            == PM_MODEL_ERROR_ARGUMENT
        && memcmp(&context->table, &context->snapshot, sizeof(context->table)) == 0
    );
    EXPECT_TRUE(
        pm_spawn_prepare_image(&context->table, context->child, 802)
            == PM_MODEL_OK
        && pm_spawn_freeze_mappings(
            &context->table,
            context->child,
            803,
            804
        ) == PM_MODEL_OK
        && pm_spawn_prepare_descriptors(&context->table, context->child, 805)
            == PM_MODEL_OK
    );
    context->snapshot = context->table;
    EXPECT_TRUE(
        pm_spawn_prepare_execution(&context->table, context->child, 806, 1)
            == PM_MODEL_ERROR_ARGUMENT
        && memcmp(&context->table, &context->snapshot, sizeof(context->table)) == 0
        && pm_spawn_prepare_execution(
            &context->table,
            context->child,
            806,
            UINT32_C(0x00001000)
        ) == PM_MODEL_ERROR_ARGUMENT
        && memcmp(&context->table, &context->snapshot, sizeof(context->table)) == 0
    );

    return true;
}

static bool check_exit_wait_failure_preservation(
    struct failure_preservation_case *context
)
{
    memset(&context->effects_sentinel, 0xa5, sizeof(context->effects_sentinel));
    context->effects = context->effects_sentinel;
    EXPECT_TRUE(
        pm_exit_begin(
            &context->table,
            context->init,
            802,
            PM_EXIT_NORMAL,
            0,
            &context->effects
        ) == PM_MODEL_ERROR_INVARIANT
        && memcmp(&context->effects, &context->effects_sentinel, sizeof(context->effects)) == 0
        && memcmp(&context->table, &context->snapshot, sizeof(context->table)) == 0
    );

    memset(&context->outcome_sentinel, 0xa5, sizeof(context->outcome_sentinel));
    context->outcome = context->outcome_sentinel;
    EXPECT_TRUE(
        pm_wait_begin(
            &context->table,
            context->init,
            0,
            UINT32_C(0x100),
            803,
            &context->outcome
        ) == PM_MODEL_ERROR_ARGUMENT
        && memcmp(&context->outcome, &context->outcome_sentinel, sizeof(context->outcome)) == 0
        && memcmp(&context->table, &context->snapshot, sizeof(context->table)) == 0
        && pm_table_validate(&context->table) == PM_MODEL_OK
    );
    return true;
}

bool test_endpoint_lookup_and_failure_preservation(void)
{
    struct failure_preservation_case context;

    context.found_pid_sentinel = UINT64_C(0xa5a5a5a5a5a5a5a5);
    return (
        check_endpoint_identity(&context)
        && check_spawn_failure_preservation(&context)
        && check_exit_wait_failure_preservation(&context)
    );
}

bool test_selected_metadata_and_index_guards(void)
{
    struct pm_table table, baseline, before;
    struct pm_process_handle init, child, found, sentinel;
    uint64_t pid, found_pid;

    EXPECT_TRUE(pm_test_initialize_running_init(&table, &init)
                && pm_test_spawn_running_child(&table, init, UINT32_C(0x302f), &child, &pid)
                && child.slot == 1 && table.endpoint_owners[47] == 2);
    baseline = table;
    memset(&sentinel, 0xa5, sizeof(sentinel));
    for (unsigned mutation = 0; mutation < 9; ++mutation) {
        enum pm_model_error expected = PM_MODEL_ERROR_INVARIANT;

        table = baseline;
        switch (mutation) {
        case 0: table.endpoint_owners[47] = 0; expected = PM_MODEL_ERROR_STALE; break;
        case 1: table.endpoint_owners[47] = 65; break;
        case 2: table.endpoint_owners[47] = 1; break;
        case 3: table.endpoint_owners[47] = 64; break;
        case 4: table.records[child.slot].endpoint = UINT32_C(0x302e); break;
        case 5: table.allocation_origin = 64; break;
        case 6: table.allocation_origin = UINT64_MAX; break;
        case 7: table.reaper.slot = 64; break;
        default: table.records[child.slot].parent.slot = 64; break;
        }
        before = table;
        found = sentinel;
        found_pid = UINT64_MAX;
        EXPECT_TRUE(pm_find_running_by_endpoint(&table, UINT32_C(0x302f), &found, &found_pid) == expected
                    && memcmp(&found, &sentinel, sizeof(found)) == 0 && found_pid == UINT64_MAX
                    && memcmp(&table, &before, sizeof(table)) == 0
                    && pm_table_validate(&table) == PM_MODEL_ERROR_INVARIANT);
    }
    for (unsigned mutation = 0; mutation < 2; ++mutation) {
        table = baseline;
        if (mutation == 0) {
            table.records[63].reserved1 = 1;
        } else {
            table.endpoint_owners[46] = 65;
        }
        before = table;
        EXPECT_TRUE(pm_find_running_by_endpoint(&table, UINT32_C(0x302f), &found, &found_pid)
                        == PM_MODEL_OK
                    && pm_test_handles_equal(found, child) && found_pid == pid
                    && memcmp(&table, &before, sizeof(table)) == 0
                    && pm_table_validate(&table) == PM_MODEL_ERROR_INVARIANT);
    }
    return true;
}

bool test_spawning_index_and_endpoint_conflicts(void)
{
    struct pm_table table, before;
    struct pm_process_handle init, running, child;
    uint64_t pid, reply = UINT64_MAX;

    EXPECT_TRUE(pm_test_initialize_running_init(&table, &init)
                && pm_test_spawn_running_child(&table, init, UINT32_C(0x202f), &running, &pid)
                && pm_begin_spawn(&table, init, 101, &child, &pid) == PM_MODEL_OK
                && pm_test_handles_equal(table.spawning, child));
    table.spawning.generation++;
    before = table;
    EXPECT_TRUE(pm_spawn_reserve_kernel(&table, child, 11) == PM_MODEL_ERROR_INVARIANT
                && memcmp(&table, &before, sizeof(table)) == 0);
    table.spawning = child;
    struct pm_process_record reserved = table.records[child.slot];

    table.records[child.slot].init_candidate = true;
    table.records[child.slot].pid = 1;
    table.records[child.slot].parent = (struct pm_process_handle){0, 0, 0};
    table.records[child.slot].spawn.parent_reply_token = 0;
    before = table;
    EXPECT_TRUE(pm_table_validate_metadata(&table) == PM_MODEL_ERROR_INVARIANT
                && pm_spawn_reserve_kernel(&table, child, 11) == PM_MODEL_ERROR_INVARIANT
                && memcmp(&table, &before, sizeof(table)) == 0);
    table.records[child.slot] = reserved;
    EXPECT_TRUE(pm_test_advance_to_stage(&table, child, PM_SPAWN_VFS_DESCRIPTORS_PREPARED));
    before = table;
    EXPECT_TRUE(pm_spawn_prepare_execution(&table, child, 16, UINT32_C(0x302f))
                    == PM_MODEL_ERROR_ARGUMENT
                && memcmp(&table, &before, sizeof(table)) == 0);
    table.endpoint_owners[48] = 65;
    before = table;
    EXPECT_TRUE(pm_spawn_prepare_execution(&table, child, 16, UINT32_C(0x3030))
                    == PM_MODEL_ERROR_INVARIANT
                && memcmp(&table, &before, sizeof(table)) == 0);
    table.endpoint_owners[48] = 0;
    EXPECT_TRUE(pm_spawn_prepare_execution(&table, child, 16, UINT32_C(0x3030)) == PM_MODEL_OK
                && pm_spawn_commit_hidden(&table, child, 17) == PM_MODEL_OK);
    table.endpoint_owners[47] = 0;
    table.endpoint_owners[48] = running.slot + 1;
    table.records[running.slot].endpoint = UINT32_C(0x4030);
    before = table;
    EXPECT_TRUE(pm_spawn_activate(&table, child, UINT32_C(0x3030), &reply) == PM_MODEL_ERROR_STATE
                && reply == UINT64_MAX && memcmp(&table, &before, sizeof(table)) == 0);
    table.endpoint_owners[48] = 0;
    table.endpoint_owners[47] = running.slot + 1;
    table.records[running.slot].endpoint = UINT32_C(0x202f);
    EXPECT_TRUE(pm_spawn_activate(&table, child, UINT32_C(0x3030), &reply) == PM_MODEL_OK
                && reply == 101 && pm_test_handle_is_none(table.spawning)
                && table.endpoint_owners[48] == child.slot + 1
                && pm_table_validate(&table) == PM_MODEL_OK);
    return true;
}
