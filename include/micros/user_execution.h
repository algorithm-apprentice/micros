#ifndef USER_EXECUTION_H
#define USER_EXECUTION_H

#include <stdbool.h>

#include "micros/kernel_objects.h"
#include "micros/user_context.h"

struct hart;
struct trap_frame;
struct vm_kernel_mapping_record;

enum user_execution_error {
    USER_EXECUTION_OK = 0,
    USER_EXECUTION_ERROR_ARGUMENT,
    USER_EXECUTION_ERROR_NOT_INITIALIZED,
    USER_EXECUTION_ERROR_PHASE,
    USER_EXECUTION_ERROR_STALE,
    USER_EXECUTION_ERROR_STATE,
    USER_EXECUTION_ERROR_CONTEXT,
    USER_EXECUTION_ERROR_STACK,
    USER_EXECUTION_ERROR_MAPPING,
    USER_EXECUTION_ERROR_BUSY,
    USER_EXECUTION_ERROR_INVARIANT,
    USER_EXECUTION_ERROR_SATP,
};

struct user_execution_binding {
    struct thread_handle thread;
    struct hart_handle hart;
    uintptr_t kernel_stack_bottom;
    uintptr_t kernel_stack_top;
    struct micros_user_context context;
};

enum user_execution_error user_execution_prepare(
    struct thread_handle thread,
    const struct micros_user_context *initial_context
);

enum user_execution_error
user_execution_preflight_post_handoff(
    struct process_handle process,
    struct thread_handle thread,
    const struct micros_user_context *initial_context,
    const struct vm_kernel_mapping_record *mapping,
    struct user_execution_binding *binding
);

enum user_execution_error
user_execution_preflight_post_handoff_fork(
    struct process_handle process,
    struct thread_handle thread,
    const struct micros_user_context *parent_context,
    const struct vm_kernel_mapping_record *mapping,
    struct user_execution_binding *binding
);

void user_execution_commit_post_handoff_prevalidated(
    const struct user_execution_binding *binding
);

enum user_execution_error user_execution_inspect(
    struct thread_handle thread,
    struct micros_user_context *context
);

enum user_execution_error user_execution_detach(
    struct thread_handle thread
);

enum user_execution_error
user_execution_capture_trap(
    struct hart *hart,
    const struct trap_frame *frame
);

enum user_execution_error
user_execution_validate_return(
    struct hart *hart,
    const struct trap_frame *frame
);

enum user_execution_error
user_execution_validate_context(
    struct thread_handle thread,
    const struct micros_user_context *context
);

enum user_execution_error
user_execution_store_context(
    struct thread_handle thread,
    const struct micros_user_context *context
);

void user_execution_install_return_frame(
    struct trap_frame *frame,
    const struct micros_user_context *context,
    struct hart *hart
);

#if defined(MICROS_BUILD_USER_EXECUTION_TEST) \
    || defined(MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_TEST) \
    || defined(MICROS_BUILD_IPC_ECALL_CORE_TEST) \
    || defined(MICROS_BUILD_IPC_SYSCALL_TEST) \
    || defined(MICROS_BUILD_IPC_SYSCALL_PANIC_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST)
bool user_execution_test_stack_bounds(
    struct thread_handle thread,
    uintptr_t *stack_bottom,
    uintptr_t *stack_top
);
#endif

#ifdef MICROS_BUILD_USER_EXECUTION_TEST
enum user_execution_test_trap_result {
    USER_EXECUTION_TEST_TRAP_INACTIVE = 0,
    USER_EXECUTION_TEST_TRAP_USER_RETURN,
    USER_EXECUTION_TEST_TRAP_SUPERVISOR_RETURN,
    USER_EXECUTION_TEST_TRAP_MISMATCH,
};

bool user_execution_test_pre_capture(
    struct hart *hart,
    const struct trap_frame *frame
);

_Noreturn void user_execution_runtime_run_self_test(void);

enum user_execution_test_trap_result
user_execution_handle_test_trap(
    struct hart *hart,
    struct trap_frame *frame
);
#endif

#endif
