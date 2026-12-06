#include "tests/host/pm_control_execution_test_internal.h"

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

    /* Enqueue fault kill -> pop via PM -> now EXIT_BEGIN succeeds and clears RTS_PAGEFAULT! */
    context->vm.faults[context->child.slot] = (struct micros_vm_fault_record){
        .state = MICROS_VM_FAULT_STATE_KILLED,
        .cause = 15,
        .endpoint = child_endpoint,
        .fault_token = 77,
        .fault_address = UINT64_C(0x40200000),
        .fault_pc = UINT64_C(0x40000100),
    };
    context->vm.pm_fault_queue[0] = context->child.slot;
    context->vm.pm_fault_head = 0;
    context->vm.pm_fault_count = 1;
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
    );
}
