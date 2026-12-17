#include "kernel/pm/pm_control_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/boot/bootstrap_control_internal.h"
#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/scheduler/scheduler_core_private.h"
#include "kernel/vm/vm_handoff_core.h"
#include "kernel/vm/vm_handoff_internal.h"
#include "micros/endpoint.h"
#include "micros/frame_ownership.h"
#include "micros/platform_info.h"
#include "micros/scheduler_core.h"
#include "micros/spawn.h"
#include "micros/user_address_space.h"

static bool trace_pc_is_canonical(uint64_t pc)
{
    return pc >= MICROS_USER_VIRTUAL_BASE
        && pc < MICROS_USER_VIRTUAL_END
        && (pc % 2U) == 0;
}

static uint64_t trace_ticks_to_ns(uint64_t ticks)
{
    return micros_platform_ticks_to_ns(ticks);
}

static bool trace_pm_claimed_fault_matches(
    const struct micros_vm_handoff_state *vm,
    uint16_t process_slot,
    uint32_t endpoint,
    const struct micros_thread *thread
)
{
    uint32_t flags = thread->runtime_flags
        & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP);

    return flags == (MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE)
        && thread->ipc_queue_kind == MICROS_IPC_QUEUE_NONE
        && !thread->ipc_delivery_pending
        && thread->ipc_receive_buffer == 0
        && thread->ipc_reply_token == 0
        && thread->ipc_reply_callee == 0
        && vm->faults[process_slot].state == MICROS_VM_FAULT_STATE_PM_CLAIMED
        && vm->faults[process_slot].endpoint == endpoint;
}

static bool trace_thread_is_stopped(
    const struct micros_vm_handoff_state *vm,
    uint16_t process_slot,
    uint32_t endpoint,
    const struct micros_thread *thread
)
{
    if ((thread->runtime_flags & MICROS_THREAD_RTS_SIGNAL_STOP) != 0) {
        return true;
    }
    return trace_pm_claimed_fault_matches(vm, process_slot, endpoint, thread);
}

static enum micros_pm_control_error trace_resolve_target(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint_value,
    bool allow_exit_stopped,
    struct micros_process_handle *process_handle,
    struct micros_thread_handle *thread_handle,
    const struct micros_thread **thread_out,
    bool *is_exit_stopped_out
)
{
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *process;
    const struct micros_vm_kernel_mapping_record *record;
    const struct micros_thread *thread;
    enum micros_endpoint_error endpoint_error;

    if (is_exit_stopped_out != NULL) {
        *is_exit_stopped_out = false;
    }
    if (
        endpoint_value == MICROS_ENDPOINT_NONE
        || endpoint_value == MICROS_ENDPOINT_ANY
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }

    if (
        allow_exit_stopped
        && state->exit.phase == MICROS_PM_CONTROL_EXIT_STOPPED
        && state->exit.endpoint == endpoint_value
    ) {
        if (
            micros_process_resolve(objects, state->exit.process, &process)
                != MICROS_KERNEL_OBJECT_OK
            || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
            || process->live_thread_count != 1
            || !micros_pm_control_process_handles_equal(
                objects->threads[state->exit.thread.slot].owner, state->exit.process
            )
            || micros_thread_resolve(objects, state->exit.thread, &thread)
                != MICROS_KERNEL_OBJECT_OK
            || !thread->context_attached
            || state->exit.process.slot >= MICROS_PROCESS_CAPACITY
            || !micros_vm_handoff_selected_record_is_valid(vm, state->exit.process.slot)
        ) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        record = &vm->mappings[state->exit.process.slot];
        if (
            record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
            || !micros_pm_control_process_handles_equal(record->process, state->exit.process)
            || record->root_physical_address != process->address_space_root
        ) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        *process_handle = state->exit.process;
        *thread_handle = state->exit.thread;
        *thread_out = thread;
        if (is_exit_stopped_out != NULL) {
            *is_exit_stopped_out = true;
        }
        return MICROS_PM_CONTROL_OK;
    }

    endpoint_error = micros_endpoint_resolve_active(registry, objects, endpoint_value, &endpoint);
    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return endpoint_error == MICROS_ENDPOINT_ERROR_INVARIANT
            ? MICROS_PM_CONTROL_ERROR_INVARIANT : MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (micros_pm_control_process_handles_equal(endpoint->owner, state->process)) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (micros_process_resolve(objects, endpoint->owner, &process) != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        process->live_thread_count == 0
        || process->address_space_root == 0
        || process->primary_endpoint != endpoint_value
        || !process->endpoint_lifecycle_consumed
        || !micros_vm_handoff_selected_record_is_valid(vm, endpoint->owner.slot)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    record = &vm->mappings[endpoint->owner.slot];
    if (
        record->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_pm_control_process_handles_equal(record->process, endpoint->owner)
        || record->root_physical_address != process->address_space_root
        || record->load_token == 0
        || record->mapping_generation == 0
        || record->exit_token != 0
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    {
        struct micros_thread_handle selected = {0, 0};

        if (
            vm->faults[endpoint->owner.slot].state == MICROS_VM_FAULT_STATE_PM_CLAIMED
            && vm->faults[endpoint->owner.slot].endpoint == endpoint_value
            && vm->faults[endpoint->owner.slot].fault_thread.generation != 0U
        ) {
            selected = vm->faults[endpoint->owner.slot].fault_thread;
        } else if (!micros_process_find_first_live_thread(objects, endpoint->owner, &selected)) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        if (
            scheduler_core_preflight_thread(objects, selected, &thread)
                != MICROS_KERNEL_OBJECT_OK
            || !micros_pm_control_process_handles_equal(thread->owner, endpoint->owner)
            || !micros_endpoint_thread_ipc_state_is_valid(registry, objects, selected)
        ) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        if (!thread->context_attached || !thread->scheduler_assigned) {
            return MICROS_PM_CONTROL_ERROR_STATE;
        }
        *process_handle = endpoint->owner;
        *thread_handle = selected;
        *thread_out = thread;
        return MICROS_PM_CONTROL_OK;
    }
}

enum micros_pm_control_error micros_pm_control_rusage_read_snapshot(
    const struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    const struct micros_frame_ownership *ownership,
    uint32_t endpoint,
    struct micros_pm_rusage_snapshot *snapshot_out
)
{
    struct micros_process_handle process_handle;
    struct micros_thread_handle thread_handle;
    const struct micros_thread *thread = NULL;
    struct micros_thread *mutable_thread;
    uint32_t live_rss_kib = 0;
    enum micros_pm_control_error error;

    if (
        state == NULL || objects == NULL || registry == NULL || vm == NULL
        || snapshot_out == NULL
        || !micros_pm_control_pointer_is_aligned(
            snapshot_out, _Alignof(struct micros_pm_rusage_snapshot)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    error = trace_resolve_target(
        state, objects, registry, vm, endpoint, true,
        &process_handle, &thread_handle, &thread, NULL
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    mutable_thread = &objects->threads[thread_handle.slot];
    if (ownership != NULL && process_handle.slot < MICROS_PROCESS_CAPACITY) {
        uint64_t pages = ownership->process_frames[process_handle.slot].count
            + vm->mappings[process_handle.slot].shared_mapped_count;
        uint64_t kib = pages > (UINT32_MAX / 4U) ? UINT32_MAX : (pages * 4U);

        live_rss_kib = (uint32_t)kib;
        if (live_rss_kib > mutable_thread->maxrss_kib) {
            mutable_thread->maxrss_kib = live_rss_kib;
        }
    }
    {
        struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
        size_t count = 0U;
        uint64_t total_cpu = objects->processes[process_handle.slot].exited_thread_cpu_ticks;
        uint64_t total_sys = 0U;
        uint32_t max_rss = live_rss_kib;
        uint64_t total_flt = 0U;
        uint64_t total_vcsw = 0U;
        uint64_t total_ivcsw = 0U;

        if (!micros_process_collect_live_threads(
                objects, process_handle, threads, MICROS_PROCESS_MAX_THREADS, &count
            ) || count == 0U) {
            threads[0] = thread_handle;
            count = 1U;
        }
        for (size_t i = 0; i < count; ++i) {
            const struct micros_thread *t = &objects->threads[threads[i].slot];

            total_cpu = UINT64_MAX - total_cpu < t->cpu_counter_ticks
                ? UINT64_MAX : total_cpu + t->cpu_counter_ticks;
            total_sys = UINT64_MAX - total_sys < t->sys_counter_ticks
                ? UINT64_MAX : total_sys + t->sys_counter_ticks;
            if (t->maxrss_kib > max_rss) {
                max_rss = t->maxrss_kib;
            }
            total_flt += t->page_faults;
            total_vcsw += t->voluntary_switches;
            total_ivcsw += t->involuntary_switches;
        }
        micros_pm_control_clear_bytes(snapshot_out, sizeof(*snapshot_out));
        snapshot_out->version = MICROS_PM_RUSAGE_SNAPSHOT_VERSION;
        snapshot_out->size = MICROS_PM_RUSAGE_SNAPSHOT_SIZE;
        snapshot_out->utime_ns = trace_ticks_to_ns(total_cpu);
        snapshot_out->stime_ns = trace_ticks_to_ns(total_sys);
        snapshot_out->maxrss_kib = max_rss;
        snapshot_out->minflt = total_flt;
        snapshot_out->majflt = 0;
        snapshot_out->nvcsw = total_vcsw;
        snapshot_out->nivcsw = total_ivcsw;
    }
    return MICROS_PM_CONTROL_OK;
}

enum micros_pm_control_error micros_pm_control_trace_regs_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    bool write,
    const struct micros_user_context *in_context,
    struct micros_pm_control_trace_regs_plan *plan
)
{
    struct micros_pm_control_trace_regs_plan candidate;
    const struct micros_thread *thread = NULL;
    bool is_exit_stopped = false;
    enum micros_pm_control_error error;

    if (
        state == NULL || objects == NULL || registry == NULL || vm == NULL
        || plan == NULL || (write && in_context == NULL)
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_trace_regs_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    error = trace_resolve_target(
        state, objects, registry, vm, endpoint, !write,
        &candidate.process, &candidate.thread, &thread, &is_exit_stopped
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    if (!is_exit_stopped
        && !trace_thread_is_stopped(vm, candidate.process.slot, endpoint, thread)) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    candidate.write = write;
    if (write) {
        uint64_t canonical_sstatus;

        if (!trace_pc_is_canonical(in_context->sepc)) {
            return MICROS_PM_CONTROL_ERROR_ARGUMENT;
        }
        canonical_sstatus = micros_pm_control_derive_user_sstatus(thread->user_context.sstatus);
        if (!micros_pm_control_sstatus_is_canonical(canonical_sstatus)) {
            return MICROS_PM_CONTROL_ERROR_INVARIANT;
        }
        micros_pm_control_copy_bytes(&candidate.context, in_context, sizeof(candidate.context));
        candidate.context.sstatus = canonical_sstatus;
    } else {
        micros_pm_control_copy_bytes(
            &candidate.context, &thread->user_context, sizeof(candidate.context)
        );
    }
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

void micros_pm_control_trace_regs_commit_prevalidated(
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_trace_regs_plan *plan
)
{
    if (plan->write) {
        struct micros_thread *thread = &objects->threads[plan->thread.slot];

        if (plan->context.sepc != thread->user_context.sepc) {
            thread->syscall_trace_flags &= (uint8_t)~(
                MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP
                | MICROS_THREAD_TRACE_SYSCALL_IN_CALL
                | MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING
            );
        }
        micros_pm_control_copy_bytes(
            &thread->user_context, &plan->context, sizeof(thread->user_context)
        );
    }
}

enum micros_pm_control_error micros_pm_control_trace_mem_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    uint32_t mode,
    uint64_t target_va,
    uint32_t length,
    struct micros_pm_control_trace_mem_plan *plan
)
{
    struct micros_pm_control_trace_mem_plan candidate;
    struct micros_thread_handle thread_handle;
    const struct micros_thread *thread = NULL;
    bool is_exit_stopped = false;
    bool write = (mode != MICROS_PM_TRACE_MEM_READ);
    enum micros_pm_control_error error;

    if (
        state == NULL || objects == NULL || registry == NULL || vm == NULL || plan == NULL
        || mode > MICROS_PM_TRACE_MEM_WRITE_TEXT
        || length == 0 || length > MICROS_PM_TRACE_MEM_MAX
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_trace_mem_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    error = trace_resolve_target(
        state, objects, registry, vm, endpoint, !write,
        &candidate.process, &thread_handle, &thread, &is_exit_stopped
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    if (!is_exit_stopped
        && !trace_thread_is_stopped(vm, candidate.process.slot, endpoint, thread)) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    candidate.target_va = target_va;
    candidate.length = length;
    candidate.mode = mode;
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

enum micros_pm_control_error micros_pm_control_trace_resume_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    struct micros_pm_control_trace_resume_plan *plan
)
{
    struct micros_pm_control_trace_resume_plan candidate;
    const struct micros_thread *thread = NULL;
    const struct micros_hart *hart = NULL;
    uint32_t clear_flags;
    uint32_t resulting_flags;
    enum micros_pm_control_error error;

    if (
        state == NULL || objects == NULL || registry == NULL || vm == NULL || plan == NULL
        || !micros_pm_control_pointer_is_aligned(
            plan, _Alignof(struct micros_pm_control_trace_resume_plan)
        )
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    error = trace_resolve_target(
        state, objects, registry, vm, endpoint, false,
        &candidate.process, &candidate.thread, &thread, NULL
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    if (
        !thread->scheduler_preemptible
        || thread->scheduler_priority >= MICROS_SCHEDULER_PRIORITY_COUNT
        || thread->scheduler_hart.slot >= MICROS_HART_CAPACITY
        || objects->harts[thread->scheduler_hart.slot].slot_state
            != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->scheduler_hart.generation
            != objects->harts[thread->scheduler_hart.slot].generation
        || thread->quantum_counter_ticks == 0
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    if (
        scheduler_core_preflight_hart(objects, thread->scheduler_hart, &hart)
            != MICROS_KERNEL_OBJECT_OK
        || objects->registered_hart_count == 0
        || (hart->current_thread.slot == candidate.thread.slot
            && hart->current_thread.generation == candidate.thread.generation)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (!trace_pm_claimed_fault_matches(vm, candidate.process.slot, endpoint, thread)) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    clear_flags = MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE;
    if ((thread->runtime_flags & MICROS_THREAD_RTS_SIGNAL_STOP) != 0) {
        clear_flags |= MICROS_THREAD_RTS_SIGNAL_STOP;
    }
    resulting_flags = thread->runtime_flags & ~clear_flags;
    if (
        resulting_flags == 0
        && scheduler_core_preflight_tail_enqueue(
            objects, hart, candidate.thread, thread->scheduler_priority
        ) != MICROS_KERNEL_OBJECT_OK
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_PM_CONTROL_OK;
}

enum micros_pm_control_error micros_pm_control_trace_resume_commit_prevalidated(
    struct micros_kernel_objects *objects,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_trace_resume_plan *plan
)
{
    struct micros_thread *thread = &objects->threads[plan->thread.slot];
    uint32_t clear_flags = MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE;

    if ((thread->runtime_flags & MICROS_THREAD_RTS_SIGNAL_STOP) != 0) {
        clear_flags |= MICROS_THREAD_RTS_SIGNAL_STOP;
    }
    if ((thread->syscall_trace_flags & MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP) != 0U) {
        thread->syscall_trace_flags &= (uint8_t)~MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP;
        if ((thread->syscall_trace_flags & MICROS_THREAD_TRACE_SYSCALL_ARMED) != 0U) {
            thread->syscall_trace_flags |= MICROS_THREAD_TRACE_SYSCALL_IN_CALL;
        }
    }
    if (micros_thread_runtime_flags_unset(objects, plan->thread, clear_flags)
            != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    micros_pm_control_clear_bytes(
        &vm->faults[plan->process.slot], sizeof(vm->faults[plan->process.slot])
    );
    {
        struct micros_thread_handle siblings[MICROS_PROCESS_MAX_THREADS];
        size_t sibling_count = 0U;

        if (micros_process_collect_live_threads(
                objects, plan->process, siblings, MICROS_PROCESS_MAX_THREADS, &sibling_count
            )) {
            for (size_t i = 0; i < sibling_count; ++i) {
                const struct micros_thread *sib = &objects->threads[siblings[i].slot];

                if (
                    (siblings[i].slot != plan->thread.slot
                        || siblings[i].generation != plan->thread.generation)
                    && (sib->runtime_flags & MICROS_THREAD_RTS_PAGEFAULT) != 0U
                ) {
                    uint32_t sib_clear = MICROS_THREAD_RTS_PAGEFAULT
                        | (sib->runtime_flags & MICROS_THREAD_RTS_INACTIVE);

                    (void)micros_thread_runtime_flags_unset(objects, siblings[i], sib_clear);
                }
            }
        }
    }
    return MICROS_PM_CONTROL_OK;
}

enum micros_pm_control_error micros_pm_control_trace_syscall_apply(
    const struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    bool enable
)
{
    struct micros_process_handle process_handle;
    struct micros_thread_handle thread_handle;
    const struct micros_thread *thread = NULL;
    struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
    size_t count = 0U;
    enum micros_pm_control_error error;

    if (state == NULL || objects == NULL || registry == NULL || vm == NULL) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    error = trace_resolve_target(
        state, objects, registry, vm, endpoint, false,
        &process_handle, &thread_handle, &thread, NULL
    );
    if (error != MICROS_PM_CONTROL_OK) {
        return error;
    }
    if (
        !micros_process_collect_live_threads(
            objects, process_handle, threads, MICROS_PROCESS_MAX_THREADS, &count
        )
        || count == 0U
    ) {
        threads[0] = thread_handle;
        count = 1U;
    }
    for (size_t i = 0U; i < count; ++i) {
        struct micros_thread *t = &objects->threads[threads[i].slot];

        if (enable) {
            t->syscall_trace_flags |= MICROS_THREAD_TRACE_SYSCALL_ARMED;
        } else {
            t->syscall_trace_flags = 0U;
        }
    }
    return MICROS_PM_CONTROL_OK;
}

enum micros_pm_control_error micros_pm_control_shutdown_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    bool bootstrap_sealed,
    uint32_t shutdown_mode
)
{
    if (state == NULL || objects == NULL || registry == NULL || vm == NULL) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        shutdown_mode != MICROS_PM_SHUTDOWN_POWEROFF
        && shutdown_mode != MICROS_PM_SHUTDOWN_REBOOT
        && shutdown_mode != MICROS_PM_SHUTDOWN_HALT
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (!bootstrap_sealed) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    return MICROS_PM_CONTROL_OK;
}

enum micros_pm_control_error micros_pm_control_query_load_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    bool bootstrap_sealed
)
{
    if (state == NULL || objects == NULL || registry == NULL || vm == NULL) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_control_validate_selected_objects(state, objects) != MICROS_PM_CONTROL_OK
        || endpoint_preflight_registry(registry) != MICROS_ENDPOINT_OK
        || micros_vm_handoff_validate_selected(vm) != MICROS_VM_HANDOFF_OK
        || !micros_pm_control_application_profile_is_exact(registry)
    ) {
        return MICROS_PM_CONTROL_ERROR_INVARIANT;
    }
    if (!bootstrap_sealed) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    return MICROS_PM_CONTROL_OK;
}

_Static_assert(
    MICROS_PROCESS_CAPACITY <= MICROS_KERNEL_SYSTEM_SNAPSHOT_CAPACITY,
    "Kernel system snapshot capacity must cover all process slots"
);

enum micros_pm_control_error micros_pm_control_system_snapshot_fill(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    const struct micros_frame_ownership *ownership,
    bool bootstrap_sealed,
    const struct micros_bootstrap_manifest_entry *manifest_entries,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    uint64_t uptime_ns,
    struct micros_kernel_system_snapshot *snapshot_out
)
{
    enum micros_pm_control_error err;
    uint32_t out_count = 0;

    if (snapshot_out == NULL) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    err = micros_pm_control_query_load_preflight(
        state, objects, registry, vm, bootstrap_sealed
    );
    if (err != MICROS_PM_CONTROL_OK) {
        return err;
    }
    micros_pm_control_clear_bytes(snapshot_out, sizeof(*snapshot_out));
    snapshot_out->version = MICROS_KERNEL_SYSTEM_SNAPSHOT_VERSION;
    snapshot_out->size = MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE;
    snapshot_out->live_threads = (uint32_t)objects->live_thread_count;
    snapshot_out->uptime_ns = uptime_ns;

    for (size_t slot = 0; slot < MICROS_PROCESS_CAPACITY; ++slot) {
        const struct micros_process *proc = &objects->processes[slot];
        struct micros_kernel_process_info *dst;

        if (proc->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE) {
            continue;
        }
        dst = &snapshot_out->records[out_count++];
        dst->endpoint = proc->primary_endpoint;
        dst->privilege_profile = proc->privilege_profile;
        dst->thread_count = proc->live_thread_count > UINT8_MAX
            ? UINT8_MAX : (uint8_t)proc->live_thread_count;
        if (proc->live_thread_count > 0) {
            struct micros_process_handle ph = {(uint16_t)slot, proc->generation};
            struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
            size_t tcount = 0U;

            if (micros_process_collect_live_threads(
                    objects, ph, threads, MICROS_PROCESS_MAX_THREADS, &tcount
                ) && tcount > 0U) {
                const struct micros_thread *first = &objects->threads[threads[0].slot];
                uint64_t total_ticks = 0U;
                uint32_t max_rss = 0U;
                uint64_t vcsw = 0U;
                uint64_t ivcsw = 0U;
                uint8_t ready_any = 0U;

                dst->runtime_flags = first->runtime_flags;
                dst->priority = first->scheduler_priority;
                for (size_t ti = 0; ti < tcount; ++ti) {
                    const struct micros_thread *t = &objects->threads[threads[ti].slot];
                    uint64_t tt =
                        UINT64_MAX - t->cpu_counter_ticks < t->sys_counter_ticks
                            ? UINT64_MAX
                            : t->cpu_counter_ticks + t->sys_counter_ticks;

                    total_ticks = UINT64_MAX - total_ticks < tt
                        ? UINT64_MAX : total_ticks + tt;
                    if (t->maxrss_kib > max_rss) {
                        max_rss = t->maxrss_kib;
                    }
                    if (t->ready_linked) {
                        ready_any = 1U;
                    }
                    vcsw += t->voluntary_switches;
                    ivcsw += t->involuntary_switches;
                }
                {
                    uint64_t ms =
                        micros_platform_ticks_to_ns(total_ticks) / UINT64_C(1000000);

                    dst->ready_linked = ready_any;
                    dst->cpu_ms = ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
                    dst->rss_kib = max_rss;
                    dst->voluntary_switches = vcsw > UINT32_MAX ? UINT32_MAX : (uint32_t)vcsw;
                    dst->involuntary_switches = ivcsw > UINT32_MAX ? UINT32_MAX : (uint32_t)ivcsw;
                }
            }
        }
        if (ownership != NULL) {
            uint64_t pages = ownership->process_frames[slot].count
                + vm->mappings[slot].shared_mapped_count;
            uint64_t kib = pages > (UINT32_MAX / 4U) ? UINT32_MAX : (pages * 4U);

            if ((uint32_t)kib > dst->rss_kib) {
                dst->rss_kib = (uint32_t)kib;
            }
        }
        if (manifest_entries != NULL && bindings != NULL) {
            size_t limit = binding_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY
                ? MICROS_BOOTSTRAP_SERVICE_CAPACITY : binding_count;

            for (size_t b = 0; b < limit; ++b) {
                if (
                    bindings[b].process.slot == (uint16_t)slot
                    && bindings[b].process.generation == proc->generation
                    && bindings[b].manifest_index < MICROS_BOOTSTRAP_SERVICE_CAPACITY
                ) {
                    const char *sname =
                        manifest_entries[bindings[b].manifest_index].service_name;
                    uint8_t len = 0;

                    while (
                        len < MICROS_KERNEL_PROCESS_NAME_CAPACITY
                        && sname[len] != '\0'
                    ) {
                        uint8_t ch = (uint8_t)sname[len];
                        dst->name[len] = (ch >= UINT8_C(0x21) && ch <= UINT8_C(0x7e))
                            ? ch : (uint8_t)'?';
                        ++len;
                    }
                    dst->name_length = len;
                    if (dst->rss_kib == 0) {
                        dst->rss_kib = bindings[b].prepared_page_count * 4U;
                    }
                    break;
                }
            }
        }
    }
    snapshot_out->record_count = out_count;
    return MICROS_PM_CONTROL_OK;
}

enum micros_pm_control_error micros_pm_control_set_priority_apply(
    const struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    bool bootstrap_sealed,
    uint32_t endpoint,
    uint8_t priority
)
{
    struct micros_process_handle process_handle;
    struct micros_thread_handle thread_handle;
    const struct micros_thread *thread = NULL;
    enum micros_pm_control_error err;
    enum micros_kernel_object_error sched_err;

    if (
        priority < MICROS_APPLICATION_PRIORITY_MIN
        || priority > MICROS_APPLICATION_PRIORITY_MAX
    ) {
        return MICROS_PM_CONTROL_ERROR_ARGUMENT;
    }
    err = micros_pm_control_query_load_preflight(
        state, objects, registry, vm, bootstrap_sealed
    );
    if (err != MICROS_PM_CONTROL_OK) {
        return err;
    }
    err = trace_resolve_target(
        state, objects, registry, vm, endpoint, false,
        &process_handle, &thread_handle, &thread, NULL
    );
    if (err != MICROS_PM_CONTROL_OK) {
        return err;
    }
    if (
        (thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) != 0
        && !trace_pm_claimed_fault_matches(vm, process_handle.slot, endpoint, thread)
    ) {
        return MICROS_PM_CONTROL_ERROR_STATE;
    }
    {
        struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
        size_t count = 0U;

        if (!micros_process_collect_live_threads(
                objects, process_handle, threads, MICROS_PROCESS_MAX_THREADS, &count
            ) || count == 0U) {
            threads[0] = thread_handle;
            count = 1U;
        }
        /* Pre-validate every thread before mutating any thread's priority (failure atomicity). */
        for (size_t i = 0; i < count; ++i) {
            const struct micros_thread *t;

            if (
                micros_thread_resolve(objects, threads[i], &t) != MICROS_KERNEL_OBJECT_OK
                || !t->scheduler_assigned
                || ((t->runtime_flags & MICROS_THREAD_RTS_INACTIVE) != 0
                    && !trace_pm_claimed_fault_matches(vm, process_handle.slot, endpoint, t))
            ) {
                return MICROS_PM_CONTROL_ERROR_STATE;
            }
            if (
                t->scheduler_hart.slot < MICROS_HART_CAPACITY
                && objects->harts[t->scheduler_hart.slot].slot_state
                    == MICROS_KERNEL_OBJECT_SLOT_LIVE
                && objects->harts[t->scheduler_hart.slot].current_thread.slot == threads[i].slot
                && objects->harts[t->scheduler_hart.slot].current_thread.generation
                    == threads[i].generation
            ) {
                return MICROS_PM_CONTROL_ERROR_STATE;
            }
        }
        for (size_t i = 0; i < count; ++i) {
            sched_err = micros_thread_set_priority(objects, threads[i], priority);
            if (sched_err == MICROS_KERNEL_OBJECT_ERROR_STATE) {
                return MICROS_PM_CONTROL_ERROR_STATE;
            }
            if (sched_err == MICROS_KERNEL_OBJECT_ERROR_POLICY
                || sched_err == MICROS_KERNEL_OBJECT_ERROR_ARGUMENT) {
                return MICROS_PM_CONTROL_ERROR_ARGUMENT;
            }
            if (sched_err != MICROS_KERNEL_OBJECT_OK) {
                return MICROS_PM_CONTROL_ERROR_INVARIANT;
            }
        }
    }
    return MICROS_PM_CONTROL_OK;
}
