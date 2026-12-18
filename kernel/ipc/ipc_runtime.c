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
static struct micros_ipc_async_registry authoritative_async_registry;
static struct micros_ipc_filter_registry authoritative_filter_registry;
static bool runtime_ready;
static bool async_runtime_ready;
static bool filter_runtime_ready;

enum micros_endpoint_error micros_ipc_runtime_initialize(
    const struct micros_privilege_profile *profiles,
    size_t profile_count
)
{
    enum micros_endpoint_error error;
    uintptr_t saved_status = riscv_irq_save();

    if (runtime_ready) {
        error = MICROS_ENDPOINT_ERROR_ALREADY_INITIALIZED;
        goto done;
    }
    if (micros_kernel_object_runtime_registry() == NULL) {
        error = MICROS_ENDPOINT_ERROR_NOT_INITIALIZED;
        goto done;
    }
    error = micros_endpoint_registry_initialize(
        &authoritative_registry,
        profiles,
        profile_count
    );
    if (error != MICROS_ENDPOINT_OK) {
        goto done;
    }
    micros_ipc_async_runtime_initialize();
    micros_ipc_filter_runtime_initialize();
    runtime_ready = true;

done:
    riscv_irq_restore(saved_status);
    return error;
}

const struct micros_endpoint_registry *micros_ipc_runtime_registry(void)
{
    return runtime_ready ? &authoritative_registry : NULL;
}

struct micros_endpoint_registry *micros_ipc_runtime_authoritative_registry(void)
{
    return runtime_ready ? &authoritative_registry : NULL;
}

enum micros_endpoint_error micros_ipc_runtime_validate(void)
{
#if defined(MICROS_BUILD_IPC_SYSCALL_TEST) || defined(MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS)
    MICROS_TEST_WORK_HIT("ipc01-target-runtime", MICROS_WORK_OWNER_KERNEL_IPC,
                         MICROS_WORK_KIND_COMPLETE_VALIDATOR_CALL, 1);
#endif
    const struct micros_kernel_objects *objects;
    enum micros_endpoint_error error;
    uintptr_t saved_status = riscv_irq_save();

    if (!runtime_ready) {
        error = MICROS_ENDPOINT_ERROR_NOT_INITIALIZED;
        goto done;
    }
    objects = micros_kernel_object_runtime_registry();
    if (objects == NULL) {
        error = MICROS_ENDPOINT_ERROR_INVARIANT;
        goto done;
    }
    error = micros_endpoint_registry_validate_objects_with_filter(
        &authoritative_registry,
        objects,
        micros_ipc_filter_endpoint_predicate,
        micros_ipc_filter_runtime_registry()
    );
    if (error == MICROS_ENDPOINT_OK
        && (!micros_ipc_async_runtime_validate() || !micros_ipc_filter_runtime_validate())) {
        error = MICROS_ENDPOINT_ERROR_INVARIANT;
    }

done:
    riscv_irq_restore(saved_status);
    return error;
}

/* ---- Async IPC runtime singleton ---- */

void micros_ipc_async_runtime_initialize(void)
{
    micros_ipc_async_registry_initialize(&authoritative_async_registry);
    async_runtime_ready = true;
}

const struct micros_ipc_async_registry *micros_ipc_async_runtime_registry(void)
{
    return async_runtime_ready ? &authoritative_async_registry : NULL;
}

struct micros_ipc_async_registry *micros_ipc_async_runtime_authoritative_registry(void)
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

/* ---- IPC filter / alarm runtime singleton ---- */

void micros_ipc_filter_runtime_initialize(void)
{
    micros_ipc_filter_registry_initialize(&authoritative_filter_registry);
    micros_ipc_filter_bind_runtime_registry(&authoritative_filter_registry);
    micros_endpoint_bind_runtime_message_filter(
        micros_ipc_filter_endpoint_predicate,
        &authoritative_filter_registry
    );
    filter_runtime_ready = true;
}

const struct micros_ipc_filter_registry *micros_ipc_filter_runtime_registry(void)
{
    return filter_runtime_ready ? &authoritative_filter_registry : NULL;
}

struct micros_ipc_filter_registry *micros_ipc_filter_runtime_authoritative_registry(void)
{
    return filter_runtime_ready ? &authoritative_filter_registry : NULL;
}

bool micros_ipc_filter_runtime_validate(void)
{
    if (!filter_runtime_ready) {
        return false;
    }
    return micros_ipc_filter_registry_validate(
        &authoritative_filter_registry,
        micros_ipc_runtime_registry(),
        micros_kernel_object_runtime_registry()
    );
}

bool micros_ipc_filter_runtime_close_endpoint(micros_endpoint_t endpoint)
{
    if (!filter_runtime_ready) {
        return true;
    }
    return micros_ipc_filter_close_endpoint(&authoritative_filter_registry, endpoint);
}

void micros_ipc_filter_runtime_check_alarms(uint64_t now_counter)
{
    struct micros_endpoint_registry *registry;
    struct micros_kernel_objects *objects;
    uint64_t rq_mask;

    if (!filter_runtime_ready || authoritative_filter_registry.armed_bitmap == 0U) {
        return;
    }
    registry = micros_ipc_runtime_authoritative_registry();
    objects = micros_kernel_object_runtime_authoritative_registry();
    if (registry == NULL || objects == NULL) {
        return;
    }
    rq_mask = micros_smp_online_slot_mask();
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_rq_lock_mask(rq_mask);
    (void)micros_ipc_filter_check_alarms(
        &authoritative_filter_registry, registry, objects, now_counter
    );
    micros_smp_rq_unlock_mask(rq_mask);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
}
