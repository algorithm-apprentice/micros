#include "kernel/boot/bootstrap_runtime_internal.h"

#include "arch/riscv64/platform.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "micros/panic.h"

static const char *diagnostic_reason_name(
    enum bootstrap_diagnostic_reason reason
)
{
    switch (reason) {
    case BOOTSTRAP_DIAGNOSTIC_MANIFEST_HEADER:
        return "manifest-header";
    case BOOTSTRAP_DIAGNOSTIC_MANIFEST_ENTRY:
        return "manifest-entry";
    case BOOTSTRAP_DIAGNOSTIC_MANIFEST_PROFILE:
        return "manifest-profile";
    case BOOTSTRAP_DIAGNOSTIC_MANIFEST_IMAGE:
        return "manifest-image";
    case BOOTSTRAP_DIAGNOSTIC_MANIFEST_CYCLE:
        return "manifest-cycle";
    case BOOTSTRAP_DIAGNOSTIC_PREPARE:
        return "prepare";
    case BOOTSTRAP_DIAGNOSTIC_RELEASE_ORDER:
        return "release-order";
    case BOOTSTRAP_DIAGNOSTIC_RELEASE_TRANSITION:
        return "release-transition";
    case BOOTSTRAP_DIAGNOSTIC_READY_MALFORMED:
        return "ready-malformed";
    case BOOTSTRAP_DIAGNOSTIC_READY_FOREIGN:
        return "ready-foreign";
    case BOOTSTRAP_DIAGNOSTIC_READY_EARLY:
        return "ready-early";
    case BOOTSTRAP_DIAGNOSTIC_READY_DUPLICATE:
        return "ready-duplicate";
    case BOOTSTRAP_DIAGNOSTIC_READY_ROLE_GATE:
        return "ready-role-gate";
    case BOOTSTRAP_DIAGNOSTIC_READY_TIMEOUT:
        return "ready-timeout";
    case BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT:
        return "service-fault";
    case BOOTSTRAP_DIAGNOSTIC_AUTHORITY:
        return "authority";
    case BOOTSTRAP_DIAGNOSTIC_COMPLETION:
        return "completion";
    case BOOTSTRAP_DIAGNOSTIC_CONSOLE_MAP_GATE:
        return "console-map-gate";
    case BOOTSTRAP_DIAGNOSTIC_CONSOLE_PROTOCOL:
        return "console-protocol";
    }
    return "authority";
}

static const char *diagnostic_phase_name(
    enum micros_bootstrap_phase phase
)
{
    switch (phase) {
    case BOOTSTRAP_PHASE_UNINITIALIZED:
        return "uninitialized";
    case BOOTSTRAP_PHASE_PREPARING:
        return "preparing";
    case BOOTSTRAP_PHASE_RUNNING:
        return "running";
    case BOOTSTRAP_PHASE_SEALED:
        return "sealed";
    case BOOTSTRAP_PHASE_FAILED:
        return "failed";
    }
    return "failed";
}

static const char *diagnostic_state_name(
    const struct bootstrap_runtime_context *runtime,
    uint32_t service_id
)
{
    const struct bootstrap_binding *binding;
    const struct bootstrap_runtime_entry *entry;

    if (service_id == 0) {
        return "none";
    }
    binding = bootstrap_control_find_binding(
        &runtime->bootstrap_state,
        service_id
    );
    if (binding == NULL) {
        return "none";
    }
    if (
        runtime->bootstrap_state.plan.controller_service_id == service_id
    ) {
        return "controller";
    }
    entry = bootstrap_runtime_find_entry(
        &runtime->bootstrap_state.transitions, service_id
    );
    if (entry == NULL) {
        return "none";
    }
    switch (entry->state) {
    case BOOTSTRAP_SERVICE_PREPARED:
        return "prepared";
    case BOOTSTRAP_SERVICE_STARTING:
        return "starting";
    case BOOTSTRAP_SERVICE_READY:
        return "ready";
    }
    return "none";
}

void bootstrap_runtime_record_failure(
    enum bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    endpoint_t endpoint,
    uint64_t detail
)
{
    struct bootstrap_runtime_context *runtime = bootstrap_runtime_context();
    const char *state_name = diagnostic_state_name(runtime, service_id);

    if (!runtime->failure_record_emitted) {
        runtime->bootstrap_state.phase = BOOTSTRAP_PHASE_FAILED;
        runtime->bootstrap_state.transitions.phase =
            BOOTSTRAP_PHASE_FAILED;
        panic_seize();
        uart_write("MICROS_BOOTSTRAP_FAILURE reason=");
        uart_write(diagnostic_reason_name(reason));
        uart_write(" service=");
        uart_write_hex64(service_id);
        uart_write(" endpoint=");
        uart_write_hex64(endpoint);
        uart_write(" phase=");
        uart_write(diagnostic_phase_name(runtime->bootstrap_state.phase));
        uart_write(" state=");
        uart_write(state_name);
        uart_write(" detail=");
        uart_write_hex64(detail);
        uart_write("\n");
        uart_flush();
        runtime->failure_record_emitted = true;
    }
}

_Noreturn void bootstrap_runtime_fail(
    enum bootstrap_diagnostic_reason reason,
    uint32_t service_id,
    endpoint_t endpoint,
    uint64_t detail
)
{
    bootstrap_runtime_record_failure(
        reason,
        service_id,
        endpoint,
        detail
    );
    bootstrap_runtime_panic_runtime("bootstrap-failure");
}

void bootstrap_runtime_check_deadline_locked(uint64_t now)
{
    const struct bootstrap_runtime_context *runtime =
        bootstrap_runtime_context();
    uint32_t service_id;
    const struct bootstrap_binding *binding;
    const struct bootstrap_runtime_entry *entry;
    const struct micros_tty_handoff_runtime_state *tty;

    if (runtime->bootstrap_state.phase != BOOTSTRAP_PHASE_RUNNING) {
        return;
    }
    tty = micros_tty_handoff_runtime_state();
    if (
        tty != NULL
        && tty_handoff_runtime_deadline_expired(now)
    ) {
        binding = bootstrap_control_find_binding(
            &runtime->bootstrap_state,
            tty->service_id
        );
        bootstrap_runtime_fail(
            BOOTSTRAP_DIAGNOSTIC_READY_TIMEOUT,
            tty->service_id,
            binding == NULL
                ? ENDPOINT_NONE
                : binding->endpoint,
            (uint64_t)tty->handoff.console_phase
        );
    }
    if (runtime->bootstrap_state.transitions.starting_service_id == 0) {
        return;
    }
    service_id = runtime->bootstrap_state.transitions.starting_service_id;
    entry = bootstrap_runtime_find_entry(
        &runtime->bootstrap_state.transitions, service_id
    );
    binding = bootstrap_control_find_binding(
        &runtime->bootstrap_state, service_id
    );
    if (
        entry == NULL
        || entry->state != BOOTSTRAP_SERVICE_STARTING
        || entry->ready_deadline == 0
    ) {
        bootstrap_runtime_fail(
            BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
            service_id,
            binding == NULL ? ENDPOINT_NONE : binding->endpoint,
            0
        );
    }
    if (now >= entry->ready_deadline) {
        bootstrap_runtime_fail(
            BOOTSTRAP_DIAGNOSTIC_READY_TIMEOUT,
            service_id,
            binding == NULL ? ENDPOINT_NONE : binding->endpoint,
            entry->ready_deadline
        );
    }
}

void bootstrap_runtime_check_deadline(uint64_t now)
{
    const struct bootstrap_runtime_context *runtime =
        bootstrap_runtime_context();

    if (__atomic_load_n(&runtime->bootstrap_state.phase, __ATOMIC_ACQUIRE) != BOOTSTRAP_PHASE_RUNNING) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    bootstrap_runtime_check_deadline_locked(now);
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
}
