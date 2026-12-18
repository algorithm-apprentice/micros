#include "kernel/scheduler/scheduler_core_private.h"
#include "kernel/objects/kernel_object_private.h"

void scheduler_core_clear_bytes(void *storage, size_t size)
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

void scheduler_core_copy_bytes(
    void *destination,
    const void *source,
    size_t size
)
{
    unsigned char *dst = destination;
    const unsigned char *src = source;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if (((uintptr_t)dst & 7U) == 0U && ((uintptr_t)src & 7U) == 0U) {
        while (size - i >= 8U) {
            __builtin_memcpy_inline(
                (uint64_t *)__builtin_assume_aligned(dst + i, 8U),
                (const uint64_t *)__builtin_assume_aligned(src + i, 8U),
                8U
            );
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        *(volatile unsigned char *)(dst + i) = *(const volatile unsigned char *)(src + i);
    }
}

bool scheduler_core_thread_handles_equal(
    struct micros_thread_handle left,
    struct micros_thread_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool scheduler_core_hart_handles_equal(
    struct micros_hart_handle left,
    struct micros_hart_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

bool scheduler_core_thread_handle_is_null(
    struct micros_thread_handle handle
)
{
    return handle.generation == 0U;
}

bool scheduler_core_hart_handle_is_null(struct micros_hart_handle handle)
{
    return handle.generation == 0U;
}

struct micros_thread_handle scheduler_core_null_thread_handle(void)
{
    struct micros_thread_handle handle = {0U, 0U};

    return handle;
}

enum micros_kernel_object_error scheduler_core_resolve_thread_mutable(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    struct micros_thread **thread
)
{
    const struct micros_thread *resolved;
    enum micros_kernel_object_error error;

    if (objects == NULL || thread == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = micros_thread_resolve(objects, handle, &resolved);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    *thread = &objects->threads[handle.slot];
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error scheduler_core_resolve_hart_mutable(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle handle,
    struct micros_hart **hart
)
{
    const struct micros_hart *resolved;
    enum micros_kernel_object_error error;

    if (objects == NULL || hart == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = micros_hart_resolve(objects, handle, &resolved);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    *hart = &objects->harts[handle.slot];
    return MICROS_KERNEL_OBJECT_OK;
}

bool scheduler_core_thread_is_current(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread
)
{
    const struct micros_thread *selected;
    const struct micros_hart *hart;

    return (
        micros_thread_resolve(objects, thread, &selected) == MICROS_KERNEL_OBJECT_OK
        && selected->scheduler_assigned
        && micros_hart_resolve(objects, selected->scheduler_hart, &hart) == MICROS_KERNEL_OBJECT_OK
        && scheduler_core_thread_handles_equal(hart->current_thread, thread)
    );
}

bool scheduler_core_hart_has_assigned_thread(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle hart_handle
)
{
    for (size_t index = 0U; index < MICROS_THREAD_CAPACITY; ++index) {
        const struct micros_thread *thread = &objects->threads[index];

        if (
            thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && thread->scheduler_assigned
            && scheduler_core_hart_handles_equal(thread->scheduler_hart, hart_handle)
        ) {
            return true;
        }
    }
    return false;
}

bool scheduler_core_add_overflows(uint64_t left, uint64_t right)
{
    return UINT64_MAX - left < right;
}

void scheduler_core_bitmap_clear(uint64_t *bitmap)
{
    for (size_t index = 0U; index < (MICROS_THREAD_CAPACITY + 63U) / 64U; ++index) {
        bitmap[index] = 0U;
    }
}

void scheduler_core_bitmap_set(uint64_t *bitmap, size_t slot)
{
    bitmap[slot / 64U] |= UINT64_C(1) << (slot % 64U);
}

bool scheduler_core_bitmap_test(const uint64_t *bitmap, size_t slot)
{
    return (bitmap[slot / 64U] & (UINT64_C(1) << (slot % 64U))) != 0U;
}

/* ---- Cross-subsystem O(1) resolution shims ---- */

enum micros_kernel_object_error scheduler_core_preflight_registry(
    const struct micros_kernel_objects *objects
)
{
    return kernel_object_require_initialized(objects);
}

enum micros_kernel_object_error scheduler_core_preflight_thread(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    const struct micros_thread **result
)
{
    const struct micros_thread *thread;
    const struct micros_process *process;
    enum micros_kernel_object_error error;

    if (result == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = micros_thread_resolve(objects, handle, &thread);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    if (
        micros_process_resolve(objects, thread->owner, &process) != MICROS_KERNEL_OBJECT_OK
        || (thread->context_attached
            && !kernel_object_stack_range_is_valid(
                thread->kernel_stack_bottom,
                thread->kernel_stack_top,
                MICROS_THREAD_KERNEL_STACK_SIZE
            ))
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    *result = thread;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error scheduler_core_preflight_hart(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle handle,
    const struct micros_hart **result
)
{
    const struct micros_hart *hart;
    enum micros_kernel_object_error error;

    if (result == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    error = kernel_object_require_initialized(objects);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    error = micros_hart_resolve(objects, handle, &hart);
    if (error != MICROS_KERNEL_OBJECT_OK) {
        return error;
    }
    *result = hart;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error scheduler_core_preflight_queue_endpoints(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *hart,
    uint8_t priority
)
{
    (void)objects;
    if (hart == NULL || priority >= MICROS_SCHEDULER_PRIORITY_COUNT) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (
        scheduler_core_thread_handle_is_null(hart->ready_head[priority])
        != scheduler_core_thread_handle_is_null(hart->ready_tail[priority])
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    return MICROS_KERNEL_OBJECT_OK;
}

/* ---- Per-hart priority ready-queue operations ---- */

static void queue_enqueue_tail_raw(
    struct micros_kernel_objects *objects,
    struct micros_hart *hart,
    struct micros_thread_handle thread_handle
)
{
    struct micros_thread *thread = &objects->threads[thread_handle.slot];
    uint8_t priority = thread->scheduler_priority;

    thread->ready_linked = true;
    thread->ready_next = scheduler_core_null_thread_handle();
    ++hart->ready_count;
    if (scheduler_core_thread_handle_is_null(hart->ready_head[priority])) {
        hart->ready_head[priority] = thread_handle;
        hart->ready_tail[priority] = thread_handle;
        return;
    }
    objects->threads[hart->ready_tail[priority].slot].ready_next = thread_handle;
    hart->ready_tail[priority] = thread_handle;
}

enum micros_kernel_object_error scheduler_core_queue_dequeue(
    struct micros_kernel_objects *objects,
    struct micros_hart *hart,
    struct micros_thread_handle thread_handle
)
{
    struct micros_thread *thread;
    struct micros_thread_handle cursor;
    struct micros_thread_handle previous = scheduler_core_null_thread_handle();
    uint8_t priority;
    size_t steps = 0U;

    if (objects == NULL || hart == NULL || thread_handle.slot >= MICROS_THREAD_CAPACITY) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    thread = &objects->threads[thread_handle.slot];
    priority = thread->scheduler_priority;
    if (priority >= MICROS_SCHEDULER_PRIORITY_COUNT || !thread->ready_linked) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    cursor = hart->ready_head[priority];
    while (!scheduler_core_thread_handle_is_null(cursor)) {
        if (++steps > MICROS_THREAD_CAPACITY || cursor.slot >= MICROS_THREAD_CAPACITY) {
            return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
        }
        if (scheduler_core_thread_handles_equal(cursor, thread_handle)) {
            if (scheduler_core_thread_handle_is_null(previous)) {
                hart->ready_head[priority] = thread->ready_next;
            } else {
                objects->threads[previous.slot].ready_next = thread->ready_next;
            }
            if (scheduler_core_thread_handles_equal(hart->ready_tail[priority], thread_handle)) {
                hart->ready_tail[priority] = previous;
            }
            if (scheduler_core_thread_handle_is_null(hart->ready_head[priority])) {
                hart->ready_tail[priority] = scheduler_core_null_thread_handle();
            }
            thread->ready_linked = false;
            thread->ready_next = scheduler_core_null_thread_handle();
            if (hart->ready_count > 0U) {
                --hart->ready_count;
            }
            return MICROS_KERNEL_OBJECT_OK;
        }
        previous = cursor;
        cursor = objects->threads[cursor.slot].ready_next;
    }
    return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
}

enum micros_kernel_object_error scheduler_core_queue_pick(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *hart,
    struct micros_thread_handle *result
)
{
    (void)objects;
    for (size_t priority = 0U; priority < MICROS_SCHEDULER_PRIORITY_COUNT; ++priority) {
        if (!scheduler_core_thread_handle_is_null(hart->ready_head[priority])) {
            *result = hart->ready_head[priority];
            return MICROS_KERNEL_OBJECT_OK;
        }
    }
    return MICROS_KERNEL_OBJECT_ERROR_EMPTY;
}

static bool other_hart_is_in_kernel(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *target_hart
)
{
    for (size_t i = 0U; i < MICROS_HART_CAPACITY; ++i) {
        const struct micros_hart *other = &objects->harts[i];

        if (
            other != target_hart
            && other->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && __atomic_load_n(&other->accounting_owner, __ATOMIC_ACQUIRE)
                == MICROS_SCHEDULER_ACCOUNTING_KERNEL
        ) {
            return true;
        }
    }
    return false;
}

enum micros_kernel_object_error scheduler_core_preflight_tail_enqueue(
    const struct micros_kernel_objects *objects,
    const struct micros_hart *hart,
    struct micros_thread_handle thread_handle,
    uint8_t priority
)
{
    if (priority >= MICROS_SCHEDULER_PRIORITY_COUNT) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (!scheduler_core_thread_handle_is_null(hart->current_thread)) {
        const struct micros_thread *current = &objects->threads[hart->current_thread.slot];

        if (
            !scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)
            && current->scheduler_assigned
            && current->runtime_flags == 0U
            && current->scheduler_preemptible
            && current->scheduler_priority > priority
            && hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_THREAD
            && !other_hart_is_in_kernel(objects, hart)
        ) {
            return MICROS_KERNEL_OBJECT_ERROR_STATE;
        }
    }
    return MICROS_KERNEL_OBJECT_OK;
}

void scheduler_core_queue_enqueue_tail_prevalidated(
    struct micros_kernel_objects *objects,
    struct micros_hart *hart,
    struct micros_thread_handle thread_handle
)
{
    struct micros_thread *thread = &objects->threads[thread_handle.slot];

    queue_enqueue_tail_raw(objects, hart, thread_handle);
    if (!scheduler_core_thread_handle_is_null(hart->current_thread)) {
        struct micros_thread *current = &objects->threads[hart->current_thread.slot];

        if (
            !scheduler_core_thread_handles_equal(hart->current_thread, thread_handle)
            && current->scheduler_assigned
            && current->runtime_flags == 0U
            && current->scheduler_preemptible
            && current->scheduler_priority > thread->scheduler_priority
        ) {
            if (hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_THREAD) {
                hart->reschedule_pending = true;
            } else {
                uint8_t priority = current->scheduler_priority;

                hart->ready_head[priority] = current->ready_next;
                if (scheduler_core_thread_handles_equal(
                        hart->ready_tail[priority], hart->current_thread
                    )) {
                    hart->ready_tail[priority] = scheduler_core_null_thread_handle();
                }
                current->ready_linked = false;
                current->ready_next = scheduler_core_null_thread_handle();
                if (hart->ready_count > 0U) {
                    --hart->ready_count;
                }
                current->runtime_flags |= MICROS_THREAD_RTS_PREEMPTED;
            }
        }
    }
}

void scheduler_core_queue_enqueue_head_prevalidated(
    struct micros_kernel_objects *objects,
    struct micros_hart *hart,
    struct micros_thread_handle thread_handle
)
{
    struct micros_thread *thread = &objects->threads[thread_handle.slot];
    uint8_t priority = thread->scheduler_priority;
    struct micros_thread_handle old_head = hart->ready_head[priority];

    thread->ready_linked = true;
    thread->ready_next = old_head;
    ++hart->ready_count;
    hart->ready_head[priority] = thread_handle;
    if (scheduler_core_thread_handle_is_null(hart->ready_tail[priority])) {
        hart->ready_tail[priority] = thread_handle;
    }
}
