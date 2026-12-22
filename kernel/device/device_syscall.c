#include "kernel/device/device_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/mmu.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/device/device_core.h"
#include "kernel/device/device_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

struct device_user_span {
    uint64_t physical_address;
    size_t length;
};

static enum syscall_abi_result resolve_user_spans(
    struct process_handle caller_process,
    uint64_t user_address,
    size_t length,
    uint32_t required_perm,
    struct device_user_span spans[2],
    size_t *span_count_out
)
{
    size_t remaining = length;
    uint64_t cursor = user_address;
    size_t count = 0U;

    if (
        length == 0U
        || length > SV39_PAGE_SIZE
        || user_address < USER_VIRTUAL_BASE
        || length > USER_VIRTUAL_END
        || user_address > USER_VIRTUAL_END - length
    ) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0U) {
        uint64_t pa = 0U;
        uint32_t perms = 0U;
        size_t contiguous = 0U;
        size_t chunk;
        enum user_address_space_error err =
            user_address_space_translate(
                caller_process, cursor, &pa, &perms, &contiguous
            );

        if (
            err != USER_ADDRESS_SPACE_OK
            || (perms & required_perm) != required_perm
            || contiguous == 0U
            || count >= 2U
        ) {
            return SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = remaining < contiguous ? remaining : contiguous;
        spans[count].physical_address = pa;
        spans[count].length = chunk;
        ++count;
        cursor += chunk;
        remaining -= chunk;
    }
    *span_count_out = count;
    return SYSCALL_ABI_OK;
}

static void copy_from_spans(
    void *dst_buf,
    const struct device_user_span *spans,
    size_t span_count
)
{
    uint8_t *dst = (uint8_t *)dst_buf;
    size_t offset = 0U;

    for (size_t i = 0U; i < span_count; ++i) {
        const uint8_t *src =
            (const uint8_t *)phys_to_virt_const(spans[i].physical_address);

        for (size_t j = 0U; j < spans[i].length; ++j) {
            dst[offset + j] = src[j];
        }
        offset += spans[i].length;
    }
}

static void copy_to_spans(
    const struct device_user_span *spans,
    size_t span_count,
    const void *src_buf
)
{
    const uint8_t *src = (const uint8_t *)src_buf;
    size_t offset = 0U;

    for (size_t i = 0U; i < span_count; ++i) {
        uint8_t *dst = (uint8_t *)phys_to_virt(spans[i].physical_address);

        for (size_t j = 0U; j < spans[i].length; ++j) {
            dst[j] = src[offset + j];
        }
        offset += spans[i].length;
    }
}

static enum syscall_return return_result(
    struct trap_frame *frame,
    enum syscall_abi_result result
)
{
    frame->a0 = (uint64_t)(int64_t)result;
    return SYSCALL_RETURN_NORMAL;
}

static enum syscall_abi_result device_control_dispatch_locked(
    struct device_core_state *state,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    const struct frame_ownership *ownership,
    const struct syscall_context *context,
    const struct syscall_arguments *arguments,
    const struct privilege_profile *profile,
    endpoint_t caller_ep
)
{
    uint64_t command = arguments->a0;

    switch (command) {
    case DEVICE_CONTROL_QUERY_SLOTS: {
        struct device_user_span spans[2];
        size_t span_count = 0U;
        struct device_slot_snapshot snap;
        enum syscall_abi_result err;

        if (!device_core_caller_has_access(state, profile, caller_ep)) {
            return SYSCALL_ABI_UNAUTHORIZED;
        }
        if (arguments->a2 != sizeof(snap) || arguments->a3 != 0U || arguments->a4 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        device_core_query_slots(state, &snap);
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        err = resolve_user_spans(
            context->process, arguments->a1, sizeof(snap),
            SV39_PERMISSION_WRITE, spans, &span_count
        );
        if (err == SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, &snap);
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return err;
    }

    case DEVICE_CONTROL_SET_POLICY: {
        struct device_user_span spans[2];
        size_t span_count = 0U;
        struct device_policy_spec spec;
        const struct endpoint_record *target_rec = NULL;
        endpoint_t target_ep;
        enum syscall_abi_result err;

        if (!device_core_caller_has_policy_authority(profile)) {
            return SYSCALL_ABI_UNAUTHORIZED;
        }
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a3 != sizeof(spec)
            || arguments->a4 != 0U
        ) {
            return SYSCALL_ABI_ARGUMENT;
        }
        target_ep = (endpoint_t)arguments->a1;
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        err = resolve_user_spans(
            context->process, arguments->a2, sizeof(spec),
            SV39_PERMISSION_READ, spans, &span_count
        );
        if (err == SYSCALL_ABI_OK) {
            copy_from_spans(&spec, spans, span_count);
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (err != SYSCALL_ABI_OK) {
            return err;
        }
        /* Allow revocation on dead endpoints, but require live endpoint to grant capabilities. */
        if (spec.window_count != 0U || spec.max_dma_pages != 0U) {
            if (endpoint_resolve_active(registry, objects, target_ep, &target_rec)
                    != ENDPOINT_OK
                || target_rec == NULL) {
                return SYSCALL_ABI_DEAD_ENDPOINT;
            }
        }
        return device_core_set_policy(
            state, target_ep, &spec, device_runtime_detach_ops()
        );
    }

    case DEVICE_CONTROL_QUERY_POLICY: {
        struct device_user_span spans[2];
        size_t span_count = 0U;
        struct device_policy_spec spec;
        enum syscall_abi_result err;

        if (arguments->a2 != sizeof(spec) || arguments->a3 != 0U || arguments->a4 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        err = device_core_query_policy(state, profile, caller_ep, &spec);
        if (err != SYSCALL_ABI_OK) {
            return err;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        err = resolve_user_spans(
            context->process, arguments->a1, sizeof(spec),
            SV39_PERMISSION_WRITE, spans, &span_count
        );
        if (err == SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, &spec);
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return err;
    }

    case DEVICE_CONTROL_MMIO_MAP: {
        struct device_user_span req_spans[2];
        struct device_user_span out_spans[2];
        size_t req_count = 0U;
        size_t out_count = 0U;
        struct device_mmio_map_request req;
        size_t binding_slot = 0U;
        uint64_t mapped_va = 0U;
        enum syscall_abi_result err;
        enum user_address_space_error map_err;

        if (arguments->a3 != 0U || arguments->a4 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        err = resolve_user_spans(
            context->process, arguments->a1, sizeof(req),
            SV39_PERMISSION_READ, req_spans, &req_count
        );
        if (err == SYSCALL_ABI_OK) {
            err = resolve_user_spans(
                context->process, arguments->a2, sizeof(mapped_va),
                SV39_PERMISSION_WRITE, out_spans, &out_count
            );
        }
        if (err == SYSCALL_ABI_OK) {
            copy_from_spans(&req, req_spans, req_count);
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (err != SYSCALL_ABI_OK) {
            return err;
        }
        err = device_core_prepare_mmio_map(
            state, profile, context->process, caller_ep, &req, &binding_slot, &mapped_va
        );
        if (err != SYSCALL_ABI_OK) {
            return err;
        }
        /* Publish mmio[] ledger under MM before installing live Sv39 PTEs so concurrent
         * BKL-free MM-locked classify_mmio_leaf() readers never observe an unrecorded MMIO leaf. */
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        device_core_commit_mmio_map(
            state, binding_slot, context->process, caller_ep, mapped_va, &req
        );
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        map_err = user_address_space_map_device_mmio(
            context->process,
            mapped_va,
            req.physical_base,
            (size_t)(req.length / SV39_PAGE_SIZE)
        );
        if (map_err != USER_ADDRESS_SPACE_OK) {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            device_core_abort_mmio_map(state, binding_slot);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return map_err == USER_ADDRESS_SPACE_ERROR_OWNERSHIP
                ? SYSCALL_ABI_RANGE
                : SYSCALL_ABI_STATE;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        err = resolve_user_spans(
            context->process, arguments->a2, sizeof(mapped_va),
            SV39_PERMISSION_WRITE, out_spans, &out_count
        );
        if (err == SYSCALL_ABI_OK) {
            copy_to_spans(out_spans, out_count, &mapped_va);
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return err;
    }

    case DEVICE_CONTROL_MMIO_UNMAP: {
        if (!device_core_caller_has_access(state, profile, caller_ep)) {
            return SYSCALL_ABI_UNAUTHORIZED;
        }
        if (arguments->a2 != 0U || arguments->a3 != 0U || arguments->a4 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        return device_core_unmap_mmio(
            state,
            context->process,
            caller_ep,
            arguments->a1,
            device_runtime_detach_ops()
        );
    }

    case DEVICE_CONTROL_DMA_PIN: {
        struct device_user_span out_spans[2];
        size_t out_count = 0U;
        uint64_t user_va = arguments->a1;
        uint64_t page_count = arguments->a2;
        uint64_t pa_out_va = arguments->a3;
        uint64_t pas[DEVICE_DMA_PIN_BATCH_MAX];
        enum syscall_abi_result err;

        if (
            arguments->a4 != 0U
            || page_count == 0U
            || page_count > DEVICE_DMA_PIN_BATCH_MAX
            || (user_va & (SV39_PAGE_SIZE - 1U)) != 0U
            || user_va < USER_VIRTUAL_BASE
            || user_va >= USER_VIRTUAL_END
            || page_count * SV39_PAGE_SIZE > USER_VIRTUAL_END - user_va
        ) {
            return SYSCALL_ABI_ARGUMENT;
        }
        if (!device_core_caller_has_access(state, profile, caller_ep)) {
            return SYSCALL_ABI_UNAUTHORIZED;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        err = resolve_user_spans(
            context->process, pa_out_va, (size_t)page_count * sizeof(uint64_t),
            SV39_PERMISSION_WRITE, out_spans, &out_count
        );
        if (err != SYSCALL_ABI_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return err;
        }
        for (size_t i = 0U; i < (size_t)page_count; ++i) {
            uint64_t va = user_va + (uint64_t)i * SV39_PAGE_SIZE;
            uint64_t pa = 0U;
            uint32_t perms = 0U;
            struct frame_owner owner;

            if (
                user_address_space_lookup(context->process, va, &pa, &perms)
                    != USER_ADDRESS_SPACE_OK
                || (perms & (SV39_PERMISSION_READ | SV39_PERMISSION_WRITE))
                    != (SV39_PERMISSION_READ | SV39_PERMISSION_WRITE)
                || frame_ownership_lookup(ownership, pa, &owner)
                    != FRAME_OWNERSHIP_OK
                || owner.kind != FRAME_OWNER_VM_WIRED
                || owner.slot != context->process.slot
                || owner.generation != context->process.generation
            ) {
                smp_domain_lock_release(LOCK_DOMAIN_MM);
                return SYSCALL_ABI_MEMORY_FAULT;
            }
            pas[i] = pa;
        }
        err = device_core_dma_pin_batch(
            state, profile, context->process, caller_ep,
            user_va, (size_t)page_count, pas
        );
        if (err == SYSCALL_ABI_OK) {
            copy_to_spans(out_spans, out_count, pas);
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return err;
    }

    case DEVICE_CONTROL_DMA_UNPIN: {
        enum syscall_abi_result err;

        if (!device_core_caller_has_access(state, profile, caller_ep)) {
            return SYSCALL_ABI_UNAUTHORIZED;
        }
        if (
            arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a2 == 0U
            || arguments->a2 > DEVICE_DMA_PIN_BATCH_MAX
        ) {
            return SYSCALL_ABI_ARGUMENT;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        err = device_core_dma_unpin_batch(
            state, context->process, caller_ep, arguments->a1, (size_t)arguments->a2
        );
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return err;
    }

    case DEVICE_CONTROL_CLOCK_MS: {
        struct device_user_span out_spans[2];
        size_t out_count = 0U;
        uint64_t ms;
        enum syscall_abi_result err;

        if (!device_core_caller_has_access(state, profile, caller_ep)) {
            return SYSCALL_ABI_UNAUTHORIZED;
        }
        if (arguments->a2 != 0U || arguments->a3 != 0U || arguments->a4 != 0U) {
            return SYSCALL_ABI_ARGUMENT;
        }
        ms = platform_ticks_to_ns(riscv_read_time()) / UINT64_C(1000000);
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        err = resolve_user_spans(
            context->process, arguments->a1, sizeof(ms),
            SV39_PERMISSION_WRITE, out_spans, &out_count
        );
        if (err == SYSCALL_ABI_OK) {
            copy_to_spans(out_spans, out_count, &ms);
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return err;
    }

    case DEVICE_CONTROL_DMA_SYNC: {
        struct device_dma_sync_span sync_spans[DEVICE_DMA_SYNC_MAX_SPANS];
        size_t sync_count = 0U;
        uint32_t cbom_size;
        enum syscall_abi_result err;

        if (
            arguments->a2 > DEVICE_DMA_SYNC_MAX_BYTES
            || arguments->a3 > UINT32_MAX
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return SYSCALL_ABI_ARGUMENT;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        cbom_size = state->cbom_block_size;
        err = device_core_resolve_dma_sync(
            state,
            profile,
            context->process,
            caller_ep,
            arguments->a1,
            (size_t)arguments->a2,
            (uint32_t)arguments->a3,
            sync_spans,
            &sync_count
        );
        if (err == SYSCALL_ABI_OK) {
            for (size_t i = 0U; i < sync_count; ++i) {
                riscv_dma_sync_phys_range(
                    sync_spans[i].physical_address,
                    sync_spans[i].length,
                    (uint32_t)arguments->a3,
                    cbom_size
                );
            }
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return err;
    }

    default:
        return SYSCALL_ABI_ARGUMENT;
    }
}

enum syscall_return device_control_handle_captured_user_ecall(
    struct hart *hart,
    struct trap_frame *frame,
    const struct syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    const struct kernel_objects *objects =
        kernel_object_runtime_registry();
    const struct endpoint_registry *registry =
        ipc_runtime_registry();
    const struct frame_ownership *ownership =
        frame_ownership_runtime_ledger();
    struct device_core_state *state = device_runtime_state();
    const struct process *proc;
    const struct privilege_profile *profile = NULL;
    endpoint_t caller_ep;
    enum syscall_abi_result res;

    (void)hart;
    if (
        objects == NULL
        || registry == NULL
        || ownership == NULL
        || state == NULL
        || context == NULL
        || context->process.slot >= PROCESS_CAPACITY
    ) {
        return return_result(frame, SYSCALL_ABI_STATE);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    proc = &objects->processes[context->process.slot];
    if (
        proc->slot_state != KERNEL_OBJECT_SLOT_LIVE
        || proc->generation != context->process.generation
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return return_result(frame, SYSCALL_ABI_STATE);
    }
    caller_ep = proc->primary_endpoint;
    if (
        privilege_profile_resolve(registry, proc->privilege_profile, &profile)
            != ENDPOINT_OK
        || profile == NULL
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return return_result(frame, SYSCALL_ABI_UNAUTHORIZED);
    }
    res = device_control_dispatch_locked(
        state, registry, objects, ownership, context, arguments, profile, caller_ep
    );
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
    return return_result(frame, res);
}
