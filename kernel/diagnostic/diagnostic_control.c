#include "kernel/diagnostic/diagnostic_history.h"

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/diagnostic/diagnostic_control_core.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/tty/tty_control_core.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "lib/runtime/memory.h"
#include "micros/ipc_core.h"
#include "micros/panic.h"
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
#include "tests/qemu/diagnostic_history_kernel.h"
#endif

static struct micros_diagnostic_reader diagnostic_reader;

static _Noreturn void panic_control(struct micros_hart *hart, struct micros_trap_frame *frame)
{
    MICROS_TRAP_PANIC(hart == NULL ? 0 : hart->hardware_id, "diagnostic-control-invariant", frame);
}

static uint64_t control_result(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum micros_diagnostic_control_result result
)
{
    switch (result) {
    case MICROS_DIAGNOSTIC_CONTROL_OK:
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_DIAGNOSTIC_CONTROL_ARGUMENT:
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
    case MICROS_DIAGNOSTIC_CONTROL_STATE:
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_STATE;
    case MICROS_DIAGNOSTIC_CONTROL_MEMORY_FAULT:
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_MEMORY_FAULT;
    case MICROS_DIAGNOSTIC_CONTROL_INVARIANT:
    default:
        panic_control(hart, frame);
    }
}

static uint64_t register_reader(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request,
    const struct micros_tty_handoff_runtime_state *state
)
{
    uint32_t cursor;
    enum micros_diagnostic_control_result result;

    if (diagnostic_reader.registered) {
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_STATE;
    }
    if (
        request->version != MICROS_TTY_CONTROL_VERSION
        || request->service_id != state->service_id
        || request->endpoint != state->endpoint
    ) {
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (!micros_diagnostic_handoff_cursor(&cursor)) {
        panic_control(hart, frame);
    }
    result = micros_diagnostic_register(
        &diagnostic_reader, state->process, request->virtual_base, request->mapped_length
    );
    if (result != MICROS_DIAGNOSTIC_CONTROL_OK) {
        return control_result(hart, frame, result);
    }
    if (micros_diagnostic_history_state()->size != 0U) {
        micros_diagnostic_record_end();
    }
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    micros_diagnostic_test_registered(cursor);
#endif
    return cursor;
}

static uint64_t read_history(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request
)
{
    const struct micros_diagnostic_history *history = micros_diagnostic_history_state();
    struct micros_diagnostic_span span;
    enum micros_diagnostic_control_result result;

    if (!diagnostic_reader.registered) {
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_STATE;
    }
    if (request->version != MICROS_TTY_CONTROL_VERSION) {
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
    }
    result = micros_diagnostic_prepare_read(
        &diagnostic_reader, history, request->diagnostic_cursor, &span
    );
    if (result != MICROS_DIAGNOSTIC_CONTROL_OK) {
        return control_result(hart, frame, result);
    }
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    if (!micros_diagnostic_test_before_read(request->diagnostic_cursor)) {
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_STATE;
    }
    /* The admitted fixture appends only after the original request preflight. */
    if (micros_diagnostic_prepare_read(
        &diagnostic_reader, history, request->diagnostic_cursor, &span
    ) != MICROS_DIAGNOSTIC_CONTROL_OK) {
        panic_control(hart, frame);
    }
#endif
    micros_diagnostic_copy(&diagnostic_reader, history, &span);
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    micros_diagnostic_test_after_read();
#endif
    return MICROS_SYSCALL_ABI_OK;
}

uint64_t micros_diagnostic_control_dispatch(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request,
    const struct micros_tty_handoff_runtime_state *state
)
{
    if (state->handoff.console_phase != MICROS_TTY_CONSOLE_OWNED) {
        return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_STATE;
    }
    if (request->command == MICROS_TTY_CONTROL_DIAGNOSTIC_REGISTER) {
        return register_reader(hart, frame, request, state);
    }
    if (request->command == MICROS_TTY_CONTROL_DIAGNOSTIC_READ) {
        return read_history(hart, frame, request);
    }
    return (uint64_t)(int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
}

void micros_diagnostic_notify_pending(struct micros_hart *hart, struct micros_trap_frame *frame)
{
    const struct micros_tty_handoff_runtime_state *state;
    struct micros_endpoint_registry *registry;
    struct micros_kernel_objects *objects;
    struct micros_ipc_kernel_notification_plan plan;
    uint64_t rq_mask;

    if (!diagnostic_reader.registered || !micros_diagnostic_notification_pending()) {
        return;
    }
    state = micros_tty_handoff_runtime_state();
    registry = micros_ipc_runtime_authoritative_registry();
    objects = micros_kernel_object_runtime_authoritative_registry();
    rq_mask = micros_smp_online_slot_mask();

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_rq_lock_mask(rq_mask);
    if (
        micros_ipc_prepare_kernel_notification(
            registry, objects, state->endpoint, MICROS_KERNEL_EVENT_DIAGNOSTIC, &plan
        ) != MICROS_IPC_OK
    ) {
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        panic_control(hart, frame);
    }
    micros_ipc_commit_kernel_notification_prevalidated(registry, objects, &plan);
    micros_smp_rq_unlock_mask(rq_mask);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_diagnostic_notification_committed();
}

void micros_diagnostic_control_reset_reader(void)
{
    (void)micros_runtime_memset(&diagnostic_reader, 0, sizeof(diagnostic_reader));
}
