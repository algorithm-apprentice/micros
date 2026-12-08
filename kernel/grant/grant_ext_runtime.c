#include "kernel/grant/grant_ext_runtime.h"

#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"

static struct micros_grant_ext_registry authoritative_ext_registry;
static bool ext_runtime_ready;

void micros_grant_ext_runtime_initialize(void)
{
    micros_grant_ext_registry_initialize(&authoritative_ext_registry);
    ext_runtime_ready = true;
}

const struct micros_grant_ext_registry *
micros_grant_ext_runtime_registry(void)
{
    return ext_runtime_ready ? &authoritative_ext_registry : NULL;
}

struct micros_grant_ext_registry *
micros_grant_ext_runtime_authoritative_registry(void)
{
    return ext_runtime_ready ? &authoritative_ext_registry : NULL;
}

bool micros_grant_ext_runtime_validate(void)
{
    if (!ext_runtime_ready) {
        return false;
    }
    return micros_grant_ext_registry_validate(
        &authoritative_ext_registry,
        micros_ipc_runtime_registry(),
        micros_kernel_object_runtime_registry()
    );
}

bool micros_grant_ext_runtime_close_endpoint(micros_endpoint_t endpoint)
{
    if (!ext_runtime_ready) {
        return true;
    }
    return micros_grant_ext_close_endpoint(&authoritative_ext_registry, endpoint);
}
