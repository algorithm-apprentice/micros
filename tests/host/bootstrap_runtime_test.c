#include "bootstrap_manifest_test_internal.h"

bool test_runtime_transitions(void)
{
    struct micros_bootstrap_manifest manifest;
    struct bootstrap_manifest_plan plan = {
        .entry_count = 2,
        .total_user_page_limit = 7,
        .controller_service_id = 1,
        .vm_service_id = 2,
        .ordered_service_ids = {1, 2},
        .ordered_manifest_indices = {1, 0},
    };
    struct micros_bootstrap_runtime runtime;
    struct micros_bootstrap_runtime snapshot;

    bootstrap_manifest_test_initialize_manifest(&manifest);
    memset(&runtime, 0, sizeof(runtime));
    EXPECT_TRUE(
        bootstrap_runtime_initialize(
            &manifest,
            &plan,
            &runtime
        ) == BOOTSTRAP_OK
        && runtime.phase == BOOTSTRAP_PHASE_RUNNING
        && runtime.entries[1].state
            == BOOTSTRAP_SERVICE_READY
        && runtime.entries[1].endpoint_state
            == BOOTSTRAP_ENDPOINT_ACTIVE
        && runtime.entries[1].scheduler_assigned
        && runtime.entries[0].state
            == BOOTSTRAP_SERVICE_PREPARED
        && runtime.entries[0].endpoint_state
            == BOOTSTRAP_ENDPOINT_RESERVED
        && !runtime.entries[0].scheduler_assigned
    );
    snapshot = runtime;
    EXPECT_TRUE(
        bootstrap_runtime_release(&runtime, 99, 10)
            == BOOTSTRAP_ERROR_ARGUMENT
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
        && bootstrap_runtime_accept_ready(&runtime, 99, 10)
            == BOOTSTRAP_ERROR_ARGUMENT
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
        && bootstrap_runtime_release(&runtime, 1, 10)
            == BOOTSTRAP_ERROR_STATE
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
        && bootstrap_classify_ready(&runtime, 1, 1, true)
            == BOOTSTRAP_READY_DUPLICATE
        && bootstrap_classify_ready(&runtime, 2, 2, true)
            == BOOTSTRAP_READY_EARLY
        && bootstrap_classify_ready(&runtime, 99, 99, true)
            == BOOTSTRAP_READY_FOREIGN
        && bootstrap_classify_ready(&runtime, 2, 2, false)
            == BOOTSTRAP_READY_MALFORMED
    );
    EXPECT_TRUE(
        bootstrap_runtime_release(&runtime, 2, 10)
            == BOOTSTRAP_OK
        && runtime.starting_service_id == 2
        && runtime.entries[0].state
            == BOOTSTRAP_SERVICE_STARTING
        && runtime.entries[0].ready_deadline == 110
        && runtime.entries[0].profile_installed
        && runtime.entries[0].scheduler_assigned
        && runtime.entries[0].endpoint_state
            == BOOTSTRAP_ENDPOINT_ACTIVE
        && bootstrap_classify_ready(&runtime, 2, 2, true)
            == BOOTSTRAP_READY_ACCEPT
        && bootstrap_classify_ready(&runtime, 2, 1, true)
            == BOOTSTRAP_READY_MALFORMED
        && bootstrap_classify_ready(&runtime, 1, 1, true)
            == BOOTSTRAP_READY_DUPLICATE
    );
    snapshot = runtime;
    EXPECT_TRUE(
        bootstrap_runtime_accept_ready(&runtime, 2, 111)
            == BOOTSTRAP_ERROR_STATE
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
        && bootstrap_runtime_accept_ready(&runtime, 2, 110)
            == BOOTSTRAP_ERROR_STATE
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
        && bootstrap_runtime_accept_ready(&runtime, 2, 109)
            == BOOTSTRAP_OK
        && runtime.entries[0].state
            == BOOTSTRAP_SERVICE_READY
        && runtime.starting_service_id == 0
        && runtime.next_order_index == 2
        && bootstrap_runtime_complete(&runtime)
            == BOOTSTRAP_OK
        && runtime.phase == BOOTSTRAP_PHASE_SEALED
        && runtime.controller_service_id == 0
        && runtime.entries[1].endpoint_state
            == BOOTSTRAP_ENDPOINT_SOURCE_ONLY
        && !runtime.entries[1].scheduler_assigned
        && bootstrap_runtime_release(&runtime, 2, 0)
            == BOOTSTRAP_ERROR_STATE
    );
    snapshot = runtime;
    EXPECT_TRUE(
        bootstrap_runtime_initialize(
            &manifest,
            &plan,
            &runtime
        ) == BOOTSTRAP_ERROR_STATE
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
    );
    return true;
}

bool test_retained_runtime_deadline(void)
{
    struct micros_bootstrap_manifest manifest;
    struct bootstrap_manifest_plan plan = {
        .entry_count = 2,
        .total_user_page_limit = 7,
        .controller_service_id = 1,
        .vm_service_id = 2,
        .ordered_service_ids = {1, 2},
        .ordered_manifest_indices = {1, 0},
    };
    struct micros_bootstrap_runtime runtime;
    struct micros_bootstrap_runtime snapshot;

    bootstrap_manifest_test_initialize_manifest(&manifest);
    memset(&runtime, 0, sizeof(runtime));
    EXPECT_TRUE(
        bootstrap_runtime_initialize(
            &manifest,
            &plan,
            &runtime
        ) == BOOTSTRAP_OK
    );
    snapshot = runtime;
    EXPECT_TRUE(
        bootstrap_runtime_release_retaining_deadline(
            &runtime,
            2,
            120,
            150
        ) == BOOTSTRAP_OK
        && runtime.entries[0].ready_deadline == 150
        && runtime.starting_service_id == 2
    );

    runtime = snapshot;
    EXPECT_TRUE(
        bootstrap_runtime_release(&runtime, 2, 120)
            == BOOTSTRAP_OK
        && runtime.entries[0].ready_deadline == 220
    );

    runtime = snapshot;
    EXPECT_TRUE(
        bootstrap_runtime_release_retaining_deadline(
            &runtime,
            2,
            150,
            150
        ) == BOOTSTRAP_ERROR_STATE
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
        && bootstrap_runtime_release_retaining_deadline(
            &runtime,
            2,
            151,
            150
        ) == BOOTSTRAP_ERROR_STATE
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
        && bootstrap_runtime_release_retaining_deadline(
            &runtime,
            2,
            120,
            0
        ) == BOOTSTRAP_ERROR_STATE
        && memcmp(&runtime, &snapshot, sizeof(runtime)) == 0
    );
    return true;
}
