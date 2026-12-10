#ifndef MICROS_KERNEL_USER_EXECUTION_INTERNAL_H
#define MICROS_KERNEL_USER_EXECUTION_INTERNAL_H

#include "micros/user_execution.h"

enum micros_user_execution_error
micros_user_execution_map_object_error(
    enum micros_kernel_object_error error
);

enum micros_user_execution_error
micros_user_execution_resolve_thread_and_process(
    struct micros_thread_handle thread_handle,
    struct micros_kernel_objects **objects,
    const struct micros_thread **thread,
    const struct micros_process **process
);

enum micros_user_execution_error
micros_user_execution_prepare_post_handoff_context(
    struct micros_process_handle process,
    const struct micros_user_context *initial_context,
    const struct micros_vm_kernel_mapping_record *mapping,
    struct micros_user_context *prepared
);

enum micros_user_execution_error
micros_user_execution_prepare_post_handoff_fork_context(
    struct micros_process_handle process,
    const struct micros_user_context *parent_context,
    const struct micros_vm_kernel_mapping_record *mapping,
    struct micros_user_context *prepared
);

enum micros_user_execution_error
micros_user_execution_prepare_bootstrap_context(
    struct micros_process_handle process,
    const struct micros_user_context *initial_context,
    struct micros_user_context *prepared
);

enum micros_user_execution_error
micros_user_execution_validate_trap_capture(
    struct micros_hart *hart,
    const struct micros_trap_frame *frame,
    struct micros_kernel_objects **objects,
    struct micros_thread_handle *thread
);

bool micros_user_execution_prepare_thread_stack(
    struct micros_thread_handle thread,
    uintptr_t *stack_bottom_out,
    uintptr_t *stack_top_out
);

#endif
