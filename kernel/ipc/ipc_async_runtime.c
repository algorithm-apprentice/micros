#include "kernel/ipc/ipc_async_runtime.h"

#include "kernel/ipc/ipc_filter_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"

static struct micros_ipc_async_registry authoritative_async_registry;
static bool async_runtime_ready;

void micros_ipc_async_runtime_initialize(void)
{
    micros_ipc_async_registry_initialize(&authoritative_async_registry);
    async_runtime_ready = true;
}

const struct micros_ipc_async_registry *micros_ipc_async_runtime_registry(void)
{
    return async_runtime_ready ? &authoritative_async_registry : NULL;
}

struct micros_ipc_async_registry *
micros_ipc_async_runtime_authoritative_registry(void)
{
    return async_runtime_ready ? &authoritative_async_registry : NULL;
}

bool micros_ipc_async_runtime_validate(void)
{
    if (!async_runtime_ready) {
        return false;
    }
    return micros_ipc_async_registry_validate_with_filter(
        &authoritative_async_registry,
        micros_ipc_filter_runtime_registry(),
        micros_ipc_runtime_registry(),
        micros_kernel_object_runtime_registry()
    );
}

bool micros_ipc_async_runtime_close_endpoint(micros_endpoint_t endpoint)
{
    if (!async_runtime_ready) {
        return true;
    }
    return micros_ipc_async_close_endpoint(&authoritative_async_registry, endpoint);
}
