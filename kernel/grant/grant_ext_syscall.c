#include "kernel/grant/grant_ext_syscall.h"

#include "kernel/smp/smp_runtime.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/grant/grant_copy_internal.h"
#include "kernel/grant/grant_ext.h"
#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "lib/runtime/memory.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_copy.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

struct grant_ext_user_span {
    uintptr_t physical_address;
    size_t length;
};

struct grant_ext_sv39_copy_ctx {
    const struct micros_kernel_objects *objects;
    bool dropped_mm;
};

static enum syscall_abi_result resolve_user_spans(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    size_t length,
    uint32_t required_permissions,
    struct grant_ext_user_span spans[2],
    size_t *span_count_out
)
{
    size_t remaining = length;
    uint64_t cursor = user_address;
    size_t span_count = 0;

    if (
        length == 0
        || length > GRANT_EXT_VECT_MAX * sizeof(struct grant_vec_entry)
        || user_address < MICROS_USER_VIRTUAL_BASE
        || length > USER_VIRTUAL_END
        || user_address > USER_VIRTUAL_END - length
    ) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0) {
        uint64_t pa = 0;
        uint32_t perms = 0;
        size_t contiguous = 0;
        size_t chunk;
        enum user_address_space_error err =
            user_address_space_translate(
                caller_process, cursor, &pa, &perms, &contiguous
            );

        if (
            err != USER_ADDRESS_SPACE_OK
            || (perms & required_permissions) != required_permissions
            || contiguous == 0
            || span_count >= 2
        ) {
            return SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = remaining < contiguous ? remaining : contiguous;
        spans[span_count].physical_address = (uintptr_t)pa;
        spans[span_count].length = chunk;
        ++span_count;
        cursor += chunk;
        remaining -= chunk;
    }
    *span_count_out = span_count;
    return SYSCALL_ABI_OK;
}

static void copy_from_spans(
    uint8_t *dst,
    const struct grant_ext_user_span *spans,
    size_t span_count
)
{
    size_t offset = 0U;

    for (size_t i = 0U; i < span_count; ++i) {
        (void)micros_runtime_memcpy(
            dst + offset,
            micros_phys_to_virt_const((uint64_t)spans[i].physical_address),
            spans[i].length
        );
        offset += spans[i].length;
    }
}

static void copy_to_spans(
    const struct grant_ext_user_span *spans,
    size_t span_count,
    const uint8_t *src
)
{
    size_t offset = 0U;

    for (size_t i = 0U; i < span_count; ++i) {
        (void)micros_runtime_memcpy(
            micros_phys_to_virt((uint64_t)spans[i].physical_address),
            src + offset,
            spans[i].length
        );
        offset += spans[i].length;
    }
}

static uint64_t map_grant_result_u64(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum micros_grant_error err
)
{
    uint64_t mapped = 0;

    if (!grant_abi_map_error(err, &mapped)) {
        TRAP_PANIC(
            hart == NULL ? 0 : hart->hardware_id, "grant-ext-invariant", frame
        );
    }
    return mapped;
}

static enum micros_grant_error ext_sv39_copy_cb(
    void *ctx,
    const struct grant_copy_authority *authority,
    uintptr_t local_address,
    bool *remote_fault_out
)
{
    struct grant_ext_sv39_copy_ctx *copy_ctx = ctx;
    struct grant_copy_range_plan remote_plan;
    struct grant_copy_range_plan local_plan;
    struct tty_device_authority device_authority;
    const struct tty_device_authority *device_ptr = NULL;
    enum tty_device_authority_status device_status;
    enum micros_grant_error remote_err;
    enum micros_grant_error local_err;
    enum micros_grant_error plan_err;
    const struct grant_copy_range_plan *src_plan;
    const struct grant_copy_range_plan *dst_plan;
    uintptr_t saved_status;
    bool released_grant_for_tty = false;

    *remote_fault_out = false;
    (void)micros_runtime_memset(&remote_plan, 0, sizeof(remote_plan));
    (void)micros_runtime_memset(&local_plan, 0, sizeof(local_plan));
    saved_status = riscv_irq_save();
    if (frame_ownership_runtime_ledger() == NULL) {
        riscv_irq_restore(saved_status);
        return GRANT_ERROR_INVARIANT;
    }
    device_status = tty_handoff_runtime_inspect_device_binding(
        copy_ctx->objects, &device_authority
    );
    if (device_status == TTY_DEVICE_AUTHORITY_INVARIANT) {
        riscv_irq_restore(saved_status);
        return GRANT_ERROR_INVARIANT;
    }
    if (device_status == TTY_DEVICE_AUTHORITY_ACTIVE) {
        device_ptr = &device_authority;
        if (
            tty_device_range_intersects(
                device_ptr,
                authority->grantor,
                authority->remote_address,
                authority->length
            )
            || tty_device_range_intersects(
                device_ptr,
                authority->grantee,
                local_address,
                authority->length
            )
        ) {
            /* TTY UART leaf validation acquires scratch MM internally; drop GRANT and MM
             * only for device-intersecting ranges (which reject with FAULT without copying). */
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            released_grant_for_tty = true;
            copy_ctx->dropped_mm = true;
        } else {
            device_ptr = NULL;
        }
    }
    remote_err = grant_copy_plan_range(
        authority->grantor,
        authority->remote_address,
        authority->length,
        authority->required_permission == GRANT_PERMISSION_READ
            ? SV39_PERMISSION_READ
            : SV39_PERMISSION_WRITE,
        device_ptr,
        &remote_plan
    );
    local_err = grant_copy_plan_range(
        authority->grantee,
        local_address,
        authority->length,
        authority->required_permission == GRANT_PERMISSION_READ
            ? SV39_PERMISSION_WRITE
            : SV39_PERMISSION_READ,
        device_ptr,
        &local_plan
    );
    if (remote_err == GRANT_ERROR_INVARIANT || local_err == GRANT_ERROR_INVARIANT) {
        riscv_irq_restore(saved_status);
        if (released_grant_for_tty) {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        }
        return GRANT_ERROR_INVARIANT;
    }
    if (remote_err == GRANT_ERROR_PHASE || local_err == GRANT_ERROR_PHASE) {
        riscv_irq_restore(saved_status);
        if (released_grant_for_tty) {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        }
        return GRANT_ERROR_PHASE;
    }
    if (remote_err != GRANT_OK || local_err != GRANT_OK) {
        if (remote_err != GRANT_OK) {
            *remote_fault_out = true;
        }
        riscv_irq_restore(saved_status);
        if (released_grant_for_tty) {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        }
        return GRANT_ERROR_FAULT;
    }
    src_plan = authority->required_permission == GRANT_PERMISSION_READ
        ? &remote_plan : &local_plan;
    dst_plan = authority->required_permission == GRANT_PERMISSION_READ
        ? &local_plan : &remote_plan;
    plan_err = grant_copy_plan_validate(src_plan, dst_plan, authority->length);
    if (plan_err != GRANT_OK) {
        riscv_irq_restore(saved_status);
        if (released_grant_for_tty) {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
        }
        return plan_err;
    }
    grant_copy_commit(src_plan, dst_plan, authority->length);
    riscv_irq_restore(saved_status);
    if (released_grant_for_tty) {
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    }
    return GRANT_OK;
}

enum micros_syscall_return grant_ext_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    struct grant_ext_registry *ext_reg =
        grant_ext_runtime_authoritative_registry();
    const struct micros_grant_registry *direct_reg =
        grant_runtime_registry();
    const struct micros_endpoint_registry *endpoint_registry =
        ipc_runtime_registry();
    const struct micros_kernel_objects *objects =
        kernel_object_runtime_registry();

    if (frame == NULL || context == NULL || arguments == NULL) {
        return SYSCALL_RETURN_NORMAL;
    }
    if (ext_reg == NULL || endpoint_registry == NULL || objects == NULL) {
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_STATE;
        return SYSCALL_RETURN_NORMAL;
    }

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    switch (arguments->a0) {
    case GRANT_EXT_CREATE: {
        struct grant_ext_create desc;
        struct grant_ext_create_plan plan;
        struct grant_ext_user_span spans[2];
        size_t span_count = 0;
        grant_ext_t created = GRANT_EXT_NONE;
        enum syscall_abi_result span_res;
        enum micros_grant_error grant_err;

        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0
            || arguments->a5 != 0 || arguments->a6 != 0
            || (arguments->a1 % _Alignof(struct grant_ext_create)) != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        span_res = resolve_user_spans(
            context->process, arguments->a1, sizeof(desc),
            SV39_PERMISSION_READ, spans, &span_count
        );
        if (span_res != SYSCALL_ABI_OK) {
            frame->a0 = (uint64_t)(int64_t)span_res;
            break;
        }
        copy_from_spans((uint8_t *)&desc, spans, span_count);
        grant_err = grant_ext_prepare_create(
            ext_reg, endpoint_registry, objects, context->process, &desc, &plan
        );
        if (grant_err != GRANT_OK) {
            frame->a0 = map_grant_result_u64(hart, frame, grant_err);
            break;
        }
        if (plan.desc.kind == GRANT_EXT_KIND_DIRECT
            || plan.desc.kind == GRANT_EXT_KIND_MAGIC) {
            struct tty_device_authority device_authority;
            enum tty_device_authority_status device_status =
                tty_handoff_runtime_inspect_device_binding(
                    objects, &device_authority
                );

            if (device_status == TTY_DEVICE_AUTHORITY_INVARIANT) {
                TRAP_PANIC(
                    hart == NULL ? 0 : hart->hardware_id,
                    "grant-ext-device-invariant", frame
                );
            }
            if (device_status == TTY_DEVICE_AUTHORITY_ACTIVE
                && tty_device_range_intersects(
                    &device_authority, plan.owner_process,
                    (uintptr_t)plan.desc.base_or_offset, (size_t)plan.desc.length
                )) {
                frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_MEMORY_FAULT;
                break;
            }
        }
        grant_ext_commit_create_prevalidated(ext_reg, &plan, &created);
        frame->a0 = created;
        break;
    }
    case GRANT_EXT_REVOKE: {
        bool faulted = false;
        enum micros_grant_error grant_err;

        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0
            || arguments->a5 != 0 || arguments->a6 != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        grant_err = grant_ext_revoke(
            ext_reg, endpoint_registry, objects, context->process, arguments->a1, &faulted
        );
        if (grant_err != GRANT_OK) {
            frame->a0 = map_grant_result_u64(hart, frame, grant_err);
        } else {
            frame->a0 = faulted
                ? (uint64_t)GRANT_EXT_REVOKE_FAULTED
                : (uint64_t)GRANT_EXT_REVOKE_OK;
        }
        break;
    }
    case GRANT_EXT_INSPECT: {
        struct grant_ext_info info;
        struct grant_ext_user_span spans[2];
        size_t span_count = 0;
        enum syscall_abi_result span_res;
        enum micros_grant_error grant_err;

        (void)micros_runtime_memset(&info, 0, sizeof(info));

        if (arguments->a3 != 0 || arguments->a4 != 0
            || arguments->a5 != 0 || arguments->a6 != 0
            || (arguments->a2 % _Alignof(struct grant_ext_info)) != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        grant_err = grant_ext_inspect(
            ext_reg, endpoint_registry, objects, context->process, arguments->a1, &info
        );
        if (grant_err != GRANT_OK) {
            frame->a0 = map_grant_result_u64(hart, frame, grant_err);
            break;
        }
        span_res = resolve_user_spans(
            context->process, arguments->a2, sizeof(info),
            SV39_PERMISSION_WRITE, spans, &span_count
        );
        if (span_res != SYSCALL_ABI_OK) {
            frame->a0 = (uint64_t)(int64_t)span_res;
            break;
        }
        copy_to_spans(spans, span_count, (const uint8_t *)&info);
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_OK;
        break;
    }
    case GRANT_EXT_VSAFECOPY: {
        struct grant_vec_entry entries[GRANT_EXT_VECT_MAX];
        struct grant_ext_user_span spans[2];
        struct grant_ext_sv39_copy_ctx copy_ctx = {
            .objects = objects,
            .dropped_mm = false,
        };
        size_t span_count = 0;
        size_t count;
        size_t completed = 0;
        enum syscall_abi_result span_res;
        enum micros_grant_error grant_err;

        if (arguments->a2 == 0 || arguments->a2 > GRANT_EXT_VECT_MAX
            || arguments->a3 != 0 || arguments->a4 != 0
            || arguments->a5 != 0 || arguments->a6 != 0
            || (arguments->a1 % _Alignof(struct grant_vec_entry)) != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        count = (size_t)arguments->a2;
        span_res = resolve_user_spans(
            context->process,
            arguments->a1,
            count * sizeof(struct grant_vec_entry),
            SV39_PERMISSION_READ | SV39_PERMISSION_WRITE,
            spans,
            &span_count
        );
        if (span_res != SYSCALL_ABI_OK) {
            frame->a0 = (uint64_t)(int64_t)span_res;
            break;
        }
        copy_from_spans((uint8_t *)entries, spans, span_count);
        grant_err = grant_ext_vsafecopy(
            ext_reg, direct_reg, endpoint_registry, objects,
            context->process, entries, count, ext_sv39_copy_cb, &copy_ctx, &completed
        );
        if (grant_err != GRANT_OK) {
            frame->a0 = map_grant_result_u64(hart, frame, grant_err);
            break;
        }
        if (copy_ctx.dropped_mm) {
            span_res = resolve_user_spans(
                context->process,
                arguments->a1,
                count * sizeof(struct grant_vec_entry),
                SV39_PERMISSION_WRITE,
                spans,
                &span_count
            );
            if (span_res != SYSCALL_ABI_OK) {
                frame->a0 = (uint64_t)(int64_t)span_res;
                break;
            }
        }
        copy_to_spans(spans, span_count, (const uint8_t *)entries);
        frame->a0 = (uint64_t)completed;
        break;
    }
    case GRANT_EXT_VALIDATE: {
        enum micros_grant_error grant_err;

        if (arguments->a1 > UINT32_MAX || arguments->a5 > UINT32_MAX || arguments->a6 != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        grant_err = grant_ext_validate_range(
            ext_reg, direct_reg, endpoint_registry, objects,
            context->process,
            (endpoint_t)arguments->a1,
            arguments->a2,
            arguments->a3,
            arguments->a4,
            (uint32_t)arguments->a5
        );
        frame->a0 = map_grant_result_u64(hart, frame, grant_err);
        break;
    }
    default:
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
        break;
    }
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_RETURN_NORMAL;
}
