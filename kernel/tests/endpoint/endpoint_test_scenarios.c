#include "kernel/tests/endpoint/endpoint_test_internal.h"

#include "micros/grant_runtime.h"
#include "micros/ipc_core.h"
#include "micros/user_address_space.h"

bool endpoint_qemu_require_held_owners(struct endpoint_qemu_work *work)
{
    if (
        thread_release(work->objects, work->threads[0])
            != KERNEL_OBJECT_OK
        || process_release(work->objects, work->processes[0])
            != KERNEL_OBJECT_ERROR_STATE
        || thread_create(
            work->objects,
            work->processes[0],
            &work->threads[0]
        ) != KERNEL_OBJECT_OK
    ) {
        return false;
    }
    return true;
}

bool endpoint_qemu_publish_and_check_authority(struct endpoint_qemu_work *work)
{
    work->record = (const struct endpoint_record *)(uintptr_t)1;
    if (
        endpoint_resolve_active(
            work->registry,
            work->objects,
            work->endpoints[0],
            &work->record
        ) != ENDPOINT_ERROR_STATE
        || work->record
            != (const struct endpoint_record *)(uintptr_t)1
        || endpoint_install_profile(
            work->registry,
            work->objects,
            work->processes[0],
            1
        ) != ENDPOINT_OK
        || endpoint_install_profile(
            work->registry,
            work->objects,
            work->processes[1],
            2
        ) != ENDPOINT_OK
        || endpoint_activate(
            work->registry,
            work->objects,
            work->endpoints[0]
        ) != ENDPOINT_OK
        || endpoint_activate(
            work->registry,
            work->objects,
            work->endpoints[1]
        ) != ENDPOINT_OK
        || endpoint_authorize_target(
            work->registry,
            work->objects,
            work->endpoints[0],
            MICROS_PRIVILEGE_OPERATION_CALL,
            work->endpoints[1]
        ) != ENDPOINT_OK
        || endpoint_authorize_target(
            work->registry,
            work->objects,
            work->endpoints[0],
            MICROS_PRIVILEGE_OPERATION_SEND,
            work->endpoints[1]
        ) != ENDPOINT_ERROR_UNAUTHORIZED
        || endpoint_authorize_target(
            work->registry,
            work->objects,
            work->endpoints[0],
            MICROS_PRIVILEGE_OPERATION_NOTIFY,
            work->endpoints[0]
        ) != ENDPOINT_OK
        || endpoint_authorize_target(
            work->registry,
            work->objects,
            work->endpoints[0],
            MICROS_PRIVILEGE_OPERATION_NOTIFY,
            work->endpoints[1]
        ) != ENDPOINT_ERROR_UNAUTHORIZED
        || endpoint_authorize_target(
            work->registry,
            work->objects,
            work->endpoints[1],
            MICROS_PRIVILEGE_OPERATION_SEND,
            work->endpoints[0]
        ) != ENDPOINT_OK
        || endpoint_authorize_target(
            work->registry,
            work->objects,
            work->endpoints[1],
            MICROS_PRIVILEGE_OPERATION_CALL,
            work->endpoints[0]
        ) != ENDPOINT_ERROR_UNAUTHORIZED
        || endpoint_authorize_target(
            work->registry,
            work->objects,
            work->endpoints[1],
            MICROS_PRIVILEGE_OPERATION_NOTIFY,
            work->endpoints[0]
        ) != ENDPOINT_ERROR_UNAUTHORIZED
        || endpoint_authorize_target(
            work->registry,
            work->objects,
            work->endpoints[1],
            MICROS_PRIVILEGE_OPERATION_NOTIFY,
            work->endpoints[1]
        ) != ENDPOINT_OK
        || process_release(work->objects, work->processes[0])
            != KERNEL_OBJECT_ERROR_STATE
    ) {
        return false;
    }
    return true;
}

bool endpoint_qemu_prepare_grant_cancellation(struct endpoint_qemu_work *work)
{
    if (
        micros_grant_create(
            work->grant_registry,
            work->registry,
            work->objects,
            work->processes[0],
            work->endpoints[1],
            MICROS_USER_VIRTUAL_BASE + UINT64_C(0x1000),
            128,
            GRANT_PERMISSION_READ,
            &work->read_grant
        ) != GRANT_OK
        || micros_grant_create(
            work->grant_registry,
            work->registry,
            work->objects,
            work->processes[1],
            work->endpoints[0],
            MICROS_USER_VIRTUAL_BASE + UINT64_C(0x2000),
            128,
            GRANT_PERMISSION_WRITE,
            &work->write_grant
        ) != GRANT_OK
        || micros_grant_create(
            work->grant_registry,
            work->registry,
            work->objects,
            work->processes[0],
            work->endpoints[1],
            MICROS_USER_VIRTUAL_BASE + UINT64_C(0x3000),
            64,
            GRANT_PERMISSION_READ
                | GRANT_PERMISSION_WRITE,
            &work->revoked_grant
        ) != GRANT_OK
        || grant_inspect(
            work->grant_registry,
            work->registry,
            work->objects,
            work->processes[0],
            work->revoked_grant,
            &work->grant_record
        ) != GRANT_OK
        || work->grant_record.permissions
            != (
                GRANT_PERMISSION_READ
                | GRANT_PERMISSION_WRITE
            )
        || grant_inspect(
            work->grant_registry,
            work->registry,
            work->objects,
            work->processes[1],
            work->revoked_grant,
            &work->grant_record
        ) != GRANT_ERROR_UNAUTHORIZED
        || micros_grant_revoke(
            work->grant_registry,
            work->registry,
            work->objects,
            work->processes[0],
            work->revoked_grant
        ) != GRANT_OK
        || grant_inspect(
            work->grant_registry,
            work->registry,
            work->objects,
            work->processes[0],
            work->revoked_grant,
            &work->grant_record
        ) != GRANT_ERROR_STALE_GRANT
        || grant_runtime_validate() != GRANT_OK
        || grant_prepare_endpoint_cancel(
            work->grant_registry,
            work->registry,
            work->objects,
            work->endpoints[0],
            &work->cancel_plan
        ) != GRANT_OK
    ) {
        return false;
    }
    return true;
}

bool endpoint_qemu_close_commit_and_reuse(struct endpoint_qemu_work *work)
{
    if (
        ipc_endpoint_close(
            work->registry,
            work->objects,
            work->endpoints[0]
        ) != IPC_OK
        || grant_commit_endpoint_cancel(
            work->grant_registry,
            &work->cancel_plan
        ) != GRANT_OK
        || work->grant_registry->active_count != 0
        || grant_inspect(
            work->grant_registry,
            work->registry,
            work->objects,
            work->processes[1],
            work->write_grant,
            &work->grant_record
        ) != GRANT_ERROR_STALE_GRANT
        || grant_runtime_validate() != GRANT_OK
        || thread_release(work->objects, work->threads[0])
            != KERNEL_OBJECT_OK
        || process_release(work->objects, work->processes[0])
            != KERNEL_OBJECT_OK
        || process_create(work->objects, &work->replacement_process)
            != KERNEL_OBJECT_OK
        || work->replacement_process.slot != work->processes[0].slot
        || work->replacement_process.generation
            != work->processes[0].generation + 1
        || thread_create(
            work->objects,
            work->replacement_process,
            &work->replacement_thread
        ) != KERNEL_OBJECT_OK
        || endpoint_reserve(
            work->registry,
            work->objects,
            work->replacement_process,
            &work->replacement_endpoint
        ) != ENDPOINT_OK
        || endpoint_install_profile(
            work->registry,
            work->objects,
            work->replacement_process,
            1
        ) != ENDPOINT_OK
        || endpoint_activate(
            work->registry,
            work->objects,
            work->replacement_endpoint
        ) != ENDPOINT_OK
    ) {
        return false;
    }
    return true;
}

bool endpoint_qemu_reject_stale_and_cleanup(struct endpoint_qemu_work *work)
{
    work->record = (const struct endpoint_record *)(uintptr_t)1;
    if (
        work->replacement_endpoint == work->endpoints[0]
        || endpoint_resolve_internal(
            work->registry,
            work->objects,
            work->endpoints[0],
            &work->record
        ) != ENDPOINT_ERROR_STALE
        || work->record
            != (const struct endpoint_record *)(uintptr_t)1
        || grant_inspect(
            work->grant_registry,
            work->registry,
            work->objects,
            work->replacement_process,
            work->read_grant,
            &work->grant_record
        ) != GRANT_ERROR_STALE_GRANT
        || micros_endpoint_close(
            work->registry,
            work->objects,
            work->replacement_endpoint
        ) != ENDPOINT_OK
        || micros_endpoint_close(
            work->registry,
            work->objects,
            work->endpoints[1]
        ) != ENDPOINT_OK
        || thread_release(work->objects, work->replacement_thread)
            != KERNEL_OBJECT_OK
        || process_release(work->objects, work->replacement_process)
            != KERNEL_OBJECT_OK
        || thread_release(work->objects, work->threads[1])
            != KERNEL_OBJECT_OK
        || process_release(work->objects, work->processes[1])
            != KERNEL_OBJECT_OK
        || work->objects->live_process_count != work->baseline_processes
        || work->objects->live_thread_count != work->baseline_threads
        || work->objects->registered_hart_count != work->baseline_harts
        || endpoint_registry_validate_objects(
            work->registry,
            work->objects
        ) != ENDPOINT_OK
        || grant_runtime_validate() != GRANT_OK
    ) {
        return false;
    }
    return true;
}
