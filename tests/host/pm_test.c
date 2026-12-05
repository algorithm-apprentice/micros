#include "tests/host/pm_test_internal.h"

bool micros_pm_control_test_run(void);
bool micros_pm_control_execution_test_run(void);

int main(void)
{
    if (
        !micros_pm_control_test_run()
        || !micros_pm_control_execution_test_run()
        || !test_protocol_contract()
        || !test_runtime_gate_and_spawn()
        || !test_reverse_rollback_and_identity()
        || !test_rollback_acknowledgment_identity()
        || !test_generation_and_pid_exhaustion()
        || !test_failed_init_is_terminal()
        || !test_endpoint_lookup_and_failure_preservation()
        || !test_orphaned_lifecycle_is_invalid()
        || !test_exit_wait_and_reply_restore()
        || !test_wait_selection()
        || !test_parent_exit_reparents_and_aborts()
        || !test_nested_parent_exit_stages_independent_waits()
        || !test_replayable_transition_model()
        || !test_rotating_pm_record_slots()
        || !test_pm_cursor_wrap_and_consumed_corruption()
        || !test_selected_metadata_and_index_guards()
        || !test_spawning_index_and_endpoint_conflicts()
        || !test_selected_wait_backlinks_preserve_failure()
        || !test_selected_exit_child_preflight()
        || !test_selected_two_parent_publication_preflight()
        || !test_exit_shared_parent_priority()
        || !test_wait_uses_first_slot()
        || !test_process_snapshot_contract()
    ) {
        return 1;
    }
    return 0;
}
