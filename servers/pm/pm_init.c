#include "servers/pm/pm_service_internal.h"

#include "lib/spawn/spawn_request.h"

bool pm_service_build_production_init_request(
    uint8_t *bytes,
    size_t capacity,
    size_t *request_size
)
{
    static const char *const arguments[] = {"init"};
    static const char *const environment[] = {
        "PATH=/bin:/sbin",
    };

    return micros_spawn_request_build(
        bytes,
        capacity,
        "/sbin/init",
        arguments,
        1,
        environment,
        1,
        NULL,
        0,
        request_size
    ) == MICROS_SPAWN_REQUEST_BUILD_OK;
}

void pm_service_start_production_init(
    struct pm_service_context *context
)
{
    struct micros_pm_coordinator_child child;
    size_t request_size;

    if (
        context == NULL
        || context->coordinator_mode
            != PM_SERVICE_COORDINATOR_READY
        || !context->process_table.runtime_enabled
        || context->process_table.init_attempted
        || !pm_service_build_production_init_request(
            context->coordinator.request_bytes,
            sizeof(context->coordinator.request_bytes),
            &request_size
        )
        || micros_pm_coordinator_spawn_init(
            &context->coordinator,
            pm_service_backend_get(),
            context,
            context->coordinator.request_bytes,
            request_size,
            &child
        ) != MICROS_PM_COORDINATOR_OK
        || child.pid != 1
    ) {
        __builtin_trap();
    }
}
