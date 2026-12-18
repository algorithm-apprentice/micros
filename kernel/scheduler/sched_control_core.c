#include "kernel/scheduler/sched_control_core.h"

#include "kernel/thread/thread_control_core.h"
#include "micros/bootstrap.h"
#include "micros/load_info.h"
#include "micros/lockstat.h"
#include "micros/perf.h"
#include "micros/scheduler_core.h"

static void sched_clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if (((uintptr_t)bytes & 7U) == 0U) {
        static const uint64_t zero = 0U;

        while (size - i >= 8U) {
            __builtin_memcpy_inline(
                (uint64_t *)__builtin_assume_aligned(bytes + i, 8U), &zero, 8U
            );
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        *(volatile uint8_t *)(bytes + i) = 0U;
    }
}

static bool process_handles_equal(
    struct micros_process_handle left,
    struct micros_process_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static bool thread_handles_equal(
    struct micros_thread_handle left,
    struct micros_thread_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static bool thread_is_hart_current(
    const struct micros_kernel_objects *objects,
    const struct micros_thread *thread,
    struct micros_thread_handle handle
)
{
    const struct micros_hart *hart;

    if (
        !thread->scheduler_assigned
        || thread->scheduler_hart.slot >= MICROS_HART_CAPACITY
        || thread->scheduler_hart.generation == 0
    ) {
        return false;
    }
    hart = &objects->harts[thread->scheduler_hart.slot];
    return hart->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && hart->generation == thread->scheduler_hart.generation
        && thread_handles_equal(hart->current_thread, handle);
}

static bool caller_has_sched_authority(
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process
)
{
    const struct micros_process *process;
    const struct micros_privilege_profile *profile;

    if (
        objects == NULL
        || registry == NULL
        || caller_process.slot >= MICROS_PROCESS_CAPACITY
        || caller_process.generation == 0
    ) {
        return false;
    }
    process = &objects->processes[caller_process.slot];
    if (
        process->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || process->generation != caller_process.generation
        || process->privilege_profile == 0
        || process->privilege_profile >= MICROS_PRIVILEGE_PROFILE_CAPACITY
    ) {
        return false;
    }
    if (
        micros_privilege_profile_resolve(
            registry,
            (uint8_t)process->privilege_profile,
            &profile
        ) != MICROS_ENDPOINT_OK
    ) {
        return false;
    }
    return (profile->kernel_operations & MICROS_KERNEL_OPERATION_SCHED_CONTROL)
        != 0;
}

static bool event_endpoint_is_live_managed(
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint
)
{
    struct micros_process_handle owner_handle;
    const struct micros_process *proc;
    const struct micros_thread *thread;

    if (
        micros_endpoint_unpack(endpoint, &owner_handle) != MICROS_ENDPOINT_OK
        || owner_handle.slot >= MICROS_PROCESS_CAPACITY
    ) {
        return false;
    }
    proc = &objects->processes[owner_handle.slot];
    if (
        proc->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || proc->generation != owner_handle.generation
        || proc->primary_endpoint != endpoint
        || proc->live_thread_count == 0
    ) {
        return false;
    }
    {
        struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
        size_t count = 0U;

        if (!micros_process_collect_live_threads(
                objects, owner_handle, threads, MICROS_PROCESS_MAX_THREADS, &count
            )) {
            return false;
        }
        for (size_t i = 0; i < count; ++i) {
            thread = &objects->threads[threads[i].slot];
            if (
                thread->scheduler_assigned
                && thread->sched_managed
                && (thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) == 0
            ) {
                return true;
            }
        }
        return false;
    }
}

static void remove_queued_event_for_endpoint(
    struct micros_sched_control_state *state,
    micros_endpoint_t endpoint
)
{
    uint16_t write_offset = 0;
    uint16_t index;

    for (index = 0; index < state->event_count; ++index) {
        uint16_t src_idx = (uint16_t)(
            (state->event_head + index) % MICROS_PROCESS_CAPACITY
        );

        if (state->events[src_idx].endpoint == endpoint) {
            continue;
        }
        if (write_offset != index) {
            uint16_t dst_idx = (uint16_t)(
                (state->event_head + write_offset) % MICROS_PROCESS_CAPACITY
            );

            state->events[dst_idx] = state->events[src_idx];
        }
        ++write_offset;
    }
    for (index = write_offset; index < state->event_count; ++index) {
        uint16_t clear_idx = (uint16_t)(
            (state->event_head + index) % MICROS_PROCESS_CAPACITY
        );

        sched_clear_bytes(&state->events[clear_idx], sizeof(state->events[clear_idx]));
    }
    state->event_count = write_offset;
    if (state->event_count == 0) {
        state->event_head = 0;
    }
}

static void compact_stale_events(
    struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects
)
{
    uint16_t write_offset = 0;
    uint16_t index;

    for (index = 0; index < state->event_count; ++index) {
        uint16_t src_idx = (uint16_t)(
            (state->event_head + index) % MICROS_PROCESS_CAPACITY
        );

        if (!event_endpoint_is_live_managed(objects, state->events[src_idx].endpoint)) {
            continue;
        }
        if (write_offset != index) {
            uint16_t dst_idx = (uint16_t)(
                (state->event_head + write_offset) % MICROS_PROCESS_CAPACITY
            );

            state->events[dst_idx] = state->events[src_idx];
        }
        ++write_offset;
    }
    for (index = write_offset; index < state->event_count; ++index) {
        uint16_t clear_idx = (uint16_t)(
            (state->event_head + index) % MICROS_PROCESS_CAPACITY
        );

        sched_clear_bytes(&state->events[clear_idx], sizeof(state->events[clear_idx]));
    }
    state->event_count = write_offset;
    if (state->event_count == 0) {
        state->event_head = 0;
    }
}

enum micros_syscall_abi_result micros_sched_control_decode(
    const struct micros_syscall_arguments *arguments,
    struct micros_sched_control_request *request
)
{
    if (arguments == NULL || request == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (arguments->a7 != MICROS_SYSCALL_ABI_SCHED_CONTROL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    sched_clear_bytes(request, sizeof(*request));
    switch (arguments->a0) {
    case MICROS_SCHED_CONTROL_ATTACH:
        if (
            arguments->a1 == 0
            || arguments->a1 > UINT64_C(1000000)
            || arguments->a2 != 0
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_ATTACH;
        request->balance_interval_ticks = arguments->a1;
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_SCHED_CONTROL_SET_POLICY:
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a2 < MICROS_SCHED_USER_PRIORITY_MIN
            || arguments->a2 > MICROS_SCHED_USER_PRIORITY_MAX
            || arguments->a3 < MICROS_SCHED_QUANTUM_TICKS_MIN
            || arguments->a3 > MICROS_SCHED_QUANTUM_TICKS_MAX
            || (arguments->a4 & ~MICROS_SCHED_CONTROL_FLAG_MASK) != 0
            || (
                (arguments->a4 & MICROS_SCHED_CONTROL_FLAG_MANAGE) != 0
                && (arguments->a4 & MICROS_SCHED_CONTROL_FLAG_UNMANAGE) != 0
            )
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_SET_POLICY;
        request->target_endpoint = (micros_endpoint_t)arguments->a1;
        request->priority = (uint8_t)arguments->a2;
        request->quantum_counter_ticks = arguments->a3;
        request->flags = (uint32_t)arguments->a4;
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_SCHED_CONTROL_POLL_EVENT:
        if (
            arguments->a1 == 0
            || (arguments->a1 % _Alignof(struct micros_sched_quantum_event)) != 0
            || arguments->a2 != MICROS_SCHED_QUANTUM_EVENT_SIZE
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_POLL_EVENT;
        request->user_buffer = arguments->a1;
        request->user_buffer_size = arguments->a2;
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_SCHED_CONTROL_DETACH:
        if (
            arguments->a1 != 0
            || arguments->a2 != 0
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_DETACH;
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_SCHED_CONTROL_QUERY_LOAD:
        if (
            arguments->a1 == 0
            || (arguments->a1 % _Alignof(struct micros_load_info)) != 0
            || arguments->a2 != MICROS_LOAD_INFO_SIZE
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_QUERY_LOAD;
        request->user_buffer = arguments->a1;
        request->user_buffer_size = arguments->a2;
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_SCHED_CONTROL_PERF_QUERY:
        if (
            arguments->a1 == 0
            || (arguments->a1 % _Alignof(struct micros_perf_snapshot)) != 0
            || arguments->a2 != MICROS_PERF_SNAPSHOT_SIZE
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_PERF_QUERY;
        request->user_buffer = arguments->a1;
        request->user_buffer_size = arguments->a2;
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_SCHED_CONTROL_PERF_CONTROL:
        if (
            arguments->a1 == 0
            || arguments->a1 > UINT32_MAX
            || arguments->a2 > UINT32_MAX
            || arguments->a3 > UINT32_MAX
            || arguments->a4 > UINT32_MAX
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_PERF_CONTROL;
        request->perf_op = (uint32_t)arguments->a1;
        request->perf_period = (uint32_t)arguments->a2;
        request->flags = (uint32_t)arguments->a3;
        request->target_endpoint = (micros_endpoint_t)arguments->a4;
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_SCHED_CONTROL_PERF_DRAIN:
        if (
            arguments->a1 == 0
            || (arguments->a1 % _Alignof(struct micros_perf_sample_batch)) != 0
            || arguments->a2 != MICROS_PERF_SAMPLE_BATCH_SIZE
            || arguments->a3 == 0
            || arguments->a3 > MICROS_PERF_DRAIN_MAX
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_PERF_DRAIN;
        request->user_buffer = arguments->a1;
        request->user_buffer_size = arguments->a2;
        request->perf_max_samples = (uint32_t)arguments->a3;
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_SCHED_CONTROL_LOCKSTAT:
        if (
            arguments->a1 == 0
            || (arguments->a1 % _Alignof(struct micros_lockstat_snapshot)) != 0
            || arguments->a2 != sizeof(struct micros_lockstat_snapshot)
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        request->command = MICROS_SCHED_CONTROL_LOCKSTAT;
        request->user_buffer = arguments->a1;
        request->user_buffer_size = arguments->a2;
        return MICROS_SYSCALL_ABI_OK;
    default:
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
}

void micros_sched_control_reset(struct micros_sched_control_state *state)
{
    if (state != NULL) {
        sched_clear_bytes(state, sizeof(*state));
    }
}

enum micros_syscall_abi_result micros_sched_control_attach(
    struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    micros_endpoint_t caller_endpoint,
    uint64_t balance_interval_ticks
)
{
    const struct micros_endpoint_record *record;
    const struct micros_process *proc;
    const struct micros_thread *thread;

    if (
        state == NULL
        || objects == NULL
        || registry == NULL
        || balance_interval_ticks == 0
        || balance_interval_ticks > UINT64_C(1000000)
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!caller_has_sched_authority(objects, registry, caller_process)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (
        micros_endpoint_resolve_active(
            registry,
            objects,
            caller_endpoint,
            &record
        ) != MICROS_ENDPOINT_OK
        || !process_handles_equal(record->owner, caller_process)
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    proc = &objects->processes[caller_process.slot];
    if (
        proc->live_thread_count != 1
        || proc->sole_thread.generation == 0
        || proc->sole_thread.slot >= MICROS_THREAD_CAPACITY
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    thread = &objects->threads[proc->sole_thread.slot];
    if (
        thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != proc->sole_thread.generation
        || !thread->scheduler_assigned
        || thread->scheduler_priority >= MICROS_SCHED_USER_PRIORITY_MIN
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (state->attached) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    sched_clear_bytes(state, sizeof(*state));
    state->attached = true;
    state->sched_process = caller_process;
    state->sched_endpoint = caller_endpoint;
    state->balance_interval_ticks = balance_interval_ticks;
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_sched_control_detach(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    bool force_fallback
)
{
    size_t index;

    if (state == NULL || objects == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (
        !force_fallback
        && !caller_has_sched_authority(objects, registry, caller_process)
    ) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (!state->attached) {
        return force_fallback
            ? MICROS_SYSCALL_ABI_OK
            : MICROS_SYSCALL_ABI_STATE;
    }
    if (
        !force_fallback
        && !process_handles_equal(caller_process, state->sched_process)
    ) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    for (index = 0; index < MICROS_THREAD_CAPACITY; ++index) {
        struct micros_thread *thread = &objects->threads[index];

        if (thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE) {
            continue;
        }
        thread->sched_managed = false;
        thread->sched_event_queued = false;
        if ((thread->runtime_flags & MICROS_THREAD_RTS_NO_QUANTUM) != 0) {
            struct micros_thread_handle handle = {
                .slot = (uint16_t)index,
                .generation = thread->generation,
            };

            if (
                thread->remaining_counter_ticks == 0
                && thread->quantum_counter_ticks != 0
            ) {
                thread->remaining_counter_ticks = thread->quantum_counter_ticks;
            }
            if (
                thread->runtime_flags == MICROS_THREAD_RTS_NO_QUANTUM
                && thread_is_hart_current(objects, thread, handle)
            ) {
                /*
                 * Convert current_thread from NO_QUANTUM to PREEMPTED so
                 * micros_hart_plan_user_return repairs and re-enqueues it
                 * atomically while preserving scheduler invariants.
                 */
                thread->runtime_flags = MICROS_THREAD_RTS_PREEMPTED;
            } else {
                (void)micros_thread_runtime_flags_unset(
                    objects,
                    handle,
                    MICROS_THREAD_RTS_NO_QUANTUM
                );
            }
        }
    }
    sched_clear_bytes(state, sizeof(*state));
    return MICROS_SYSCALL_ABI_OK;
}

bool micros_sched_control_can_quiesce_target(
    const struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    micros_endpoint_t target_endpoint
)
{
    const struct micros_endpoint_record *target_record;
    const struct micros_process *target_process;
    struct micros_process_handle target_handle;

    if (
        state == NULL
        || objects == NULL
        || registry == NULL
        || !caller_has_sched_authority(objects, registry, caller_process)
        || !state->attached
        || !process_handles_equal(caller_process, state->sched_process)
    ) {
        return false;
    }
    if (
        micros_endpoint_resolve_active(
            registry, objects, target_endpoint, &target_record
        ) != MICROS_ENDPOINT_OK
    ) {
        return false;
    }
    target_handle = target_record->owner;
    if (target_handle.slot >= MICROS_PROCESS_CAPACITY) {
        return false;
    }
    target_process = &objects->processes[target_handle.slot];
    if (
        target_process->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || target_process->generation != target_handle.generation
        || target_process->primary_endpoint != target_endpoint
        || target_process->live_thread_count == 0
    ) {
        return false;
    }
    if (
        process_handles_equal(target_handle, state->sched_process)
        || target_process->privilege_profile
            == MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
    ) {
        return false;
    }
    return true;
}

enum micros_syscall_abi_result micros_sched_control_set_policy(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    micros_endpoint_t target_endpoint,
    uint8_t priority,
    uint64_t quantum_counter_ticks,
    uint32_t flags
)
{
    const struct micros_endpoint_record *target_record;
    struct micros_process_handle target_handle;
    const struct micros_process *target_process;
    struct micros_thread_handle target_thread_handle;
    struct micros_thread *target_thread;
    enum micros_endpoint_error endpoint_error;
    enum micros_kernel_object_error error;

    if (
        state == NULL
        || objects == NULL
        || registry == NULL
        || priority < MICROS_SCHED_USER_PRIORITY_MIN
        || priority > MICROS_SCHED_USER_PRIORITY_MAX
        || quantum_counter_ticks < MICROS_SCHED_QUANTUM_TICKS_MIN
        || quantum_counter_ticks > MICROS_SCHED_QUANTUM_TICKS_MAX
        || (flags & ~MICROS_SCHED_CONTROL_FLAG_MASK) != 0
        || (
            (flags & MICROS_SCHED_CONTROL_FLAG_MANAGE) != 0
            && (flags & MICROS_SCHED_CONTROL_FLAG_UNMANAGE) != 0
        )
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!caller_has_sched_authority(objects, registry, caller_process)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (!state->attached) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!process_handles_equal(caller_process, state->sched_process)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    endpoint_error = micros_endpoint_resolve_active(
        registry,
        objects,
        target_endpoint,
        &target_record
    );
    if (endpoint_error == MICROS_ENDPOINT_ERROR_CLOSING) {
        return MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
    }
    if (endpoint_error != MICROS_ENDPOINT_OK) {
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    }
    target_handle = target_record->owner;
    if (target_handle.slot >= MICROS_PROCESS_CAPACITY) {
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    }
    target_process = &objects->processes[target_handle.slot];
    if (
        target_process->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || target_process->generation != target_handle.generation
        || target_process->primary_endpoint != target_endpoint
        || target_process->live_thread_count == 0
    ) {
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    }
    if (
        process_handles_equal(target_handle, state->sched_process)
        || target_process->privilege_profile
            == MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER
    ) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }

    {
        struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
        size_t count = 0U;
        bool any_event = false;

        if (!micros_process_collect_live_threads(
                objects, target_handle, threads, MICROS_PROCESS_MAX_THREADS, &count
            ) || count == 0U) {
            return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
        }
        for (size_t i = 0; i < count; ++i) {
            target_thread_handle = threads[i];
            target_thread = &objects->threads[target_thread_handle.slot];
            if (
                target_thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
                || target_thread->generation != target_thread_handle.generation
                || (target_thread->runtime_flags & MICROS_THREAD_RTS_INACTIVE) != 0
            ) {
                return MICROS_SYSCALL_ABI_STATE;
            }
        }
        for (size_t i = 0; i < count; ++i) {
            target_thread_handle = threads[i];
            target_thread = &objects->threads[target_thread_handle.slot];
            error = micros_thread_install_policy(
                objects,
                target_thread_handle,
                priority,
                quantum_counter_ticks
            );
            if (error != MICROS_KERNEL_OBJECT_OK) {
                return MICROS_SYSCALL_ABI_STATE;
            }
            if ((flags & MICROS_SCHED_CONTROL_FLAG_MANAGE) != 0) {
                target_thread->sched_managed = true;
            } else if ((flags & MICROS_SCHED_CONTROL_FLAG_UNMANAGE) != 0) {
                target_thread->sched_managed = false;
            }
            if (target_thread->sched_event_queued) {
                any_event = true;
                target_thread->sched_event_queued = false;
            }
        }
        if (any_event) {
            remove_queued_event_for_endpoint(state, target_endpoint);
        }
    }
    return MICROS_SYSCALL_ABI_OK;
}

bool micros_sched_control_thread_needs_quantum(
    const struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
)
{
    const struct micros_thread *thread;

    if (
        state == NULL
        || objects == NULL
        || !state->attached
        || thread_handle.generation == 0
        || thread_handle.slot >= MICROS_THREAD_CAPACITY
    ) {
        return false;
    }
    thread = &objects->threads[thread_handle.slot];
    return thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && thread->generation == thread_handle.generation
        && thread->scheduler_assigned
        && thread->sched_managed
        && thread->remaining_counter_ticks == 0
        && (
            thread->runtime_flags
            & (MICROS_THREAD_RTS_INACTIVE | MICROS_THREAD_RTS_NO_QUANTUM)
        ) == 0;
}

bool micros_sched_control_prepare_thread_quantum(
    struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle
)
{
    const struct micros_thread *thread;

    if (!micros_sched_control_thread_needs_quantum(state, objects, thread_handle)) {
        return false;
    }
    thread = &objects->threads[thread_handle.slot];
    if (
        !thread->sched_event_queued
        && state->event_count >= MICROS_PROCESS_CAPACITY
    ) {
        compact_stale_events(state, objects);
    }
    return thread->sched_event_queued
        || state->event_count < MICROS_PROCESS_CAPACITY;
}

enum micros_syscall_abi_result micros_sched_control_on_thread_quantum(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    bool *should_notify
)
{
    struct micros_thread *thread;
    const struct micros_process *owner;
    enum micros_kernel_object_error error;

    if (should_notify == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    *should_notify = false;
    if (!micros_sched_control_thread_needs_quantum(state, objects, thread_handle)) {
        return MICROS_SYSCALL_ABI_OK;
    }
    thread = &objects->threads[thread_handle.slot];
    if (
        thread->owner.slot >= MICROS_PROCESS_CAPACITY
        || objects->processes[thread->owner.slot].slot_state
            != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || objects->processes[thread->owner.slot].generation
            != thread->owner.generation
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        !thread->sched_event_queued
        && state->event_count >= MICROS_PROCESS_CAPACITY
    ) {
        compact_stale_events(state, objects);
        if (state->event_count >= MICROS_PROCESS_CAPACITY) {
            /* Fail closed before setting RTS_NO_QUANTUM to prevent hanging */
            return MICROS_SYSCALL_ABI_STATE;
        }
    }
    owner = &objects->processes[thread->owner.slot];
    error = micros_thread_runtime_flags_set(
        objects,
        thread_handle,
        MICROS_THREAD_RTS_NO_QUANTUM
    );
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!thread->sched_event_queued) {
        struct micros_thread_handle siblings[MICROS_PROCESS_MAX_THREADS];
        size_t sib_count = 0U;
        uint16_t tail = (uint16_t)(
            (state->event_head + state->event_count) % MICROS_PROCESS_CAPACITY
        );
        struct micros_sched_quantum_event *ev = &state->events[tail];

        sched_clear_bytes(ev, sizeof(*ev));
        ev->version = MICROS_SCHED_CONTROL_VERSION;
        ev->size = MICROS_SCHED_QUANTUM_EVENT_SIZE;
        ev->endpoint = owner->primary_endpoint;
        ev->priority = thread->scheduler_priority;
        ev->quantum_ticks = thread->quantum_counter_ticks;
        ++state->event_count;
        if (micros_process_collect_live_threads(
                objects, thread->owner, siblings, MICROS_PROCESS_MAX_THREADS, &sib_count
            ) && sib_count > 0U) {
            for (size_t i = 0; i < sib_count; ++i) {
                objects->threads[siblings[i].slot].sched_event_queued = true;
            }
        } else {
            thread->sched_event_queued = true;
        }
    }
    *should_notify = true;
    return MICROS_SYSCALL_ABI_OK;
}

void micros_sched_control_on_timer_tick(
    struct micros_sched_control_state *state,
    bool *should_balance
)
{
    if (should_balance == NULL) {
        return;
    }
    *should_balance = false;
    if (state == NULL || !state->attached || state->balance_interval_ticks == 0) {
        return;
    }
    ++state->balance_tick_counter;
    if (state->balance_tick_counter >= state->balance_interval_ticks) {
        state->balance_tick_counter = 0;
        *should_balance = true;
    }
}

enum micros_syscall_abi_result micros_sched_control_peek_event(
    const struct micros_sched_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process,
    struct micros_sched_quantum_event *event_out
)
{
    if (state == NULL || objects == NULL || registry == NULL || event_out == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!caller_has_sched_authority(objects, registry, caller_process)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (!state->attached) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!process_handles_equal(caller_process, state->sched_process)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (state->event_count == 0) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    *event_out = state->events[state->event_head];
    event_out->remaining_events = (uint64_t)(state->event_count - 1);
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_sched_control_pop_event(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process
)
{
    struct micros_sched_quantum_event *head;
    struct micros_process_handle owner_handle;

    if (state == NULL || objects == NULL || registry == NULL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!caller_has_sched_authority(objects, registry, caller_process)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    if (!state->attached || state->event_count == 0) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!process_handles_equal(caller_process, state->sched_process)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    head = &state->events[state->event_head];
    if (
        micros_endpoint_unpack(head->endpoint, &owner_handle) == MICROS_ENDPOINT_OK
        && owner_handle.slot < MICROS_PROCESS_CAPACITY
    ) {
        const struct micros_process *proc = &objects->processes[owner_handle.slot];

        if (
            proc->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && proc->generation == owner_handle.generation
            && proc->live_thread_count > 0
        ) {
            struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
            size_t count = 0U;

            if (micros_process_collect_live_threads(
                    objects, owner_handle, threads, MICROS_PROCESS_MAX_THREADS, &count
                )) {
                for (size_t i = 0; i < count; ++i) {
                    objects->threads[threads[i].slot].sched_event_queued = false;
                }
            }
        }
    }
    sched_clear_bytes(head, sizeof(*head));
    state->event_head = (uint16_t)(
        (state->event_head + 1) % MICROS_PROCESS_CAPACITY
    );
    --state->event_count;
    return MICROS_SYSCALL_ABI_OK;
}

void micros_sched_control_cancel_thread_event(
    struct micros_sched_control_state *state,
    struct micros_kernel_objects *objects,
    micros_endpoint_t target_endpoint
)
{
    struct micros_process_handle owner_handle;

    if (
        state == NULL
        || objects == NULL
        || target_endpoint == MICROS_ENDPOINT_NONE
        || target_endpoint == MICROS_ENDPOINT_ANY
    ) {
        return;
    }
    if (state->attached && state->event_count != 0) {
        remove_queued_event_for_endpoint(state, target_endpoint);
    }
    if (
        micros_endpoint_unpack(target_endpoint, &owner_handle) == MICROS_ENDPOINT_OK
        && owner_handle.slot < MICROS_PROCESS_CAPACITY
    ) {
        const struct micros_process *proc = &objects->processes[owner_handle.slot];

        if (
            proc->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && proc->generation == owner_handle.generation
            && proc->live_thread_count > 0
        ) {
            struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
            size_t count = 0U;

            if (micros_process_collect_live_threads(
                    objects, owner_handle, threads, MICROS_PROCESS_MAX_THREADS, &count
                )) {
                for (size_t i = 0; i < count; ++i) {
                    objects->threads[threads[i].slot].sched_event_queued = false;
                }
            }
        }
    }
}

enum micros_syscall_abi_result micros_sched_control_authorize_load_query(
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    struct micros_process_handle caller_process
)
{
    if (objects == NULL || registry == NULL) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!caller_has_sched_authority(objects, registry, caller_process)) {
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    }
    return MICROS_SYSCALL_ABI_OK;
}
