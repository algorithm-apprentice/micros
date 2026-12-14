#include "kernel/memory/user_address_space_internal.h"

#include "arch/riscv64/mmu.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "kernel/vm/vm_handoff_internal.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/kernel_object_runtime.h"

static void clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

static void copy_bytes(void *destination, const void *source, size_t size)
{
    uint8_t *output = destination;
    const uint8_t *input = source;
    size_t index;

    for (index = 0; index < size; ++index) {
        output[index] = input[index];
    }
}

static bool bytes_equal(
    const void *left,
    const void *right,
    size_t size
)
{
    const uint8_t *left_bytes = left;
    const uint8_t *right_bytes = right;
    size_t index;

    for (index = 0; index < size; ++index) {
        if (left_bytes[index] != right_bytes[index]) {
            return false;
        }
    }
    return true;
}

static void clear_page(uint64_t physical_address)
{
    micros_user_address_space_clear_page(physical_address);
}

static uint64_t active_root(void)
{
    return micros_user_address_space_active_root();
}

static _Noreturn void panic_invariant(const char *reason)
{
    micros_user_address_space_panic_invariant(reason);
}

static enum micros_user_address_space_error
require_read_authority(
    struct micros_user_address_space_runtime_view *view,
    const struct micros_frame_ownership **ledger,
    const struct micros_kernel_objects **objects,
    const struct micros_kernel_address_space_report **kernel_report
)
{
    enum micros_frame_owner_kind leaf_owner_kind;
    enum micros_user_address_space_error error =
        micros_user_address_space_runtime_require_read(view);

    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    error = micros_user_address_space_leaf_owner_kind(
        view->ownership_phase,
        &leaf_owner_kind
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    *ledger = view->ledger;
    *objects = view->objects;
    *kernel_report = view->kernel_report;
    return MICROS_USER_ADDRESS_SPACE_OK;
}

static enum micros_user_address_space_error resolve_process_with_root(
    struct micros_user_address_space_runtime_view *view,
    struct micros_process_handle process,
    const struct micros_process **resolved
)
{
    return micros_user_address_space_runtime_resolve_process(
        view,
        process,
        true,
        resolved
    );
}

static enum micros_user_address_space_error acquire_scratch(
    const struct micros_user_address_space_runtime_view *view,
    struct micros_user_address_space_scratch_lease *lease
)
{
    return micros_user_address_space_acquire_selected_scratch(view, lease);
}

static void release_scratch(
    struct micros_user_address_space_scratch_lease *lease
)
{
    micros_user_address_space_release_scratch(lease);
}

static void copy_vm_action_mappings(
    const struct micros_vm_kernel_mapping_entry *entries,
    size_t entry_count,
    struct micros_user_address_space_vm_mapping *mappings
)
{
    size_t index;

    for (index = 0; index < entry_count; ++index) {
        mappings[index].virtual_address =
            entries[index].virtual_address;
        mappings[index].physical_address =
            entries[index].physical_address;
        mappings[index].permissions = entries[index].permissions;
        mappings[index].reserved = entries[index].reserved;
    }
}

static bool teardown_record_matches(
    const struct micros_vm_handoff_state *state,
    struct micros_process_handle process,
    uint64_t root_physical_address,
    const uint64_t
        table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *entries,
    size_t entry_count
)
{
    const struct micros_vm_kernel_mapping_record *record;

    if (
        state == NULL
        || process.slot >= MICROS_PROCESS_CAPACITY
        || table_frames == NULL
        || entries == NULL
    ) {
        return false;
    }
    record = &state->mappings[process.slot];
    return (
        state->phase == MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        && (
            record->phase == MICROS_VM_KERNEL_MAPPING_FROZEN
            || record->phase
                == MICROS_VM_KERNEL_MAPPING_EXIT_DETACHED
        )
        && micros_user_address_space_process_handles_equal(
            record->process,
            process
        )
        && record->root_physical_address == root_physical_address
        && record->entry_count == entry_count
        && bytes_equal(
            record->table_frames,
            table_frames,
            sizeof(record->table_frames)
        )
        && bytes_equal(
            record->entries,
            entries,
            entry_count * sizeof(*entries)
        )
    );
}

struct vm_teardown_context {
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    const struct micros_kernel_address_space_report *kernel_report;
    const struct micros_process *process;
};

static enum micros_user_address_space_error
preflight_vm_teardown(
    struct micros_user_address_space_runtime_view *runtime,
    struct micros_process_handle process,
    uint64_t root_physical_address,
    const uint64_t
        table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *entries,
    size_t entry_count,
    struct vm_teardown_context *context
)
{
    const struct micros_vm_handoff_state *state;
    enum micros_user_address_space_error error;

    error = require_read_authority(
        runtime,
        &context->ledger,
        &context->objects,
        &context->kernel_report
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (
        context->ledger->phase
            != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_PHASE;
    }
    state = micros_vm_handoff_runtime_state();
    if (
        state == NULL
        || micros_vm_handoff_validate_selected(state)
            != MICROS_VM_HANDOFF_OK
        || !micros_vm_handoff_process_is_valid(process)
        || !micros_vm_handoff_selected_record_is_valid(state, process.slot)
        || !teardown_record_matches(
            state,
            process,
            root_physical_address,
            table_frames,
            entries,
            entry_count
        )
        || active_root() != state->root_physical_address
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_STATE;
    }
    error = resolve_process_with_root(
        runtime,
        process,
        &context->process
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (
        context->process->address_space_root
            != root_physical_address
        || context->process->live_thread_count != 0
        || context->process->primary_endpoint
            != MICROS_PROCESS_ENDPOINT_NONE
        || context->process->privilege_profile != 0
        || active_root() == root_physical_address
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_STATE;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

static enum micros_user_address_space_error
validate_vm_teardown_table_plan(
    struct micros_user_address_space_runtime_view *runtime,
    struct micros_user_address_space_scratch_lease *scratch,
    struct micros_process_handle process,
    const uint64_t
        table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *entries,
    size_t entry_count
)
{
    struct micros_user_address_space_vm_mapping
        mappings[MICROS_APPLICATION_RESIDENT_PAGE_MAX];
    struct micros_user_address_space_vm_table_plan table_plan;
    enum micros_user_address_space_error error;

    clear_bytes(mappings, sizeof(mappings));
    copy_vm_action_mappings(entries, entry_count, mappings);
    error = micros_user_address_space_prepare_vm_table_plan(
        process,
        table_frames,
        mappings,
        entry_count,
        &table_plan
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    return micros_user_address_space_validate_vm_table_plan_locked(runtime, scratch, &table_plan);
}

static void prepare_vm_teardown_candidate(
    struct micros_process_handle process,
    uint64_t root_physical_address,
    const uint64_t
        table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *entries,
    size_t entry_count,
    struct micros_user_address_space_vm_teardown_plan *candidate
)
{
    size_t index;

    candidate->active = true;
    candidate->entry_count = (uint32_t)entry_count;
    candidate->process = process;
    candidate->root_physical_address = root_physical_address;
    for (
        index = 0;
        index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
        ++index
    ) {
        candidate->table_frames[index] = table_frames[index];
    }
    for (index = 0; index < entry_count; ++index) {
        candidate->data_frames[index] =
            entries[index].physical_address;
    }
}

enum micros_user_address_space_error
micros_user_address_space_prepare_vm_teardown(
    struct micros_process_handle process,
    uint64_t root_physical_address,
    const uint64_t
        table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *entries,
    size_t entry_count,
    struct micros_user_address_space_vm_teardown_plan *plan
)
{
    struct micros_user_address_space_vm_teardown_plan candidate;
    struct vm_teardown_context context;
    struct micros_user_address_space_runtime_view runtime;
    struct micros_user_address_space_scratch_lease scratch;
    enum micros_user_address_space_error error;
    uintptr_t saved_status;

    if (
        table_frames == NULL
        || entries == NULL
        || plan == NULL
        || entry_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    clear_bytes(&candidate, sizeof(candidate));
    saved_status = micros_user_address_space_runtime_lock();
    error = preflight_vm_teardown(
        &runtime,
        process,
        root_physical_address,
        table_frames,
        entries,
        entry_count,
        &context
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = acquire_scratch(&runtime, &scratch);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = validate_vm_teardown_table_plan(
        &runtime,
        &scratch,
        process,
        table_frames,
        entries,
        entry_count
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done_with_scratch;
    }
    prepare_vm_teardown_candidate(
        process,
        root_physical_address,
        table_frames,
        entries,
        entry_count,
        &candidate
    );
    copy_bytes(plan, &candidate, sizeof(candidate));
    error = MICROS_USER_ADDRESS_SPACE_OK;

done_with_scratch:
    release_scratch(&scratch);
done:
    micros_user_address_space_runtime_unlock(saved_status);
    return error;
}

void micros_user_address_space_commit_vm_teardown_prevalidated(
    struct micros_user_address_space_vm_teardown_plan *plan
)
{
    size_t index;

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    if (
        plan == NULL
        || !plan->active
        || plan->entry_count
            > MICROS_APPLICATION_RESIDENT_PAGE_MAX
        || plan->process.slot >= MICROS_PROCESS_CAPACITY
        || plan->process.generation == 0
        || plan->reserved1 != 0
        || plan->root_physical_address == 0
        || active_root() == plan->root_physical_address
        || micros_kernel_object_runtime_detach_address_space(
            plan->process,
            plan->root_physical_address
        ) != MICROS_KERNEL_OBJECT_OK
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        panic_invariant("vm-teardown-commit");
    }
    for (index = 0; index < plan->entry_count; ++index) {
        clear_page(plan->data_frames[index]);
    }
    for (
        index = 0;
        index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT;
        ++index
    ) {
        clear_page(plan->table_frames[index]);
    }
    micros_riscv_publish_page_table_mm_locked();
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    clear_bytes(plan, sizeof(*plan));
}

enum micros_user_address_space_error
micros_user_address_space_prepare_vm_exec_swap(
    struct micros_process_handle caller,
    uint64_t old_root_physical_address,
    const uint64_t old_table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *old_entries,
    size_t old_entry_count,
    struct micros_process_handle staging,
    uint64_t new_root_physical_address,
    const uint64_t new_table_frames[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    const struct micros_vm_kernel_mapping_entry *new_entries,
    size_t new_entry_count,
    struct micros_user_address_space_vm_exec_swap_plan *plan
)
{
    struct micros_user_address_space_vm_exec_swap_plan candidate;
    struct micros_user_address_space_runtime_view runtime;
    struct micros_user_address_space_scratch_lease scratch;
    const struct micros_frame_ownership *ledger;
    const struct micros_kernel_objects *objects;
    const struct micros_kernel_address_space_report *kernel_report;
    const struct micros_vm_handoff_state *state;
    const struct micros_process *caller_proc;
    const struct micros_process *staging_proc;
    enum micros_user_address_space_error error;
    uintptr_t saved_status;
    size_t index;

    if (
        old_table_frames == NULL || old_entries == NULL
        || new_table_frames == NULL || new_entries == NULL
        || plan == NULL
        || old_entry_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX
        || new_entry_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX
        || caller.slot == staging.slot
    ) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    clear_bytes(&candidate, sizeof(candidate));
    saved_status = micros_user_address_space_runtime_lock();
    error = require_read_authority(&runtime, &ledger, &objects, &kernel_report);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    if (ledger->phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
        error = MICROS_USER_ADDRESS_SPACE_ERROR_PHASE;
        goto done;
    }
    state = micros_vm_handoff_runtime_state();
    if (
        state == NULL
        || micros_vm_handoff_validate_selected(state) != MICROS_VM_HANDOFF_OK
        || !micros_vm_handoff_process_is_valid(caller)
        || !micros_vm_handoff_process_is_valid(staging)
        || active_root() != state->root_physical_address
        || active_root() == old_root_physical_address
        || active_root() == new_root_physical_address
        || old_root_physical_address == new_root_physical_address
    ) {
        error = MICROS_USER_ADDRESS_SPACE_ERROR_STATE;
        goto done;
    }
    error = resolve_process_with_root(&runtime, caller, &caller_proc);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = resolve_process_with_root(&runtime, staging, &staging_proc);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    if (
        caller_proc->address_space_root != old_root_physical_address
        || caller_proc->live_thread_count != 1
        || caller_proc->primary_endpoint == MICROS_PROCESS_ENDPOINT_NONE
        || caller_proc->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
        || staging_proc->address_space_root != new_root_physical_address
        || staging_proc->live_thread_count != 0
        || staging_proc->primary_endpoint != MICROS_PROCESS_ENDPOINT_NONE
        || staging_proc->privilege_profile != 0
    ) {
        error = MICROS_USER_ADDRESS_SPACE_ERROR_STATE;
        goto done;
    }
    error = acquire_scratch(&runtime, &scratch);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = validate_vm_teardown_table_plan(
        &runtime, &scratch, caller, old_table_frames, old_entries, old_entry_count
    );
    release_scratch(&scratch);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = acquire_scratch(&runtime, &scratch);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done;
    }
    error = validate_vm_teardown_table_plan(
        &runtime, &scratch, staging, new_table_frames, new_entries, new_entry_count
    );
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        goto done_with_scratch;
    }
    candidate.active = true;
    candidate.old_entry_count = (uint32_t)old_entry_count;
    candidate.caller = caller;
    candidate.staging = staging;
    candidate.old_root_physical_address = old_root_physical_address;
    candidate.new_root_physical_address = new_root_physical_address;
    for (index = 0; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        candidate.old_table_frames[index] = old_table_frames[index];
    }
    for (index = 0; index < old_entry_count; ++index) {
        candidate.old_data_frames[index] = old_entries[index].physical_address;
    }
    copy_bytes(plan, &candidate, sizeof(candidate));
    error = MICROS_USER_ADDRESS_SPACE_OK;

done_with_scratch:
    release_scratch(&scratch);
done:
    micros_user_address_space_runtime_unlock(saved_status);
    return error;
}

void micros_user_address_space_commit_vm_exec_swap_prevalidated(
    struct micros_user_address_space_vm_exec_swap_plan *plan
)
{
    size_t index;

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    if (
        plan == NULL
        || !plan->active
        || plan->old_entry_count > MICROS_APPLICATION_RESIDENT_PAGE_MAX
        || plan->caller.slot >= MICROS_PROCESS_CAPACITY
        || plan->staging.slot >= MICROS_PROCESS_CAPACITY
        || plan->caller.slot == plan->staging.slot
        || plan->old_root_physical_address == 0
        || plan->new_root_physical_address == 0
        || active_root() == plan->old_root_physical_address
        || active_root() == plan->new_root_physical_address
        || micros_kernel_object_runtime_detach_address_space(
            plan->staging, plan->new_root_physical_address
        ) != MICROS_KERNEL_OBJECT_OK
        || micros_kernel_object_runtime_replace_address_space(
            plan->caller, plan->old_root_physical_address, plan->new_root_physical_address
        ) != MICROS_KERNEL_OBJECT_OK
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        panic_invariant("vm-exec-swap-commit");
    }
    for (index = 0; index < plan->old_entry_count; ++index) {
        clear_page(plan->old_data_frames[index]);
    }
    for (index = 0; index < MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT; ++index) {
        clear_page(plan->old_table_frames[index]);
    }
    micros_riscv_publish_page_table_mm_locked();
    micros_riscv_publish_instructions_mm_locked();
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    clear_bytes(plan, sizeof(*plan));
}
