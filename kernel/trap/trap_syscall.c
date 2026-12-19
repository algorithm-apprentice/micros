#include "kernel/trap/trap_internal.h"

#include <stddef.h>

#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/scheduler/sched_control_syscall.h"
#include "micros/panic.h"
#include "micros/scheduler.h"

static _Noreturn void trap_fail_syscall_return(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    const struct bootstrap_control_state *state =
        micros_bootstrap_runtime_state();

    if (
        frame->a7
            == SYSCALL_ABI_BOOTSTRAP_CONTROL
        && state != NULL
        && (
            state->phase == BOOTSTRAP_PHASE_RUNNING
            || state->phase
                == BOOTSTRAP_PHASE_SEALED
        )
    ) {
        bootstrap_runtime_fail(
            state->phase
                    == BOOTSTRAP_PHASE_SEALED
                ? BOOTSTRAP_DIAGNOSTIC_COMPLETION
                : BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            0,
            ENDPOINT_NONE,
            0
        );
    }
    if (
        frame->a7 == SYSCALL_ABI_TTY_CONTROL
    ) {
        trap_record_tty_owner_failure();
    }
    TRAP_PANIC(
        hart->hardware_id,
        "ipc-syscall-return",
        frame
    );
}

void trap_handle_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct micros_thread_handle caller_thread = hart->current_thread;

    perf_runtime_record_syscall(hart, frame->a7);
    trap_test_hooks_before_ecall(hart, frame);
    enum micros_syscall_return syscall_return =
        syscall_handle_user_ecall(hart, frame);

    trap_test_hooks_after_dispatch(hart, frame, syscall_return);
    if (syscall_return == SYSCALL_RETURN_CAPTURED) {
        sched_control_check_thread_quantum(NULL, caller_thread);
    }
    enum micros_scheduler_error scheduler_error =
        syscall_return == SYSCALL_RETURN_CAPTURED
            ? scheduler_select_captured_user_return(
                hart,
                frame
            )
            : scheduler_select_user_return(
                hart,
                frame
            );

    if (scheduler_error != SCHEDULER_OK) {
        trap_fail_syscall_return(hart, frame);
    }
    trap_test_hooks_after_syscall_return(hart, frame, syscall_return);
}
