#include "kernel/scheduler/scheduler_core_internal.h"
#include "tests/host/pm_control_execution_test_internal.h"
#include "kernel/boot/bootstrap_control_internal.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/memory/frame_ownership_internal.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "micros/ipc_core.h"
#include "micros/spawn.h"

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

struct pm_control_exit_scenario {
    struct pm_control_execution_test_context *context;
    struct micros_thread_handle thread;
    struct micros_process_handle child;
    uint64_t exit_token;
};

static bool begin_child_exit(
    struct pm_control_exit_scenario *scenario
)
{
    struct micros_pm_control_exit_begin_plan begin;
    struct micros_pm_control_exit_begin_plan sentinel;
    struct pm_control_execution_test_context *context =
        scenario->context;

    EXPECT_TRUE(
        pm_control_execution_test_activate_child(
            context,
            &scenario->thread
        )
        && pm_control_execution_test_block_child_in_exit_call(
            context,
            scenario->thread
        )
    );
    scenario->child = context->child;
    memset(&sentinel, 0xa5, sizeof(sentinel));
    begin = sentinel;
    context->objects.threads[scenario->thread.slot].ipc_reply_phase = MICROS_IPC_REPLY_PHASE_STAGED;
    EXPECT_TRUE(micros_pm_control_exit_begin_preflight(
        &context->control, &context->objects, &context->endpoints, &context->vm,
        pm_control_execution_test_process_endpoint(scenario->child), &begin
    ) == MICROS_PM_CONTROL_ERROR_INVARIANT && memcmp(&begin, &sentinel, sizeof(begin)) == 0);
    context->objects.threads[scenario->thread.slot].ipc_reply_phase = MICROS_IPC_REPLY_PHASE_RETURNED;
    EXPECT_TRUE(
        micros_pm_control_exit_begin_preflight(
            &context->control,
            &context->objects,
            &context->endpoints,
            &context->vm,
            pm_control_execution_test_process_endpoint(
                context->pm_process
            ),
            &begin
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && memcmp(&begin, &sentinel, sizeof(begin)) == 0
    );
    /*
     * Regression: SCHED-managed child with modified priority/quantum and
     * RTS_NO_QUANTUM set on EXIT call still exits cleanly via EXIT_BEGIN.
     */
    context->objects.threads[scenario->thread.slot].scheduler_priority = 6;
    context->objects.threads[scenario->thread.slot].quantum_counter_ticks = 20000;
    context->objects.threads[scenario->thread.slot].remaining_counter_ticks = 0;
    context->objects.threads[scenario->thread.slot].sched_managed = true;
    context->objects.threads[scenario->thread.slot].sched_event_queued = true;
    context->objects.threads[scenario->thread.slot].runtime_flags |=
        MICROS_THREAD_RTS_NO_QUANTUM;
    EXPECT_TRUE(
        micros_pm_control_exit_begin_preflight(
            &context->control,
            &context->objects,
            &context->endpoints,
            &context->vm,
            pm_control_execution_test_process_endpoint(
                scenario->child
            ),
            &begin
        ) == MICROS_PM_CONTROL_OK
        && begin.process.slot == scenario->child.slot
        && begin.thread.slot == scenario->thread.slot
        && begin.exit_token == 1
        && begin.load_token == context->load_token
        && begin.mapping_generation == context->mapping_generation
        && begin.result.version == MICROS_PM_EXIT_BEGIN_VERSION
        && begin.result.size == MICROS_PM_EXIT_BEGIN_SIZE
        && begin.result.exit_token == begin.exit_token
    );
    scenario->exit_token = begin.exit_token;
    micros_pm_control_exit_begin_commit_prevalidated(
        &context->control,
        &context->objects,
        &context->endpoints,
        &begin
    );
    EXPECT_TRUE(
        !context->objects.threads[scenario->thread.slot].sched_managed
        && !context->objects.threads[scenario->thread.slot].sched_event_queued
    );
    EXPECT_TRUE(
        context->control.exit.phase
            == MICROS_PM_CONTROL_EXIT_STOPPED
        && context->control.reservation_origin == 4
        && context->endpoints.endpoints[
            scenario->child.slot
        ].state == MICROS_ENDPOINT_STATE_SOURCE_ONLY
        && context->objects.threads[
            scenario->thread.slot
        ].runtime_flags
            == (
                MICROS_THREAD_RTS_INACTIVE
                | MICROS_THREAD_RTS_IPC_REPLY
            )
        && micros_pm_control_state_validate_objects(
            &context->control,
            &context->objects
        ) == MICROS_PM_CONTROL_OK
        && micros_endpoint_registry_validate_objects(
            &context->endpoints,
            &context->objects
        ) == MICROS_ENDPOINT_OK
        && micros_pm_control_runtime_validate_reservation(
            &context->control,
            &context->objects,
            &context->ownership,
            &context->vm
        ) == MICROS_PM_CONTROL_OK
    );
    return true;
}

static bool detach_child_execution(
    struct pm_control_exit_scenario *scenario
)
{
    struct micros_pm_control_exit_detach_plan detach;
    struct pm_control_execution_test_context *context =
        scenario->context;
    uint32_t endpoint =
        pm_control_execution_test_process_endpoint(
            scenario->child
        );

    EXPECT_TRUE(
        micros_pm_control_exit_detach_preflight(
            &context->control,
            &context->objects,
            &context->endpoints,
            &context->vm,
            scenario->exit_token + 1,
            endpoint,
            &detach
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && micros_pm_control_exit_detach_preflight(
            &context->control,
            &context->objects,
            &context->endpoints,
            &context->vm,
            scenario->exit_token,
            endpoint,
            &detach
        ) == MICROS_PM_CONTROL_OK
        && micros_ipc_endpoint_close(
            &context->endpoints,
            &context->objects,
            endpoint
        ) == MICROS_IPC_OK
    );
    micros_pm_control_exit_detach_commit_prevalidated(
        &context->control,
        &context->objects,
        &context->vm,
        &detach
    );
    EXPECT_TRUE(
        context->control.exit.phase
            == MICROS_PM_CONTROL_EXIT_DETACHED
        && context->control.reservation_origin == 4
        && context->vm.mappings[scenario->child.slot].phase
            == MICROS_VM_KERNEL_MAPPING_EXIT_DETACHED
        && context->vm.mappings[scenario->child.slot].exit_token
            == scenario->exit_token
        && context->objects.processes[
            scenario->child.slot
        ].live_thread_count == 0
        && context->objects.processes[scenario->child.slot].sole_thread.slot == 0
        && context->objects.processes[scenario->child.slot].sole_thread.generation == 0
        && context->objects.processes[
            scenario->child.slot
        ].primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE
        && context->objects.processes[
            scenario->child.slot
        ].privilege_profile == 0
        && context->objects.processes[
            scenario->child.slot
        ].endpoint_lifecycle_consumed
        && context->objects.threads[
            scenario->thread.slot
        ].slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE
        && micros_pm_control_state_validate_objects(
            &context->control,
            &context->objects
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_runtime_validate_reservation(
            &context->control,
            &context->objects,
            &context->ownership,
            &context->vm
        ) == MICROS_PM_CONTROL_OK
    );
    return true;
}

static bool validate_stopped_file_page(struct pm_control_exit_scenario *scenario)
{
    struct pm_control_execution_test_context *context = scenario->context;
    struct micros_frame_ownership *ownership = &context->ownership;
    struct micros_vm_kernel_mapping_record *record = &context->vm.mappings[scenario->child.slot];
    const uint64_t physical = UINT64_C(0x00404000);
    struct micros_frame_vm_claim_plan claim;
    struct micros_pm_control_exit_detach_plan detach;

    /* Model the already-installed leaf's ledger and VM record, not its PTE. */
    EXPECT_TRUE(micros_frame_ownership_vm_claim_preflight(ownership, physical, &claim)
        == MICROS_FRAME_OWNERSHIP_OK);
    micros_frame_ownership_vm_claim_commit_prevalidated(ownership, &claim);
    ownership->owners[claim.frame_index] = (struct micros_frame_owner){
        .generation = scenario->child.generation, .slot = scenario->child.slot, .kind = MICROS_FRAME_OWNER_VM_WIRED,
    };
    --ownership->owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE];
    ++ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED];
    micros_frame_ownership_index_insert_prevalidated(ownership, claim.frame_index);
    record->file_page = physical;

    EXPECT_TRUE(micros_pm_control_runtime_validate_reservation(
        &context->control, &context->objects, ownership, &context->vm) == MICROS_PM_CONTROL_OK);
    EXPECT_TRUE(micros_pm_control_runtime_validate_vm_reservation(
        &context->control, &context->objects, ownership, &context->vm) == MICROS_PM_CONTROL_OK);
    EXPECT_TRUE(micros_pm_control_exit_detach_preflight(&context->control, &context->objects,
        &context->endpoints, &context->vm, scenario->exit_token,
        pm_control_execution_test_process_endpoint(scenario->child), &detach) == MICROS_PM_CONTROL_ERROR_INVARIANT);

    record->file_page = context->vm.mappings[scenario->child.slot].table_frames[0];
    EXPECT_TRUE(micros_pm_control_runtime_validate_reservation(
        &context->control, &context->objects, ownership, &context->vm) == MICROS_PM_CONTROL_ERROR_INVARIANT);
    EXPECT_TRUE(micros_pm_control_runtime_validate_vm_reservation(
        &context->control, &context->objects, ownership, &context->vm) == MICROS_PM_CONTROL_ERROR_INVARIANT);

    record->file_page = 0;
    micros_frame_ownership_index_remove_prevalidated(ownership, claim.frame_index);
    micros_frame_ownership_allocator_mark_free(ownership->allocator, claim.frame_index);
    ownership->owners[claim.frame_index] = (struct micros_frame_owner){0};
    ++ownership->allocator->free_frame_count;
    --ownership->owned_frame_count;
    --ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED];
    return true;
}

static bool validate_stopped_dynamic_and_hidden_pages(struct pm_control_exit_scenario *scenario)
{
    struct pm_control_execution_test_context *context = scenario->context;
    struct micros_frame_ownership *ownership = &context->ownership;
    struct micros_vm_kernel_mapping_record *record = &context->vm.mappings[scenario->child.slot];
    const uint64_t phys_table = UINT64_C(0x00405000);
    const uint64_t phys_data = UINT64_C(0x00406000);
    const uint64_t phys_hidden = UINT64_C(0x00407000);
    struct micros_frame_vm_claim_plan claims[3];
    const uint64_t addrs[3] = {phys_table, phys_data, phys_hidden};
    const enum micros_frame_owner_kind kinds[3] = {
        MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE,
        MICROS_FRAME_OWNER_VM_WIRED,
        MICROS_FRAME_OWNER_VM_HIDDEN,
    };

    for (size_t i = 0; i < 3; ++i) {
        EXPECT_TRUE(micros_frame_ownership_vm_claim_preflight(ownership, addrs[i], &claims[i])
            == MICROS_FRAME_OWNERSHIP_OK);
        micros_frame_ownership_vm_claim_commit_prevalidated(ownership, &claims[i]);
        ownership->owners[claims[i].frame_index] = (struct micros_frame_owner){
            .generation = scenario->child.generation, .slot = scenario->child.slot, .kind = (uint8_t)kinds[i],
        };
        --ownership->owner_counts[MICROS_FRAME_OWNER_VM_TRANSFERABLE];
        ++ownership->owner_counts[kinds[i]];
        micros_frame_ownership_index_insert_prevalidated(ownership, claims[i].frame_index);
    }
    record->dynamic_table_count = 1;
    record->dynamic_page_count = 1;
    record->hidden_page_count = 1;

    EXPECT_TRUE(micros_pm_control_runtime_validate_reservation(
        &context->control, &context->objects, ownership, &context->vm) == MICROS_PM_CONTROL_OK);
    EXPECT_TRUE(micros_pm_control_runtime_validate_vm_reservation(
        &context->control, &context->objects, ownership, &context->vm) == MICROS_PM_CONTROL_OK);
    EXPECT_TRUE(micros_frame_ownership_validate(ownership) == MICROS_FRAME_OWNERSHIP_OK);

    /* Corrupt hidden count -> must fail validation. */
    record->hidden_page_count = 0;
    EXPECT_TRUE(micros_pm_control_runtime_validate_reservation(
        &context->control, &context->objects, ownership, &context->vm) == MICROS_PM_CONTROL_ERROR_INVARIANT);
    record->hidden_page_count = 1;

    /* Stale generation on VM_HIDDEN owner must fail validation. */
    ++ownership->owners[claims[2].frame_index].generation;
    EXPECT_TRUE(micros_pm_control_runtime_validate_reservation(
        &context->control, &context->objects, ownership, &context->vm) == MICROS_PM_CONTROL_ERROR_INVARIANT);
    --ownership->owners[claims[2].frame_index].generation;

    /* Clean up dynamic frames before detach & static release. */
    record->dynamic_table_count = 0;
    record->dynamic_page_count = 0;
    record->hidden_page_count = 0;
    for (size_t i = 0; i < 3; ++i) {
        micros_frame_ownership_index_remove_prevalidated(ownership, claims[i].frame_index);
        micros_frame_ownership_allocator_mark_free(ownership->allocator, claims[i].frame_index);
        ownership->owners[claims[i].frame_index] = (struct micros_frame_owner){0};
        ++ownership->allocator->free_frame_count;
        --ownership->owned_frame_count;
        --ownership->owner_counts[kinds[i]];
    }
    return true;
}

static bool detached_ownership_corruption_is_rejected(
    struct pm_control_exit_scenario *scenario
)
{
    struct micros_frame_owner owner =
        scenario->context->ownership.owners[0];

    ++scenario->context->ownership.owners[0].generation;
    EXPECT_TRUE(
        micros_pm_control_runtime_validate_reservation(
            &scenario->context->control,
            &scenario->context->objects,
            &scenario->context->ownership,
            &scenario->context->vm
        ) == MICROS_PM_CONTROL_ERROR_INVARIANT
    );
    scenario->context->ownership.owners[0] = owner;
    EXPECT_TRUE(
        micros_pm_control_runtime_validate_reservation(
            &scenario->context->control,
            &scenario->context->objects,
            &scenario->context->ownership,
            &scenario->context->vm
        ) == MICROS_PM_CONTROL_OK
    );
    return true;
}

static bool release_child_vm(
    struct pm_control_exit_scenario *scenario
)
{
    struct pm_control_execution_test_context *context =
        scenario->context;
    struct micros_vm_exit_release_action vm_release;
    struct micros_frame_vm_process_release_plan ownership_release;
    uint64_t data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    size_t index;

    EXPECT_TRUE(
        micros_vm_exit_release_preflight(
            &context->vm,
            scenario->exit_token,
            context->load_token,
            context->mapping_generation,
            &vm_release
        ) == MICROS_VM_HANDOFF_OK
    );
    /* Nonzero dynamic counts must reject static VM exit release. */
    context->vm.mappings[scenario->child.slot].dynamic_page_count = 1;
    EXPECT_TRUE(
        micros_vm_exit_release_preflight(
            &context->vm, scenario->exit_token, context->load_token,
            context->mapping_generation, &vm_release
        ) == MICROS_VM_HANDOFF_ERROR_STATE
    );
    context->vm.mappings[scenario->child.slot].dynamic_page_count = 0;
    context->vm.mappings[scenario->child.slot].hidden_page_count = 1;
    EXPECT_TRUE(
        micros_vm_exit_release_preflight(
            &context->vm, scenario->exit_token, context->load_token,
            context->mapping_generation, &vm_release
        ) == MICROS_VM_HANDOFF_ERROR_STATE
    );
    context->vm.mappings[scenario->child.slot].hidden_page_count = 0;
    for (index = 0; index < vm_release.entry_count; ++index) {
        data_frames[index] =
            vm_release.entries[index].physical_address;
    }
    EXPECT_TRUE(
        micros_frame_ownership_vm_release_process_preflight(
            &context->ownership,
            scenario->child,
            data_frames,
            vm_release.entry_count,
            vm_release.table_frames,
            &ownership_release
        ) == MICROS_FRAME_OWNERSHIP_OK
    );
    context->objects.processes[
        scenario->child.slot
    ].address_space_root = 0;
    micros_frame_ownership_vm_release_process_commit_prevalidated(
        &context->ownership,
        &ownership_release
    );
    micros_vm_exit_release_commit_prevalidated(
        &context->vm,
        scenario->child
    );
    return (
        micros_pm_control_runtime_validate_reservation(
            &context->control,
            &context->objects,
            &context->ownership,
            &context->vm
        ) == MICROS_PM_CONTROL_OK
    );
}

static bool release_count_corruption_preserves_state(
    struct pm_control_exit_scenario *scenario
)
{
    struct pm_control_execution_test_context *context = scenario->context;
    struct micros_pm_control_release_exited_plan release;
    struct micros_pm_control_release_exited_plan sentinel;
    struct micros_pm_control_state state_snapshot = context->control;
    struct micros_vm_handoff_state vm_snapshot = context->vm;
    struct micros_kernel_objects objects_snapshot;
    const size_t process_count = context->objects.live_process_count;

    EXPECT_TRUE(context->objects.max_threads_per_process == 1 && context->objects.live_thread_count == 1);
    context->objects.live_process_count = 1;
    objects_snapshot = context->objects;
    memset(&sentinel, 0xa5, sizeof(sentinel));
    release = sentinel;
    EXPECT_TRUE(
        micros_pm_control_release_exited_preflight(
            &context->control, &context->objects, &context->vm,
            scenario->exit_token + 1, &release
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && memcmp(&release, &sentinel, sizeof(release)) == 0
        && micros_pm_control_release_exited_preflight(
            &context->control, &context->objects, &context->vm,
            scenario->exit_token, &release
        ) == MICROS_PM_CONTROL_ERROR_INVARIANT
        && memcmp(&release, &sentinel, sizeof(release)) == 0
        && memcmp(&context->control, &state_snapshot, sizeof(state_snapshot)) == 0
        && memcmp(&context->objects, &objects_snapshot, sizeof(objects_snapshot)) == 0
        && memcmp(&context->vm, &vm_snapshot, sizeof(vm_snapshot)) == 0
    );
    context->objects.live_process_count = process_count;
    return true;
}

static bool release_child_process(
    struct pm_control_exit_scenario *scenario
)
{
    struct pm_control_execution_test_context *context =
        scenario->context;
    struct micros_pm_control_release_exited_plan release;
    const struct micros_process *stale_process = NULL;

    EXPECT_TRUE(
        micros_pm_control_release_exited_preflight(
            &context->control,
            &context->objects,
            &context->vm,
            scenario->exit_token + 1,
            &release
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && micros_pm_control_release_exited_preflight(
            &context->control,
            &context->objects,
            &context->vm,
            scenario->exit_token,
            &release
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_release_exited_commit_prevalidated(
        &context->control,
        &context->objects,
        &release
    );
    EXPECT_TRUE(
        context->control.exit.phase == MICROS_PM_CONTROL_EXIT_NONE
        && context->control.reservation_origin == 4
        && context->control.last_exit_token == scenario->exit_token
        && context->objects.processes[
            scenario->child.slot
        ].slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE
        && context->objects.processes[
            scenario->child.slot
        ].generation == scenario->child.generation
        && micros_process_resolve(
            &context->objects,
            scenario->child,
            &stale_process
        ) == MICROS_KERNEL_OBJECT_ERROR_STALE
        && stale_process == NULL
        && micros_pm_control_state_validate_objects(
            &context->control,
            &context->objects
        ) == MICROS_PM_CONTROL_OK
        && micros_kernel_objects_validate(&context->objects)
            == MICROS_KERNEL_OBJECT_OK
        && micros_endpoint_registry_validate_objects(
            &context->endpoints,
            &context->objects
        ) == MICROS_ENDPOINT_OK
        && micros_vm_handoff_state_validate(&context->vm)
            == MICROS_VM_HANDOFF_OK
    );
    return true;
}

static bool test_fault_killed_exit_path(
    struct pm_control_execution_test_context *context
)
{
    struct micros_thread_handle thread;
    struct micros_pm_fault_exit_info info = {0};
    struct micros_pm_control_exit_begin_plan begin;
    struct micros_syscall_arguments args = {
        .a0 = MICROS_PM_CONTROL_FAULT_DEQUEUE,
        .a1 = UINT64_C(0x40008000),
        .a2 = MICROS_PM_FAULT_EXIT_INFO_SIZE,
        .a7 = MICROS_SYSCALL_ABI_PM_CONTROL,
    };
    struct micros_pm_control_request decoded;
    uint32_t child_endpoint;

    EXPECT_TRUE(micros_pm_control_decode(&args, &decoded) == MICROS_SYSCALL_ABI_OK
        && decoded.command == MICROS_PM_CONTROL_FAULT_DEQUEUE
        && decoded.output_address == args.a1);
    args.a2 = MICROS_PM_FAULT_EXIT_INFO_SIZE - 8;
    EXPECT_TRUE(micros_pm_control_decode(&args, &decoded) == MICROS_SYSCALL_ABI_ARGUMENT);

    EXPECT_TRUE(pm_control_execution_test_initialize_fixture(context));
    EXPECT_TRUE(pm_control_execution_test_activate_child(context, &thread));
    child_endpoint = pm_control_execution_test_process_endpoint(context->child);

    /* Park child in RTS_PAGEFAULT | RTS_INACTIVE with IPC clear, but NOT yet PM_CLAIMED. */
    EXPECT_TRUE(micros_thread_runtime_flags_set(
        &context->objects, thread, MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
    ) == MICROS_KERNEL_OBJECT_OK);
    EXPECT_TRUE(micros_pm_control_exit_begin_preflight(
        &context->control, &context->objects, &context->endpoints, &context->vm,
        child_endpoint, &begin
    ) == MICROS_PM_CONTROL_ERROR_STATE);

    /* Enqueue a queued core-service fault ahead of child's fault, remove it via
     * micros_vm_handoff_remove_pm_fault_slot (reincarnation cleanup), and verify child pops cleanly! */
    {
        uint16_t core_slot = (context->child.slot == 7U) ? 8U : 7U;

        context->vm.faults[core_slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_KILLED,
            .cause = 15,
            .endpoint = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | core_slot,
        };
        context->vm.faults[context->child.slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_KILLED,
            .cause = 15,
            .endpoint = child_endpoint,
            .fault_token = 77,
            .fault_address = UINT64_C(0x40200000),
            .fault_pc = UINT64_C(0x40000100),
        };
        context->vm.pm_fault_queue[0] = core_slot;
        context->vm.pm_fault_queue[1] = context->child.slot;
        context->vm.pm_fault_head = 0;
        context->vm.pm_fault_count = 2;
        micros_vm_handoff_remove_pm_fault_slot(&context->vm, core_slot);
        EXPECT_TRUE(
            context->vm.pm_fault_count == 1
            && context->vm.faults[core_slot].state == MICROS_VM_FAULT_STATE_NONE
        );
    }
    EXPECT_TRUE(micros_vm_handoff_pop_pm_fault_exit(&context->vm, &info));
    EXPECT_TRUE(info.version == MICROS_PM_FAULT_EXIT_INFO_VERSION
        && info.size == MICROS_PM_FAULT_EXIT_INFO_SIZE
        && info.endpoint == child_endpoint
        && info.cause == 15
        && context->vm.pm_fault_count == 0
        && context->vm.faults[context->child.slot].state == MICROS_VM_FAULT_STATE_PM_CLAIMED);
    EXPECT_TRUE(!micros_vm_handoff_pop_pm_fault_exit(&context->vm, &info));

    EXPECT_TRUE(micros_pm_control_exit_begin_preflight(
        &context->control, &context->objects, &context->endpoints, &context->vm,
        child_endpoint, &begin
    ) == MICROS_PM_CONTROL_OK);
    micros_pm_control_exit_begin_commit_prevalidated(
        &context->control, &context->objects, &context->endpoints, &begin
    );
    EXPECT_TRUE(context->objects.threads[thread.slot].runtime_flags == MICROS_THREAD_RTS_INACTIVE);
    EXPECT_TRUE(micros_pm_control_state_validate_objects(&context->control, &context->objects)
        == MICROS_PM_CONTROL_OK);
    EXPECT_TRUE(micros_pm_control_runtime_validate_vm_reservation(
        &context->control, &context->objects, &context->ownership, &context->vm
    ) == MICROS_PM_CONTROL_OK);
    return true;
}

static bool test_transactional_exec_lifecycle(
    struct pm_control_execution_test_context *context,
    bool stop_on_entry
)
{
    struct micros_thread_handle thread;
    struct micros_process_handle caller;
    struct micros_process_handle staging;
    struct micros_pm_control_reserve_plan reserve;
    struct micros_pm_control_abort_plan abort_plan;
    struct micros_pm_control_prepare_plan prepare_plan;
    struct micros_pm_control_exec_begin_plan exec_begin;
    struct micros_pm_control_exec_finish_plan exec_finish;
    struct micros_vm_load_begin_plan vm_begin;
    struct micros_vm_scratch_map_request map_req;
    struct micros_vm_scratch_commit_request commit_req;
    struct micros_vm_scratch_plan scratch_plan;
    struct micros_frame_vm_claim_plan claim;
    struct micros_vm_load_freeze_plan freeze_req;
    struct micros_vm_load_freeze_state_plan freeze_plan;
    struct micros_frame_vm_freeze_plan owner_freeze;
    struct micros_vm_exec_swap_action swap_action;
    struct micros_frame_vm_process_release_plan old_release;
    struct micros_frame_vm_process_rebind_plan new_rebind;
    struct micros_vm_kernel_mapping_entry staged_entries[4];
    uint64_t old_data_frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    uint64_t new_data_frames[4];
    uint64_t new_table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT];
    uint32_t caller_endpoint;
    uint64_t staging_base = UINT64_C(0x00600000);
    uint64_t saved_sstatus;
    uint64_t saved_reply_token;
    size_t i;

    EXPECT_TRUE(pm_control_execution_test_initialize_fixture(context));
    EXPECT_TRUE(
        pm_control_execution_test_activate_child(context, &thread)
        && pm_control_execution_test_block_child_in_exit_call(context, thread)
    );
    caller = context->child;
    caller_endpoint = pm_control_execution_test_process_endpoint(caller);

    /* Dirty caller registers and simulate SCHED-managed expired quantum before EXEC_BEGIN. */
    saved_sstatus = context->objects.threads[thread.slot].user_context.sstatus;
    saved_reply_token = context->objects.threads[thread.slot].ipc_reply_token;
    context->objects.threads[thread.slot].user_context.a0 = UINT64_C(0xdeadbeef);
    context->objects.threads[thread.slot].user_context.ra = UINT64_C(0xcafebabe);
    context->objects.threads[thread.slot].sched_managed = true;
    context->objects.threads[thread.slot].sched_event_queued = true;
    context->objects.threads[thread.slot].runtime_flags |= MICROS_THREAD_RTS_NO_QUANTUM;

    /* 1. Reserve staging slot S and freeze a new image into S. */
    EXPECT_TRUE(
        micros_pm_control_reserve_preflight(&context->control, &context->objects, &reserve)
            == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_reserve_commit_prevalidated(&context->control, &context->objects, &reserve);
    staging = reserve.process;
    EXPECT_TRUE(staging.slot != caller.slot);

    EXPECT_TRUE(
        micros_vm_load_begin_preflight(&context->vm, reserve.transaction, staging, true, &vm_begin)
            == MICROS_VM_HANDOFF_OK
    );
    micros_vm_load_begin_commit_prevalidated(&context->vm, &vm_begin);

    staged_entries[0] = (struct micros_vm_kernel_mapping_entry){
        .virtual_address = MICROS_APPLICATION_ENTRY,
        .physical_address = staging_base,
        .permissions = MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_EXECUTE,
    };
    staged_entries[1] = (struct micros_vm_kernel_mapping_entry){
        .virtual_address = MICROS_APPLICATION_ENTRY + MICROS_SV39_PAGE_SIZE,
        .physical_address = staging_base + MICROS_SV39_PAGE_SIZE,
        .permissions = MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ,
    };
    staged_entries[2] = (struct micros_vm_kernel_mapping_entry){
        .virtual_address = MICROS_APPLICATION_ENTRY + 2 * MICROS_SV39_PAGE_SIZE,
        .physical_address = staging_base + 2 * MICROS_SV39_PAGE_SIZE,
        .permissions = MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE,
    };
    staged_entries[3] = (struct micros_vm_kernel_mapping_entry){
        .virtual_address = MICROS_APPLICATION_STACK_BASE,
        .physical_address = staging_base + 3 * MICROS_SV39_PAGE_SIZE,
        .permissions = MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE,
    };
    for (i = 0; i < 4; ++i) {
        new_data_frames[i] = staged_entries[i].physical_address;
        map_req = (struct micros_vm_scratch_map_request){
            .load_token = vm_begin.load_token,
            .virtual_address = staged_entries[i].virtual_address,
            .physical_address = staged_entries[i].physical_address,
            .permissions = staged_entries[i].permissions,
        };
        commit_req = (struct micros_vm_scratch_commit_request){
            .load_token = vm_begin.load_token,
            .virtual_address = staged_entries[i].virtual_address,
            .physical_address = staged_entries[i].physical_address,
        };
        EXPECT_TRUE(
            micros_vm_scratch_map_preflight(&context->vm, &context->ownership, &map_req, &scratch_plan)
                == MICROS_VM_HANDOFF_OK
            && micros_frame_ownership_vm_claim_preflight(
                &context->ownership, staged_entries[i].physical_address, &claim
            ) == MICROS_FRAME_OWNERSHIP_OK
        );
        micros_frame_ownership_vm_claim_commit_prevalidated(&context->ownership, &claim);
        micros_vm_scratch_map_commit_prevalidated(&context->vm, &scratch_plan);
        EXPECT_TRUE(
            micros_vm_scratch_commit_preflight(&context->vm, &commit_req, &scratch_plan)
                == MICROS_VM_HANDOFF_OK
        );
        micros_vm_scratch_commit_commit_prevalidated(&context->vm, &scratch_plan);
    }
    memset(&freeze_req, 0, sizeof(freeze_req));
    freeze_req.version = MICROS_VM_LOAD_FREEZE_PLAN_VERSION;
    freeze_req.size = MICROS_VM_LOAD_FREEZE_PLAN_SIZE;
    freeze_req.load_token = vm_begin.load_token;
    freeze_req.entry = MICROS_APPLICATION_ENTRY;
    freeze_req.stack_pointer = MICROS_APPLICATION_STACK_TOP - 80;
    freeze_req.image_page_count = 3;
    freeze_req.data_page_count = 4;
    for (i = 0; i < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++i) {
        new_table_frames[i] = staging_base + (4 + i) * MICROS_SV39_PAGE_SIZE;
        freeze_req.table_frames[i] = new_table_frames[i];
    }
    freeze_req.page_plan_digest = micros_vm_load_page_plan_digest(3, 4, staged_entries);
    EXPECT_TRUE(
        micros_vm_load_freeze_preflight(&context->vm, &context->ownership, &freeze_req, &freeze_plan)
            == MICROS_VM_HANDOFF_OK
        && micros_frame_ownership_vm_freeze_preflight(
            &context->ownership, staging, new_data_frames, 4, new_table_frames, &owner_freeze
        ) == MICROS_FRAME_OWNERSHIP_OK
    );
    micros_frame_ownership_vm_freeze_commit_prevalidated(&context->ownership, &owner_freeze);
    micros_vm_load_freeze_commit_prevalidated(&context->vm, &freeze_plan);
    EXPECT_TRUE(
        micros_process_attach_address_space(
            &context->objects, staging, new_table_frames[0]
        ) == MICROS_KERNEL_OBJECT_OK
    );

    /* 2. Negative EXEC_BEGIN checks + valid EXEC_BEGIN commit. */
    EXPECT_TRUE(
        micros_pm_control_exec_begin_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            pm_control_execution_test_process_endpoint(context->pm_process),
            reserve.transaction, vm_begin.load_token, freeze_plan.mapping_generation, &exec_begin
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );
    EXPECT_TRUE(
        micros_pm_control_exec_begin_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            caller_endpoint, reserve.transaction, vm_begin.load_token,
            freeze_plan.mapping_generation + 1, &exec_begin
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );
    EXPECT_TRUE(
        micros_pm_control_exec_begin_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            caller_endpoint, reserve.transaction, vm_begin.load_token,
            freeze_plan.mapping_generation, &exec_begin
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_exec_begin_commit_prevalidated(&context->control, &context->objects, &exec_begin);
    EXPECT_TRUE(
        saved_reply_token != 0
        && context->objects.threads[thread.slot].ipc_reply_token == 0
        && context->objects.threads[thread.slot].ipc_reply_callee == 0
        && context->objects.threads[thread.slot].ipc_reply_phase == MICROS_IPC_REPLY_PHASE_NONE
        && context->objects.threads[thread.slot].ipc_receive_buffer == 0
        && micros_thread_ipc_state_is_clear(&context->objects.threads[thread.slot])
        && context->control.exec.phase == MICROS_PM_CONTROL_EXEC_ACTIVE
        && context->objects.threads[thread.slot].sched_managed
        && !context->objects.threads[thread.slot].sched_event_queued
        && context->objects.threads[thread.slot].runtime_flags == MICROS_THREAD_RTS_INACTIVE
        && micros_pm_control_state_validate_objects(&context->control, &context->objects)
            == MICROS_PM_CONTROL_OK
        && micros_pm_control_runtime_validate_reservation(
            &context->control, &context->objects, &context->ownership, &context->vm
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_runtime_validate_vm_reservation(
            &context->control, &context->objects, &context->ownership, &context->vm
        ) == MICROS_PM_CONTROL_OK
    );

    /* Reject ABORT_RESERVED, PREPARE_EXECUTION, and premature EXEC_FINISH during EXEC_ACTIVE. */
    EXPECT_TRUE(
        micros_pm_control_abort_preflight(
            &context->control, &context->objects, reserve.transaction, &abort_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && micros_pm_control_prepare_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            reserve.transaction, vm_begin.load_token, freeze_plan.mapping_generation, &prepare_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && micros_pm_control_exec_finish_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            caller_endpoint, reserve.transaction, vm_begin.load_token,
            freeze_plan.mapping_generation, false, &exec_finish
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );

    /* 3. Execute VM_EXEC_SWAP + ownership release/rebind + address-space root swap. */
    EXPECT_TRUE(
        micros_vm_exec_swap_preflight(
            &context->vm, caller, exec_begin.old_load_token, exec_begin.old_mapping_generation,
            reserve.transaction, staging, vm_begin.load_token, freeze_plan.mapping_generation,
            &swap_action
        ) == MICROS_VM_HANDOFF_OK
    );
    for (i = 0; i < swap_action.old_entry_count; ++i) {
        old_data_frames[i] = swap_action.old_entries[i].physical_address;
    }
    EXPECT_TRUE(
        micros_frame_ownership_vm_release_process_preflight(
            &context->ownership, caller, old_data_frames, swap_action.old_entry_count,
            swap_action.old_table_frames, &old_release
        ) == MICROS_FRAME_OWNERSHIP_OK
        && micros_frame_ownership_vm_rebind_process_preflight(
            &context->ownership, staging, caller,
            swap_action.old_entry_count + MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT,
            new_data_frames, swap_action.new_entry_count, swap_action.new_table_frames, &new_rebind
        ) == MICROS_FRAME_OWNERSHIP_OK
        && micros_process_detach_address_space(
            &context->objects, staging, swap_action.new_root_physical_address
        ) == MICROS_KERNEL_OBJECT_OK
        && micros_process_replace_address_space(
            &context->objects, caller, swap_action.old_root_physical_address,
            swap_action.new_root_physical_address
        ) == MICROS_KERNEL_OBJECT_OK
    );
    micros_frame_ownership_vm_release_process_commit_prevalidated(&context->ownership, &old_release);
    micros_frame_ownership_vm_rebind_process_commit_prevalidated(&context->ownership, &new_rebind);
    micros_vm_exec_swap_commit_prevalidated(&context->vm, &swap_action);
    micros_pm_control_exec_mark_swapped_prevalidated(&context->control, swap_action.final_load_token);

    EXPECT_TRUE(
        context->control.exec.phase == MICROS_PM_CONTROL_EXEC_SWAPPED
        && micros_pm_control_state_validate_objects(&context->control, &context->objects)
            == MICROS_PM_CONTROL_OK
        && micros_pm_control_runtime_validate_reservation(
            &context->control, &context->objects, &context->ownership, &context->vm
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_runtime_validate_vm_reservation(
            &context->control, &context->objects, &context->ownership, &context->vm
        ) == MICROS_PM_CONTROL_OK
    );

    /* 4. EXEC_FINISH releases staging slot S, resets caller thread context/IPC, and
     * either enqueues ready or atomically holds stopped at _start for traced processes. */
    EXPECT_TRUE(
        micros_pm_control_exec_finish_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            caller_endpoint, reserve.transaction, swap_action.final_load_token,
            freeze_plan.mapping_generation, stop_on_entry, &exec_finish
        ) == MICROS_PM_CONTROL_OK
        && exec_finish.stop_on_entry == stop_on_entry
    );
    micros_pm_control_exec_finish_commit_prevalidated(
        &context->control, &context->objects, &exec_finish
    );

    EXPECT_TRUE(
        context->control.active_transaction == 0
        && context->control.exec.phase == MICROS_PM_CONTROL_EXEC_NONE
        && context->objects.processes[staging.slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE
        && context->objects.processes[caller.slot].address_space_root == new_table_frames[0]
        && context->objects.threads[thread.slot].runtime_flags
            == (stop_on_entry ? MICROS_THREAD_RTS_SIGNAL_STOP : 0U)
        && context->objects.threads[thread.slot].ready_linked == !stop_on_entry
        && context->objects.threads[thread.slot].user_context.sepc == MICROS_APPLICATION_ENTRY
        && context->objects.threads[thread.slot].user_context.sp == MICROS_APPLICATION_STACK_TOP - 80
        && context->objects.threads[thread.slot].user_context.sstatus == saved_sstatus
        && context->objects.threads[thread.slot].user_context.a0 == 0
        && context->objects.threads[thread.slot].user_context.ra == 0
        && context->objects.threads[thread.slot].ipc_reply_token == 0
        && micros_pm_control_state_validate_objects(&context->control, &context->objects)
            == MICROS_PM_CONTROL_OK
        && micros_endpoint_registry_validate_objects(&context->endpoints, &context->objects)
            == MICROS_ENDPOINT_OK
        && micros_frame_ownership_validate(&context->ownership) == MICROS_FRAME_OWNERSHIP_OK
        && micros_vm_handoff_state_validate(&context->vm) == MICROS_VM_HANDOFF_OK
    );
    if (stop_on_entry) {
        struct micros_pm_control_signal_stop_plan stop_plan;

        EXPECT_TRUE(
            micros_pm_control_signal_stop_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                caller_endpoint, false, &stop_plan
            ) == MICROS_PM_CONTROL_OK
        );
        micros_pm_control_signal_stop_commit_prevalidated(&context->objects, &stop_plan);
        EXPECT_TRUE(
            context->objects.threads[thread.slot].runtime_flags == 0U
            && context->objects.threads[thread.slot].ready_linked
        );
    }
    return true;
}

static bool test_fork_prepare_activate_and_abort(
    struct pm_control_execution_test_context *context
)
{
    struct micros_thread_handle parent_thread;
    struct micros_process_handle parent;
    uint32_t parent_endpoint;
    struct micros_pm_control_reserve_plan reserve;
    struct micros_process_handle child;
    struct micros_vm_load_begin_plan vm_begin;
    struct micros_vm_fork_clone_plan clone_req = {0};
    struct micros_vm_fork_clone_state_plan clone_plan = {0};
    struct micros_frame_vm_freeze_plan clone_ownership;
    struct micros_pm_control_prepare_plan fork_prepare;
    struct micros_pm_control_execution_binding fork_binding = {0};
    struct micros_pm_control_abort_prepared_plan abort_plan;
    struct micros_pm_control_activate_plan activate_plan;
    uint64_t fork_base_pa = UINT64_C(0x00600000);
    size_t i;

    EXPECT_TRUE(pm_control_execution_test_initialize_fixture(context));
    EXPECT_TRUE(
        pm_control_execution_test_activate_child(context, &parent_thread)
        && pm_control_execution_test_block_child_in_exit_call(context, parent_thread)
    );
    parent = context->child;
    parent_endpoint = pm_control_execution_test_process_endpoint(parent);

    /* Give parent distinctive user registers while waiting in canonical RTS_IPC_REPLY on PM. */
    context->objects.threads[parent_thread.slot].user_context.sepc = MICROS_APPLICATION_ENTRY + 0x100;
    context->objects.threads[parent_thread.slot].user_context.sp = MICROS_APPLICATION_STACK_TOP - 128;
    context->objects.threads[parent_thread.slot].user_context.ra = UINT64_C(0x40000240);
    context->objects.threads[parent_thread.slot].user_context.s0 = UINT64_C(0x1122334455667788);
    context->objects.threads[parent_thread.slot].user_context.a0 = UINT64_C(0x999);
    context->objects.threads[parent_thread.slot].ipc_receive_buffer = MICROS_APPLICATION_STACK_TOP - 64;

    /* Reserve child process and fork-clone static mappings. */
    EXPECT_TRUE(
        micros_pm_control_reserve_preflight(&context->control, &context->objects, &reserve)
            == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_reserve_commit_prevalidated(&context->control, &context->objects, &reserve);
    child = reserve.process;
    EXPECT_TRUE(
        micros_vm_load_begin_preflight(&context->vm, reserve.transaction, child, true, &vm_begin)
            == MICROS_VM_HANDOFF_OK
    );
    micros_vm_load_begin_commit_prevalidated(&context->vm, &vm_begin);

    clone_req.version = MICROS_VM_FORK_CLONE_PLAN_VERSION;
    clone_req.size = MICROS_VM_FORK_CLONE_PLAN_SIZE;
    clone_req.parent_endpoint = parent_endpoint;
    clone_req.entry_count = context->vm.mappings[parent.slot].entry_count;
    clone_req.parent_load_token = context->vm.mappings[parent.slot].load_token;
    clone_req.child_load_token = vm_begin.load_token;
    for (i = 0; i < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++i) {
        clone_req.table_frames[i] = fork_base_pa + i * MICROS_FRAME_SIZE;
    }
    for (i = 0; i < clone_req.entry_count; ++i) {
        clone_req.data_frames[i] =
            fork_base_pa + (MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT + i) * MICROS_FRAME_SIZE;
    }
    EXPECT_TRUE(
        micros_vm_fork_clone_preflight(
            &context->vm, &context->ownership, parent, &clone_req, &clone_plan
        ) == MICROS_VM_HANDOFF_OK
        && micros_frame_ownership_vm_fork_clone_preflight(
            &context->ownership, child, clone_req.data_frames, clone_req.entry_count,
            clone_req.table_frames, &clone_ownership
        ) == MICROS_FRAME_OWNERSHIP_OK
        && micros_process_attach_address_space(
            &context->objects, child, clone_req.table_frames[0]
        ) == MICROS_KERNEL_OBJECT_OK
    );
    micros_frame_ownership_vm_fork_clone_commit_prevalidated(&context->ownership, &clone_ownership);
    micros_vm_fork_clone_commit_prevalidated(&context->vm, &clone_plan);

    /* Reject PREPARE_FORK if parent is not waiting on PM. */
    context->objects.threads[parent_thread.slot].ipc_reply_callee = parent_endpoint;
    EXPECT_TRUE(
        micros_pm_control_prepare_fork_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            reserve.transaction, vm_begin.load_token, clone_plan.freeze.mapping_generation,
            parent_endpoint, 9, &fork_prepare
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );
    context->objects.threads[parent_thread.slot].ipc_reply_callee = context->control.endpoint;

    /* Valid PREPARE_FORK clones parent context with a0=0 and encodes child reply pid=0, self=9. */
    EXPECT_TRUE(
        micros_pm_control_prepare_fork_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            reserve.transaction, vm_begin.load_token, clone_plan.freeze.mapping_generation,
            parent_endpoint, 9, &fork_prepare
        ) == MICROS_PM_CONTROL_OK
        && fork_prepare.fork_parent_endpoint == parent_endpoint
        && fork_prepare.fork_receive_buffer == MICROS_APPLICATION_STACK_TOP - 64
        && fork_prepare.initial_context.sepc == MICROS_APPLICATION_ENTRY + 0x100
        && fork_prepare.initial_context.sp == MICROS_APPLICATION_STACK_TOP - 128
        && fork_prepare.initial_context.ra == UINT64_C(0x40000240)
        && fork_prepare.initial_context.s0 == UINT64_C(0x1122334455667788)
        && fork_prepare.initial_context.a0 == MICROS_SYSCALL_ABI_OK
        && fork_prepare.initial_context.sstatus == 0
        && fork_prepare.fork_child_reply.source == context->control.endpoint
        && fork_prepare.fork_child_reply.type == MICROS_PM_MESSAGE_RESULT
        && fork_prepare.fork_child_reply.payload[4] == (uint8_t)(MICROS_PM_MESSAGE_FORK & 0xff)
        && fork_prepare.fork_child_reply.payload[16] == 0
        && fork_prepare.fork_child_reply.payload[32] == 9
    );

    fork_binding.thread = fork_prepare.thread;
    fork_binding.hart = (struct micros_hart_handle){
        MICROS_APPLICATION_SCHEDULER_HART,
        context->objects.harts[MICROS_APPLICATION_SCHEDULER_HART].generation,
    };
    fork_binding.kernel_stack_bottom = UINT64_C(0x80200000);
    fork_binding.kernel_stack_top = UINT64_C(0x80204000);
    fork_binding.context = fork_prepare.initial_context;
    fork_binding.context.sstatus = context->objects.threads[parent_thread.slot].user_context.sstatus;
    micros_pm_control_prepare_commit_prevalidated(
        &context->control, &context->objects, &context->endpoints, &context->vm,
        &fork_prepare, &fork_binding
    );
    EXPECT_TRUE(
        context->control.prepared.fork_parent_endpoint == parent_endpoint
        && micros_pm_control_state_validate_objects(&context->control, &context->objects)
            == MICROS_PM_CONTROL_OK
        && micros_pm_control_abort_prepared_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            reserve.transaction, vm_begin.load_token, clone_plan.freeze.mapping_generation,
            fork_prepare.prepared_token, &abort_plan
        ) == MICROS_PM_CONTROL_OK
    );

    /* ABORT_PREPARED must reject non-zero dynamic/shared counters on fork child,
     * while prepared_vm_reservation_relation_is_valid allows shared counts on fork child
     * and rejects them on non-fork spawn child. */
    context->vm.mappings[child.slot].shared_mapped_count = 1;
    EXPECT_TRUE(
        micros_pm_control_runtime_validate_vm_reservation(
            &context->control, &context->objects, &context->ownership, &context->vm
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_abort_prepared_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            reserve.transaction, vm_begin.load_token, clone_plan.freeze.mapping_generation,
            fork_prepare.prepared_token, &abort_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );
    context->control.prepared.fork_parent_endpoint = 0;
    EXPECT_TRUE(
        micros_pm_control_runtime_validate_vm_reservation(
            &context->control, &context->objects, &context->ownership, &context->vm
        ) != MICROS_PM_CONTROL_OK
    );
    context->control.prepared.fork_parent_endpoint = parent_endpoint;
    context->vm.mappings[child.slot].shared_mapped_count = 0;

    /* Activate forked child cleanly. */
    EXPECT_TRUE(
        micros_pm_control_activate_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            reserve.transaction, vm_begin.load_token, clone_plan.freeze.mapping_generation,
            fork_prepare.prepared_token, &activate_plan
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_activate_commit_prevalidated(
        &context->control, &context->objects, &context->endpoints, &context->vm, &activate_plan
    );
    EXPECT_TRUE(
        context->control.active_transaction == 0
        && context->control.prepared.token == 0
        && context->objects.threads[fork_prepare.thread.slot].runtime_flags == 0
        && context->objects.threads[fork_prepare.thread.slot].ready_linked
        && context->objects.threads[fork_prepare.thread.slot].user_context.a0 == 0
        && context->objects.threads[fork_prepare.thread.slot].user_context.s0
            == UINT64_C(0x1122334455667788)
        && micros_pm_control_state_validate_objects(&context->control, &context->objects)
            == MICROS_PM_CONTROL_OK
        && micros_frame_ownership_validate(&context->ownership) == MICROS_FRAME_OWNERSHIP_OK
        && micros_vm_handoff_state_validate(&context->vm) == MICROS_VM_HANDOFF_OK
    );
    return true;
}

static bool test_signal_stage_return_stop_and_kill_begin(
    struct pm_control_execution_test_context *context
)
{
    struct micros_process_handle child;
    struct micros_thread_handle child_thread;
    struct micros_pm_control_signal_stage_plan stage_plan;
    struct micros_pm_control_signal_stop_plan stop_plan;
    struct micros_pm_control_signal_return_plan ret_plan;
    struct micros_pm_control_exit_begin_plan kill_plan;
    struct micros_pm_control_exit_detach_plan detach_plan;
    struct micros_pm_signal_delivery delivery = {
        .signo = MICROS_SIGUSR1,
        .flags = MICROS_SA_NODEFER,
        .handler_pc = MICROS_APPLICATION_ENTRY + 0x40,
        .restorer_pc = MICROS_APPLICATION_ENTRY + 0x80,
        .saved_mask = MICROS_SIGNAL_BIT(MICROS_SIGUSR2),
    };
    struct micros_signal_frame frame;
    uint32_t child_endpoint = 0;

    EXPECT_TRUE(
        pm_control_execution_test_initialize_fixture(context)
        && pm_control_execution_test_activate_child(context, &child_thread)
    );
    child = context->child;
    child_endpoint = pm_control_execution_test_process_endpoint(child);

    /* 1. SIGNAL_STAGE succeeds once and rejects duplicate staging until cleared. */
    EXPECT_TRUE(
        micros_pm_control_signal_stage_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &delivery, &stage_plan
        ) == MICROS_PM_CONTROL_OK
        && !stage_plan.clear_fault
    );
    micros_pm_control_signal_stage_commit_prevalidated(&context->objects, &context->vm, &stage_plan);
    EXPECT_TRUE(
        context->objects.threads[child_thread.slot].signal_frame_pending
        && context->objects.threads[child_thread.slot].signal_delivery.signo == MICROS_SIGUSR1
        && micros_pm_control_signal_stage_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &delivery, &stage_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );
    context->objects.threads[child_thread.slot].signal_frame_pending = false;
    memset(
        &context->objects.threads[child_thread.slot].signal_delivery, 0,
        sizeof(context->objects.threads[child_thread.slot].signal_delivery)
    );

    /* 2. SIGNAL_STOP sets/unsets RTS_SIGNAL_STOP and unlinks/re-enqueues on ready queue. */
    EXPECT_TRUE(
        context->objects.threads[child_thread.slot].ready_linked
        && micros_pm_control_signal_stop_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, &stop_plan
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_signal_stop_commit_prevalidated(&context->objects, &stop_plan);
    EXPECT_TRUE(
        !context->objects.threads[child_thread.slot].ready_linked
        && (context->objects.threads[child_thread.slot].runtime_flags
            & MICROS_THREAD_RTS_SIGNAL_STOP) != 0
        && micros_pm_control_signal_stop_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, false, &stop_plan
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_signal_stop_commit_prevalidated(&context->objects, &stop_plan);
    EXPECT_TRUE(
        context->objects.threads[child_thread.slot].ready_linked
        && context->objects.threads[child_thread.slot].runtime_flags == 0
    );

    /* 3. SIGNAL_RETURN validates frame, sanitizes sstatus, restores registers, and clears IPC_REPLY. */
    EXPECT_TRUE(
        pm_control_execution_test_block_child_in_exit_call(context, child_thread)
    );
    context->objects.threads[child_thread.slot].ipc_reply_phase = MICROS_IPC_REPLY_PHASE_RETURNED;

    memset(&frame, 0, sizeof(frame));
    frame.magic = MICROS_SIGNAL_FRAME_MAGIC;
    frame.version = MICROS_SIGNAL_FRAME_VERSION;
    frame.signo = MICROS_SIGUSR1;
    frame.saved_mask = MICROS_SIGNAL_BIT(MICROS_SIGTERM);
    frame.saved_context.sepc = MICROS_APPLICATION_ENTRY + 0x120;
    frame.saved_context.sp = MICROS_APPLICATION_STACK_TOP - 256;
    frame.saved_context.a0 = UINT64_C(0xdeadbeef);
    frame.saved_context.sstatus = UINT64_C(0xffffffff); /* attempted privilege escalation must be sanitized! */
    EXPECT_TRUE(
        micros_pm_control_signal_return_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &frame, &ret_plan
        ) == MICROS_PM_CONTROL_OK
        && ret_plan.restored_context.sstatus != UINT64_C(0xffffffff)
        && ret_plan.restored_context.a0 == UINT64_C(0xdeadbeef)
        && ret_plan.result.saved_mask == MICROS_SIGNAL_BIT(MICROS_SIGTERM)
    );
    frame.magic = 0;
    EXPECT_TRUE(
        micros_pm_control_signal_return_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &frame, &ret_plan
        ) == MICROS_PM_CONTROL_ERROR_ARGUMENT
    );
    micros_pm_control_signal_return_commit_prevalidated(&context->objects, &ret_plan);
    EXPECT_TRUE(
        context->objects.threads[child_thread.slot].runtime_flags == 0
        && context->objects.threads[child_thread.slot].ready_linked
        && context->objects.threads[child_thread.slot].ipc_reply_token == 0
        && context->objects.threads[child_thread.slot].user_context.sepc
            == MICROS_APPLICATION_ENTRY + 0x120
        && context->objects.threads[child_thread.slot].user_context.a0 == UINT64_C(0xdeadbeef)
    );

    /* 4. SIGNAL_STAGE on PM_CLAIMED fault clears fault record and wakes thread into handler. */
    EXPECT_TRUE(
        micros_thread_runtime_flags_set(
            &context->objects, child_thread, MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
        ) == MICROS_KERNEL_OBJECT_OK
    );
    context->vm.faults[child.slot] = (struct micros_vm_fault_record){
        .state = MICROS_VM_FAULT_STATE_PM_CLAIMED,
        .cause = 13,
        .endpoint = child_endpoint,
    };
    delivery.signo = MICROS_SIGSEGV;
    EXPECT_TRUE(
        micros_pm_control_signal_stage_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &delivery, &stage_plan
        ) == MICROS_PM_CONTROL_OK
        && stage_plan.clear_fault
    );
    micros_pm_control_signal_stage_commit_prevalidated(&context->objects, &context->vm, &stage_plan);
    EXPECT_TRUE(
        context->vm.faults[child.slot].state == MICROS_VM_FAULT_STATE_NONE
        && context->objects.threads[child_thread.slot].runtime_flags == 0
        && context->objects.threads[child_thread.slot].ready_linked
        && context->objects.threads[child_thread.slot].signal_frame_pending
    );

    /* 4b. Finding 5: SIGNAL_STAGE rejects threads in IPC_SEND to PM or unclaimed VM page fault. */
    EXPECT_TRUE(
        micros_thread_runtime_flags_set(
            &context->objects, child_thread, MICROS_THREAD_RTS_PAGEFAULT
        ) == MICROS_KERNEL_OBJECT_OK
    );
    context->objects.threads[child_thread.slot].signal_frame_pending = false;
    context->vm.faults[child.slot] = (struct micros_vm_fault_record){
        .state = MICROS_VM_FAULT_STATE_CLAIMED,
        .cause = 13,
        .endpoint = child_endpoint,
        .fault_token = 55,
    };
    EXPECT_TRUE(
        micros_pm_control_signal_stage_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &delivery, &stage_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );
    context->vm.faults[child.slot] = (struct micros_vm_fault_record){0};
    EXPECT_TRUE(
        micros_thread_runtime_flags_unset(
            &context->objects, child_thread, MICROS_THREAD_RTS_PAGEFAULT
        ) == MICROS_KERNEL_OBJECT_OK
    );

    /* 4c. Finding 2: EXIT_BEGIN accepts PM_CLAIMED fault combined with RTS_SIGNAL_STOP. */
    {
        struct micros_pm_control_exit_begin_plan stopped_fault_begin;

        EXPECT_TRUE(
            micros_thread_runtime_flags_set(
                &context->objects, child_thread,
                MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
                    | MICROS_THREAD_RTS_SIGNAL_STOP
            ) == MICROS_KERNEL_OBJECT_OK
        );
        context->vm.faults[child.slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_PM_CLAIMED,
            .cause = 15,
            .endpoint = child_endpoint,
        };
        EXPECT_TRUE(
            micros_pm_control_exit_begin_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, &stopped_fault_begin
            ) == MICROS_PM_CONTROL_OK
        );
        /* SET_PRIORITY succeeds on PM_CLAIMED fault-stopped thread and rejects KILLED/service priority. */
        EXPECT_TRUE(
            micros_pm_control_set_priority_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                true, child_endpoint, MICROS_APPLICATION_PRIORITY_MIN
            ) == MICROS_PM_CONTROL_OK
            && context->objects.threads[child_thread.slot].scheduler_priority
                == MICROS_APPLICATION_PRIORITY_MIN
            && micros_pm_control_set_priority_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                true, child_endpoint, MICROS_APPLICATION_PRIORITY_MIN - 1
            ) == MICROS_PM_CONTROL_ERROR_ARGUMENT
            && micros_pm_control_set_priority_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                true, context->control.endpoint, MICROS_APPLICATION_PRIORITY_MAX
            ) == MICROS_PM_CONTROL_ERROR_STATE
        );
        context->vm.faults[child.slot].state = MICROS_VM_FAULT_STATE_KILLED;
        EXPECT_TRUE(
            micros_pm_control_set_priority_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                true, child_endpoint, MICROS_APPLICATION_PRIORITY_MAX
            ) == MICROS_PM_CONTROL_ERROR_STATE
        );
        context->vm.faults[child.slot] = (struct micros_vm_fault_record){0};
        EXPECT_TRUE(
            micros_thread_runtime_flags_unset(
                &context->objects, child_thread,
                MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
                    | MICROS_THREAD_RTS_SIGNAL_STOP
            ) == MICROS_KERNEL_OBJECT_OK
            && micros_pm_control_set_priority_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                true, child_endpoint, MICROS_APPLICATION_PRIORITY_MAX
            ) == MICROS_PM_CONTROL_OK
            && context->objects.threads[child_thread.slot].scheduler_priority
                == MICROS_APPLICATION_PRIORITY_MAX
            && micros_pm_control_set_priority_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                true, child_endpoint, MICROS_APPLICATION_SCHEDULER_PRIORITY
            ) == MICROS_PM_CONTROL_OK
            && context->objects.threads[child_thread.slot].scheduler_priority
                == MICROS_APPLICATION_SCHEDULER_PRIORITY
            && micros_scheduler_core_validate(&context->objects) == MICROS_KERNEL_OBJECT_OK
        );
    }

    /* 5. Finding 1: KILL_BEGIN -> EXIT_DETACH on thread blocked in IPC_REPLY to a non-PM service
     * (VFS) succeeds cleanly without tripping validate_stopped_objects! */
    {
        struct micros_process_handle vfs_proc = {0, context->objects.processes[0].generation};
        uint32_t vfs_endpoint = 0;

        EXPECT_TRUE(
            micros_endpoint_reserve(
                &context->endpoints, &context->objects, vfs_proc, &vfs_endpoint
            ) == MICROS_ENDPOINT_OK
            && micros_endpoint_install_profile(
                &context->endpoints, &context->objects, vfs_proc, MICROS_PRIVILEGE_PROFILE_VFS
            ) == MICROS_ENDPOINT_OK
            && micros_endpoint_activate(
                &context->endpoints, &context->objects, vfs_endpoint
            ) == MICROS_ENDPOINT_OK
            && pm_control_execution_test_block_child_in_exit_call(context, child_thread)
        );
        context->objects.threads[child_thread.slot].ipc_reply_phase =
            MICROS_IPC_REPLY_PHASE_RETURNED;
        context->objects.threads[child_thread.slot].ipc_reply_callee = vfs_endpoint;
    }
    EXPECT_TRUE(
        micros_pm_control_kill_begin_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &kill_plan
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_kill_begin_commit_prevalidated(
        &context->control, &context->objects, &context->endpoints, &context->vm, &kill_plan
    );
    EXPECT_TRUE(
        context->control.exit.phase == MICROS_PM_CONTROL_EXIT_STOPPED
        && !context->objects.threads[child_thread.slot].ready_linked
        && !context->objects.threads[child_thread.slot].signal_frame_pending
        && !context->objects.threads[child_thread.slot].ipc_delivery_pending
        && context->objects.threads[child_thread.slot].runtime_flags
            == (MICROS_THREAD_RTS_INACTIVE | MICROS_THREAD_RTS_IPC_REPLY)
        && micros_pm_control_exit_detach_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            kill_plan.exit_token, child_endpoint, &detach_plan
        ) == MICROS_PM_CONTROL_OK
        && micros_ipc_endpoint_close(&context->endpoints, &context->objects, child_endpoint)
            == MICROS_IPC_OK
    );
    return true;
}

static bool test_trace_and_rusage_lifecycle(
    struct pm_control_execution_test_context *context
)
{
    struct micros_process_handle child;
    struct micros_thread_handle child_thread;
    struct micros_pm_rusage_snapshot rusage;
    struct micros_pm_control_trace_regs_plan regs_plan;
    struct micros_pm_control_trace_mem_plan mem_plan;
    struct micros_pm_control_trace_resume_plan resume_plan;
    struct micros_pm_control_signal_stop_plan stop_plan;
    struct micros_pm_control_exit_begin_plan kill_plan;
    struct micros_user_context patched;
    uint32_t child_endpoint;

    EXPECT_TRUE(
        pm_control_execution_test_initialize_fixture(context)
        && pm_control_execution_test_activate_child(context, &child_thread)
    );
    child = context->child;
    child_endpoint = pm_control_execution_test_process_endpoint(child);

    /* 1. RUSAGE_READ returns ticks, faults, switches, and frame-backed maxrss_kib. */
    context->objects.threads[child_thread.slot].cpu_counter_ticks = 123;
    context->objects.threads[child_thread.slot].sys_counter_ticks = 45;
    context->objects.threads[child_thread.slot].page_faults = 7;
    context->objects.threads[child_thread.slot].voluntary_switches = 9;
    context->objects.threads[child_thread.slot].involuntary_switches = 2;
    EXPECT_TRUE(
        micros_pm_control_rusage_read_snapshot(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            &context->ownership, child_endpoint, &rusage
        ) == MICROS_PM_CONTROL_OK
        && rusage.version == MICROS_PM_RUSAGE_SNAPSHOT_VERSION
        && rusage.size == MICROS_PM_RUSAGE_SNAPSHOT_SIZE
        && rusage.utime_ns == 12300
        && rusage.stime_ns == 4500
        && rusage.minflt == 7
        && rusage.majflt == 0
        && rusage.nvcsw == 9
        && rusage.nivcsw == 2
        && rusage.maxrss_kib
            == context->ownership.process_frames[child.slot].count * 4U
    );

    /* 2. TRACE_REGS and TRACE_MEM reject running (non-stopped) application. */
    EXPECT_TRUE(
        micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, false, NULL, &regs_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && micros_pm_control_trace_mem_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, false, MICROS_APPLICATION_ENTRY, 8, &mem_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && micros_pm_control_trace_resume_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &resume_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );

    /* 3. Stop child -> GETREGS/SETREGS (canonicalizing sstatus, rejecting bad sepc) & TRACE_MEM ok. */
    EXPECT_TRUE(
        micros_pm_control_signal_stop_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, &stop_plan
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_signal_stop_commit_prevalidated(&context->objects, &stop_plan);

    EXPECT_TRUE(
        micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, false, NULL, &regs_plan
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_trace_mem_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, MICROS_APPLICATION_ENTRY, 8, &mem_plan
        ) == MICROS_PM_CONTROL_OK
    );
    patched = regs_plan.context;
    patched.a0 = UINT64_C(0x13579bdf);
    patched.sepc = MICROS_APPLICATION_ENTRY + 4;
    patched.sstatus = UINT64_MAX; /* attempt privilege escalation -> must be canonicalized */
    EXPECT_TRUE(
        micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, &patched, &regs_plan
        ) == MICROS_PM_CONTROL_OK
        && regs_plan.context.sstatus != UINT64_MAX
        && regs_plan.context.a0 == UINT64_C(0x13579bdf)
    );
    micros_pm_control_trace_regs_commit_prevalidated(&context->objects, &regs_plan);
    EXPECT_TRUE(
        context->objects.threads[child_thread.slot].user_context.a0 == UINT64_C(0x13579bdf)
        && context->objects.threads[child_thread.slot].user_context.sepc
            == MICROS_APPLICATION_ENTRY + 4
    );
    /* Non-canonical / unaligned sepc must be rejected! */
    patched.sepc = MICROS_APPLICATION_ENTRY + 1;
    EXPECT_TRUE(
        micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, &patched, &regs_plan
        ) == MICROS_PM_CONTROL_ERROR_ARGUMENT
    );
    patched.sepc = UINT64_C(0xffffffff80000000);
    EXPECT_TRUE(
        micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, &patched, &regs_plan
        ) == MICROS_PM_CONTROL_ERROR_ARGUMENT
    );
    patched.sepc = MICROS_USER_VIRTUAL_END;
    EXPECT_TRUE(
        micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, &patched, &regs_plan
        ) == MICROS_PM_CONTROL_ERROR_ARGUMENT
    );

    /* 4. PM_CLAIMED fault stop (e.g. ebreak) allows GETREGS/SETREGS and TRACE_RESUME! */
    EXPECT_TRUE(
        micros_pm_control_signal_stop_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, false, &stop_plan
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_signal_stop_commit_prevalidated(&context->objects, &stop_plan);
    EXPECT_TRUE(
        micros_thread_runtime_flags_set(
            &context->objects, child_thread, MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
        ) == MICROS_KERNEL_OBJECT_OK
    );
    context->vm.faults[child.slot] = (struct micros_vm_fault_record){
        .state = MICROS_VM_FAULT_STATE_PM_CLAIMED,
        .cause = 3, /* BREAKPOINT */
        .endpoint = child_endpoint,
    };
    /* Verify M6: invalid scheduler state (non-preemptible) is rejected in preflight. */
    context->objects.threads[child_thread.slot].scheduler_preemptible = false;
    EXPECT_TRUE(
        micros_pm_control_trace_resume_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &resume_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );
    context->objects.threads[child_thread.slot].scheduler_preemptible = true;
    EXPECT_TRUE(
        micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, false, NULL, &regs_plan
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_trace_resume_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &resume_plan
        ) == MICROS_PM_CONTROL_OK
    );
    EXPECT_TRUE(
        micros_pm_control_trace_resume_commit_prevalidated(
            &context->objects, &context->vm, &resume_plan
        ) == MICROS_PM_CONTROL_OK
    );
    EXPECT_TRUE(
        context->vm.faults[child.slot].state == MICROS_VM_FAULT_STATE_NONE
        && context->objects.threads[child_thread.slot].runtime_flags == 0
        && context->objects.threads[child_thread.slot].ready_linked
    );

    /* 4b. Syscall trace state-machine transitions: TRACE_SYSCALL, TRACE_RESUME, SIGNAL_STAGE, TRACE_REGS. */
    {
        struct micros_pm_control_signal_stage_plan stage_plan;
        struct micros_pm_signal_delivery delivery = {
            .signo = MICROS_SIGUSR1,
            .flags = MICROS_SA_NODEFER,
            .handler_pc = MICROS_APPLICATION_ENTRY + 0x40,
            .restorer_pc = MICROS_APPLICATION_ENTRY + 0x80,
            .saved_mask = 0,
        };

        /* Arm syscall tracing on child. */
        EXPECT_TRUE(
            micros_pm_control_trace_syscall_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, true
            ) == MICROS_PM_CONTROL_OK
            && context->objects.threads[child_thread.slot].syscall_trace_flags
                == MICROS_THREAD_TRACE_SYSCALL_ARMED
        );
        /* SYSCALL_ENTRY stop resumed while ARMED transitions ENTRY_STOP -> IN_CALL. */
        EXPECT_TRUE(
            micros_thread_runtime_flags_set(
                &context->objects, child_thread,
                MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
            ) == MICROS_KERNEL_OBJECT_OK
        );
        context->objects.threads[child_thread.slot].syscall_trace_flags |=
            MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP;
        context->vm.faults[child.slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_PM_CLAIMED,
            .cause = MICROS_FAULT_CAUSE_SYSCALL_ENTRY,
            .endpoint = child_endpoint,
        };
        EXPECT_TRUE(
            micros_pm_control_trace_resume_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, &resume_plan
            ) == MICROS_PM_CONTROL_OK
            && micros_pm_control_trace_resume_commit_prevalidated(
                &context->objects, &context->vm, &resume_plan
            ) == MICROS_PM_CONTROL_OK
            && context->objects.threads[child_thread.slot].syscall_trace_flags
                == (MICROS_THREAD_TRACE_SYSCALL_ARMED | MICROS_THREAD_TRACE_SYSCALL_IN_CALL)
        );
        /* Non-fault SIGNAL_STAGE (!clear_fault) must clear IN_CALL/ENTRY_STOP while preserving ARMED & EXIT_PENDING. */
        context->objects.threads[child_thread.slot].syscall_trace_flags |=
            MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING;
        EXPECT_TRUE(
            micros_pm_control_signal_stage_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, &delivery, &stage_plan
            ) == MICROS_PM_CONTROL_OK
            && !stage_plan.clear_fault
        );
        micros_pm_control_signal_stage_commit_prevalidated(&context->objects, &context->vm, &stage_plan);
        EXPECT_TRUE(
            context->objects.threads[child_thread.slot].syscall_trace_flags
                == (MICROS_THREAD_TRACE_SYSCALL_ARMED | MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING)
        );
        context->objects.threads[child_thread.slot].signal_frame_pending = false;
        memset(
            &context->objects.threads[child_thread.slot].signal_delivery, 0,
            sizeof(context->objects.threads[child_thread.slot].signal_delivery)
        );
        /* Fault-claimed SIGNAL_STAGE (clear_fault) clears ENTRY_STOP | IN_CALL | EXIT_PENDING while keeping ARMED. */
        EXPECT_TRUE(
            micros_thread_runtime_flags_set(
                &context->objects, child_thread,
                MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
            ) == MICROS_KERNEL_OBJECT_OK
        );
        context->objects.threads[child_thread.slot].syscall_trace_flags =
            MICROS_THREAD_TRACE_SYSCALL_ARMED | MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP
            | MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING;
        context->vm.faults[child.slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_PM_CLAIMED,
            .cause = MICROS_FAULT_CAUSE_SYSCALL_ENTRY,
            .endpoint = child_endpoint,
        };
        EXPECT_TRUE(
            micros_pm_control_signal_stage_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, &delivery, &stage_plan
            ) == MICROS_PM_CONTROL_OK
            && stage_plan.clear_fault
        );
        micros_pm_control_signal_stage_commit_prevalidated(&context->objects, &context->vm, &stage_plan);
        EXPECT_TRUE(
            context->objects.threads[child_thread.slot].syscall_trace_flags
                == MICROS_THREAD_TRACE_SYSCALL_ARMED
        );
        context->objects.threads[child_thread.slot].signal_frame_pending = false;
        memset(
            &context->objects.threads[child_thread.slot].signal_delivery, 0,
            sizeof(context->objects.threads[child_thread.slot].signal_delivery)
        );
        /* Modifying sepc via TRACE_REGS clears ENTRY_STOP | IN_CALL | EXIT_PENDING while keeping ARMED. */
        EXPECT_TRUE(
            micros_pm_control_signal_stop_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, true, &stop_plan
            ) == MICROS_PM_CONTROL_OK
        );
        micros_pm_control_signal_stop_commit_prevalidated(&context->objects, &stop_plan);
        context->objects.threads[child_thread.slot].syscall_trace_flags =
            MICROS_THREAD_TRACE_SYSCALL_ARMED | MICROS_THREAD_TRACE_SYSCALL_IN_CALL
            | MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING;
        patched = context->objects.threads[child_thread.slot].user_context;
        patched.sepc += 4U;
        EXPECT_TRUE(
            micros_pm_control_trace_regs_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, true, &patched, &regs_plan
            ) == MICROS_PM_CONTROL_OK
        );
        micros_pm_control_trace_regs_commit_prevalidated(&context->objects, &regs_plan);
        EXPECT_TRUE(
            context->objects.threads[child_thread.slot].syscall_trace_flags
                == MICROS_THREAD_TRACE_SYSCALL_ARMED
        );
        EXPECT_TRUE(
            micros_pm_control_signal_stop_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, false, &stop_plan
            ) == MICROS_PM_CONTROL_OK
        );
        micros_pm_control_signal_stop_commit_prevalidated(&context->objects, &stop_plan);
        /* Disarming clears all 4 trace bits, and TRACE_RESUME without ARMED must not set IN_CALL! */
        EXPECT_TRUE(
            micros_thread_runtime_flags_set(
                &context->objects, child_thread,
                MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
            ) == MICROS_KERNEL_OBJECT_OK
        );
        context->objects.threads[child_thread.slot].syscall_trace_flags =
            MICROS_THREAD_TRACE_SYSCALL_ARMED | MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP
            | MICROS_THREAD_TRACE_SYSCALL_IN_CALL | MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING;
        context->vm.faults[child.slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_PM_CLAIMED,
            .cause = MICROS_FAULT_CAUSE_SYSCALL_ENTRY,
            .endpoint = child_endpoint,
        };
        EXPECT_TRUE(
            micros_pm_control_trace_syscall_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, false
            ) == MICROS_PM_CONTROL_OK
            && context->objects.threads[child_thread.slot].syscall_trace_flags == 0U
        );
        /* Even if ENTRY_STOP were somehow set while ARMED == 0, TRACE_RESUME clears it without IN_CALL. */
        context->objects.threads[child_thread.slot].syscall_trace_flags =
            MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP;
        EXPECT_TRUE(
            micros_pm_control_trace_resume_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, &resume_plan
            ) == MICROS_PM_CONTROL_OK
            && micros_pm_control_trace_resume_commit_prevalidated(
                &context->objects, &context->vm, &resume_plan
            ) == MICROS_PM_CONTROL_OK
            && context->objects.threads[child_thread.slot].syscall_trace_flags == 0U
        );
        /* Leave ARMED set to verify kill_begin zeroes syscall_trace_flags below. */
        EXPECT_TRUE(
            micros_pm_control_trace_syscall_apply(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                child_endpoint, true
            ) == MICROS_PM_CONTROL_OK
        );
    }

    /* 5. During EXIT_STOPPED (core-dump window), read-only RUSAGE/REGS/MEM succeed, writes fail! */
    EXPECT_TRUE(
        micros_pm_control_kill_begin_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, &kill_plan
        ) == MICROS_PM_CONTROL_OK
    );
    micros_pm_control_kill_begin_commit_prevalidated(
        &context->control, &context->objects, &context->endpoints, &context->vm, &kill_plan
    );
    EXPECT_TRUE(context->objects.threads[child_thread.slot].syscall_trace_flags == 0U);
    EXPECT_TRUE(
        micros_pm_control_rusage_read_snapshot(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            &context->ownership, child_endpoint, &rusage
        ) == MICROS_PM_CONTROL_OK
        && rusage.utime_ns == 12300
        && micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, false, NULL, &regs_plan
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_trace_regs_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, &regs_plan.context, &regs_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && micros_pm_control_trace_mem_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, false, MICROS_APPLICATION_ENTRY, 64, &mem_plan
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_trace_mem_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            child_endpoint, true, MICROS_APPLICATION_ENTRY, 8, &mem_plan
        ) == MICROS_PM_CONTROL_ERROR_STATE
    );

    /* 6. PM_CONTROL_SHUTDOWN preflight: rejects pre-seal and invalid mode; accepts sealed modes. */
    EXPECT_TRUE(
        micros_pm_control_shutdown_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            false, MICROS_PM_SHUTDOWN_POWEROFF
        ) == MICROS_PM_CONTROL_ERROR_STATE
        && micros_pm_control_shutdown_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            true, 0
        ) == MICROS_PM_CONTROL_ERROR_ARGUMENT
        && micros_pm_control_shutdown_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            true, 4
        ) == MICROS_PM_CONTROL_ERROR_ARGUMENT
        && micros_pm_control_shutdown_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            true, MICROS_PM_SHUTDOWN_POWEROFF
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_shutdown_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            true, MICROS_PM_SHUTDOWN_REBOOT
        ) == MICROS_PM_CONTROL_OK
        && micros_pm_control_shutdown_preflight(
            &context->control, &context->objects, &context->endpoints, &context->vm,
            true, MICROS_PM_SHUTDOWN_HALT
        ) == MICROS_PM_CONTROL_OK
    );

    /* 7. PM_CONTROL_QUERY_LOAD & SYSTEM_SNAPSHOT preflight/fill (SOM-21, SOM-22). */
    {
        struct micros_kernel_system_snapshot sys_snap;
        struct micros_bootstrap_manifest_entry manifest_entries[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
        struct micros_bootstrap_binding bindings[1];
        bool found_pm = false;
        bool found_child = false;

        memset(manifest_entries, 0, sizeof(manifest_entries));
        memcpy(manifest_entries[0].service_name, "pm", 3);
        memset(bindings, 0, sizeof(bindings));
        bindings[0].manifest_index = 0;
        bindings[0].service_id = context->control.service_id;
        bindings[0].process = context->control.process;
        bindings[0].prepared_page_count = 12;

        EXPECT_TRUE(
            micros_pm_control_query_load_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm, false
            ) == MICROS_PM_CONTROL_ERROR_STATE
            && micros_pm_control_query_load_preflight(
                &context->control, &context->objects, &context->endpoints, &context->vm, true
            ) == MICROS_PM_CONTROL_OK
            && micros_pm_control_system_snapshot_fill(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                &context->ownership, false, manifest_entries, bindings, 1, 99999, &sys_snap
            ) == MICROS_PM_CONTROL_ERROR_STATE
            && micros_pm_control_system_snapshot_fill(
                &context->control, &context->objects, &context->endpoints, &context->vm,
                &context->ownership, true, manifest_entries, bindings, 1, 99999, &sys_snap
            ) == MICROS_PM_CONTROL_OK
            && sys_snap.version == MICROS_KERNEL_SYSTEM_SNAPSHOT_VERSION
            && sys_snap.size == MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE
            && sys_snap.uptime_ns == 99999
            && sys_snap.record_count == context->objects.live_process_count
        );
        for (uint32_t i = 0; i < sys_snap.record_count; ++i) {
            if (sys_snap.records[i].endpoint == context->control.endpoint) {
                found_pm = sys_snap.records[i].name_length == 2
                    && memcmp(sys_snap.records[i].name, "pm", 2) == 0
                    && sys_snap.records[i].rss_kib >= 48;
            }
            if (sys_snap.records[i].endpoint == child_endpoint) {
                found_child = sys_snap.records[i].thread_count == 1
                    && sys_snap.records[i].privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
                    && sys_snap.records[i].rss_kib > 0;
            }
        }
        EXPECT_TRUE(found_pm && found_child);
    }
    return true;
}

bool test_exit_begin_detach_release(
    struct pm_control_execution_test_context *context
)
{
    struct pm_control_exit_scenario scenario = {
        .context = context,
    };

    return (
        begin_child_exit(&scenario)
        && validate_stopped_file_page(&scenario)
        && validate_stopped_dynamic_and_hidden_pages(&scenario)
        && detach_child_execution(&scenario)
        && detached_ownership_corruption_is_rejected(&scenario)
        && release_child_vm(&scenario)
        && release_count_corruption_preserves_state(&scenario)
        && release_child_process(&scenario)
        && test_fault_killed_exit_path(context)
        && test_transactional_exec_lifecycle(context, false)
        && test_transactional_exec_lifecycle(context, true)
        && test_fork_prepare_activate_and_abort(context)
        && test_signal_stage_return_stop_and_kill_begin(context)
        && test_trace_and_rusage_lifecycle(context)
    );
}
