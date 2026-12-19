#include "kernel/diagnostic/diagnostic_history.h"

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
    TRAP_PANIC(hart == NULL ? 0 : hart->hardware_id, "diagnostic-control-invariant", frame);
}

static uint64_t control_result(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum diagnostic_control_result result
)
{
    switch (result) {
    case DIAGNOSTIC_CONTROL_OK:
        return SYSCALL_ABI_OK;
    case DIAGNOSTIC_CONTROL_ARGUMENT:
        return (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
    case DIAGNOSTIC_CONTROL_STATE:
        return (uint64_t)(int64_t)SYSCALL_ABI_STATE;
    case DIAGNOSTIC_CONTROL_MEMORY_FAULT:
        return (uint64_t)(int64_t)SYSCALL_ABI_MEMORY_FAULT;
    case DIAGNOSTIC_CONTROL_INVARIANT:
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
    enum diagnostic_control_result result;

    if (diagnostic_reader.registered) {
        return (uint64_t)(int64_t)SYSCALL_ABI_STATE;
    }
    if (
        request->version != TTY_CONTROL_VERSION
        || request->service_id != state->service_id
        || request->endpoint != state->endpoint
    ) {
        return (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
    }
    if (!diagnostic_handoff_cursor(&cursor)) {
        panic_control(hart, frame);
    }
    result = diagnostic_register(
        &diagnostic_reader, state->process, request->virtual_base, request->mapped_length
    );
    if (result != DIAGNOSTIC_CONTROL_OK) {
        return control_result(hart, frame, result);
    }
    if (diagnostic_history_state()->size != 0U) {
        diagnostic_record_end();
    }
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    diagnostic_test_registered(cursor);
#endif
    return cursor;
}

static uint64_t read_history(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request
)
{
    const struct micros_diagnostic_history *history = diagnostic_history_state();
    struct diagnostic_span span;
    enum diagnostic_control_result result;

    if (!diagnostic_reader.registered) {
        return (uint64_t)(int64_t)SYSCALL_ABI_STATE;
    }
    if (request->version != TTY_CONTROL_VERSION) {
        return (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
    }
    result = diagnostic_prepare_read(
        &diagnostic_reader, history, request->diagnostic_cursor, &span
    );
    if (result != DIAGNOSTIC_CONTROL_OK) {
        return control_result(hart, frame, result);
    }
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    if (!diagnostic_test_before_read(request->diagnostic_cursor)) {
        return (uint64_t)(int64_t)SYSCALL_ABI_STATE;
    }
    /* The admitted fixture appends only after the original request preflight. */
    if (diagnostic_prepare_read(
        &diagnostic_reader, history, request->diagnostic_cursor, &span
    ) != DIAGNOSTIC_CONTROL_OK) {
        panic_control(hart, frame);
    }
#endif
    diagnostic_copy(&diagnostic_reader, history, &span);
#ifdef MICROS_BUILD_TTY_SERVICE_TEST
    diagnostic_test_after_read();
#endif
    return SYSCALL_ABI_OK;
}

uint64_t diagnostic_control_dispatch(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request,
    const struct micros_tty_handoff_runtime_state *state
)
{
    if (state->handoff.console_phase != TTY_CONSOLE_OWNED) {
        return (uint64_t)(int64_t)SYSCALL_ABI_STATE;
    }
    if (request->command == TTY_CONTROL_DIAGNOSTIC_REGISTER) {
        return register_reader(hart, frame, request, state);
    }
    if (request->command == TTY_CONTROL_DIAGNOSTIC_READ) {
        return read_history(hart, frame, request);
    }
    return (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
}

void diagnostic_notify_pending(struct micros_hart *hart, struct micros_trap_frame *frame)
{
    const struct micros_tty_handoff_runtime_state *state;
    struct micros_endpoint_registry *registry;
    struct micros_kernel_objects *objects;
    struct ipc_kernel_notification_plan plan;
    uint64_t rq_mask;

    if (
        !__atomic_load_n(&diagnostic_reader.registered, __ATOMIC_ACQUIRE)
        || !diagnostic_notification_pending()
    ) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    if (!diagnostic_reader.registered || !diagnostic_notification_pending()) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return;
    }
    state = micros_tty_handoff_runtime_state();
    registry = ipc_runtime_authoritative_registry();
    objects = kernel_object_runtime_authoritative_registry();
    rq_mask = micros_smp_online_slot_mask();

    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    smp_rq_lock_mask(rq_mask);
    if (
        ipc_prepare_kernel_notification(
            registry, objects, state->endpoint, KERNEL_EVENT_DIAGNOSTIC, &plan
        ) != IPC_OK
    ) {
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        panic_control(hart, frame);
    }
    ipc_commit_kernel_notification_prevalidated(registry, objects, &plan);
    smp_rq_unlock_mask(rq_mask);
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    diagnostic_notification_committed();
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
}

void diagnostic_control_reset_reader(void)
{
    (void)micros_runtime_memset(&diagnostic_reader, 0, sizeof(diagnostic_reader));
}
