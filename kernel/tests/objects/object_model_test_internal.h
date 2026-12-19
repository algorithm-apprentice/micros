#ifndef KERNEL_OBJECT_MODEL_TEST_INTERNAL_H
#define KERNEL_OBJECT_MODEL_TEST_INTERNAL_H

#include "micros/kernel_object_runtime.h"
#include "micros/scheduler_core.h"

struct kernel_object_model_test_work {
    struct kernel_objects *objects;
    struct hart *hart;
    struct hart_handle hart_handle;
    struct process_handle first_process;
    struct process_handle replacement_process;
    struct thread_handle thread;
    struct thread_handle unchanged_thread;
    struct thread_handle current;
    struct scheduler_return_plan plan;
    const struct process *resolved_process;
    enum kernel_object_error error;
};

bool kernel_object_model_test_create_process_and_thread(
    struct kernel_object_model_test_work *work
);

bool kernel_object_model_test_attach_and_select_thread(
    struct kernel_object_model_test_work *work,
    uintptr_t stack_bottom,
    uintptr_t stack_top,
    const struct micros_user_context *context
);

bool kernel_object_model_test_retire_thread_and_process(
    struct kernel_object_model_test_work *work
);

bool kernel_object_model_test_verify_process_reuse(
    struct kernel_object_model_test_work *work
);

#endif
