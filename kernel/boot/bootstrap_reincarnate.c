#include "kernel/boot/bootstrap_runtime_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/mmu.h"
#include "kernel/device/device_runtime.h"
#include "kernel/diagnostic/diagnostic_history.h"
#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/ipc/ipc_async_runtime.h"
#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/irq/irq_runtime.h"
#include "kernel/scheduler/sched_control_syscall.h"
#include "kernel/scheduler/scheduler_core_private.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_core.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_core.h"
#include "micros/kernel_memory_map.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static bool bootstrap_has_rs_service(const struct bootstrap_control_state *bootstrap)
{
    if (bootstrap == NULL || bootstrap->phase != BOOTSTRAP_PHASE_SEALED) {
        return false;
    }
    for (size_t i = 0U; i < bootstrap->entry_count; ++i) {
        if (bootstrap->manifest.entries[i].profile_id == MICROS_PRIVILEGE_PROFILE_RS) {
            return true;
        }
    }
    return false;
}

static bool profile_is_recoverable_core(
    const struct bootstrap_control_state *bootstrap,
    uint8_t profile_id
)
{
    if (!bootstrap_has_rs_service(bootstrap)) {
        return false;
    }
    return profile_id == MICROS_PRIVILEGE_PROFILE_BLK
        || profile_id == MICROS_PRIVILEGE_PROFILE_TTY
        || profile_id == MICROS_PRIVILEGE_PROFILE_MFS
        || profile_id == MICROS_PRIVILEGE_PROFILE_NET
        || profile_id == MICROS_PRIVILEGE_PROFILE_SCHED;
}

static bool any_foreign_thread_has_staged_source(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle owner,
    endpoint_t endpoint
)
{
    for (size_t i = 0U; i < THREAD_CAPACITY; ++i) {
        const struct micros_thread *t = &objects->threads[i];

        if (
            t->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || (t->owner.slot == owner.slot && t->owner.generation == owner.generation)
        ) {
            continue;
        }
        if (
            t->ipc_delivery_pending
            && t->ipc_staged_result == IPC_OK
            && t->ipc_inbound_message.source == endpoint
        ) {
            return true;
        }
    }
    return false;
}

static void release_staged_inbound_on_dying_service(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle service_thread_handle
)
{
    struct micros_thread *service_thread = &objects->threads[service_thread_handle.slot];

    if (
        !service_thread->ipc_delivery_pending
        || service_thread->ipc_staged_result != IPC_OK
    ) {
        return;
    }
    if (service_thread->ipc_inbound_message.reply_token != 0U) {
        for (size_t i = 0U; i < THREAD_CAPACITY; ++i) {
            struct micros_thread *caller = &objects->threads[i];

            if (
                caller->slot_state == KERNEL_OBJECT_SLOT_LIVE
                && caller->ipc_reply_phase == IPC_REPLY_PHASE_STAGED
                && caller->ipc_request_receiver.slot == service_thread_handle.slot
                && caller->ipc_request_receiver.generation == service_thread_handle.generation
            ) {
                caller->ipc_reply_phase = IPC_REPLY_PHASE_RETURNED;
                caller->ipc_request_receiver = (struct micros_thread_handle){0U, 0U};
            }
        }
    }
    service_thread->ipc_delivery_pending = false;
    service_thread->ipc_receive_buffer = 0U;
    bootstrap_runtime_clear_bytes(
        &service_thread->ipc_inbound_message,
        sizeof(service_thread->ipc_inbound_message)
    );
    service_thread->ipc_staged_result = IPC_OK;
}

static bool restore_service_writable_memory(
    const struct bootstrap_runtime_context *runtime,
    size_t binding_index,
    struct micros_process_handle lookup_process,
    endpoint_t new_endpoint
)
{
    const struct preparation_record *record = &runtime->preparation_records[binding_index];
    const struct bootstrap_binding *binding =
        &runtime->bootstrap_state.bindings[binding_index];
    struct micros_bootstrap_service_config config;
    uint64_t launcher_endpoint = ENDPOINT_NONE;

    if (record->image == NULL || record->entry == NULL) {
        return false;
    }

    /* 1. Restore all writable image segments (data + zeroed BSS) from immutable .rodata image. */
    for (size_t seg_idx = 0U; seg_idx < record->image->segment_count; ++seg_idx) {
        const struct bootstrap_image_segment *seg = &record->image->segments[seg_idx];

        if ((seg->flags & BOOTSTRAP_IMAGE_WRITE) == 0U) {
            continue;
        }
        for (uint64_t offset = 0U; offset < seg->memory_size; offset += SV39_PAGE_SIZE) {
            uint64_t pa = 0U;
            uint32_t perms = 0U;

            if (
                user_address_space_lookup(
                    lookup_process, seg->virtual_address + offset, &pa, &perms
                ) != USER_ADDRESS_SPACE_OK
                || (perms & SV39_PERMISSION_WRITE) == 0U
            ) {
                return false;
            }
            bootstrap_runtime_clear_bytes(micros_phys_to_virt(pa), SV39_PAGE_SIZE);
            if (offset < seg->file_size) {
                uint64_t remaining = seg->file_size - offset;
                size_t copy_size = remaining < SV39_PAGE_SIZE
                    ? (size_t)remaining
                    : SV39_PAGE_SIZE;

                bootstrap_runtime_copy_bytes(
                    micros_phys_to_virt(pa),
                    seg->file_bytes + offset,
                    copy_size
                );
            }
        }
    }

    /* 2. Zero every user stack page. */
    for (uint16_t page = 0U; page < record->entry->stack_page_count; ++page) {
        uint64_t va = USER_STACK_TOP - ((uint64_t)page + 1U) * SV39_PAGE_SIZE;
        uint64_t pa = 0U;
        uint32_t perms = 0U;

        if (
            user_address_space_lookup(lookup_process, va, &pa, &perms)
                != USER_ADDRESS_SPACE_OK
            || (perms & SV39_PERMISSION_WRITE) == 0U
        ) {
            return false;
        }
        bootstrap_runtime_clear_bytes(micros_phys_to_virt(pa), SV39_PAGE_SIZE);
    }

    /* 3. Patch fresh micros_bootstrap_service_config with rotated endpoint & reincarnated flag. */
    bootstrap_runtime_clear_bytes(&config, sizeof(config));
    config.version = MICROS_BOOTSTRAP_MANIFEST_VERSION;
    config.manifest_version = MICROS_BOOTSTRAP_MANIFEST_VERSION;
    config.service_id = binding->service_id;
    config.self_endpoint = new_endpoint;
    config.service_count = runtime->bootstrap_state.entry_count;
    for (size_t i = 0U; i < runtime->bootstrap_state.entry_count; ++i) {
        uint32_t sid = runtime->bootstrap_state.bindings[i].service_id;
        endpoint_t ep = (i == binding_index)
            ? new_endpoint
            : runtime->bootstrap_state.bindings[i].endpoint;

        if (sid == 0U || sid > MICROS_BOOTSTRAP_SERVICE_CAPACITY) {
            return false;
        }
        config.services[sid - 1U].service_id = sid;
        config.services[sid - 1U].endpoint = ep;
        if (
            (runtime->bootstrap_state.manifest.entries[i].role_flags
                & MICROS_BOOTSTRAP_ROLE_CONTROLLER) != 0U
        ) {
            launcher_endpoint = ep;
        }
    }
    config.launcher_endpoint = (endpoint_t)launcher_endpoint;
    config.manifest_view_address = 0U;
    config.reserved[0] = BOOTSTRAP_CONFIG_FLAG_REINCARNATED;
    if (
        (runtime->bootstrap_state.manifest.entries[binding->manifest_index].role_flags
            & MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER) != 0U
    ) {
        platform_pack_console_config(
            &micros_platform_info()->uart,
            &config.reserved[1],
            &config.reserved[2]
        );
    }

    {
        const uint8_t *src = (const uint8_t *)&config;
        size_t remaining = sizeof(config);
        uint64_t cursor = record->image->config_address;
        size_t copied = 0U;

        while (remaining > 0U) {
            uint64_t page_va = cursor & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
            uint64_t page_off = cursor - page_va;
            size_t chunk = (size_t)(SV39_PAGE_SIZE - page_off);
            uint64_t pa = 0U;
            uint32_t perms = 0U;

            if (chunk > remaining) {
                chunk = remaining;
            }
            if (
                user_address_space_lookup(lookup_process, page_va, &pa, &perms)
                    != USER_ADDRESS_SPACE_OK
                || (perms & SV39_PERMISSION_WRITE) == 0U
            ) {
                return false;
            }
            bootstrap_runtime_copy_bytes(
                micros_phys_to_virt(pa + page_off), src + copied, chunk
            );
            cursor += chunk;
            copied += chunk;
            remaining -= chunk;
        }
    }
    return true;
}

bool bootstrap_runtime_teardown_faulted_core_service(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_grant_registry *grants,
    const struct micros_hart *current_hart,
    struct micros_process_handle proc_handle,
    struct micros_thread_handle thread_handle,
    endpoint_t old_endpoint,
    uint8_t profile_id
)
{
    struct grant_cancel_plan grant_plan;
    uint64_t rq_mask;
    struct micros_thread *thread;
    bool closed = false;

    if (
        objects == NULL
        || registry == NULL
        || grants == NULL
        || !profile_is_recoverable_core(&bootstrap_runtime_context()->bootstrap_state, profile_id)
        || proc_handle.slot >= PROCESS_CAPACITY
        || thread_handle.slot >= THREAD_CAPACITY
        || old_endpoint == ENDPOINT_NONE
        || old_endpoint == ENDPOINT_ANY
    ) {
        return false;
    }

    /* Immediately detach PLIC IRQ routes, quiesce/unmap any user MMIO/DMA, and reset
     * sched_control / tty_handoff state so hardware and scheduling are never stranded. */
    (void)irq_runtime_detach_endpoint(old_endpoint);
    device_runtime_detach_endpoint(old_endpoint);
    if (profile_id == MICROS_PRIVILEGE_PROFILE_SCHED) {
        sched_control_runtime_force_detach_endpoint(objects, registry, old_endpoint);
    }
    if (profile_id == MICROS_PRIVILEGE_PROFILE_TTY) {
        diagnostic_control_reset_reader();
        tty_handoff_runtime_prepare_reincarnate();
    }

    /* Close old_endpoint immediately under GRANT -> IPC -> RQ to wake blocked callers (VFS/RS)
     * with DEAD_ENDPOINT and prevent cross-service PM -> VFS -> NET/SCHED -> PM deadlocks. */
    rq_mask = micros_smp_online_slot_mask();
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    smp_rq_lock_mask(rq_mask);

    thread = &objects->threads[thread_handle.slot];
    if (
        registry->endpoints[proc_handle.slot].state == ENDPOINT_STATE_ACTIVE
        && registry->endpoints[proc_handle.slot].value == old_endpoint
        && thread->slot_state == KERNEL_OBJECT_SLOT_LIVE
        && thread->generation == thread_handle.generation
        && (thread->runtime_flags & THREAD_RTS_INACTIVE) != 0U
        && !thread->ready_linked
        && !scheduler_core_thread_is_current(objects, thread_handle)
        && !any_foreign_thread_has_staged_source(objects, proc_handle, old_endpoint)
    ) {
        release_staged_inbound_on_dying_service(objects, thread_handle);
        thread->runtime_flags =
            (thread->runtime_flags & THREAD_RTS_IPC_MASK) | THREAD_RTS_INACTIVE;
        closed = (
            grant_prepare_endpoint_cancel(
                grants, registry, objects, old_endpoint, &grant_plan
            ) == GRANT_OK
            && ipc_endpoint_close(registry, objects, old_endpoint) == IPC_OK
            && grant_commit_endpoint_cancel(grants, &grant_plan) == GRANT_OK
            && ipc_async_runtime_close_endpoint(old_endpoint)
            && ipc_filter_runtime_close_endpoint(old_endpoint)
            && grant_ext_runtime_close_endpoint(old_endpoint)
        );
    }

    smp_rq_unlock_mask(rq_mask);
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);

    if (closed && current_hart != NULL) {
        smp_kick_all_other_harts(current_hart);
    }
    return closed;
}

void bootstrap_runtime_teardown_faulted_core_endpoint(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_grant_registry *grants,
    const struct micros_hart *current_hart,
    endpoint_t old_endpoint
)
{
    struct bootstrap_runtime_context *runtime = bootstrap_runtime_context();
    const struct bootstrap_binding *binding = NULL;
    uint8_t profile_id;

    if (
        objects == NULL
        || registry == NULL
        || grants == NULL
        || runtime->bootstrap_state.phase != BOOTSTRAP_PHASE_SEALED
        || old_endpoint == ENDPOINT_NONE
        || old_endpoint == ENDPOINT_ANY
    ) {
        return;
    }
    for (size_t i = 0U; i < runtime->bootstrap_state.entry_count; ++i) {
        if (runtime->bootstrap_state.bindings[i].endpoint == old_endpoint) {
            binding = &runtime->bootstrap_state.bindings[i];
            break;
        }
    }
    if (binding == NULL || binding->manifest_index >= MICROS_BOOTSTRAP_SERVICE_CAPACITY) {
        return;
    }
    profile_id = runtime->bootstrap_state.manifest.entries[binding->manifest_index].profile_id;
    if (!profile_is_recoverable_core(&runtime->bootstrap_state, profile_id)) {
        return;
    }
    if (
        binding->process.slot >= PROCESS_CAPACITY
        || registry->endpoints[binding->process.slot].state != ENDPOINT_STATE_ACTIVE
        || registry->endpoints[binding->process.slot].value != old_endpoint
    ) {
        return;
    }
    /* Retry briefly on SMP if a remote hart is finishing a transient staged reply from
     * old_endpoint (e.g. INJECT_FAULT OK reply to VFS immediately before faulting). */
    for (unsigned attempt = 0U; attempt < 64U; ++attempt) {
        if (
            bootstrap_runtime_teardown_faulted_core_service(
                objects, registry, grants, current_hart,
                binding->process, binding->thread, old_endpoint, profile_id
            )
            || registry->endpoints[binding->process.slot].state != ENDPOINT_STATE_ACTIVE
        ) {
            return;
        }
        if (!smp_is_active()) {
            return;
        }
        if (current_hart != NULL) {
            smp_kick_all_other_harts(current_hart);
        }
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        for (volatile int spin = 0; spin < 32; ++spin) {
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    }
}

enum syscall_abi_result bootstrap_runtime_reincarnate_core_service(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_grant_registry *grants,
    struct vm_handoff_state *vm,
    struct micros_hart *current_hart,
    endpoint_t old_endpoint,
    endpoint_t *new_endpoint_out
)
{
    struct bootstrap_runtime_context *runtime = bootstrap_runtime_context();
    struct bootstrap_binding *binding = NULL;
    size_t binding_index = MICROS_BOOTSTRAP_SERVICE_CAPACITY;
    struct micros_process_handle old_proc;
    struct micros_thread_handle old_thread;
    struct micros_process_handle new_proc;
    struct micros_thread_handle new_thread;
    endpoint_t new_endpoint = ENDPOINT_NONE;
    struct smp_quiesce_set qset;
    enum smp_quiesce_result qres = SMP_QUIESCE_NOT_NEEDED;
    struct grant_cancel_plan grant_plan;
    uint64_t rq_mask;
    uint64_t saved_sstatus;
    uint8_t profile_id;
    struct micros_process *proc;
    struct micros_thread *thread;
    struct micros_hart *target_hart;
    bool already_closed = false;

    if (
        objects == NULL
        || registry == NULL
        || grants == NULL
        || vm == NULL
        || new_endpoint_out == NULL
        || old_endpoint == ENDPOINT_NONE
        || old_endpoint == ENDPOINT_ANY
    ) {
        return SYSCALL_ABI_ARGUMENT;
    }
    *new_endpoint_out = ENDPOINT_NONE;

    if (
        runtime->bootstrap_state.phase != BOOTSTRAP_PHASE_SEALED
        || vm->phase != VM_HANDOFF_PHASE_HANDED_OFF
    ) {
        return SYSCALL_ABI_STATE;
    }

    for (size_t i = 0U; i < runtime->bootstrap_state.entry_count; ++i) {
        if (runtime->bootstrap_state.bindings[i].endpoint == old_endpoint) {
            binding = &runtime->bootstrap_state.bindings[i];
            binding_index = i;
            break;
        }
    }
    if (binding == NULL || binding->manifest_index >= MICROS_BOOTSTRAP_SERVICE_CAPACITY) {
        return SYSCALL_ABI_STATE;
    }
    profile_id = runtime->bootstrap_state.manifest.entries[binding->manifest_index].profile_id;
    if (!profile_is_recoverable_core(&runtime->bootstrap_state, profile_id)) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }

    old_proc = binding->process;
    old_thread = binding->thread;
    if (
        old_proc.slot >= PROCESS_CAPACITY
        || old_proc.generation == 0U
        || old_proc.generation >= ENDPOINT_GENERATION_MAX
        || old_thread.slot >= THREAD_CAPACITY
        || old_thread.generation == 0U
        || old_thread.generation == UINT32_MAX
    ) {
        return SYSCALL_ABI_STATE;
    }
    proc = &objects->processes[old_proc.slot];
    thread = &objects->threads[old_thread.slot];
    already_closed = (
        registry->endpoints[old_proc.slot].state == ENDPOINT_STATE_FREE
        && proc->primary_endpoint == PROCESS_ENDPOINT_NONE
        && proc->privilege_profile == 0U
        && proc->endpoint_lifecycle_consumed
    );
    if (
        proc->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || proc->generation != old_proc.generation
        || (!already_closed
            && (proc->primary_endpoint != old_endpoint
                || proc->privilege_profile != profile_id))
        || proc->live_thread_count != 1U
        || thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != old_thread.generation
        || !thread->scheduler_assigned
        || thread->scheduler_hart.slot >= HART_CAPACITY
    ) {
        return SYSCALL_ABI_STATE;
    }

    new_proc.slot = old_proc.slot;
    new_proc.generation = old_proc.generation + 1U;
    new_thread.slot = old_thread.slot;
    new_thread.generation = old_thread.generation + 1U;
    if (endpoint_pack(new_proc, &new_endpoint) != ENDPOINT_OK) {
        return SYSCALL_ABI_STATE;
    }

    rq_mask = micros_smp_online_slot_mask();
    qset.count = 0U;
    qset.process_locked = false;

    if (!already_closed) {
        /* Step 1: Quiesce the live core service across all online harts (KERNEL only held). */
        qres = smp_quiesce_endpoint_all(
            objects, registry, old_endpoint, current_hart, &qset
        );
        if (qres == SMP_QUIESCE_TIMEOUT) {
            return SYSCALL_ABI_WOULD_BLOCK;
        }

        /* Step 2: Cancel grants, close old endpoint (unblocking callers with DEAD_ENDPOINT),
         * cancel async/filter alarms, and detach from runqueue under GRANT -> IPC -> RQ.
         * Wait briefly if a remote hart holds a transient staged reply or is still exiting
         * old_thread's kernel stack. */
        {
            bool ready_to_close = false;

            for (unsigned attempt = 0U; attempt < 512U; ++attempt) {
                smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
                smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
                smp_rq_lock_mask(rq_mask);
                if (
                    registry->endpoints[old_proc.slot].state == ENDPOINT_STATE_FREE
                    && proc->primary_endpoint == PROCESS_ENDPOINT_NONE
                    && !scheduler_core_thread_is_current(objects, old_thread)
                    && !thread->ready_linked
                    && !smp_thread_stack_is_busy(old_thread.slot)
                ) {
                    already_closed = true;
                    ready_to_close = true;
                    break;
                }
                if (
                    !scheduler_core_thread_is_current(objects, old_thread)
                    && !smp_thread_stack_is_busy(old_thread.slot)
                    && !any_foreign_thread_has_staged_source(objects, old_proc, old_endpoint)
                ) {
                    ready_to_close = true;
                    break;
                }
                smp_rq_unlock_mask(rq_mask);
                smp_domain_lock_release(LOCK_DOMAIN_IPC);
                smp_domain_lock_release(LOCK_DOMAIN_GRANT);
                if (!smp_is_active()) {
                    break;
                }
                smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
                for (volatile int spin = 0; spin < 32; ++spin) {
                }
                smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
            }
            if (!ready_to_close) {
                if (qres == SMP_QUIESCE_ACTIVE) {
                    smp_unquiesce_set(objects, &qset, current_hart);
                }
                return SYSCALL_ABI_WOULD_BLOCK;
            }
        }

        if (!already_closed) {
            release_staged_inbound_on_dying_service(objects, old_thread);
            if (thread->ready_linked) {
                if (
                    scheduler_core_queue_dequeue(
                        objects, &objects->harts[thread->scheduler_hart.slot], old_thread
                    ) != KERNEL_OBJECT_OK
                ) {
                    smp_rq_unlock_mask(rq_mask);
                    smp_domain_lock_release(LOCK_DOMAIN_IPC);
                    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
                    if (qres == SMP_QUIESCE_ACTIVE) {
                        smp_unquiesce_set(objects, &qset, current_hart);
                    }
                    return SYSCALL_ABI_STATE;
                }
            }
            thread->runtime_flags =
                (thread->runtime_flags & THREAD_RTS_IPC_MASK) | THREAD_RTS_INACTIVE;

            {
                bool close_ok = (
                    grant_prepare_endpoint_cancel(
                        grants, registry, objects, old_endpoint, &grant_plan
                    ) == GRANT_OK
                    && ipc_endpoint_close(registry, objects, old_endpoint) == IPC_OK
                    && grant_commit_endpoint_cancel(grants, &grant_plan) == GRANT_OK
                    && ipc_async_runtime_close_endpoint(old_endpoint)
                    && ipc_filter_runtime_close_endpoint(old_endpoint)
                    && grant_ext_runtime_close_endpoint(old_endpoint)
                );

                smp_rq_unlock_mask(rq_mask);
                smp_domain_lock_release(LOCK_DOMAIN_IPC);
                smp_domain_lock_release(LOCK_DOMAIN_GRANT);
                if (!close_ok) {
                    if (qres == SMP_QUIESCE_ACTIVE) {
                        smp_unquiesce_set(objects, &qset, current_hart);
                    }
                    return SYSCALL_ABI_STATE;
                }
            }
        } else {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        }
    } else {
        /* Faulted core service was already closed in trap handler; confirm it is off all harts
         * and no remote hart is still executing on old_thread's kernel stack. */
        bool stack_clear = false;

        for (unsigned attempt = 0U; attempt < 512U; ++attempt) {
            smp_rq_lock_mask(rq_mask);
            if (
                !scheduler_core_thread_is_current(objects, old_thread)
                && !thread->ready_linked
                && (thread->runtime_flags & THREAD_RTS_INACTIVE) != 0U
                && !smp_thread_stack_is_busy(old_thread.slot)
            ) {
                stack_clear = true;
                smp_rq_unlock_mask(rq_mask);
                break;
            }
            smp_rq_unlock_mask(rq_mask);
            if (!smp_is_active()) {
                break;
            }
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            for (volatile int spin = 0; spin < 32; ++spin) {
            }
            smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
        }
        if (!stack_clear) {
            return SYSCALL_ABI_WOULD_BLOCK;
        }
    }

    /* Step 3: Idempotently detach PLIC IRQ routes, user MMIO/DMA, scheduler and TTY state. */
    (void)irq_runtime_detach_endpoint(old_endpoint);
    device_runtime_detach_endpoint(old_endpoint);
    if (profile_id == MICROS_PRIVILEGE_PROFILE_SCHED) {
        sched_control_runtime_force_detach_endpoint(objects, registry, old_endpoint);
    }
    if (profile_id == MICROS_PRIVILEGE_PROFILE_TTY) {
        diagnostic_control_reset_reader();
        tty_handoff_runtime_prepare_reincarnate();
    }

    /* Step 4 & 5: Under MM(2), restore writable data/BSS/stack + patched service config and
     * shoot down remote TLBs/I-caches; then under MM(2) -> GRANT(3) -> IPC(4) -> RQ(5),
     * atomically rotate frame ownership, process/thread generations, initial context, active
     * endpoint, clear any queued/claimed fault entry, and enqueue runnable. */
    saved_sstatus =
        (thread->user_context.sstatus & ~(uint64_t)RISCV_SSTATUS_SPP)
        | RISCV_SSTATUS_SPIE;

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    if (!restore_service_writable_memory(runtime, binding_index, old_proc, new_endpoint)) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (qres == SMP_QUIESCE_ACTIVE) {
            smp_unquiesce_set(objects, &qset, current_hart);
        }
        return SYSCALL_ABI_STATE;
    }
    /* Publish restored writable pages and I-cache coherency before making new_thread runnable. */
    riscv_publish_page_table_mm_locked();
    riscv_publish_instructions_mm_locked();

    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    smp_rq_lock_mask(rq_mask);

    if (
        frame_ownership_runtime_rotate_process_generation(old_proc, new_proc.generation)
            != FRAME_OWNERSHIP_OK
    ) {
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (qres == SMP_QUIESCE_ACTIVE) {
            smp_unquiesce_set(objects, &qset, current_hart);
        }
        return SYSCALL_ABI_STATE;
    }

    /* Rotate process & thread handles atomically with frame ownership and restore immutable profile. */
    proc->generation = new_proc.generation;
    proc->primary_endpoint = new_endpoint;
    proc->privilege_profile = profile_id;
    proc->endpoint_lifecycle_consumed = true;
    proc->sole_thread = new_thread;

    thread->generation = new_thread.generation;
    thread->owner = new_proc;
    thread->runtime_flags = 0U;
    thread->ready_linked = false;
    thread->ready_next = (struct micros_thread_handle){0U, 0U};
    thread->signal_frame_pending = false;
    thread->syscall_trace_flags = 0U;
    thread->sched_managed = false;
    thread->sched_event_queued = false;
    thread->remaining_counter_ticks = binding->scheduler_quantum_counter_ticks;
    bootstrap_runtime_clear_bytes(&thread->signal_delivery, sizeof(thread->signal_delivery));
    bootstrap_runtime_clear_bytes(&thread->user_context, sizeof(thread->user_context));
    thread->user_context.sepc = runtime->preparation_records[binding_index].image->entry;
    thread->user_context.sp = USER_STACK_TOP;
    thread->user_context.sstatus = saved_sstatus;
    if (thread->kernel_stack_bottom != 0U) {
        bootstrap_runtime_clear_bytes(
            (void *)thread->kernel_stack_bottom, THREAD_KERNEL_STACK_SIZE
        );
    }

    /* Re-publish rotated active endpoint with exact immutable privilege profile. */
    {
        struct endpoint_record *ep_rec = &registry->endpoints[new_proc.slot];

        bootstrap_runtime_clear_bytes(ep_rec, sizeof(*ep_rec));
        ep_rec->state = ENDPOINT_STATE_ACTIVE;
        ep_rec->value = new_endpoint;
        ep_rec->owner = new_proc;
    }

    /* Keep bootstrap bindings consistent for runtime validators and trap fault lookups. */
    binding->process = new_proc;
    binding->thread = new_thread;
    binding->endpoint = new_endpoint;
    runtime->prepared_bindings[binding_index].process = new_proc;
    runtime->prepared_bindings[binding_index].thread = new_thread;
    runtime->prepared_bindings[binding_index].endpoint = new_endpoint;
    runtime->preparation_records[binding_index].process = new_proc;
    runtime->preparation_records[binding_index].thread = new_thread;
    runtime->preparation_records[binding_index].endpoint = new_endpoint;
    if (profile_id == MICROS_PRIVILEGE_PROFILE_TTY) {
        tty_handoff_runtime_rotate_identity(new_proc, new_thread, new_endpoint);
    }

    /* Remove any queued or claimed fault record and old quiesce state before enqueueing. */
    vm_handoff_remove_pm_fault_slot(vm, new_proc.slot);
    smp_clear_quiesced_thread(old_thread);

    /* Enqueue reincarnated core service runnable on its assigned hart. */
    target_hart = &objects->harts[thread->scheduler_hart.slot];
    scheduler_core_queue_enqueue_tail_prevalidated(objects, target_hart, new_thread);

    smp_rq_unlock_mask(rq_mask);
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);

    /* Step 6: Release process quiesce lock and kick harts to run the new incarnation. */
    if (qres == SMP_QUIESCE_ACTIVE) {
        smp_unquiesce_set(objects, &qset, current_hart);
    }
    smp_notify_runnable_thread(objects, new_thread, current_hart);
    *new_endpoint_out = new_endpoint;
    return SYSCALL_ABI_OK;
}
