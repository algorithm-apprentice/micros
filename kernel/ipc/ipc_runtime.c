#include "micros/ipc_runtime.h"
#include "micros/work_observation.h"

#include <stdbool.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "kernel/ipc/ipc_async_runtime.h"
#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/kernel_object_runtime.h"

static struct micros_endpoint_registry authoritative_registry;
static struct ipc_async_registry authoritative_async_registry;
static struct ipc_filter_registry authoritative_filter_registry;
static bool runtime_ready;
static bool async_runtime_ready;
static bool filter_runtime_ready;

enum micros_endpoint_error ipc_runtime_initialize(
    const struct micros_privilege_profile *profiles,
    size_t profile_count
)
{
    enum micros_endpoint_error error;
    uintptr_t saved_status = riscv_irq_save();

    if (runtime_ready) {
        error = ENDPOINT_ERROR_ALREADY_INITIALIZED;
        goto done;
    }
    if (kernel_object_runtime_registry() == NULL) {
        error = ENDPOINT_ERROR_NOT_INITIALIZED;
        goto done;
    }
    error = endpoint_registry_initialize(
        &authoritative_registry,
        profiles,
        profile_count
    );
    if (error != ENDPOINT_OK) {
        goto done;
    }
    ipc_async_runtime_initialize();
    ipc_filter_runtime_initialize();
    runtime_ready = true;

done:
    riscv_irq_restore(saved_status);
    return error;
}

const struct micros_endpoint_registry *ipc_runtime_registry(void)
{
    return runtime_ready ? &authoritative_registry : NULL;
}

struct micros_endpoint_registry *ipc_runtime_authoritative_registry(void)
{
    return runtime_ready ? &authoritative_registry : NULL;
}

enum micros_endpoint_error ipc_runtime_validate(void)
{
#if defined(MICROS_BUILD_IPC_SYSCALL_TEST) || defined(MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS)
    MICROS_TEST_WORK_HIT("ipc01-target-runtime", MICROS_WORK_OWNER_KERNEL_IPC,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    const struct micros_kernel_objects *objects;
    enum micros_endpoint_error error;
    uintptr_t saved_status = riscv_irq_save();

    if (!runtime_ready) {
        error = ENDPOINT_ERROR_NOT_INITIALIZED;
        goto done;
    }
    objects = kernel_object_runtime_registry();
    if (objects == NULL) {
        error = ENDPOINT_ERROR_INVARIANT;
        goto done;
    }
    error = endpoint_registry_validate_objects_with_filter(
        &authoritative_registry,
        objects,
        ipc_filter_endpoint_predicate,
        ipc_filter_runtime_registry()
    );
    if (error == ENDPOINT_OK
        && (!ipc_async_runtime_validate() || !ipc_filter_runtime_validate())) {
        error = ENDPOINT_ERROR_INVARIANT;
    }

done:
    riscv_irq_restore(saved_status);
    return error;
}

/* ---- Async IPC runtime singleton ---- */

void ipc_async_runtime_initialize(void)
{
    ipc_async_registry_initialize(&authoritative_async_registry);
    async_runtime_ready = true;
}

const struct ipc_async_registry *ipc_async_runtime_registry(void)
{
    return async_runtime_ready ? &authoritative_async_registry : NULL;
}

struct ipc_async_registry *ipc_async_runtime_authoritative_registry(void)
{
    return async_runtime_ready ? &authoritative_async_registry : NULL;
}

bool ipc_async_runtime_validate(void)
{
    if (!async_runtime_ready) {
        return false;
    }
    return ipc_async_registry_validate_with_filter(
        &authoritative_async_registry,
        ipc_filter_runtime_registry(),
        ipc_runtime_registry(),
        kernel_object_runtime_registry()
    );
}

bool ipc_async_runtime_close_endpoint(endpoint_t endpoint)
{
    if (!async_runtime_ready) {
        return true;
    }
    return ipc_async_close_endpoint(&authoritative_async_registry, endpoint);
}

/* ---- IPC filter / alarm runtime singleton ---- */

void ipc_filter_runtime_initialize(void)
{
    ipc_filter_registry_initialize(&authoritative_filter_registry);
    ipc_filter_bind_runtime_registry(&authoritative_filter_registry);
    endpoint_bind_runtime_message_filter(
        ipc_filter_endpoint_predicate,
        &authoritative_filter_registry
    );
    filter_runtime_ready = true;
}

const struct ipc_filter_registry *ipc_filter_runtime_registry(void)
{
    return filter_runtime_ready ? &authoritative_filter_registry : NULL;
}

struct ipc_filter_registry *ipc_filter_runtime_authoritative_registry(void)
{
    return filter_runtime_ready ? &authoritative_filter_registry : NULL;
}

bool ipc_filter_runtime_validate(void)
{
    if (!filter_runtime_ready) {
        return false;
    }
    return ipc_filter_registry_validate(
        &authoritative_filter_registry,
        ipc_runtime_registry(),
        kernel_object_runtime_registry()
    );
}

bool ipc_filter_runtime_close_endpoint(endpoint_t endpoint)
{
    if (!filter_runtime_ready) {
        return true;
    }
    return ipc_filter_close_endpoint(&authoritative_filter_registry, endpoint);
}

void ipc_filter_runtime_check_alarms(uint64_t now_counter)
{
    struct micros_endpoint_registry *registry;
    struct micros_kernel_objects *objects;
    uint64_t rq_mask;

    if (!filter_runtime_ready || authoritative_filter_registry.armed_bitmap == 0U) {
        return;
    }
    registry = ipc_runtime_authoritative_registry();
    objects = kernel_object_runtime_authoritative_registry();
    if (registry == NULL || objects == NULL) {
        return;
    }
    rq_mask = micros_smp_online_slot_mask();
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    smp_rq_lock_mask(rq_mask);
    (void)ipc_filter_check_alarms(
        &authoritative_filter_registry, registry, objects, now_counter
    );
    smp_rq_unlock_mask(rq_mask);
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
}
