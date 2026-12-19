#include "micros/grant_runtime.h"
#include "micros/work_observation.h"

#include <stdbool.h>
#include <stddef.h>

#include "arch/riscv64/interrupt.h"
#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"

static struct micros_grant_registry authoritative_registry;
static struct grant_ext_registry authoritative_ext_registry;
static bool runtime_ready;
static bool ext_runtime_ready;

enum micros_grant_error grant_runtime_initialize(void)
{
    enum micros_grant_error error;
    uintptr_t saved_status = riscv_irq_save();

    if (runtime_ready) {
        error = GRANT_ERROR_ALREADY_INITIALIZED;
        goto done;
    }
    if (ipc_runtime_registry() == NULL || kernel_object_runtime_registry() == NULL) {
        error = GRANT_ERROR_NOT_INITIALIZED;
        goto done;
    }
    error = grant_registry_initialize(&authoritative_registry);
    if (error != GRANT_OK) {
        goto done;
    }
    grant_ext_runtime_initialize();
    runtime_ready = true;

done:
    riscv_irq_restore(saved_status);
    return error;
}

const struct micros_grant_registry *grant_runtime_registry(void)
{
    return runtime_ready ? &authoritative_registry : NULL;
}

struct micros_grant_registry *grant_runtime_authoritative_registry(void)
{
    return runtime_ready ? &authoritative_registry : NULL;
}

enum micros_grant_error grant_runtime_validate(void)
{
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    MICROS_TEST_WORK_HIT("boot02-grant-runtime", MICROS_WORK_OWNER_KERNEL_GRANT,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    const struct micros_endpoint_registry *endpoint_registry;
    const struct micros_kernel_objects *objects;
    enum micros_grant_error error;
    uintptr_t saved_status = riscv_irq_save();

    if (!runtime_ready) {
        error = GRANT_ERROR_NOT_INITIALIZED;
        goto done;
    }
    endpoint_registry = ipc_runtime_registry();
    objects = kernel_object_runtime_registry();
    if (endpoint_registry == NULL || objects == NULL) {
        error = GRANT_ERROR_INVARIANT;
        goto done;
    }
    error = grant_registry_validate(&authoritative_registry, endpoint_registry, objects);
    if (error == GRANT_OK && !grant_ext_runtime_validate()) {
        error = GRANT_ERROR_INVARIANT;
    }

done:
    riscv_irq_restore(saved_status);
    return error;
}

void grant_ext_runtime_initialize(void)
{
    grant_ext_registry_initialize(&authoritative_ext_registry);
    ext_runtime_ready = true;
}

const struct grant_ext_registry *grant_ext_runtime_registry(void)
{
    return ext_runtime_ready ? &authoritative_ext_registry : NULL;
}

struct grant_ext_registry *grant_ext_runtime_authoritative_registry(void)
{
    return ext_runtime_ready ? &authoritative_ext_registry : NULL;
}

bool grant_ext_runtime_validate(void)
{
    if (!ext_runtime_ready) {
        return false;
    }
    return grant_ext_registry_validate(
        &authoritative_ext_registry,
        ipc_runtime_registry(),
        kernel_object_runtime_registry()
    );
}

bool grant_ext_runtime_close_endpoint(endpoint_t endpoint)
{
    if (!ext_runtime_ready) {
        return true;
    }
    return grant_ext_close_endpoint(&authoritative_ext_registry, endpoint);
}
