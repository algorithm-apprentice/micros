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
#define tty_ctl_lock(dom) smp_domain_lock_acquire(dom)
#define tty_ctl_unlock(dom) smp_domain_lock_release(dom)
#else
#define tty_ctl_lock(dom) ((void)0)
#define tty_ctl_unlock(dom) ((void)0)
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
    enum syscall_abi_result result
)
{
    frame->a0 = (uint64_t)(int64_t)result;
    return SYSCALL_RETURN_NORMAL;
}

static _Noreturn void fail_tty_control(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum bootstrap_diagnostic_reason reason,
    const struct micros_tty_handoff_runtime_state *state
)
{
    const struct bootstrap_control_state *bootstrap =
        micros_bootstrap_runtime_state();

    if (
        state != NULL
        && bootstrap != NULL
        && bootstrap->phase == BOOTSTRAP_PHASE_RUNNING
    ) {
        bootstrap_runtime_fail(reason, state->service_id, state->endpoint, 0);
    }
    tty_owner_fault_record();
    TRAP_PANIC(hart == NULL ? 0 : hart->hardware_id, "tty-control-invariant", frame);
}

static enum micros_syscall_return handle_commit(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request,
    const struct micros_tty_handoff_runtime_state *state,
    const struct bootstrap_control_state *bootstrap
)
{
    struct tty_handoff handoff;
    struct plic_tty_enable_plan plic_plan;
    enum tty_handoff_error error;

    tty_ctl_lock(LOCK_DOMAIN_OBJECTS);
    tty_ctl_lock(LOCK_DOMAIN_IRQ);
    error = tty_handoff_runtime_prepare_commit(&handoff);
    if (error == TTY_HANDOFF_ERROR_STATE) {
        tty_ctl_unlock(LOCK_DOMAIN_IRQ);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        return return_result(frame, SYSCALL_ABI_STATE);
    }
    if (error != TTY_HANDOFF_OK) {
        tty_ctl_unlock(LOCK_DOMAIN_IRQ);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        fail_tty_control(hart, frame, BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT, state);
    }
    if (bootstrap->phase == BOOTSTRAP_PHASE_SEALED) {
        /* Post-seal RS reincarnation skips launcher READY, so clear the startup deadline here. */
        handoff.deadline_armed = false;
        handoff.deadline = 0U;
    }
    if (!tty_control_commit_tuple_matches(request, state->service_id, state->endpoint)) {
        tty_ctl_unlock(LOCK_DOMAIN_IRQ);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        return return_result(frame, SYSCALL_ABI_ARGUMENT);
    }
    if (!plic_prepare_tty_enable(&plic_plan)) {
        tty_ctl_unlock(LOCK_DOMAIN_IRQ);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        fail_tty_control(hart, frame, BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT, state);
    }

    tty_handoff_runtime_commit_console_prevalidated(&handoff);
    plic_commit_tty_prepare_prevalidated(&plic_plan);
    plic_commit_tty_enable_prevalidated(&plic_plan);
    riscv_external_interrupt_enable();
    tty_ctl_unlock(LOCK_DOMAIN_IRQ);
    tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
#if defined(__riscv)
    smp_kick_all_other_harts(hart);
#endif
    return return_result(frame, SYSCALL_ABI_OK);
}

static enum micros_syscall_return handle_complete(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request,
    const struct micros_tty_handoff_runtime_state *state
)
{
    struct tty_handoff handoff;
    enum tty_handoff_error error;
    uint32_t irq_source = platform_uart_irq_source();

    tty_ctl_lock(LOCK_DOMAIN_OBJECTS);
    tty_ctl_lock(LOCK_DOMAIN_IRQ);
    error = tty_handoff_runtime_prepare_complete(irq_source, &handoff);
    if (error == TTY_HANDOFF_ERROR_STATE) {
        tty_ctl_unlock(LOCK_DOMAIN_IRQ);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        return return_result(frame, SYSCALL_ABI_STATE);
    }
    if (error != TTY_HANDOFF_OK) {
        tty_ctl_unlock(LOCK_DOMAIN_IRQ);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        fail_tty_control(hart, frame, BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT, state);
    }
    if (!tty_control_complete_tuple_matches(request)) {
        tty_ctl_unlock(LOCK_DOMAIN_IRQ);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        return return_result(frame, SYSCALL_ABI_ARGUMENT);
    }
    if (!micros_plic_complete(irq_source)) {
        tty_ctl_unlock(LOCK_DOMAIN_IRQ);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        fail_tty_control(hart, frame, BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT, state);
    }
    tty_handoff_runtime_commit_complete_prevalidated(&handoff);
    tty_ctl_unlock(LOCK_DOMAIN_IRQ);
    tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    tty_service_test_record_completion();
#endif
    return return_result(frame, SYSCALL_ABI_OK);
}

enum micros_syscall_return tty_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    struct micros_tty_control_request request;
    struct micros_tty_handoff_runtime_state *state;
    const struct bootstrap_control_state *bootstrap;
    const struct micros_endpoint_registry *registry;
    enum tty_control_authority_result authority;

    if (tty_control_decode(arguments, &request) != SYSCALL_ABI_OK) {
        return return_result(frame, SYSCALL_ABI_ARGUMENT);
    }
    state = tty_handoff_runtime_authoritative_state();
    bootstrap = bootstrap_runtime_authoritative_state();
    registry = ipc_runtime_authoritative_registry();
    authority = tty_control_syscall_authority_resolve(
        state, bootstrap, registry, context->objects, context
    );
    if (authority == TTY_CONTROL_AUTHORITY_UNAUTHORIZED) {
        return return_result(frame, SYSCALL_ABI_UNAUTHORIZED);
    }
    if (authority != TTY_CONTROL_AUTHORITY_AUTHORIZED) {
        fail_tty_control(hart, frame, BOOTSTRAP_DIAGNOSTIC_AUTHORITY, state);
    }

    switch (request.command) {
    case TTY_CONTROL_COMMIT:
        return handle_commit(hart, frame, &request, state, bootstrap);
    case TTY_CONTROL_IRQ_COMPLETE:
        return handle_complete(hart, frame, &request, state);
    case TTY_CONTROL_DIAGNOSTIC_REGISTER:
    case TTY_CONTROL_DIAGNOSTIC_READ:
        tty_ctl_lock(LOCK_DOMAIN_OBJECTS);
        tty_ctl_lock(LOCK_DOMAIN_MM);
        frame->a0 = diagnostic_control_dispatch(hart, frame, &request, state);
        tty_ctl_unlock(LOCK_DOMAIN_MM);
        tty_ctl_unlock(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_RETURN_NORMAL;
    case TTY_CONTROL_CLOCK_READ:
        /* Normalize hardware timebase to 10 MHz ticks (100 ns) for TTY VTIME timing. */
        frame->a0 = platform_ticks_to_ns(riscv_read_time()) / UINT64_C(100);
        return SYSCALL_RETURN_NORMAL;
    default:
        return return_result(frame, SYSCALL_ABI_ARGUMENT);
    }
}
