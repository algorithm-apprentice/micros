#include "kernel/tty/tty_control_syscall.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/diagnostic/diagnostic_history.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/platform/plic.h"
#if defined(__riscv)
#include "kernel/smp/smp_runtime.h"
#endif
#include "kernel/tty/tty_control_core.h"
#include "kernel/tty/tty_control_syscall_core.h"
#include "kernel/tty/tty_fault.h"
#include "kernel/tty/tty_handoff_runtime.h"
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
#include "kernel/tests/tty/tty_service_test.h"
#endif
#include "micros/panic.h"

static enum micros_syscall_return return_result(
    struct micros_trap_frame *frame,
    enum micros_syscall_abi_result result
)
{
    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}

static _Noreturn void fail_tty_control(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum micros_bootstrap_diagnostic_reason reason,
    const struct micros_tty_handoff_runtime_state *state
)
{
    const struct micros_bootstrap_control_state *bootstrap =
        micros_bootstrap_runtime_state();

    if (
        state != NULL
        && bootstrap != NULL
        && bootstrap->phase == MICROS_BOOTSTRAP_PHASE_RUNNING
    ) {
        micros_bootstrap_runtime_fail(reason, state->service_id, state->endpoint, 0);
    }
    micros_tty_owner_fault_record();
    MICROS_TRAP_PANIC(hart == NULL ? 0 : hart->hardware_id, "tty-control-invariant", frame);
}

static enum micros_syscall_return handle_commit(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request,
    const struct micros_tty_handoff_runtime_state *state,
    const struct micros_bootstrap_control_state *bootstrap
)
{
    struct micros_tty_handoff handoff;
    struct micros_plic_tty_enable_plan plic_plan;
    enum micros_tty_handoff_error error;

    error = micros_tty_handoff_runtime_prepare_commit(&handoff);
    if (error == MICROS_TTY_HANDOFF_ERROR_STATE) {
        return return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    if (error != MICROS_TTY_HANDOFF_OK) {
        fail_tty_control(hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT, state);
    }
    if (bootstrap->phase == MICROS_BOOTSTRAP_PHASE_SEALED) {
        /* Post-seal RS reincarnation skips launcher READY, so clear the startup deadline here. */
        handoff.deadline_armed = false;
        handoff.deadline = 0U;
    }
    if (!micros_tty_control_commit_tuple_matches(request, state->service_id, state->endpoint)) {
        return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    if (!micros_plic_prepare_tty_enable(&plic_plan)) {
        fail_tty_control(hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT, state);
    }

    micros_tty_handoff_runtime_commit_console_prevalidated(&handoff);
    micros_plic_commit_tty_prepare_prevalidated(&plic_plan);
    micros_plic_commit_tty_enable_prevalidated(&plic_plan);
    riscv_external_interrupt_enable();
#if defined(__riscv)
    micros_smp_kick_all_other_harts(hart);
#endif
    return return_result(frame, MICROS_SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_complete(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request,
    const struct micros_tty_handoff_runtime_state *state
)
{
    struct micros_tty_handoff handoff;
    enum micros_tty_handoff_error error;
    uint32_t irq_source = micros_platform_uart_irq_source();

    error = micros_tty_handoff_runtime_prepare_complete(irq_source, &handoff);
    if (error == MICROS_TTY_HANDOFF_ERROR_STATE) {
        return return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    if (error != MICROS_TTY_HANDOFF_OK) {
        fail_tty_control(hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT, state);
    }
    if (!micros_tty_control_complete_tuple_matches(request)) {
        return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    if (!micros_plic_complete(irq_source)) {
        fail_tty_control(hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT, state);
    }
    micros_tty_handoff_runtime_commit_complete_prevalidated(&handoff);
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    micros_tty_service_test_record_completion();
#endif
    return return_result(frame, MICROS_SYSCALL_ABI_OK);
}

enum micros_syscall_return micros_tty_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    struct micros_tty_control_request request;
    struct micros_tty_handoff_runtime_state *state;
    const struct micros_bootstrap_control_state *bootstrap;
    const struct micros_endpoint_registry *registry;
    enum micros_tty_control_authority_result authority;

    if (micros_tty_control_decode(arguments, &request) != MICROS_SYSCALL_ABI_OK) {
        return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    state = micros_tty_handoff_runtime_authoritative_state();
    bootstrap = micros_bootstrap_runtime_authoritative_state();
    registry = micros_ipc_runtime_authoritative_registry();
    authority = micros_tty_control_syscall_authority_resolve(
        state, bootstrap, registry, context->objects, context
    );
    if (authority == MICROS_TTY_CONTROL_AUTHORITY_UNAUTHORIZED) {
        return return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
    }
    if (authority != MICROS_TTY_CONTROL_AUTHORITY_AUTHORIZED) {
        fail_tty_control(hart, frame, MICROS_BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state);
    }

    switch (request.command) {
    case MICROS_TTY_CONTROL_COMMIT:
        return handle_commit(hart, frame, &request, state, bootstrap);
    case MICROS_TTY_CONTROL_IRQ_COMPLETE:
        return handle_complete(hart, frame, &request, state);
    case MICROS_TTY_CONTROL_DIAGNOSTIC_REGISTER:
    case MICROS_TTY_CONTROL_DIAGNOSTIC_READ:
        frame->a0 = micros_diagnostic_control_dispatch(hart, frame, &request, state);
        return MICROS_SYSCALL_RETURN_NORMAL;
    case MICROS_TTY_CONTROL_CLOCK_READ:
        /* Normalize hardware timebase to 10 MHz ticks (100 ns) for TTY VTIME timing. */
        frame->a0 = micros_platform_ticks_to_ns(riscv_read_time()) / UINT64_C(100);
        return MICROS_SYSCALL_RETURN_NORMAL;
    default:
        return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
    }
}
