#ifndef KERNEL_OBJECT_PRIVATE_H
#define KERNEL_OBJECT_PRIVATE_H

#include "micros/kernel_objects.h"

#define KERNEL_OBJECTS_MAGIC UINT64_C(0x4d4943524f534f42)

bool kernel_object_process_handle_is_valid(struct process_handle handle);
bool kernel_object_thread_handle_is_valid(struct thread_handle handle);
bool kernel_object_hart_handle_is_valid(struct hart_handle handle);
bool kernel_object_thread_handles_equal(
    struct thread_handle left,
    struct thread_handle right
);
bool kernel_object_process_thread_index_is_valid(
    const struct kernel_objects *objects,
    const struct process *process,
    struct process_handle owner
);

bool kernel_object_thread_resources_are_clear(const struct thread *thread);
void kernel_object_clear_thread_scheduler_metadata(struct thread *thread);
void kernel_object_clear_thread_ipc_state(struct thread *thread);
void kernel_object_copy_user_context(
    struct micros_user_context *destination,
    const struct micros_user_context *source
);
void kernel_object_clear_user_context(struct micros_user_context *context);
bool kernel_object_user_context_is_zero(const struct micros_user_context *context);
bool kernel_object_trap_anchor_is_zero(const struct hart_trap_anchor *trap);
bool kernel_object_timer_state_is_initial(const struct hart_timer_state *timer);

enum kernel_object_error kernel_object_require_initialized(
    const struct kernel_objects *objects
);
enum kernel_object_error kernel_object_resolve_process_mutable(
    struct kernel_objects *objects,
    struct process_handle handle,
    struct process **process
);
enum kernel_object_error kernel_object_resolve_thread_mutable(
    struct kernel_objects *objects,
    struct thread_handle handle,
    struct thread **thread
);
enum kernel_object_error kernel_object_resolve_hart_mutable(
    struct kernel_objects *objects,
    struct hart_handle handle,
    struct hart **hart
);

bool kernel_object_stack_range_is_valid(
    uintptr_t bottom,
    uintptr_t top,
    uintptr_t minimum_size
);
bool kernel_object_ranges_overlap(
    uintptr_t first_bottom,
    uintptr_t first_top,
    uintptr_t second_bottom,
    uintptr_t second_top
);
bool kernel_object_trap_anchor_stacks_are_valid(
    const struct hart_trap_anchor *trap
);

#endif
