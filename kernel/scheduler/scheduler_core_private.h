#ifndef KERNEL_SCHEDULER_CORE_PRIVATE_H
#define KERNEL_SCHEDULER_CORE_PRIVATE_H

#include "micros/scheduler_core.h"
#include "kernel/scheduler/scheduler_core_internal.h"

void scheduler_core_clear_bytes(void *storage, size_t size);

void scheduler_core_copy_bytes(
    void *destination,
    const void *source,
    size_t size
);

bool scheduler_core_thread_handles_equal(
    struct thread_handle left,
    struct thread_handle right
);

bool scheduler_core_hart_handles_equal(
    struct hart_handle left,
    struct hart_handle right
);

bool scheduler_core_thread_handle_is_null(
    struct thread_handle handle
);

bool scheduler_core_hart_handle_is_null(struct hart_handle handle);

struct thread_handle scheduler_core_null_thread_handle(void);

enum kernel_object_error scheduler_core_resolve_thread_mutable(
    struct kernel_objects *objects,
    struct thread_handle handle,
    struct thread **thread
);

enum kernel_object_error scheduler_core_resolve_hart_mutable(
    struct kernel_objects *objects,
    struct hart_handle handle,
    struct hart **hart
);

bool scheduler_core_hart_has_assigned_thread(
    const struct kernel_objects *objects,
    struct hart_handle hart_handle
);

bool scheduler_core_add_overflows(uint64_t left, uint64_t right);

void scheduler_core_bitmap_clear(uint64_t *bitmap);

void scheduler_core_bitmap_set(uint64_t *bitmap, size_t slot);

bool scheduler_core_bitmap_test(const uint64_t *bitmap, size_t slot);

enum kernel_object_error scheduler_core_queue_dequeue(
    struct kernel_objects *objects,
    struct hart *hart,
    struct thread_handle thread_handle
);

enum kernel_object_error scheduler_core_queue_pick(
    const struct kernel_objects *objects,
    const struct hart *hart,
    struct thread_handle *result
);

enum kernel_object_error scheduler_core_preflight_tail_enqueue(
    const struct kernel_objects *objects,
    const struct hart *hart,
    struct thread_handle thread_handle,
    uint8_t priority
);

void scheduler_core_queue_enqueue_tail_prevalidated(
    struct kernel_objects *objects,
    struct hart *hart,
    struct thread_handle thread_handle
);

void scheduler_core_queue_enqueue_head_prevalidated(
    struct kernel_objects *objects,
    struct hart *hart,
    struct thread_handle thread_handle
);

#endif
