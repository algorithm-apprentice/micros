#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <stdint.h>

#include "micros/scheduler_core.h"

struct micros_hart;
struct micros_trap_frame;

enum micros_scheduler_error {
    SCHEDULER_OK = 0,
    SCHEDULER_ERROR_ARGUMENT,
    SCHEDULER_ERROR_NOT_INITIALIZED,
    SCHEDULER_ERROR_STATE,
    SCHEDULER_ERROR_EMPTY,
    SCHEDULER_ERROR_TIMER,
    SCHEDULER_ERROR_TIMER_INACTIVE,
    SCHEDULER_ERROR_TIMER_TICK_OVERFLOW,
    SCHEDULER_ERROR_TIMER_REARM_FAILED,
    SCHEDULER_ERROR_CONTEXT,
    SCHEDULER_ERROR_IDLE,
    SCHEDULER_ERROR_INVARIANT,
};

enum micros_scheduler_error scheduler_initialize(
    uint64_t preemption_interval
);

bool scheduler_is_initialized(void);

enum micros_scheduler_error scheduler_admit(
    struct micros_thread_handle thread,
    uint8_t priority,
    uint64_t quantum_counter_ticks
);

enum micros_scheduler_error
scheduler_prepare_start_timer(void);

enum micros_scheduler_error scheduler_start(void);

enum micros_scheduler_error scheduler_user_trap_enter(
    struct micros_hart *hart,
    const struct micros_trap_frame *frame
);

enum micros_scheduler_error scheduler_handle_user_timer(
    struct micros_hart *hart
);

enum micros_scheduler_error
scheduler_enter_supervisor_interrupt(
    struct micros_hart *hart
);

enum micros_scheduler_error scheduler_handle_supervisor_timer(
    struct micros_hart *hart
);

enum micros_scheduler_error scheduler_select_user_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

enum micros_scheduler_error
scheduler_select_captured_user_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#if defined(MICROS_BUILD_USER_EXECUTION_TEST) \
    || defined(MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST) \
    || defined(MICROS_BUILD_IPC_ECALL_CORE_TEST) \
    || defined(MICROS_BUILD_GRANT_SYSCALL_TEST)
_Noreturn void scheduler_test_enter_without_timer(
    struct micros_thread_handle thread
);
#endif

#if defined(MICROS_BUILD_USER_EXECUTION_TEST) \
    || defined(MICROS_BUILD_ADDRESS_SPACE_HANDOFF_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_TEST) \
    || defined(MICROS_BUILD_IPC_ECALL_CORE_TEST) \
    || defined(MICROS_BUILD_IPC_SYSCALL_TEST) \
    || defined(MICROS_BUILD_GRANT_SYSCALL_TEST) \
    || defined(MICROS_BUILD_USER_RUNTIME_TEST)
enum micros_scheduler_error scheduler_test_prepare_supervisor_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);
#endif

#ifdef MICROS_BUILD_SCHEDULER_TEST
enum scheduler_test_trap_action {
    SCHEDULER_TEST_CONTINUE = 0,
    SCHEDULER_TEST_RETURN_SUPERVISOR,
    SCHEDULER_TEST_CAPTURED_USER_RETURN,
    SCHEDULER_TEST_MISMATCH,
};

bool scheduler_test_after_start(
    const struct micros_hart *hart
);

enum scheduler_test_trap_action
scheduler_test_handle_user_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    bool user_timer
);

bool scheduler_test_after_user_return(
    const struct micros_hart *hart,
    const struct micros_trap_frame *frame
);

bool scheduler_test_handle_external_interrupt(
    struct micros_hart *hart,
    const struct micros_trap_frame *frame
);

bool scheduler_test_rejects_malformed_completion(
    struct micros_thread_handle thread
);

void scheduler_test_note_selector_entry(void);
bool scheduler_test_handle_idle_timer(struct micros_hart *hart);

_Noreturn void scheduler_runtime_run_self_test(void);
#endif

#if defined(MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST) \
    || defined(MICROS_BUILD_SCHEDULER_INVALID_NEXT_TEST)
bool scheduler_invalid_test_before_user_timer(
    const struct micros_hart *hart,
    const struct micros_trap_frame *frame
);

bool scheduler_invalid_test_after_user_timer(
    const struct micros_hart *hart,
    const struct micros_trap_frame *frame
);

bool scheduler_invalid_test_handle_user_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    bool user_timer
);

bool scheduler_invalid_test_report(
    struct micros_hart *hart,
    const struct micros_trap_frame *frame,
    bool outgoing
);

_Noreturn void scheduler_invalid_runtime_run_self_test(void);
#endif

#endif
