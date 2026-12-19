#include "kernel/trap/trap_internal.h"

#include "arch/riscv64/interrupt.h"
#include "kernel/irq/irq_runtime.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/scheduler.h"
#include "micros/timer.h"

static void trap_handle_scheduler_timer_error(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum micros_scheduler_error error
)
{
    switch (error) {
    case MICROS_SCHEDULER_OK:
        return;
    case MICROS_SCHEDULER_ERROR_TIMER_INACTIVE:
        TRAP_PANIC(
            hart->hardware_id,
            "unexpected-timer",
            frame
        );
    case MICROS_SCHEDULER_ERROR_TIMER_TICK_OVERFLOW:
        TRAP_PANIC(
            hart->hardware_id,
            "timer-tick-overflow",
            frame
        );
    case MICROS_SCHEDULER_ERROR_TIMER_REARM_FAILED:
        TRAP_PANIC(
            hart->hardware_id,
            "timer-rearm-failed",
            frame
        );
    default:
        TRAP_PANIC(
            hart->hardware_id,
            "scheduler-timer",
            frame
        );
    }
}

void trap_handle_user_external(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    perf_runtime_record_ext_irq(hart);
    irq_runtime_dispatch_external(hart, frame);
    if (
        micros_scheduler_select_user_return(hart, frame)
            != MICROS_SCHEDULER_OK
    ) {
        trap_record_tty_owner_failure();
        TRAP_PANIC(
            hart->hardware_id,
            "scheduler-external-return",
            frame
        );
    }
}

void trap_handle_user_timer(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    perf_runtime_record_timer_tick(hart, frame, PERF_SAMPLE_USER);
    trap_test_hooks_before_user_timer(hart, frame);
    trap_handle_scheduler_timer_error(
        hart,
        frame,
        micros_scheduler_handle_user_timer(hart)
    );
    trap_test_hooks_after_user_timer(hart, frame);
}

bool trap_handle_supervisor_interrupt(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum trap_interrupt_route interrupt_route
)
{
    if ((frame->scause & MICROS_SCAUSE_INTERRUPT) != 0) {
        if (
            interrupt_route
                == TRAP_INTERRUPT_SUPERVISOR_SOFTWARE
        ) {
            riscv_software_interrupt_clear();
            perf_runtime_record_soft_irq(hart);
            if (micros_scheduler_is_initialized()) {
                if (
                    micros_scheduler_enter_supervisor_interrupt(hart)
                        != MICROS_SCHEDULER_OK
                ) {
                    TRAP_PANIC(
                        hart->hardware_id,
                        "scheduler-software-entry",
                        frame
                    );
                }
                {
                    struct micros_hart_handle hh =
                        kernel_object_runtime_hart_handle(hart);

                    if (hh.generation != 0U && hh.slot < HART_CAPACITY) {
                        smp_rq_lock(hh.slot);
                        hart->reschedule_pending = true;
                        smp_rq_unlock(hh.slot);
                    } else {
                        hart->reschedule_pending = true;
                    }
                }
            }
            return true;
        }
        if (
            interrupt_route
                == TRAP_INTERRUPT_SUPERVISOR_EXTERNAL
        ) {
            perf_runtime_record_ext_irq(hart);
            if (
                micros_scheduler_enter_supervisor_interrupt(hart)
                    != MICROS_SCHEDULER_OK
            ) {
                trap_record_tty_owner_failure();
                TRAP_PANIC(
                    hart->hardware_id,
                    "scheduler-external-entry",
                    frame
                );
            }
            irq_runtime_dispatch_external(hart, frame);
            smp_dispatch_pending_work(
                kernel_object_runtime_registry(),
                hart
            );
            return true;
        }
        if (
            interrupt_route
                == TRAP_INTERRUPT_SUPERVISOR_TIMER
        ) {
            if (micros_scheduler_is_initialized()) {
                bool was_idle =
                    hart->accounting_owner == MICROS_SCHEDULER_ACCOUNTING_IDLE;

                perf_runtime_record_timer_tick(
                    hart,
                    frame,
                    was_idle ? PERF_SAMPLE_IDLE : PERF_SAMPLE_KERNEL
                );
                trap_handle_scheduler_timer_error(
                    hart,
                    frame,
                    micros_scheduler_handle_supervisor_timer(hart)
                );
                smp_dispatch_pending_work(
                    kernel_object_runtime_registry(),
                    hart
                );
                return true;
            }
            enum timer_interrupt_result result =
                timer_handle_interrupt(hart);

            switch (result) {
            case TIMER_INTERRUPT_HANDLED:
            case TIMER_INTERRUPT_HANDLED_SPURIOUS:
                return true;
            case TIMER_INTERRUPT_INACTIVE:
                TRAP_PANIC(
                    hart->hardware_id,
                    "unexpected-timer",
                    frame
                );
            case TIMER_INTERRUPT_TICK_OVERFLOW:
                TRAP_PANIC(
                    hart->hardware_id,
                    "timer-tick-overflow",
                    frame
                );
            case TIMER_INTERRUPT_REARM_FAILED:
                TRAP_PANIC(
                    hart->hardware_id,
                    "timer-rearm-failed",
                    frame
                );
            }
            TRAP_PANIC(
                hart->hardware_id,
                "timer-result-invalid",
                frame
            );
        }
        TRAP_PANIC(
            hart->hardware_id,
            "unexpected-interrupt",
            frame
        );
    }
    return false;
}
