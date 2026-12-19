#ifndef KERNEL_USER_EXECUTION_INTERNAL_H
#define KERNEL_USER_EXECUTION_INTERNAL_H

#include "micros/user_execution.h"

enum user_execution_error
user_execution_map_object_error(
    enum kernel_object_error error
);

enum user_execution_error
user_execution_resolve_thread_and_process(
    struct thread_handle thread_handle,
    struct kernel_objects **objects,
    const struct thread **thread,
    const struct process **process
);

enum user_execution_error
user_execution_prepare_post_handoff_context(
    struct process_handle process,
    const struct micros_user_context *initial_context,
    const struct vm_kernel_mapping_record *mapping,
    struct micros_user_context *prepared
);

enum user_execution_error
user_execution_prepare_post_handoff_fork_context(
    struct process_handle process,
    const struct micros_user_context *parent_context,
    const struct vm_kernel_mapping_record *mapping,
    struct micros_user_context *prepared
);

enum user_execution_error
user_execution_prepare_bootstrap_context(
    struct process_handle process,
    const struct micros_user_context *initial_context,
    struct micros_user_context *prepared
);

enum user_execution_error
user_execution_validate_trap_capture(
    struct hart *hart,
    const struct trap_frame *frame,
    struct kernel_objects **objects,
    struct thread_handle *thread
);

bool user_execution_prepare_thread_stack(
    struct thread_handle thread,
    uintptr_t *stack_bottom_out,
    uintptr_t *stack_top_out
);

#endif
