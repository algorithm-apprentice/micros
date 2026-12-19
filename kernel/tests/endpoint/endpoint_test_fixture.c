#include "kernel/tests/endpoint/endpoint_test_internal.h"

#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "micros/kernel_object_runtime.h"

static const struct micros_privilege_profile profiles[2] = {
    {
        .id = 1,
        .name = "CLIENT",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .call_targets = UINT32_C(1) << 2,
        .notify_targets = UINT32_C(1) << 1,
    },
    {
        .id = 2,
        .name = "SERVER",
        .operations =
            MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_SEND
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_NOTIFY,
        .send_targets = UINT32_C(1) << 1,
        .notify_targets = UINT32_C(1) << 2,
    },
};
static const struct micros_privilege_profile invalid_profile = {
    .id = 0,
    .name = "INVALID",
};

bool endpoint_qemu_capture_baseline(struct endpoint_qemu_work *work)
{
    work->objects = kernel_object_runtime_test_registry();
    if (work->objects == NULL) {
        return false;
    }
    work->baseline_processes = work->objects->live_process_count;
    work->baseline_threads = work->objects->live_thread_count;
    work->baseline_harts = work->objects->registered_hart_count;
    return true;
}

bool endpoint_qemu_initialize_runtimes(struct endpoint_qemu_work *work)
{
    if (
        work->baseline_processes != 0
        || work->baseline_threads != 0
        || work->baseline_harts != 1
        || ipc_runtime_registry() != NULL
        || ipc_runtime_authoritative_registry() != NULL
        || grant_runtime_registry() != NULL
        || grant_runtime_authoritative_registry() != NULL
        || grant_runtime_validate()
            != GRANT_ERROR_NOT_INITIALIZED
        || grant_runtime_initialize()
            != GRANT_ERROR_NOT_INITIALIZED
        || grant_runtime_registry() != NULL
        || grant_runtime_authoritative_registry() != NULL
        || ipc_runtime_validate()
            != ENDPOINT_ERROR_NOT_INITIALIZED
        || ipc_runtime_initialize(&invalid_profile, 1)
            != ENDPOINT_ERROR_PROFILE
        || ipc_runtime_registry() != NULL
        || ipc_runtime_authoritative_registry() != NULL
        || ipc_runtime_initialize(
            profiles,
            sizeof(profiles) / sizeof(profiles[0])
        ) != ENDPOINT_OK
        || grant_runtime_initialize() != GRANT_OK
        || grant_runtime_initialize()
            != GRANT_ERROR_ALREADY_INITIALIZED
        || ipc_runtime_initialize(
            profiles,
            sizeof(profiles) / sizeof(profiles[0])
        ) != ENDPOINT_ERROR_ALREADY_INITIALIZED
        || (
            work->registry =
                ipc_runtime_authoritative_registry()
        ) == NULL
        || (
            work->grant_registry =
                grant_runtime_authoritative_registry()
        ) == NULL
        || ipc_runtime_validate() != ENDPOINT_OK
        || grant_runtime_validate() != GRANT_OK
    ) {
        return false;
    }
    return true;
}

bool endpoint_qemu_reserve_clients(struct endpoint_qemu_work *work)
{
    if (
        process_create(work->objects, &work->processes[0])
            != KERNEL_OBJECT_OK
        || thread_create(
            work->objects,
            work->processes[0],
            &work->threads[0]
        ) != KERNEL_OBJECT_OK
        || process_create(work->objects, &work->processes[1])
            != KERNEL_OBJECT_OK
        || thread_create(
            work->objects,
            work->processes[1],
            &work->threads[1]
        ) != KERNEL_OBJECT_OK
        || endpoint_reserve(
            work->registry,
            work->objects,
            work->processes[0],
            &work->endpoints[0]
        ) != ENDPOINT_OK
        || endpoint_reserve(
            work->registry,
            work->objects,
            work->processes[1],
            &work->endpoints[1]
        ) != ENDPOINT_OK
    ) {
        return false;
    }
    return true;
}
