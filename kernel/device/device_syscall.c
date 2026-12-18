#include "kernel/device/device_syscall.h"

#include <stddef.h>
#include <stdint.h>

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

static enum micros_syscall_abi_result resolve_user_spans(
    struct micros_process_handle caller_process,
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
        || length > MICROS_SV39_PAGE_SIZE
        || user_address < MICROS_USER_VIRTUAL_BASE
        || length > MICROS_USER_VIRTUAL_END
        || user_address > MICROS_USER_VIRTUAL_END - length
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0U) {
        uint64_t pa = 0U;
        uint32_t perms = 0U;
        size_t contiguous = 0U;
        size_t chunk;
        enum micros_user_address_space_error err =
            micros_user_address_space_translate(
                caller_process, cursor, &pa, &perms, &contiguous
            );

        if (
            err != MICROS_USER_ADDRESS_SPACE_OK
            || (perms & required_perm) != required_perm
            || contiguous == 0U
            || count >= 2U
        ) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = remaining < contiguous ? remaining : contiguous;
        spans[count].physical_address = pa;
        spans[count].length = chunk;
        ++count;
        cursor += chunk;
        remaining -= chunk;
    }
    *span_count_out = count;
    return MICROS_SYSCALL_ABI_OK;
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
            (const uint8_t *)micros_phys_to_virt_const(spans[i].physical_address);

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
        uint8_t *dst = (uint8_t *)micros_phys_to_virt(spans[i].physical_address);

        for (size_t j = 0U; j < spans[i].length; ++j) {
            dst[j] = src[offset + j];
        }
        offset += spans[i].length;
    }
}

static enum micros_syscall_return return_result(
    struct micros_trap_frame *frame,
    enum micros_syscall_abi_result result
)
{
    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}

enum micros_syscall_return micros_device_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    const struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_registry();
    const struct micros_endpoint_registry *registry =
        micros_ipc_runtime_registry();
    const struct micros_frame_ownership *ownership =
        micros_frame_ownership_runtime_ledger();
    struct micros_device_core_state *state = micros_device_runtime_state();
    const struct micros_process *proc;
    const struct micros_privilege_profile *profile = NULL;
    micros_endpoint_t caller_ep;
    uint64_t command = arguments->a0;

    (void)hart;
    if (
        objects == NULL
        || registry == NULL
        || ownership == NULL
        || state == NULL
        || context == NULL
        || context->process.slot >= MICROS_PROCESS_CAPACITY
    ) {
        return return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    proc = &objects->processes[context->process.slot];
    if (
        proc->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || proc->generation != context->process.generation
    ) {
        return return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    caller_ep = proc->primary_endpoint;
    if (
        micros_privilege_profile_resolve(registry, proc->privilege_profile, &profile)
            != MICROS_ENDPOINT_OK
        || profile == NULL
    ) {
        return return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
    }

    switch (command) {
    case MICROS_DEVICE_CONTROL_QUERY_SLOTS: {
        struct device_user_span spans[2];
        size_t span_count = 0U;
        struct micros_device_slot_snapshot snap;
        enum micros_syscall_abi_result err;

        if (!micros_device_core_caller_has_access(state, profile, caller_ep)) {
            return return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
        }
        if (arguments->a2 != sizeof(snap) || arguments->a3 != 0U || arguments->a4 != 0U) {
            return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        err = resolve_user_spans(
            context->process, arguments->a1, sizeof(snap),
            MICROS_SV39_PERMISSION_WRITE, spans, &span_count
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        micros_device_core_query_slots(state, &snap);
        copy_to_spans(spans, span_count, &snap);
        return return_result(frame, MICROS_SYSCALL_ABI_OK);
    }

    case MICROS_DEVICE_CONTROL_SET_POLICY: {
        struct device_user_span spans[2];
        size_t span_count = 0U;
        struct micros_device_policy_spec spec;
        const struct micros_endpoint_record *target_rec = NULL;
        micros_endpoint_t target_ep;
        enum micros_syscall_abi_result err;

        if (!micros_device_core_caller_has_policy_authority(profile)) {
            return return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
        }
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a3 != sizeof(spec)
            || arguments->a4 != 0U
        ) {
            return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        target_ep = (micros_endpoint_t)arguments->a1;
        err = resolve_user_spans(
            context->process, arguments->a2, sizeof(spec),
            MICROS_SV39_PERMISSION_READ, spans, &span_count
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        copy_from_spans(&spec, spans, span_count);
        /* Allow revocation on dead endpoints, but require live endpoint to grant capabilities. */
        if (spec.window_count != 0U || spec.max_dma_pages != 0U) {
            if (micros_endpoint_resolve_active(registry, objects, target_ep, &target_rec)
                    != MICROS_ENDPOINT_OK
                || target_rec == NULL) {
                return return_result(frame, MICROS_SYSCALL_ABI_DEAD_ENDPOINT);
            }
        }
        err = micros_device_core_set_policy(
            state, target_ep, &spec, micros_device_runtime_detach_ops()
        );
        return return_result(frame, err);
    }

    case MICROS_DEVICE_CONTROL_QUERY_POLICY: {
        struct device_user_span spans[2];
        size_t span_count = 0U;
        struct micros_device_policy_spec spec;
        enum micros_syscall_abi_result err;

        if (arguments->a2 != sizeof(spec) || arguments->a3 != 0U || arguments->a4 != 0U) {
            return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        err = micros_device_core_query_policy(state, profile, caller_ep, &spec);
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        err = resolve_user_spans(
            context->process, arguments->a1, sizeof(spec),
            MICROS_SV39_PERMISSION_WRITE, spans, &span_count
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        copy_to_spans(spans, span_count, &spec);
        return return_result(frame, MICROS_SYSCALL_ABI_OK);
    }

    case MICROS_DEVICE_CONTROL_MMIO_MAP: {
        struct device_user_span req_spans[2];
        struct device_user_span out_spans[2];
        size_t req_count = 0U;
        size_t out_count = 0U;
        struct micros_device_mmio_map_request req;
        size_t binding_slot = 0U;
        uint64_t mapped_va = 0U;
        enum micros_syscall_abi_result err;
        enum micros_user_address_space_error map_err;

        if (arguments->a3 != 0U || arguments->a4 != 0U) {
            return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        err = resolve_user_spans(
            context->process, arguments->a1, sizeof(req),
            MICROS_SV39_PERMISSION_READ, req_spans, &req_count
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        err = resolve_user_spans(
            context->process, arguments->a2, sizeof(mapped_va),
            MICROS_SV39_PERMISSION_WRITE, out_spans, &out_count
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        copy_from_spans(&req, req_spans, req_count);
        err = micros_device_core_prepare_mmio_map(
            state, profile, context->process, caller_ep, &req, &binding_slot, &mapped_va
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        /* Publish mmio[] ledger under MM before installing live Sv39 PTEs so concurrent
         * BKL-free MM-locked classify_mmio_leaf() readers never observe an unrecorded MMIO leaf. */
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        micros_device_core_commit_mmio_map(
            state, binding_slot, context->process, caller_ep, mapped_va, &req
        );
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        map_err = micros_user_address_space_map_device_mmio(
            context->process,
            mapped_va,
            req.physical_base,
            (size_t)(req.length / MICROS_SV39_PAGE_SIZE)
        );
        if (map_err != MICROS_USER_ADDRESS_SPACE_OK) {
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
            micros_device_core_abort_mmio_map(state, binding_slot);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
            return return_result(
                frame,
                map_err == MICROS_USER_ADDRESS_SPACE_ERROR_OWNERSHIP
                    ? MICROS_SYSCALL_ABI_RANGE
                    : MICROS_SYSCALL_ABI_STATE
            );
        }
        copy_to_spans(out_spans, out_count, &mapped_va);
        return return_result(frame, MICROS_SYSCALL_ABI_OK);
    }

    case MICROS_DEVICE_CONTROL_MMIO_UNMAP: {
        if (!micros_device_core_caller_has_access(state, profile, caller_ep)) {
            return return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
        }
        if (arguments->a2 != 0U || arguments->a3 != 0U || arguments->a4 != 0U) {
            return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        return return_result(
            frame,
            micros_device_core_unmap_mmio(
                state,
                context->process,
                caller_ep,
                arguments->a1,
                micros_device_runtime_detach_ops()
            )
        );
    }

    case MICROS_DEVICE_CONTROL_DMA_PIN: {
        struct device_user_span out_spans[2];
        size_t out_count = 0U;
        uint64_t user_va = arguments->a1;
        uint64_t page_count = arguments->a2;
        uint64_t pa_out_va = arguments->a3;
        uint64_t pas[MICROS_DEVICE_DMA_PIN_BATCH_MAX];
        enum micros_syscall_abi_result err;

        if (
            arguments->a4 != 0U
            || page_count == 0U
            || page_count > MICROS_DEVICE_DMA_PIN_BATCH_MAX
            || (user_va & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U
            || user_va < MICROS_USER_VIRTUAL_BASE
            || user_va >= MICROS_USER_VIRTUAL_END
            || page_count * MICROS_SV39_PAGE_SIZE > MICROS_USER_VIRTUAL_END - user_va
        ) {
            return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        if (!micros_device_core_caller_has_access(state, profile, caller_ep)) {
            return return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
        }
        err = resolve_user_spans(
            context->process, pa_out_va, (size_t)page_count * sizeof(uint64_t),
            MICROS_SV39_PERMISSION_WRITE, out_spans, &out_count
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        for (size_t i = 0U; i < (size_t)page_count; ++i) {
            uint64_t va = user_va + (uint64_t)i * MICROS_SV39_PAGE_SIZE;
            uint64_t pa = 0U;
            uint32_t perms = 0U;
            struct micros_frame_owner owner;

            if (
                micros_user_address_space_lookup(context->process, va, &pa, &perms)
                    != MICROS_USER_ADDRESS_SPACE_OK
                || (perms & (MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE))
                    != (MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE)
                || micros_frame_ownership_lookup(ownership, pa, &owner)
                    != MICROS_FRAME_OWNERSHIP_OK
                || owner.kind != MICROS_FRAME_OWNER_VM_WIRED
                || owner.slot != context->process.slot
                || owner.generation != context->process.generation
            ) {
                return return_result(frame, MICROS_SYSCALL_ABI_MEMORY_FAULT);
            }
            pas[i] = pa;
        }
        err = micros_device_core_dma_pin_batch(
            state, profile, context->process, caller_ep,
            user_va, (size_t)page_count, pas
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        copy_to_spans(out_spans, out_count, pas);
        return return_result(frame, MICROS_SYSCALL_ABI_OK);
    }

    case MICROS_DEVICE_CONTROL_DMA_UNPIN: {
        if (!micros_device_core_caller_has_access(state, profile, caller_ep)) {
            return return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
        }
        if (
            arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a2 == 0U
            || arguments->a2 > MICROS_DEVICE_DMA_PIN_BATCH_MAX
        ) {
            return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        return return_result(
            frame,
            micros_device_core_dma_unpin_batch(
                state, context->process, caller_ep, arguments->a1, (size_t)arguments->a2
            )
        );
    }

    case MICROS_DEVICE_CONTROL_CLOCK_MS: {
        struct device_user_span out_spans[2];
        size_t out_count = 0U;
        uint64_t ms;
        enum micros_syscall_abi_result err;

        if (!micros_device_core_caller_has_access(state, profile, caller_ep)) {
            return return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
        }
        if (arguments->a2 != 0U || arguments->a3 != 0U || arguments->a4 != 0U) {
            return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
        }
        err = resolve_user_spans(
            context->process, arguments->a1, sizeof(ms),
            MICROS_SV39_PERMISSION_WRITE, out_spans, &out_count
        );
        if (err != MICROS_SYSCALL_ABI_OK) {
            return return_result(frame, err);
        }
        ms = micros_platform_ticks_to_ns(riscv_read_time()) / UINT64_C(1000000);
        copy_to_spans(out_spans, out_count, &ms);
        return return_result(frame, MICROS_SYSCALL_ABI_OK);
    }

    default:
        return return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
    }
}
