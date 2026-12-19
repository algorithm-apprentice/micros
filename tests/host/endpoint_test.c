#include "endpoint_test_internal.h"

bool ipc_call_test_run(void);
bool ipc_abi_test_run(void);
bool ipc_close_test_run(void);
bool ipc_deadlock_test_run(void);
bool ipc_delivery_test_run(void);
bool ipc_notify_test_run(void);
bool ipc_operation_test_run(void);
bool ipc_queue_test_run(void);
bool ipc_queue_mutation_test_run(void);
bool ipc_reply_test_run(void);
bool ipc_state_test_run(void);
bool grant_test_run(void);
bool grant_copy_test_run(void);
bool grant_syscall_core_test_run(void);
bool user_address_space_core_test_run(void);

static const struct {
    const char *name;
    bool (*run)(void);
} tests[] = {
    {
        "endpoint encoding boundaries",
        endpoint_test_encoding_boundaries,
    },
    {
        "profile table is immutable and specific",
        endpoint_test_profile_table_is_immutable_and_specific,
    },
    {
        "invalid profile tables preserve storage",
        endpoint_test_invalid_profile_tables_preserve_storage,
    },
    {
        "validator rejects corruption",
        endpoint_test_validator_rejects_corruption,
    },
    {
        "endpoint lifecycle and authorization",
        endpoint_test_lifecycle_and_authorization,
    },
    {
        "profile install and close require held threads",
        endpoint_test_profile_install_and_close_require_held_threads,
    },
    {
        "endpoint reuse rejects stale generation",
        endpoint_test_reuse_rejects_stale_generation,
    },
    {
        "source-only seal preserves staged source",
        endpoint_test_source_only_seal_preserves_staged_source,
    },
    {
        "resolution rejects unimplemented slots",
        endpoint_test_resolution_rejects_unimplemented_slots,
    },
    {
        "relationship validator rejects corruption",
        endpoint_test_relationship_validator_rejects_corruption,
    },
    {
        "dormant IPC state substrate",
        ipc_state_test_run,
    },
    {
        "direct grant registry lifecycle",
        grant_test_run,
    },
    {
        "checked direct grant copy",
        grant_copy_test_run,
    },
    {
        "phase-aware user address-space authority",
        user_address_space_core_test_run,
    },
    {
        "unified grant syscall ABI",
        grant_syscall_core_test_run,
    },
    {
        "stable IPC syscall ABI",
        ipc_abi_test_run,
    },
    {
        "IPC sender and receiver queue topology",
        ipc_queue_test_run,
    },
    {
        "IPC sender and receiver enqueue",
        ipc_queue_mutation_test_run,
    },
    {
        "IPC matching delivery commit",
        ipc_delivery_test_run,
    },
    {
        "authorized IPC send and receive",
        ipc_operation_test_run,
    },
    {
        "authorized IPC call",
        ipc_call_test_run,
    },
    {
        "authorized one-shot IPC reply",
        ipc_reply_test_run,
    },
    {
        "authorized coalesced IPC notify",
        ipc_notify_test_run,
    },
    {
        "bounded IPC deadlock detection",
        ipc_deadlock_test_run,
    },
    {
        "atomic IPC endpoint close cancellation",
        ipc_close_test_run,
    },
    {
        "selected endpoint queries retain local authority",
        endpoint_test_selected_queries_retain_local_authority,
    },
};

int main(void)
{
    size_t index;

    for (index = 0; index < sizeof(tests) / sizeof(tests[0]); ++index) {
        if (!tests[index].run()) {
            fprintf(
                stderr,
                "not ok %zu - %s\n",
                index + 1,
                tests[index].name
            );
            return 1;
        }
        printf("ok %zu - %s\n", index + 1, tests[index].name);
    }
    return 0;
}
