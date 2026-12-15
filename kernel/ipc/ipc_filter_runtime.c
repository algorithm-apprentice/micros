#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/smp/smp_runtime.h"

#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"

static struct micros_ipc_filter_registry authoritative_filter_registry;
static bool filter_runtime_ready;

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

const struct micros_ipc_filter_registry *
micros_ipc_filter_runtime_registry(void)
{
    return filter_runtime_ready ? &authoritative_filter_registry : NULL;
}

struct micros_ipc_filter_registry *
micros_ipc_filter_runtime_authoritative_registry(void)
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
    return micros_ipc_filter_close_endpoint(
        &authoritative_filter_registry, endpoint
    );
}

void micros_ipc_filter_runtime_check_alarms(uint64_t now_counter)
{
    struct micros_endpoint_registry *registry;
    struct micros_kernel_objects *objects;

    if (!filter_runtime_ready || authoritative_filter_registry.armed_bitmap == 0) {
        return;
    }
    registry = micros_ipc_runtime_authoritative_registry();
    objects = micros_kernel_object_runtime_authoritative_registry();
    if (registry == NULL || objects == NULL) {
        return;
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_rq_lock_mask(rq_mask);
        (void)micros_ipc_filter_check_alarms(
            &authoritative_filter_registry, registry, objects, now_counter
        );
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
}
