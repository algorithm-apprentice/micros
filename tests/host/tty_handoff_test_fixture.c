#include "tty_handoff_test_internal.h"

static struct tty_handoff_test_fixture fixture_state;

struct tty_handoff_test_fixture *tty_handoff_test_fixture(void)
{
    return &fixture_state;
}

const struct bootstrap_binding *
bootstrap_control_find_binding(
    const struct bootstrap_control_state *state,
    uint32_t service_id
)
{
    return bootstrap_control_find_binding_bounded(
        state,
        service_id
    );
}

enum kernel_object_error process_resolve(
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
        return KERNEL_OBJECT_ERROR_STALE;
    }
    *process = &fixture->runtime_process;
    return KERNEL_OBJECT_OK;
}

enum kernel_object_error thread_resolve(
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
        return KERNEL_OBJECT_ERROR_STALE;
    }
    *thread = &fixture->runtime_thread;
    return KERNEL_OBJECT_OK;
}

enum micros_endpoint_error endpoint_resolve_internal(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    endpoint_t endpoint,
    const struct endpoint_record **record
)
{
    struct tty_handoff_test_fixture *fixture = tty_handoff_test_fixture();

    if (
        registry == NULL
        || objects == NULL
        || record == NULL
        || endpoint != fixture->runtime_endpoint.value
    ) {
        return ENDPOINT_ERROR_STALE;
    }
    *record = &fixture->runtime_endpoint;
    return ENDPOINT_OK;
}

enum micros_endpoint_error endpoint_registry_validate_objects(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    return registry == NULL || objects == NULL
        ? ENDPOINT_ERROR_ARGUMENT : ENDPOINT_OK;
}

enum micros_endpoint_error
privilege_profile_allows_kernel_operation(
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
        ? ENDPOINT_OK
        : ENDPOINT_ERROR_UNAUTHORIZED;
}
