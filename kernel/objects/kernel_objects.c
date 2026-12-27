#include "micros/kernel_objects.h"
#include "micros/work_observation.h"

#include <stdint.h>

#include "kernel/objects/kernel_object_private.h"
#include "kernel/scheduler/scheduler_core_internal.h"

#ifndef MICROS_ENABLE_KERNEL_VALIDATORS
#define MICROS_ENABLE_KERNEL_VALIDATORS 1
#endif

_Static_assert(
    sizeof(struct user_context) % 8U == 0U
    && _Alignof(struct user_context) >= 8U,
    "user_context must be 8-byte aligned and word-sized"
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

bool kernel_object_process_handle_is_valid(struct process_handle handle)
{
    return (
        handle.slot < PROCESS_CAPACITY
        && handle.generation != 0U
        && handle.generation <= PROCESS_GENERATION_MAX
    );
}

bool kernel_object_thread_handle_is_valid(struct thread_handle handle)
{
    return handle.slot < THREAD_CAPACITY && handle.generation != 0U;
}

bool kernel_object_hart_handle_is_valid(struct hart_handle handle)
{
    return handle.slot < HART_CAPACITY && handle.generation != 0U;
}

bool kernel_object_thread_handles_equal(
    struct thread_handle left,
    struct thread_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool kernel_object_process_thread_index_is_valid(
    const struct kernel_objects *objects,
    const struct process *process,
    struct process_handle owner
)
{
    const struct thread *thread;

    if (
        objects->max_threads_per_process == 0U
        || objects->max_threads_per_process > THREAD_CAPACITY
        || objects->live_thread_count > THREAD_CAPACITY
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
        thread->slot_state == KERNEL_OBJECT_SLOT_LIVE
        && thread->generation == process->sole_thread.generation
        && thread->owner.slot == owner.slot
        && thread->owner.generation == owner.generation
    );
}

enum kernel_object_error kernel_object_require_initialized(
    const struct kernel_objects *objects
)
{
    if (objects == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (objects->initialization_magic != KERNEL_OBJECTS_MAGIC) {
        return KERNEL_OBJECT_ERROR_NOT_INITIALIZED;
    }
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error kernel_object_resolve_process_mutable(
    struct kernel_objects *objects,
    struct process_handle handle,
    struct process **process
)
{
    struct process *candidate;

    if (!kernel_object_process_handle_is_valid(handle)) {
        return KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->processes[handle.slot];
    if (
        candidate->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return KERNEL_OBJECT_ERROR_STALE;
    }
    *process = candidate;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error kernel_object_resolve_thread_mutable(
    struct kernel_objects *objects,
    struct thread_handle handle,
    struct thread **thread
)
{
    struct thread *candidate;

    if (!kernel_object_thread_handle_is_valid(handle)) {
        return KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->threads[handle.slot];
    if (
        candidate->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return KERNEL_OBJECT_ERROR_STALE;
    }
    *thread = candidate;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error kernel_object_resolve_hart_mutable(
    struct kernel_objects *objects,
    struct hart_handle handle,
    struct hart **hart
)
{
    struct hart *candidate;

    if (!kernel_object_hart_handle_is_valid(handle)) {
        return KERNEL_OBJECT_ERROR_STALE;
    }
    candidate = &objects->harts[handle.slot];
    if (
        candidate->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || candidate->generation != handle.generation
    ) {
        return KERNEL_OBJECT_ERROR_STALE;
    }
    *hart = candidate;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error process_next_generation(
    uint16_t slot,
    uint32_t current_generation,
    uint32_t *next_generation
)
{
    uint32_t candidate;
    uint32_t endpoint;

    if (
        next_generation == NULL
        || slot >= (UINT16_C(1) << PROCESS_SLOT_BITS)
        || current_generation > PROCESS_GENERATION_MAX
    ) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (current_generation == PROCESS_GENERATION_MAX) {
        return KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    }
    candidate = current_generation + 1U;
    endpoint = (candidate << PROCESS_SLOT_BITS) | slot;
    if (endpoint == PROCESS_ENDPOINT_NONE || endpoint == PROCESS_ENDPOINT_ANY) {
        return KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    }
    *next_generation = candidate;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error thread_next_generation(
    uint32_t current_generation,
    uint32_t *next_generation
)
{
    if (next_generation == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (current_generation == UINT32_MAX) {
        return KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED;
    }
    *next_generation = current_generation + 1U;
    return KERNEL_OBJECT_OK;
}

static bool thread_scheduler_metadata_is_zero(const struct thread *thread)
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

void kernel_object_clear_thread_scheduler_metadata(struct thread *thread)
{
    thread->runtime_flags = 0U;
    thread->scheduler_assigned = false;
    thread->scheduler_preemptible = false;
    thread->sched_managed = false;
    thread->sched_event_queued = false;
    thread->scheduler_priority = 0U;
    thread->scheduler_hart = (struct hart_handle){0U, 0U};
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
    thread->ready_next = (struct thread_handle){0U, 0U};
    thread->signal_frame_pending = false;
    thread->syscall_trace_flags = 0U;
    clear_bytes(&thread->signal_delivery, sizeof(thread->signal_delivery));
}

bool thread_ipc_state_is_clear(const struct thread *thread)
{
    if (thread == NULL) {
        return false;
    }
    return (
        thread->ipc_queue_kind == IPC_QUEUE_NONE
        && thread->ipc_next.slot == 0U
        && thread->ipc_next.generation == 0U
        && thread->ipc_send_destination == 0U
        && thread->ipc_receive_source == 0U
        && thread->ipc_receive_buffer == 0U
        && !thread->ipc_delivery_pending
        && thread->ipc_staged_result == IPC_OK
        && thread->ipc_reply_token == 0U
        && thread->ipc_reply_callee == 0U
        && thread->ipc_reply_phase == IPC_REPLY_PHASE_NONE
        && thread->ipc_call_type == 0U
        && thread->ipc_request_receiver.slot == 0U
        && thread->ipc_request_receiver.generation == 0U
        && bytes_are_zero(&thread->ipc_outbound_message, sizeof(thread->ipc_outbound_message))
        && bytes_are_zero(&thread->ipc_inbound_message, sizeof(thread->ipc_inbound_message))
    );
}

bool kernel_object_thread_resources_are_clear(const struct thread *thread)
{
    return (
        thread != NULL
        && thread->owner.generation == 0U
        && !thread->context_attached
        && thread->kernel_stack_bottom == 0U
        && thread->kernel_stack_top == 0U
        && kernel_object_user_context_is_zero(&thread->user_context)
        && thread_scheduler_metadata_is_zero(thread)
        && thread_ipc_state_is_clear(thread)
        && !thread->signal_frame_pending
        && thread->syscall_trace_flags == 0U
        && bytes_are_zero(&thread->signal_delivery, sizeof(thread->signal_delivery))
    );
}

void kernel_object_clear_thread_ipc_state(struct thread *thread)
{
    thread->ipc_queue_kind = IPC_QUEUE_NONE;
    thread->ipc_next = (struct thread_handle){0U, 0U};
    clear_bytes(&thread->ipc_outbound_message, sizeof(thread->ipc_outbound_message));
    thread->ipc_send_destination = 0U;
    thread->ipc_receive_source = 0U;
    thread->ipc_receive_buffer = 0U;
    thread->ipc_delivery_pending = false;
    clear_bytes(&thread->ipc_inbound_message, sizeof(thread->ipc_inbound_message));
    thread->ipc_staged_result = IPC_OK;
    thread->ipc_reply_token = 0U;
    thread->ipc_reply_callee = 0U;
    thread->ipc_reply_phase = IPC_REPLY_PHASE_NONE;
    thread->ipc_call_type = 0U;
    thread->ipc_request_receiver = (struct thread_handle){0U, 0U};
}

void kernel_object_copy_user_context(
    struct user_context *destination,
    const struct user_context *source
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

void kernel_object_clear_user_context(struct user_context *context)
{
    clear_bytes(context, sizeof(*context));
}

bool kernel_object_user_context_is_zero(const struct user_context *context)
{
    return bytes_are_zero(context, sizeof(*context));
}

bool kernel_object_trap_anchor_is_zero(const struct hart_trap_anchor *trap)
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

bool kernel_object_timer_state_is_initial(const struct hart_timer_state *timer)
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
        && (bottom % TRAP_STACK_ALIGNMENT) == 0U
        && (top % TRAP_STACK_ALIGNMENT) == 0U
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

bool kernel_object_trap_anchor_stacks_are_valid(const struct hart_trap_anchor *trap)
{
    return (
        kernel_object_stack_range_is_valid(
            trap->primary_stack_bottom, trap->primary_stack_top,
            PRIMARY_TRAP_STACK_MIN_SIZE
        )
        && kernel_object_stack_range_is_valid(
            trap->emergency_stack_bottom, trap->emergency_stack_top,
            EMERGENCY_TRAP_STACK_MIN_SIZE
        )
        && !kernel_object_ranges_overlap(
            trap->primary_stack_bottom, trap->primary_stack_top,
            trap->emergency_stack_bottom, trap->emergency_stack_top
        )
    );
}

enum kernel_object_error kernel_objects_initialize(
    struct kernel_objects *objects,
    size_t max_threads_per_process,
    size_t max_harts
)
{
    if (objects == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (
        max_threads_per_process == 0U
        || max_threads_per_process > THREAD_CAPACITY
        || max_harts == 0U
        || max_harts > HART_CAPACITY
    ) {
        return KERNEL_OBJECT_ERROR_POLICY;
    }
    if (objects->initialization_magic == KERNEL_OBJECTS_MAGIC) {
        return KERNEL_OBJECT_ERROR_ALREADY_INITIALIZED;
    }
    if (!bytes_are_zero(objects, sizeof(*objects))) {
        return KERNEL_OBJECT_ERROR_STORAGE;
    }
    objects->initialization_magic = KERNEL_OBJECTS_MAGIC;
    objects->max_threads_per_process = max_threads_per_process;
    objects->max_harts = max_harts;
    for (size_t i = 0U; i < PROCESS_CAPACITY; ++i) {
        objects->processes[i].primary_endpoint = PROCESS_ENDPOINT_NONE;
    }
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error kernel_objects_validate(
    const struct kernel_objects *objects
)
{
#if !MICROS_ENABLE_KERNEL_VALIDATORS
    if (objects == NULL) {
        return KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    return objects->initialization_magic == KERNEL_OBJECTS_MAGIC
        ? KERNEL_OBJECT_OK : KERNEL_OBJECT_ERROR_NOT_INITIALIZED;
#else
#if defined(MICROS_BUILD_IPC_SYSCALL_TEST) || defined(MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS)
    TEST_WORK_HIT("ipc01-target-objects", WORK_OWNER_KERNEL_OBJECTS,
                         WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    return scheduler_core_validate(objects);
#endif
}
