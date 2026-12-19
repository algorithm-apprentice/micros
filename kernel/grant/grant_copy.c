#include "micros/grant_copy.h"

#include "kernel/grant/grant_copy_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "kernel/memory/user_address_space_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "lib/runtime/memory.h"
#include "micros/device_control.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

_Static_assert(
    GRANT_COPY_MAX == SV39_PAGE_SIZE,
    "grant copy maximum must remain one page"
);

static enum micros_grant_error grant_copy_map_address_error(
    enum user_address_space_error error
)
{
    switch (error) {
    case USER_ADDRESS_SPACE_OK:
        return GRANT_OK;
    case USER_ADDRESS_SPACE_ERROR_RANGE:
    case USER_ADDRESS_SPACE_ERROR_NOT_MAPPED:
    case USER_ADDRESS_SPACE_ERROR_PERMISSION:
        return GRANT_ERROR_FAULT;
    case USER_ADDRESS_SPACE_ERROR_PHASE:
        return GRANT_ERROR_PHASE;
    default:
        return GRANT_ERROR_INVARIANT;
    }
}

enum micros_grant_error grant_copy_plan_range(
    struct micros_process_handle process,
    uintptr_t address,
    size_t length,
    uint32_t required_permission,
    const struct tty_device_authority *device_authority,
    struct grant_copy_range_plan *plan
)
{
    struct grant_copy_range_plan candidate;
    uintptr_t current = address;
    size_t remaining = length;
    bool device_fault = false;

    (void)micros_runtime_memset(&candidate, 0, sizeof(candidate));
    while (remaining != 0U) {
        uint64_t physical_address;
        uint32_t permissions;
        size_t contiguous;
        size_t chunk_length;
        enum user_address_space_error address_error;

        if ((uint64_t)current >= DEVICE_MMIO_VA_BASE
            && (uint64_t)current < DEVICE_MMIO_VA_END) {
            return GRANT_ERROR_FAULT;
        }
        if (device_authority != NULL
            && tty_device_range_intersects(device_authority, process, current, 1U)) {
            address_error = user_address_space_validate_tty_uart_mapping(
                process, device_authority->root_physical_address
            );
            if (address_error == USER_ADDRESS_SPACE_ERROR_PHASE) {
                return GRANT_ERROR_PHASE;
            }
            if (address_error != USER_ADDRESS_SPACE_OK) {
                return GRANT_ERROR_INVARIANT;
            }
            chunk_length = ((uintptr_t)MICROS_TTY_UART_VIRTUAL_BASE + MICROS_TTY_UART_MAPPED_LENGTH)
                - current;
            if (chunk_length > remaining) {
                chunk_length = remaining;
            }
            current += chunk_length;
            remaining -= chunk_length;
            device_fault = true;
            continue;
        }
        if (candidate.chunk_count >= 2U) {
            return GRANT_ERROR_INVARIANT;
        }
        address_error = user_address_space_translate(
            process, current, &physical_address, &permissions, &contiguous
        );
        if (address_error != USER_ADDRESS_SPACE_OK) {
            return grant_copy_map_address_error(address_error);
        }
        if ((permissions & required_permission) == 0U) {
            return GRANT_ERROR_FAULT;
        }
        chunk_length = contiguous < remaining ? contiguous : remaining;
        candidate.chunks[candidate.chunk_count].physical_address = physical_address;
        candidate.chunks[candidate.chunk_count].length = chunk_length;
        ++candidate.chunk_count;
        current += chunk_length;
        remaining -= chunk_length;
    }
    if (device_fault) {
        return GRANT_ERROR_FAULT;
    }
    (void)micros_runtime_memcpy(plan, &candidate, sizeof(*plan));
    return GRANT_OK;
}

struct grant_copy_execution {
    const struct micros_frame_ownership *ledger;
    struct grant_copy_authority authority;
    struct grant_copy_range_plan remote_plan;
    struct grant_copy_range_plan local_plan;
    struct tty_device_authority device_authority;
    const struct grant_copy_range_plan *source_plan;
    const struct grant_copy_range_plan *destination_plan;
    enum micros_grant_error remote_error;
    enum micros_grant_error local_error;
    enum micros_grant_error error;
    enum tty_device_authority_status device_status;
};

static bool grant_copy_local_range_is_valid(
    uintptr_t local_address,
    size_t length
)
{
    if (
        length != 0
        && (
            local_address == 0
            || local_address < MICROS_USER_VIRTUAL_BASE
            || local_address >= USER_VIRTUAL_END
            || UINTPTR_MAX - local_address < length
            || length > USER_VIRTUAL_END - local_address
        )
    ) {
        return false;
    }
    return true;
}

static bool grant_copy_prepare_participant_plans(
    struct grant_copy_execution *work,
    uintptr_t local_address,
    size_t length,
    uint32_t required_permission
)
{
    work->remote_error = grant_copy_plan_range(
        work->authority.grantor,
        work->authority.remote_address,
        length,
        required_permission == GRANT_PERMISSION_READ
            ? SV39_PERMISSION_READ
            : SV39_PERMISSION_WRITE,
        work->device_status == TTY_DEVICE_AUTHORITY_ACTIVE
            ? &work->device_authority
            : NULL,
        &work->remote_plan
    );
    work->local_error = grant_copy_plan_range(
        work->authority.grantee,
        local_address,
        length,
        required_permission == GRANT_PERMISSION_READ
            ? SV39_PERMISSION_WRITE
            : SV39_PERMISSION_READ,
        work->device_status == TTY_DEVICE_AUTHORITY_ACTIVE
            ? &work->device_authority
            : NULL,
        &work->local_plan
    );
    if (
        work->remote_error == GRANT_ERROR_INVARIANT
        || work->local_error == GRANT_ERROR_INVARIANT
    ) {
        work->error = GRANT_ERROR_INVARIANT;
        return false;
    }
    if (
        work->remote_error == GRANT_ERROR_PHASE
        || work->local_error == GRANT_ERROR_PHASE
    ) {
        work->error = GRANT_ERROR_PHASE;
        return false;
    }
    if (
        work->remote_error != GRANT_OK
        || work->local_error != GRANT_OK
    ) {
        work->error = GRANT_ERROR_FAULT;
        return false;
    }
    return true;
}

static enum micros_grant_error grant_copy_execute(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length,
    uint32_t required_permission
)
{
    struct grant_copy_execution work;
    uintptr_t saved_status;

    (void)micros_runtime_memset(&work.remote_plan, 0, sizeof(work.remote_plan));
    (void)micros_runtime_memset(&work.local_plan, 0, sizeof(work.local_plan));

    if (
        grant_registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || grantor_endpoint == ENDPOINT_NONE
        || grantor_endpoint == ENDPOINT_ANY
        || (
            required_permission != GRANT_PERMISSION_READ
            && required_permission != GRANT_PERMISSION_WRITE
        )
    ) {
        return GRANT_ERROR_ARGUMENT;
    }
    if (length > GRANT_COPY_MAX) {
        return GRANT_ERROR_RANGE;
    }
    if (!grant_copy_local_range_is_valid(local_address, length)) {
        return GRANT_ERROR_RANGE;
    }
    bool holding_locks = true;

    saved_status = riscv_irq_save();
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    work.error = grant_prepare_copy_authority(
        grant_registry,
        endpoint_registry,
        objects,
        grantee,
        grantor_endpoint,
        grant,
        grant_offset,
        length,
        required_permission,
        &work.authority
    );
    if (work.error != GRANT_OK) {
        goto done;
    }
    work.ledger = frame_ownership_runtime_ledger();
    if (work.ledger == NULL) {
        work.error = GRANT_ERROR_INVARIANT;
        goto done;
    }
    if (
        work.ledger->phase
            != FRAME_OWNERSHIP_PHASE_BOOTSTRAP
        && work.ledger->phase
            != FRAME_OWNERSHIP_PHASE_HANDED_OFF
    ) {
        work.error = GRANT_ERROR_PHASE;
        goto done;
    }
    if (length == 0) {
        work.error = GRANT_OK;
        goto done;
    }
    work.device_status =
        tty_handoff_runtime_inspect_device_binding(
            objects,
            &work.device_authority
        );
    if (
        work.device_status
            == TTY_DEVICE_AUTHORITY_INVARIANT
    ) {
        work.error = GRANT_ERROR_INVARIANT;
        goto done;
    }
    if (
        work.device_status == TTY_DEVICE_AUTHORITY_ACTIVE
        && (
            tty_device_range_intersects(
                &work.device_authority,
                work.authority.grantor,
                work.authority.remote_address,
                length
            )
            || tty_device_range_intersects(
                &work.device_authority,
                work.authority.grantee,
                local_address,
                length
            )
        )
    ) {
        /* TTY UART device-leaf validation acquires scratch MM internally and rejects with FAULT. */
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        holding_locks = false;
    } else {
        work.device_status = TTY_DEVICE_AUTHORITY_NONE;
    }

    if (!grant_copy_prepare_participant_plans(
        &work, local_address, length, required_permission
    )) {
        goto done;
    }
    if (required_permission == GRANT_PERMISSION_READ) {
        work.source_plan = &work.remote_plan;
        work.destination_plan = &work.local_plan;
    } else {
        work.source_plan = &work.local_plan;
        work.destination_plan = &work.remote_plan;
    }
    work.error = grant_copy_plan_validate(
        work.source_plan,
        work.destination_plan,
        length
    );
    if (work.error != GRANT_OK) {
        goto done;
    }
    grant_copy_commit(
        work.source_plan,
        work.destination_plan,
        length
    );

done:
    if (holding_locks) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
    }
    riscv_irq_restore(saved_status);
    return work.error;
}

struct grant_copy_validation {
    const struct micros_frame_ownership *ledger;
    struct grant_copy_authority authority;
    struct grant_copy_range_plan remote_plan;
    struct tty_device_authority device_authority;
    enum micros_grant_error error;
    enum tty_device_authority_status device_status;
};

static void grant_copy_prepare_remote_plan(
    struct grant_copy_validation *work,
    const struct micros_kernel_objects *objects,
    size_t length,
    uint32_t required_permission
)
{
    work->device_status =
        tty_handoff_runtime_inspect_device_binding(
            objects,
            &work->device_authority
        );
    if (
        work->device_status
            == TTY_DEVICE_AUTHORITY_INVARIANT
    ) {
        work->error = GRANT_ERROR_INVARIANT;
        return;
    }
    work->error = grant_copy_plan_range(
        work->authority.grantor,
        work->authority.remote_address,
        length,
        required_permission == GRANT_PERMISSION_READ
            ? SV39_PERMISSION_READ
            : SV39_PERMISSION_WRITE,
        work->device_status == TTY_DEVICE_AUTHORITY_ACTIVE
            ? &work->device_authority
            : NULL,
        &work->remote_plan
    );
}

enum micros_grant_error grant_validate_range(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission
)
{
    struct grant_copy_validation work;
    uintptr_t saved_status;

    (void)micros_runtime_memset(&work.remote_plan, 0, sizeof(work.remote_plan));

    if (
        grant_registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || grantor_endpoint == ENDPOINT_NONE
        || grantor_endpoint == ENDPOINT_ANY
        || (
            required_permission != GRANT_PERMISSION_READ
            && required_permission != GRANT_PERMISSION_WRITE
        )
    ) {
        return GRANT_ERROR_ARGUMENT;
    }
    if (length > GRANT_COPY_MAX) {
        return GRANT_ERROR_RANGE;
    }
    saved_status = riscv_irq_save();
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    work.error = grant_prepare_copy_authority(
        grant_registry,
        endpoint_registry,
        objects,
        grantee,
        grantor_endpoint,
        grant,
        grant_offset,
        length,
        required_permission,
        &work.authority
    );
    if (work.error != GRANT_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        goto done;
    }
    work.ledger = frame_ownership_runtime_ledger();
    if (work.ledger == NULL) {
        work.error = GRANT_ERROR_INVARIANT;
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        goto done;
    }
    if (
        work.ledger->phase != FRAME_OWNERSHIP_PHASE_BOOTSTRAP
        && work.ledger->phase != FRAME_OWNERSHIP_PHASE_HANDED_OFF
    ) {
        work.error = GRANT_ERROR_PHASE;
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        goto done;
    }
    if (length == 0) {
        work.error = GRANT_OK;
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        goto done;
    }
    work.device_status =
        tty_handoff_runtime_inspect_device_binding(
            objects,
            &work.device_authority
        );
    if (work.device_status == TTY_DEVICE_AUTHORITY_INVARIANT) {
        work.error = GRANT_ERROR_INVARIANT;
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        goto done;
    }
    if (
        work.device_status == TTY_DEVICE_AUTHORITY_ACTIVE
        && tty_device_range_intersects(
            &work.device_authority,
            work.authority.grantor,
            work.authority.remote_address,
            length
        )
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        grant_copy_prepare_remote_plan(
            &work, objects, length, required_permission
        );
        goto done;
    }
    work.error = grant_copy_plan_range(
        work.authority.grantor,
        work.authority.remote_address,
        length,
        required_permission == GRANT_PERMISSION_READ
            ? SV39_PERMISSION_READ
            : SV39_PERMISSION_WRITE,
        NULL,
        &work.remote_plan
    );
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);

done:
    riscv_irq_restore(saved_status);
    return work.error;
}

enum micros_grant_error micros_grant_copy_from(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length
)
{
    return grant_copy_execute(
        grant_registry,
        endpoint_registry,
        objects,
        grantee,
        grantor_endpoint,
        grant,
        grant_offset,
        local_address,
        length,
        GRANT_PERMISSION_READ
    );
}

enum micros_grant_error micros_grant_copy_to(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length
)
{
    return grant_copy_execute(
        grant_registry,
        endpoint_registry,
        objects,
        grantee,
        grantor_endpoint,
        grant,
        grant_offset,
        local_address,
        length,
        GRANT_PERMISSION_WRITE
    );
}

static bool grant_bkl_free_caller_still_eligible(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle caller_thread,
    struct micros_process_handle grantee
)
{
    const struct micros_thread *thread;
    const struct micros_process *process;

    if (
        caller_thread.generation == 0U
        || caller_thread.slot >= THREAD_CAPACITY
        || grantee.generation == 0U
        || grantee.slot >= PROCESS_CAPACITY
    ) {
        return false;
    }
    thread = &objects->threads[caller_thread.slot];
    process = &objects->processes[grantee.slot];
    return (
        thread->slot_state == KERNEL_OBJECT_SLOT_LIVE
        && thread->generation == caller_thread.generation
        && thread->owner.slot == grantee.slot
        && thread->owner.generation == grantee.generation
        && thread->syscall_trace_flags == 0U
        && !thread->signal_frame_pending
        && !smp_thread_is_quiesced(caller_thread)
        && process->slot_state == KERNEL_OBJECT_SLOT_LIVE
        && process->generation == grantee.generation
        && !smp_process_is_quiesced(grantee)
    );
}

bool grant_copy_try_bkl_free(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle caller_thread,
    struct micros_process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    uintptr_t local_address,
    size_t length,
    uint32_t required_permission,
    enum micros_grant_error *error_out
)
{
    struct grant_copy_execution work;

    (void)micros_runtime_memset(&work.remote_plan, 0, sizeof(work.remote_plan));
    (void)micros_runtime_memset(&work.local_plan, 0, sizeof(work.local_plan));

    if (
        error_out == NULL
        || grant_registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || grantor_endpoint == ENDPOINT_NONE
        || grantor_endpoint == ENDPOINT_ANY
        || (
            required_permission != GRANT_PERMISSION_READ
            && required_permission != GRANT_PERMISSION_WRITE
        )
    ) {
        if (error_out != NULL) {
            *error_out = GRANT_ERROR_ARGUMENT;
            return true;
        }
        return false;
    }
    if (length > GRANT_COPY_MAX || !grant_copy_local_range_is_valid(local_address, length)) {
        *error_out = GRANT_ERROR_RANGE;
        return true;
    }
    work.ledger = frame_ownership_runtime_ledger();
    if (work.ledger == NULL || work.ledger->phase != FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
        return false;
    }
    work.device_status = tty_handoff_runtime_inspect_device_binding(
        objects, &work.device_authority
    );
    if (work.device_status == TTY_DEVICE_AUTHORITY_INVARIANT) {
        return false;
    }

    /* Strict ascending lock order: MM (rank 1) -> GRANT (rank 2). */
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    if (!grant_bkl_free_caller_still_eligible(objects, caller_thread, grantee)) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    work.error = grant_prepare_copy_authority(
        grant_registry,
        endpoint_registry,
        objects,
        grantee,
        grantor_endpoint,
        grant,
        grant_offset,
        length,
        required_permission,
        &work.authority
    );
    if (work.error != GRANT_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (work.error == GRANT_ERROR_INVARIANT) {
            return false;
        }
        *error_out = work.error;
        return true;
    }
    if (length == 0U) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        *error_out = GRANT_OK;
        return true;
    }
    if (
        work.device_status == TTY_DEVICE_AUTHORITY_ACTIVE
        && (
            tty_device_range_intersects(
                &work.device_authority, work.authority.grantor,
                work.authority.remote_address, length
            )
            || tty_device_range_intersects(
                &work.device_authority, work.authority.grantee,
                local_address, length
            )
        )
    ) {
        /* TTY UART device-leaf validation acquires scratch MM internally; fall back to BKL. */
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    work.device_status = TTY_DEVICE_AUTHORITY_NONE;
    if (!grant_copy_prepare_participant_plans(&work, local_address, length, required_permission)) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (work.error == GRANT_ERROR_INVARIANT) {
            return false;
        }
        *error_out = work.error;
        return true;
    }
    if (required_permission == GRANT_PERMISSION_READ) {
        work.source_plan = &work.remote_plan;
        work.destination_plan = &work.local_plan;
    } else {
        work.source_plan = &work.local_plan;
        work.destination_plan = &work.remote_plan;
    }
    work.error = grant_copy_plan_validate(work.source_plan, work.destination_plan, length);
    if (work.error == GRANT_OK) {
        grant_copy_commit(work.source_plan, work.destination_plan, length);
    }
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    if (work.error == GRANT_ERROR_INVARIANT) {
        return false;
    }
    *error_out = work.error;
    return true;
}

bool grant_validate_range_try_bkl_free(
    const struct micros_grant_registry *grant_registry,
    const struct micros_endpoint_registry *endpoint_registry,
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle caller_thread,
    struct micros_process_handle grantee,
    endpoint_t grantor_endpoint,
    grant_t grant,
    size_t grant_offset,
    size_t length,
    uint32_t required_permission,
    enum micros_grant_error *error_out
)
{
    struct grant_copy_validation work;

    (void)micros_runtime_memset(&work.remote_plan, 0, sizeof(work.remote_plan));

    if (
        error_out == NULL
        || grant_registry == NULL
        || endpoint_registry == NULL
        || objects == NULL
        || grantor_endpoint == ENDPOINT_NONE
        || grantor_endpoint == ENDPOINT_ANY
        || (
            required_permission != GRANT_PERMISSION_READ
            && required_permission != GRANT_PERMISSION_WRITE
        )
    ) {
        if (error_out != NULL) {
            *error_out = GRANT_ERROR_ARGUMENT;
            return true;
        }
        return false;
    }
    if (length > GRANT_COPY_MAX) {
        *error_out = GRANT_ERROR_RANGE;
        return true;
    }
    work.ledger = frame_ownership_runtime_ledger();
    if (work.ledger == NULL || work.ledger->phase != FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
        return false;
    }
    work.device_status = tty_handoff_runtime_inspect_device_binding(
        objects, &work.device_authority
    );
    if (work.device_status == TTY_DEVICE_AUTHORITY_INVARIANT) {
        return false;
    }

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    if (!grant_bkl_free_caller_still_eligible(objects, caller_thread, grantee)) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    work.error = grant_prepare_copy_authority(
        grant_registry,
        endpoint_registry,
        objects,
        grantee,
        grantor_endpoint,
        grant,
        grant_offset,
        length,
        required_permission,
        &work.authority
    );
    if (work.error != GRANT_OK || length == 0U) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (work.error == GRANT_ERROR_INVARIANT) {
            return false;
        }
        *error_out = work.error;
        return true;
    }
    if (
        work.device_status == TTY_DEVICE_AUTHORITY_ACTIVE
        && tty_device_range_intersects(
            &work.device_authority, work.authority.grantor,
            work.authority.remote_address, length
        )
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    work.error = grant_copy_plan_range(
        work.authority.grantor,
        work.authority.remote_address,
        length,
        required_permission == GRANT_PERMISSION_READ
            ? SV39_PERMISSION_READ
            : SV39_PERMISSION_WRITE,
        NULL,
        &work.remote_plan
    );
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    if (work.error == GRANT_ERROR_INVARIANT) {
        return false;
    }
    *error_out = work.error;
    return true;
}
