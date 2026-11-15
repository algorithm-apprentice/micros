#include "tty_handoff_test_internal.h"
#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"

static struct tty_handoff_test_fixture fixture_state;

struct tty_handoff_test_fixture *tty_handoff_test_fixture(void)
{
    return &fixture_state;
}

const struct micros_bootstrap_binding *
micros_bootstrap_control_find_binding(
    const struct micros_bootstrap_control_state *state,
    uint32_t service_id
)
{
    return micros_bootstrap_control_find_binding_bounded(
        state,
        service_id
    );
}

static enum micros_bootstrap_error tty_handoff_test_select_service(
    const struct micros_bootstrap_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t service_id,
    enum micros_bootstrap_phase phase,
    struct micros_bootstrap_service_selection *selection
)
{
    const struct micros_bootstrap_binding *binding;
    const struct micros_bootstrap_runtime_entry *runtime;

    if (state == NULL || registry == NULL || objects == NULL || selection == NULL || state->phase != phase) {
        return MICROS_BOOTSTRAP_ERROR_ARGUMENT;
    }
    binding = micros_bootstrap_control_find_binding_bounded(state, service_id);
    runtime = bootstrap_runtime_find_entry(&state->transitions, service_id);
    if (binding == NULL || runtime == NULL
        || binding->manifest_index >= state->entry_count
        || (phase == MICROS_BOOTSTRAP_PHASE_SEALED && runtime->state != MICROS_BOOTSTRAP_SERVICE_READY)) {
        return MICROS_BOOTSTRAP_ERROR_INVARIANT;
    }
    *selection = (struct micros_bootstrap_service_selection){
        .binding = binding, .runtime = runtime, .manifest = &state->manifest.entries[binding->manifest_index],
    };
    return MICROS_BOOTSTRAP_OK;
}

enum micros_bootstrap_error micros_bootstrap_control_select_service(
    const struct micros_bootstrap_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t service_id,
    struct micros_bootstrap_service_selection *selection
)
{
    return tty_handoff_test_select_service(
        state, registry, objects, service_id, MICROS_BOOTSTRAP_PHASE_RUNNING, selection
    );
}

enum micros_bootstrap_error micros_bootstrap_control_select_sealed_service(
    const struct micros_bootstrap_control_state *state,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    uint32_t service_id,
    struct micros_bootstrap_service_selection *selection
)
{
    return tty_handoff_test_select_service(
        state, registry, objects, service_id, MICROS_BOOTSTRAP_PHASE_SEALED, selection
    );
}

enum micros_kernel_object_error scheduler_core_preflight_registry(const struct micros_kernel_objects *objects)
{
    return objects == NULL ? MICROS_KERNEL_OBJECT_ERROR_ARGUMENT : MICROS_KERNEL_OBJECT_OK;
}

enum micros_endpoint_error endpoint_preflight_registry(const struct micros_endpoint_registry *registry)
{
    return registry == NULL ? MICROS_ENDPOINT_ERROR_ARGUMENT : MICROS_ENDPOINT_OK;
}

enum micros_kernel_object_error micros_process_resolve(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle handle,
    const struct micros_process **process
)
{
    struct tty_handoff_test_fixture *fixture = tty_handoff_test_fixture();

    if (
        objects == NULL
        || process == NULL
        || handle.slot != fixture->runtime_process_handle.slot
        || handle.generation != fixture->runtime_process_handle.generation
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    *process = &fixture->runtime_process;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_kernel_object_error micros_thread_resolve(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    const struct micros_thread **thread
)
{
    struct tty_handoff_test_fixture *fixture = tty_handoff_test_fixture();

    if (
        objects == NULL
        || thread == NULL
        || handle.slot != fixture->runtime_thread_handle.slot
        || handle.generation != fixture->runtime_thread_handle.generation
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_STALE;
    }
    *thread = &fixture->runtime_thread;
    return MICROS_KERNEL_OBJECT_OK;
}

enum micros_endpoint_error micros_endpoint_resolve_internal(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint,
    const struct micros_endpoint_record **record
)
{
    struct tty_handoff_test_fixture *fixture = tty_handoff_test_fixture();

    if (
        registry == NULL
        || objects == NULL
        || record == NULL
        || endpoint != fixture->runtime_endpoint.value
    ) {
        return MICROS_ENDPOINT_ERROR_STALE;
    }
    *record = &fixture->runtime_endpoint;
    return MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error micros_endpoint_registry_validate_objects(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    return registry == NULL || objects == NULL
        ? MICROS_ENDPOINT_ERROR_ARGUMENT : MICROS_ENDPOINT_OK;
}

enum micros_endpoint_error
micros_privilege_profile_allows_kernel_operation(
    const struct micros_endpoint_registry *registry,
    uint8_t profile_id,
    uint8_t operation
)
{
    return (
        registry != NULL
        && profile_id == MICROS_PRIVILEGE_PROFILE_TTY
        && operation == 3
    )
        ? MICROS_ENDPOINT_OK
        : MICROS_ENDPOINT_ERROR_UNAUTHORIZED;
}
