#include "vm_handoff_test_internal.h"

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

bool vm_handoff_test_test_load_transaction_lifecycle(void)
{
    struct micros_vm_handoff_state state = vm_handoff_test_handed_off_state();
    struct micros_vm_load_freeze_plan request;
    struct micros_vm_load_freeze_state_plan freeze;
    struct micros_vm_load_abort_action abort;
    struct micros_vm_exit_release_action release;
    struct micros_process_handle process = vm_handoff_test_dynamic_process();
    uint64_t load_token;
    uint64_t mapping_generation;

    EXPECT_TRUE(vm_handoff_test_begin_and_fill_load(&state, UINT64_C(0x44)));
    load_token = state.load.load_token;
    request = vm_handoff_test_valid_freeze_plan(&state);
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&state, &vm_handoff_test_memory_get()->ownership, &request, &freeze)
            == MICROS_VM_HANDOFF_OK
        && freeze.mapping_generation != 0
        && freeze.result.version == MICROS_VM_LOAD_FREEZE_RESULT_VERSION
        && freeze.result.size == MICROS_VM_LOAD_FREEZE_RESULT_SIZE
        && freeze.result.mapping_generation == freeze.mapping_generation
        && freeze.action.process.slot == process.slot
        && freeze.action.entry == MICROS_APPLICATION_ENTRY
        && freeze.action.stack_pointer == request.stack_pointer
        && freeze.action.entry_count == 4
        && request.page_plan_digest == UINT64_C(0x8bc20d9c24364308)
    );
    EXPECT_TRUE(vm_handoff_test_commit_freeze(&state, &freeze));
    mapping_generation = freeze.mapping_generation;
    EXPECT_TRUE(
        state.load.phase == MICROS_VM_LOAD_PHASE_FROZEN
        && state.mappings[process.slot].phase == MICROS_VM_KERNEL_MAPPING_FROZEN
        && micros_vm_load_commit_preflight(&state,
            load_token,
            mapping_generation) == MICROS_VM_HANDOFF_ERROR_STATE
        && micros_vm_load_mark_activated(&state,
            process,
            UINT64_C(0x44),
            load_token,
            mapping_generation) == MICROS_VM_HANDOFF_ERROR_STATE
        && micros_vm_load_mark_prepared(&state,
            process,
            UINT64_C(0x44),
            load_token,
            mapping_generation) == MICROS_VM_HANDOFF_OK
        && state.mappings[process.slot].phase
            == MICROS_VM_KERNEL_MAPPING_PREPARED
        && micros_vm_load_abort_preflight(&state,
            load_token,
            mapping_generation,
            &abort) == MICROS_VM_HANDOFF_ERROR_STATE
        && micros_vm_load_mark_unprepared(&state,
            process,
            UINT64_C(0x44),
            load_token,
            mapping_generation) == MICROS_VM_HANDOFF_OK
        && state.mappings[process.slot].phase
            == MICROS_VM_KERNEL_MAPPING_FROZEN
        && micros_vm_load_mark_prepared(&state,
            process,
            UINT64_C(0x44),
            load_token,
            mapping_generation) == MICROS_VM_HANDOFF_OK
        && micros_vm_load_mark_activated(&state,
            process,
            UINT64_C(0x44),
            load_token,
            mapping_generation) == MICROS_VM_HANDOFF_OK
        && micros_vm_load_commit_preflight(&state,
            load_token,
            mapping_generation) == MICROS_VM_HANDOFF_OK
    );
    micros_vm_load_commit_commit_prevalidated(&state);
    EXPECT_TRUE(
        state.load.phase == MICROS_VM_LOAD_PHASE_IDLE
        && state.mappings[process.slot].phase == MICROS_VM_KERNEL_MAPPING_ACTIVE
        && micros_vm_load_mark_exit_detached(&state,
            process,
            UINT64_C(0x55),
            load_token,
            mapping_generation) == MICROS_VM_HANDOFF_OK
        && micros_vm_exit_release_preflight(&state,
            UINT64_C(0x55),
            load_token,
            mapping_generation,
            &release) == MICROS_VM_HANDOFF_OK
        && release.process.slot == process.slot
        && release.root_physical_address == request.table_frames[0]
        && release.entry_count == 4
    );
    EXPECT_TRUE(vm_handoff_test_commit_exit(&state, &release));
    EXPECT_TRUE(
        state.mappings[process.slot].phase == MICROS_VM_KERNEL_MAPPING_UNUSED
        && micros_vm_handoff_state_validate(&state) == MICROS_VM_HANDOFF_OK
    );
    return true;
}

bool vm_handoff_test_test_load_abort_before_and_after_freeze(void)
{
    struct micros_vm_handoff_state state = vm_handoff_test_handed_off_state();
    struct micros_vm_load_abort_action abort_action;
    struct micros_vm_load_freeze_plan request;
    struct micros_vm_load_freeze_state_plan freeze;
    struct micros_process_handle process = vm_handoff_test_dynamic_process();

    EXPECT_TRUE(vm_handoff_test_begin_and_fill_load(&state, UINT64_C(0x70)));
    EXPECT_TRUE(
        micros_vm_load_abort_preflight(&state,
            state.load.load_token,
            0,
            &abort_action) == MICROS_VM_HANDOFF_OK
        && !abort_action.frozen
        && abort_action.entry_count == 4
    );
    EXPECT_TRUE(vm_handoff_test_commit_abort(&state, &abort_action));
    EXPECT_TRUE(
        state.load.phase == MICROS_VM_LOAD_PHASE_IDLE
        && state.mappings[process.slot].phase == MICROS_VM_KERNEL_MAPPING_UNUSED
    );

    EXPECT_TRUE(vm_handoff_test_begin_and_fill_load(&state, UINT64_C(0x71)));
    request = vm_handoff_test_valid_freeze_plan(&state);
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&state, &vm_handoff_test_memory_get()->ownership, &request, &freeze)
            == MICROS_VM_HANDOFF_OK
    );
    EXPECT_TRUE(vm_handoff_test_commit_freeze(&state, &freeze));
    EXPECT_TRUE(
        micros_vm_load_abort_preflight(&state,
            state.load.load_token,
            freeze.mapping_generation,
            &abort_action) == MICROS_VM_HANDOFF_OK
        && abort_action.frozen
        && abort_action.root_physical_address == request.table_frames[0]
        && abort_action.entry_count == 4
    );
    EXPECT_TRUE(vm_handoff_test_commit_abort(&state, &abort_action));
    EXPECT_TRUE(
        state.load.phase == MICROS_VM_LOAD_PHASE_IDLE
        && state.mappings[process.slot].phase == MICROS_VM_KERNEL_MAPPING_UNUSED
        && micros_vm_handoff_state_validate(&state) == MICROS_VM_HANDOFF_OK
    );
    return true;
}

bool vm_handoff_test_test_load_failures_preserve_state(void)
{
    struct micros_vm_handoff_state state = vm_handoff_test_handed_off_state();
    struct micros_vm_handoff_state snapshot;
    struct micros_vm_load_begin_plan begin;
    struct micros_vm_load_freeze_plan request;
    struct micros_vm_load_freeze_state_plan freeze;
    struct micros_vm_load_freeze_state_plan freeze_sentinel;
    struct micros_vm_scratch_map_request map_request;
    struct micros_vm_scratch_plan scratch;
    struct micros_process_handle process = vm_handoff_test_dynamic_process();

    snapshot = state;
    EXPECT_TRUE(
        micros_vm_load_begin_preflight(&state,
            UINT64_C(0x80),
            process,
            false,
            &begin) == MICROS_VM_HANDOFF_ERROR_STATE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    EXPECT_TRUE(vm_handoff_test_begin_and_fill_load(&state, UINT64_C(0x81)));
    snapshot = state;
    map_request = (struct micros_vm_scratch_map_request){
        .load_token = state.load.load_token,
        .virtual_address = MICROS_USER_VIRTUAL_BASE,
        .physical_address = UINT64_C(0x00900000),
        .permissions =
            MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ,
    };
    EXPECT_TRUE(
        micros_vm_scratch_map_preflight(&state, &vm_handoff_test_memory_get()->ownership, &map_request, &scratch)
            == MICROS_VM_HANDOFF_ERROR_STATE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    request = vm_handoff_test_valid_freeze_plan(&state);
    request.page_plan_digest ^= 1;
    memset(&freeze_sentinel, 0xa5, sizeof(freeze_sentinel));
    freeze = freeze_sentinel;
    snapshot = state;
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&state, &vm_handoff_test_memory_get()->ownership, &request, &freeze)
            == MICROS_VM_HANDOFF_ERROR_SUMMARY
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && memcmp(&freeze, &freeze_sentinel, sizeof(freeze)) == 0
    );
    return true;
}

bool vm_handoff_test_test_freeze_stack_boundaries(void)
{
    struct micros_vm_handoff_state state = vm_handoff_test_handed_off_state();
    struct micros_vm_handoff_state snapshot;
    struct micros_vm_load_freeze_plan request;
    struct micros_vm_load_freeze_state_plan freeze;
    struct micros_vm_load_freeze_state_plan sentinel;

    EXPECT_TRUE(vm_handoff_test_begin_and_fill_load(&state, UINT64_C(0x90)));
    request = vm_handoff_test_valid_freeze_plan(&state);
    request.stack_pointer =
        MICROS_APPLICATION_STACK_TOP - MICROS_APPLICATION_STACK_OCCUPIED_MAX;
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&state, &vm_handoff_test_memory_get()->ownership, &request, &freeze)
            == MICROS_VM_HANDOFF_OK
    );

    request.stack_pointer -= 16;
    memset(&sentinel, 0xa5, sizeof(sentinel));
    freeze = sentinel;
    snapshot = state;
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&state, &vm_handoff_test_memory_get()->ownership, &request, &freeze)
            == MICROS_VM_HANDOFF_ERROR_ARGUMENT
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && memcmp(&freeze, &sentinel, sizeof(freeze)) == 0
    );
    return true;
}

bool vm_handoff_test_test_rejects_oversized_later_mapping_record(void)
{
    struct micros_vm_handoff_state state = vm_handoff_test_handed_off_state();
    struct micros_vm_load_freeze_plan request;
    struct micros_vm_load_freeze_state_plan freeze;
    struct micros_process_handle process = vm_handoff_test_dynamic_process();
    struct micros_vm_kernel_mapping_record *record;
    size_t index;

    EXPECT_TRUE(vm_handoff_test_begin_and_fill_load(&state, UINT64_C(0x91)));
    request = vm_handoff_test_valid_freeze_plan(&state);
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&state, &vm_handoff_test_memory_get()->ownership, &request, &freeze)
            == MICROS_VM_HANDOFF_OK
    );
    EXPECT_TRUE(vm_handoff_test_commit_freeze(&state, &freeze));
    EXPECT_TRUE(
        micros_vm_load_mark_prepared(
            &state,
            process,
            UINT64_C(0x91),
            state.load.load_token,
            freeze.mapping_generation) == MICROS_VM_HANDOFF_OK
        && micros_vm_load_mark_activated(
            &state,
            process,
            UINT64_C(0x91),
            state.load.load_token,
            freeze.mapping_generation) == MICROS_VM_HANDOFF_OK
    );
    micros_vm_load_commit_commit_prevalidated(&state);

    state.mappings[8] = state.mappings[process.slot];
    record = &state.mappings[8];
    record->process.slot = 8;
    record->process.generation = 10;
    record->load_token = state.last_load_token + 1;
    record->mapping_generation = state.last_mapping_generation + 1;
    for (index = 0; index < record->entry_count; ++index) {
        record->entries[index].physical_address += UINT64_C(0x00100000);
    }
    for (index = 0; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        record->table_frames[index] += UINT64_C(0x00100000);
    }
    record->root_physical_address = record->table_frames[0];
    record->entry_count = MICROS_APPLICATION_RESIDENT_PAGE_MAX + 1;
    state.last_load_token = record->load_token;
    state.last_mapping_generation = record->mapping_generation;

    EXPECT_TRUE(
        micros_vm_handoff_state_validate(&state)
            == MICROS_VM_HANDOFF_ERROR_INVARIANT
    );
    return true;
}

bool vm_handoff_test_test_exec_swap_replaces_mapping_and_slot_token(void)
{
    struct micros_vm_handoff_state state = vm_handoff_test_handed_off_state();
    struct micros_vm_load_freeze_plan request;
    struct micros_vm_load_freeze_state_plan freeze;
    struct micros_vm_load_begin_plan begin;
    struct micros_vm_exec_swap_action swap;
    struct micros_vm_exit_release_action release;
    struct micros_process_handle caller = vm_handoff_test_dynamic_process();
    struct micros_process_handle staging = {.slot = 8, .generation = 3};
    uint64_t old_load_token;
    uint64_t old_generation;
    uint64_t staging_load_token;
    uint64_t staging_generation;
    uint64_t base_pa = UINT64_C(0x00900000);
    size_t index;

    /* 1. Load, freeze, prepare, activate, and commit caller in slot 7. */
    EXPECT_TRUE(vm_handoff_test_begin_and_fill_load(&state, UINT64_C(0xa0)));
    request = vm_handoff_test_valid_freeze_plan(&state);
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&state, &vm_handoff_test_memory_get()->ownership, &request, &freeze)
            == MICROS_VM_HANDOFF_OK
        && vm_handoff_test_commit_freeze(&state, &freeze)
        && micros_vm_load_mark_prepared(
            &state, caller, UINT64_C(0xa0), state.load.load_token, freeze.mapping_generation
        ) == MICROS_VM_HANDOFF_OK
        && micros_vm_load_mark_activated(
            &state, caller, UINT64_C(0xa0), state.load.load_token, freeze.mapping_generation
        ) == MICROS_VM_HANDOFF_OK
    );
    old_load_token = state.load.load_token;
    old_generation = freeze.mapping_generation;
    micros_vm_load_commit_commit_prevalidated(&state);

    /* 2. Stage a second image into slot 8 with distinct physical frames and stack pointer. */
    EXPECT_TRUE(
        micros_vm_load_begin_preflight(&state, UINT64_C(0xa1), staging, true, &begin)
            == MICROS_VM_HANDOFF_OK
    );
    micros_vm_load_begin_commit_prevalidated(&state, &begin);
    EXPECT_TRUE(
        vm_handoff_test_append_page(&state, MICROS_APPLICATION_ENTRY, base_pa,
            MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_EXECUTE)
        && vm_handoff_test_append_page(&state, MICROS_APPLICATION_ENTRY + MICROS_FRAME_SIZE,
            base_pa + MICROS_FRAME_SIZE, MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ)
        && vm_handoff_test_append_page(&state, MICROS_APPLICATION_ENTRY + 2 * MICROS_FRAME_SIZE,
            base_pa + 2 * MICROS_FRAME_SIZE,
            MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE)
        && vm_handoff_test_append_page(&state, MICROS_APPLICATION_STACK_BASE,
            base_pa + 3 * MICROS_FRAME_SIZE,
            MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE)
    );
    request = vm_handoff_test_valid_freeze_plan(&state);
    request.stack_pointer = MICROS_APPLICATION_STACK_TOP - 64;
    for (index = 0; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        request.table_frames[index] = base_pa + (4 + index) * MICROS_FRAME_SIZE;
    }
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&state, &vm_handoff_test_memory_get()->ownership, &request, &freeze)
            == MICROS_VM_HANDOFF_OK
        && vm_handoff_test_commit_freeze(&state, &freeze)
    );
    staging_load_token = state.load.load_token;
    staging_generation = freeze.mapping_generation;

    /* 3. Verify exec swap rejects dirty caller dynamic/file counters. */
    state.mappings[caller.slot].dynamic_page_count = 1;
    EXPECT_TRUE(
        micros_vm_exec_swap_preflight(
            &state, caller, old_load_token, old_generation,
            UINT64_C(0xa1), staging, staging_load_token, staging_generation, &swap
        ) == MICROS_VM_HANDOFF_ERROR_STATE
    );
    state.mappings[caller.slot].dynamic_page_count = 0;
    state.mappings[caller.slot].hidden_page_count = 1;
    EXPECT_TRUE(
        micros_vm_exec_swap_preflight(
            &state, caller, old_load_token, old_generation,
            UINT64_C(0xa1), staging, staging_load_token, staging_generation, &swap
        ) == MICROS_VM_HANDOFF_ERROR_STATE
    );
    state.mappings[caller.slot].hidden_page_count = 0;
    state.mappings[caller.slot].file_page = base_pa + 10 * MICROS_FRAME_SIZE;
    EXPECT_TRUE(
        micros_vm_exec_swap_preflight(
            &state, caller, old_load_token, old_generation,
            UINT64_C(0xa1), staging, staging_load_token, staging_generation, &swap
        ) == MICROS_VM_HANDOFF_ERROR_STATE
    );
    state.mappings[caller.slot].file_page = 0;

    /* 4. Preflight and commit exec swap. */
    EXPECT_TRUE(
        micros_vm_exec_swap_preflight(
            &state, caller, old_load_token, old_generation,
            UINT64_C(0xa1), staging, staging_load_token, staging_generation, &swap
        ) == MICROS_VM_HANDOFF_OK
        && swap.final_load_token > state.last_load_token
        && (swap.final_load_token & 63U) == caller.slot
        && swap.result.version == MICROS_VM_EXEC_SWAP_RESULT_VERSION
        && swap.result.size == MICROS_VM_EXEC_SWAP_RESULT_SIZE
        && swap.result.final_load_token == swap.final_load_token
    );
    micros_vm_exec_swap_commit_prevalidated(&state, &swap);

    EXPECT_TRUE(
        state.load.phase == MICROS_VM_LOAD_PHASE_IDLE
        && state.mappings[staging.slot].phase == MICROS_VM_KERNEL_MAPPING_UNUSED
        && state.mappings[caller.slot].phase == MICROS_VM_KERNEL_MAPPING_ACTIVE
        && state.mappings[caller.slot].process.slot == caller.slot
        && state.mappings[caller.slot].process.generation == caller.generation
        && state.mappings[caller.slot].load_token == swap.final_load_token
        && state.mappings[caller.slot].mapping_generation == staging_generation
        && state.mappings[caller.slot].stack_pointer == MICROS_APPLICATION_STACK_TOP - 64
        && state.mappings[caller.slot].root_physical_address == base_pa + 4 * MICROS_FRAME_SIZE
        && micros_vm_handoff_state_validate(&state) == MICROS_VM_HANDOFF_OK
    );

    /* 4b. Fork static clone preflight and commit from active caller into a loading child. */
    {
        struct micros_process_handle child = { .slot = 14, .generation = 4 };
        struct micros_vm_fork_clone_plan clone_req = {0};
        struct micros_vm_fork_clone_state_plan clone_plan = {0};
        struct micros_vm_load_abort_action abort_action = {0};
        uint64_t fork_pa = base_pa + 16 * MICROS_FRAME_SIZE;

        EXPECT_TRUE(
            micros_vm_load_begin_preflight(&state, UINT64_C(0xc1), child, true, &begin)
                == MICROS_VM_HANDOFF_OK
        );
        micros_vm_load_begin_commit_prevalidated(&state, &begin);

        clone_req.version = MICROS_VM_FORK_CLONE_PLAN_VERSION;
        clone_req.size = MICROS_VM_FORK_CLONE_PLAN_SIZE;
        clone_req.parent_endpoint = UINT32_C(0x00003007);
        clone_req.entry_count = state.mappings[caller.slot].entry_count;
        clone_req.parent_load_token = state.mappings[caller.slot].load_token;
        clone_req.child_load_token = begin.load_token;
        for (index = 0; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
            clone_req.table_frames[index] = fork_pa + index * MICROS_FRAME_SIZE;
        }
        for (index = 0; index < clone_req.entry_count; ++index) {
            clone_req.data_frames[index] =
                fork_pa + (MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT + index) * MICROS_FRAME_SIZE;
        }
        /* Reject if parent has active legacy file_page. */
        state.mappings[caller.slot].file_page = fork_pa + 32 * MICROS_FRAME_SIZE;
        EXPECT_TRUE(
            micros_vm_fork_clone_preflight(
                &state, &vm_handoff_test_memory_get()->ownership, caller, &clone_req, &clone_plan
            ) == MICROS_VM_HANDOFF_ERROR_STATE
        );
        state.mappings[caller.slot].file_page = 0;

        /* Reject duplicate frame between table and data. */
        clone_req.data_frames[0] = clone_req.table_frames[0];
        EXPECT_TRUE(
            micros_vm_fork_clone_preflight(
                &state, &vm_handoff_test_memory_get()->ownership, caller, &clone_req, &clone_plan
            ) == MICROS_VM_HANDOFF_ERROR_ARGUMENT
        );
        clone_req.data_frames[0] = fork_pa + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT * MICROS_FRAME_SIZE;

        /* Valid fork static clone preflight and commit. */
        EXPECT_TRUE(
            micros_vm_fork_clone_preflight(
                &state, &vm_handoff_test_memory_get()->ownership, caller, &clone_req, &clone_plan
            ) == MICROS_VM_HANDOFF_OK
            && clone_plan.freeze.action.entry_count == state.mappings[caller.slot].entry_count
            && clone_plan.parent_source_frames[0]
                == state.mappings[caller.slot].entries[0].physical_address
            && clone_plan.freeze.action.entries[0].physical_address == clone_req.data_frames[0]
            && clone_plan.freeze.action.entries[0].virtual_address
                == state.mappings[caller.slot].entries[0].virtual_address
            && clone_plan.freeze.action.entries[0].permissions
                == state.mappings[caller.slot].entries[0].permissions
        );
        micros_vm_fork_clone_commit_prevalidated(&state, &clone_plan);
        EXPECT_TRUE(
            state.load.phase == MICROS_VM_LOAD_PHASE_FROZEN
            && state.mappings[child.slot].phase == MICROS_VM_KERNEL_MAPPING_FROZEN
            && state.mappings[child.slot].entry_count == state.mappings[caller.slot].entry_count
            && state.mappings[child.slot].root_physical_address == clone_req.table_frames[0]
            && state.mappings[child.slot].stack_pointer == state.mappings[caller.slot].stack_pointer
            && micros_vm_handoff_state_validate(&state) == MICROS_VM_HANDOFF_OK
            && micros_vm_load_abort_preflight(
                &state, begin.load_token, clone_plan.freeze.mapping_generation, &abort_action
            ) == MICROS_VM_HANDOFF_OK
        );
        micros_vm_load_abort_commit_prevalidated(&state);
    }

    /* 5. Subsequent exit detach + VM_EXIT_RELEASE resolves caller.slot via final_load_token! */
    EXPECT_TRUE(
        micros_vm_load_mark_exit_detached(
            &state, caller, UINT64_C(0xb1), swap.final_load_token, staging_generation
        ) == MICROS_VM_HANDOFF_OK
    );
    state.mappings[caller.slot].shared_mapped_count = 1;
    EXPECT_TRUE(
        micros_vm_exit_release_preflight(
            &state, UINT64_C(0xb1), swap.final_load_token, staging_generation, &release
        ) == MICROS_VM_HANDOFF_ERROR_STATE
    );
    state.mappings[caller.slot].shared_mapped_count = 0;
    state.mappings[caller.slot].shared_hidden_count = 1;
    EXPECT_TRUE(
        micros_vm_exit_release_preflight(
            &state, UINT64_C(0xb1), swap.final_load_token, staging_generation, &release
        ) == MICROS_VM_HANDOFF_ERROR_STATE
    );
    state.mappings[caller.slot].shared_hidden_count = 0;
    EXPECT_TRUE(
        micros_vm_exit_release_preflight(
            &state, UINT64_C(0xb1), swap.final_load_token, staging_generation, &release
        ) == MICROS_VM_HANDOFF_OK
        && release.process.slot == caller.slot
        && release.root_physical_address == base_pa + 4 * MICROS_FRAME_SIZE
    );
    return true;
}
