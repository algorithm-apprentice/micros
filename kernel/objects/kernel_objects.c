#include "micros/kernel_objects.h"
#include "micros/work_observation.h"

#include <stdint.h>

#include "kernel/objects/kernel_object_private.h"
#include "kernel/scheduler/scheduler_core_internal.h"

_Static_assert(
    sizeof(struct micros_user_context) % 8U == 0U
    && _Alignof(struct micros_user_context) >= 8U,
    "micros_user_context must be 8-byte aligned and word-sized"
);

static bool bytes_are_zero(const void *storage, size_t size)
{
    const unsigned char *bytes = storage;

    for (size_t i = 0U; i < size; ++i) {
        if (bytes[i] != 0U) {
            return false;
        }
    }
    return true;
}

static void clear_bytes(void *storage, size_t size)
{
    unsigned char *bytes = storage;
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
        *(volatile unsigned char *)(bytes + i) = 0U;
    }
}

bool kernel_object_process_handle_is_valid(struct micros_process_handle handle)
{
    return (
        handle.slot < MICROS_PROCESS_CAPACITY
        && handle.generation != 0U
        && handle.generation <= MICROS_PROCESS_GENERATION_MAX
    );
}

bool kernel_object_thread_handle_is_valid(struct micros_thread_handle handle)
{
    return handle.slot < MICROS_THREAD_CAPACITY && handle.generation != 0U;
}

bool kernel_object_hart_handle_is_valid(struct micros_hart_handle handle)
{
    return handle.slot < MICROS_HART_CAPACITY && handle.generation != 0U;
}

bool kernel_object_thread_handles_equal(
    struct micros_thread_handle left,
    struct micros_thread_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool kernel_object_process_thread_index_is_valid(
    const struct micros_kernel_objects *objects,
    const struct micros_process *process,
    struct micros_process_handle owner
)
{
    const struct micros_thread *thread;

    if (
        objects->max_threads_per_process == 0U
        || objects->max_threads_per_process > MICROS_THREAD_CAPACITY
        || objects->live_thread_count > MICROS_THREAD_CAPACITY
        || process->live_thread_count > objects->max_threads_per_process
        || process->live_thread_count > objects->live_thread_count
    ) {
        return false;
    }
    if (process->live_thread_count != 1U) {
        return process->sole_thread.slot == 0U && process->sole_thread.generation == 0U;
    }
    if (!kernel_object_thread_handle_is_valid(process->sole_thread)) {
        return false;
    }
    thread = &objects->threads[process->sole_thread.slot];
    return (
        thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && thread->generation == process->sole_thread.generation
        && thread->owner.slot == owner.slot
        && thread->owner.generation == owner.generation
    );
}

enum micros_kernel_object_error kernel_object_require_initialized(
    const struct micros_kernel_objects *objects
)
{
    if (objects == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (objects->initialization_magic != MICROS_KERNEL_OBJECTS_MAGIC) {
        return MICROS_KERNEL_OBJECT_ERROR_NOT_INITIALIZED;
    }
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error kernel_object_resolve_process_mutable(
    struct micros_kernel_objects *objects,
    struct micros_process_handle handle,
    struct micros_process **process
)
{
    struct micros_process *candidate;

    if (!kernel_object_process_handle_is_valid(handle)) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->processes[handle.slot];
    if (
        candidate->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    *process = candidate;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error kernel_object_resolve_thread_mutable(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    struct micros_thread **thread
)
{
    struct micros_thread *candidate;

    if (!kernel_object_thread_handle_is_valid(handle)) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->threads[handle.slot];
    if (
        candidate->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    *thread = candidate;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error kernel_object_resolve_hart_mutable(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle handle,
    struct micros_hart **hart
)
{
    struct micros_hart *candidate;

    if (!kernel_object_hart_handle_is_valid(handle)) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->harts[handle.slot];
    if (
        candidate->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    *hart = candidate;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_process_next_generation(
    uint16_t slot,
    uint32_t current_generation,
    uint32_t *next_generation
)
{
    uint32_t candidate;
    uint32_t endpoint;

    if (
        next_generation == NULL
        || slot >= (UINT16_C(1) << MICROS_PROCESS_SLOT_BITS)
        || current_generation > MICROS_PROCESS_GENERATION_MAX
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (current_generation == MICROS_PROCESS_GENERATION_MAX) {
        return MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    }
    candidate = current_generation + 1U;
    endpoint = (candidate << MICROS_PROCESS_SLOT_BITS) | slot;
    if (endpoint == MICROS_PROCESS_ENDPOINT_NONE || endpoint == MICROS_PROCESS_ENDPOINT_ANY) {
        return MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    }
    *next_generation = candidate;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_thread_next_generation(
    uint32_t current_generation,
    uint32_t *next_generation
)
{
    if (next_generation == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (current_generation == UINT32_MAX) {
        return MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    }
    *next_generation = current_generation + 1U;
    return MICROS_KERNEL_OBJECT_OK;
}

static bool thread_scheduler_metadata_is_zero(const struct micros_thread *thread)
{
    return (
        thread->runtime_flags == 0U
        && !thread->scheduler_assigned
        && !thread->scheduler_preemptible
        && !thread->sched_managed
        && !thread->sched_event_queued
        && thread->scheduler_priority == 0U
        && thread->scheduler_hart.generation == 0U
        && thread->cpu_affinity_mask == 0U
        && thread->quantum_counter_ticks == 0U
        && thread->remaining_counter_ticks == 0U
        && thread->cpu_counter_ticks == 0U
        && thread->sys_counter_ticks == 0U
        && thread->page_faults == 0U
        && thread->voluntary_switches == 0U
        && thread->involuntary_switches == 0U
        && thread->maxrss_kib == 0U
        && !thread->ready_linked
        && thread->ready_next.generation == 0U
    );
}

void kernel_object_clear_thread_scheduler_metadata(struct micros_thread *thread)
{
    thread->runtime_flags = 0U;
    thread->scheduler_assigned = false;
    thread->scheduler_preemptible = false;
    thread->sched_managed = false;
    thread->sched_event_queued = false;
    thread->scheduler_priority = 0U;
    thread->scheduler_hart = (struct micros_hart_handle){0U, 0U};
    thread->cpu_affinity_mask = 0U;
    thread->quantum_counter_ticks = 0U;
    thread->remaining_counter_ticks = 0U;
    thread->cpu_counter_ticks = 0U;
    thread->sys_counter_ticks = 0U;
    thread->page_faults = 0U;
    thread->voluntary_switches = 0U;
    thread->involuntary_switches = 0U;
    thread->maxrss_kib = 0U;
    thread->ready_linked = false;
    thread->ready_next = (struct micros_thread_handle){0U, 0U};
    thread->signal_frame_pending = false;
    thread->syscall_trace_flags = 0U;
    clear_bytes(&thread->signal_delivery, sizeof(thread->signal_delivery));
}

bool micros_thread_ipc_state_is_clear(const struct micros_thread *thread)
{
    if (thread == NULL) {
        return false;
    }
    return (
        thread->ipc_queue_kind == MICROS_IPC_QUEUE_NONE
        && thread->ipc_next.slot == 0U
        && thread->ipc_next.generation == 0U
        && thread->ipc_send_destination == 0U
        && thread->ipc_receive_source == 0U
        && thread->ipc_receive_buffer == 0U
        && !thread->ipc_delivery_pending
        && thread->ipc_staged_result == MICROS_IPC_OK
        && thread->ipc_reply_token == 0U
        && thread->ipc_reply_callee == 0U
        && thread->ipc_reply_phase == MICROS_IPC_REPLY_PHASE_NONE
        && thread->ipc_call_type == 0U
        && thread->ipc_request_receiver.slot == 0U
        && thread->ipc_request_receiver.generation == 0U
        && bytes_are_zero(&thread->ipc_outbound_message, sizeof(thread->ipc_outbound_message))
        && bytes_are_zero(&thread->ipc_inbound_message, sizeof(thread->ipc_inbound_message))
    );
}

bool kernel_object_thread_resources_are_clear(const struct micros_thread *thread)
{
    return (
        thread != NULL
        && thread->owner.generation == 0U
        && !thread->context_attached
        && thread->kernel_stack_bottom == 0U
        && thread->kernel_stack_top == 0U
        && kernel_object_user_context_is_zero(&thread->user_context)
        && thread_scheduler_metadata_is_zero(thread)
        && micros_thread_ipc_state_is_clear(thread)
        && !thread->signal_frame_pending
        && thread->syscall_trace_flags == 0U
        && bytes_are_zero(&thread->signal_delivery, sizeof(thread->signal_delivery))
    );
}

void kernel_object_clear_thread_ipc_state(struct micros_thread *thread)
{
    thread->ipc_queue_kind = MICROS_IPC_QUEUE_NONE;
    thread->ipc_next = (struct micros_thread_handle){0U, 0U};
    clear_bytes(&thread->ipc_outbound_message, sizeof(thread->ipc_outbound_message));
    thread->ipc_send_destination = 0U;
    thread->ipc_receive_source = 0U;
    thread->ipc_receive_buffer = 0U;
    thread->ipc_delivery_pending = false;
    clear_bytes(&thread->ipc_inbound_message, sizeof(thread->ipc_inbound_message));
    thread->ipc_staged_result = MICROS_IPC_OK;
    thread->ipc_reply_token = 0U;
    thread->ipc_reply_callee = 0U;
    thread->ipc_reply_phase = MICROS_IPC_REPLY_PHASE_NONE;
    thread->ipc_call_type = 0U;
    thread->ipc_request_receiver = (struct micros_thread_handle){0U, 0U};
}

void kernel_object_copy_user_context(
    struct micros_user_context *destination,
    const struct micros_user_context *source
)
{
    unsigned char *dst = (unsigned char *)destination;
    const unsigned char *src = (const unsigned char *)source;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    for (size_t i = 0U; i < sizeof(*destination); i += 8U) {
        __builtin_memcpy_inline(
            (uint64_t *)__builtin_assume_aligned(dst + i, 8U),
            (const uint64_t *)__builtin_assume_aligned(src + i, 8U),
            8U
        );
    }
#else
    for (size_t i = 0U; i < sizeof(*destination); ++i) {
        *(volatile unsigned char *)(dst + i) = *(const volatile unsigned char *)(src + i);
    }
#endif
}

void kernel_object_clear_user_context(struct micros_user_context *context)
{
    clear_bytes(context, sizeof(*context));
}

bool kernel_object_user_context_is_zero(const struct micros_user_context *context)
{
    return bytes_are_zero(context, sizeof(*context));
}

bool kernel_object_trap_anchor_is_zero(const struct micros_hart_trap_anchor *trap)
{
    return (
        trap->primary_stack_top == 0U
        && trap->primary_stack_bottom == 0U
        && trap->emergency_stack_top == 0U
        && trap->emergency_stack_bottom == 0U
        && trap->entry_t0 == 0U
        && trap->entry_t1 == 0U
        && trap->entry_t2 == 0U
    );
}

bool kernel_object_timer_state_is_initial(const struct micros_hart_timer_state *timer)
{
    return (
        !timer->initialized
        && !timer->active
        && timer->interval == 0U
        && timer->deadline == 0U
        && timer->ticks == 0U
        && timer->test_stop_after == 0U
    );
}

bool kernel_object_stack_range_is_valid(
    uintptr_t bottom,
    uintptr_t top,
    uintptr_t minimum_size
)
{
    return (
        bottom != 0U
        && top > bottom
        && (bottom % MICROS_TRAP_STACK_ALIGNMENT) == 0U
        && (top % MICROS_TRAP_STACK_ALIGNMENT) == 0U
        && (top - bottom) >= minimum_size
    );
}

bool kernel_object_ranges_overlap(
    uintptr_t first_bottom,
    uintptr_t first_top,
    uintptr_t second_bottom,
    uintptr_t second_top
)
{
    return first_bottom < second_top && second_bottom < first_top;
}

bool kernel_object_trap_anchor_stacks_are_valid(const struct micros_hart_trap_anchor *trap)
{
    return (
        kernel_object_stack_range_is_valid(
            trap->primary_stack_bottom, trap->primary_stack_top,
            MICROS_PRIMARY_TRAP_STACK_MIN_SIZE
        )
        && kernel_object_stack_range_is_valid(
            trap->emergency_stack_bottom, trap->emergency_stack_top,
            MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE
        )
        && !kernel_object_ranges_overlap(
            trap->primary_stack_bottom, trap->primary_stack_top,
            trap->emergency_stack_bottom, trap->emergency_stack_top
        )
    );
}

enum micros_kernel_object_error micros_kernel_objects_initialize(
    struct micros_kernel_objects *objects,
    size_t max_threads_per_process,
    size_t max_harts
)
{
    if (objects == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (
        max_threads_per_process == 0U
        || max_threads_per_process > MICROS_THREAD_CAPACITY
        || max_harts == 0U
        || max_harts > MICROS_HART_CAPACITY
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_POLICY;
    }
    if (objects->initialization_magic == MICROS_KERNEL_OBJECTS_MAGIC) {
        return MICROS_KERNEL_OBJECT_ERROR_ALREADY_INITIALIZED;
    }
    if (!bytes_are_zero(objects, sizeof(*objects))) {
        return MICROS_KERNEL_OBJECT_ERROR_STORAGE;
    }
    objects->initialization_magic = MICROS_KERNEL_OBJECTS_MAGIC;
    objects->max_threads_per_process = max_threads_per_process;
    objects->max_harts = max_harts;
    for (size_t i = 0U; i < MICROS_PROCESS_CAPACITY; ++i) {
        objects->processes[i].primary_endpoint = MICROS_PROCESS_ENDPOINT_NONE;
    }
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_kernel_objects_validate(
    const struct micros_kernel_objects *objects
)
{
#if defined(MICROS_BUILD_IPC_SYSCALL_TEST) || defined(MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS)
    MICROS_TEST_WORK_HIT("ipc01-target-objects", MICROS_WORK_OWNER_KERNEL_OBJECTS,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    return micros_scheduler_core_validate(objects);
}
