#include "kernel/ipc/ipc_filter_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "lib/runtime/memory.h"
#include "micros/ipc_abi.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

struct ipc_filter_user_span {
    uintptr_t physical_address;
    size_t length;
};

static enum syscall_abi_result resolve_user_spans(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    size_t length,
    uint32_t required_permissions,
    struct ipc_filter_user_span spans[2],
    size_t *span_count_out
)
{
    size_t remaining = length;
    uint64_t cursor = user_address;
    size_t span_count = 0;

    if (
        length == 0
        || length > IPC_FILTER_MAX_ELEMENTS * sizeof(struct ipc_filter_element)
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
    const struct ipc_filter_user_span *spans,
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
    const struct ipc_filter_user_span *spans,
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

static uint64_t map_ipc_result_u64(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    enum micros_ipc_error err
)
{
    uint64_t mapped = 0;

    if (!ipc_abi_map_error(err, &mapped)) {
        TRAP_PANIC(
            hart == NULL ? 0 : hart->hardware_id, "ipc-filter-invariant", frame
        );
    }
    return mapped;
}

enum micros_syscall_return ipc_filter_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    struct micros_endpoint_registry *registry =
        ipc_runtime_authoritative_registry();
    struct ipc_filter_registry *filter_reg =
        ipc_filter_runtime_authoritative_registry();
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    endpoint_t caller_endpoint = ENDPOINT_NONE;

    if (frame == NULL || context == NULL || arguments == NULL) {
        return SYSCALL_RETURN_NORMAL;
    }
    if (registry == NULL || filter_reg == NULL || objects == NULL) {
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_STATE;
        return SYSCALL_RETURN_NORMAL;
    }
    if (endpoint_pack(context->process, &caller_endpoint) != ENDPOINT_OK) {
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_DEAD_ENDPOINT;
        return SYSCALL_RETURN_NORMAL;
    }
    if (arguments->a5 != 0 || arguments->a6 != 0) {
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
        return SYSCALL_RETURN_NORMAL;
    }

    switch (arguments->a0) {
    case IPC_FILTER_ADD_BLACKLIST:
    case IPC_FILTER_ADD_WHITELIST: {
        struct ipc_filter_element elements[IPC_FILTER_MAX_ELEMENTS];
        struct ipc_filter_user_span spans[2];
        size_t span_count = 0;
        size_t count;
        uint32_t ftype = arguments->a0 == IPC_FILTER_ADD_BLACKLIST
            ? IPC_FILTER_TYPE_BLACKLIST
            : IPC_FILTER_TYPE_WHITELIST;
        enum syscall_abi_result span_res;
        enum micros_ipc_error ipc_err;

        if (arguments->a2 == 0 || arguments->a2 > IPC_FILTER_MAX_ELEMENTS
            || arguments->a3 != 0 || arguments->a4 != 0
            || (arguments->a1 % _Alignof(struct ipc_filter_element)) != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        count = (size_t)arguments->a2;
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        span_res = resolve_user_spans(
            context->process,
            arguments->a1,
            count * sizeof(struct ipc_filter_element),
            SV39_PERMISSION_READ,
            spans,
            &span_count
        );
        if (span_res != SYSCALL_ABI_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            frame->a0 = (uint64_t)(int64_t)span_res;
            break;
        }
        copy_from_spans((uint8_t *)elements, spans, span_count);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        ipc_err = ipc_filter_add(
            filter_reg, registry, objects, caller_endpoint, ftype, elements, count
        );
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        frame->a0 = map_ipc_result_u64(hart, frame, ipc_err);
        break;
    }
    case IPC_FILTER_CLEAR: {
        size_t cleared = 0;
        enum micros_ipc_error ipc_err;

        if (arguments->a1 != 0 || arguments->a2 != 0
            || arguments->a3 != 0 || arguments->a4 != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        ipc_err = ipc_filter_clear(
            filter_reg, registry, objects, caller_endpoint, &cleared
        );
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        if (ipc_err != IPC_OK) {
            frame->a0 = map_ipc_result_u64(hart, frame, ipc_err);
        } else {
            frame->a0 = (uint64_t)cleared;
        }
        break;
    }
    case IPC_FILTER_STATUS: {
        struct ipc_filter_status status;
        struct ipc_filter_user_span spans[2];
        size_t span_count = 0;
        enum micros_ipc_error ipc_err;
        enum syscall_abi_result span_res;

        (void)micros_runtime_memset(&status, 0, sizeof(status));

        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0
            || (arguments->a1 % _Alignof(struct ipc_filter_status)) != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        ipc_err = ipc_filter_status(
            filter_reg, registry, objects, caller_endpoint, &status
        );
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        if (ipc_err != IPC_OK) {
            frame->a0 = map_ipc_result_u64(hart, frame, ipc_err);
            break;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        span_res = resolve_user_spans(
            context->process,
            arguments->a1,
            sizeof(status),
            SV39_PERMISSION_WRITE,
            spans,
            &span_count
        );
        if (span_res != SYSCALL_ABI_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            frame->a0 = (uint64_t)(int64_t)span_res;
            break;
        }
        copy_to_spans(spans, span_count, (const uint8_t *)&status);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_OK;
        break;
    }
    case IPC_FILTER_SET_ALARM: {
        enum micros_ipc_error ipc_err;

        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            break;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        ipc_err = ipc_filter_set_alarm(
            filter_reg, registry, objects, caller_endpoint,
            arguments->a1, riscv_read_time()
        );
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        frame->a0 = map_ipc_result_u64(hart, frame, ipc_err);
        break;
    }
    default:
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
        break;
    }
    return SYSCALL_RETURN_NORMAL;
}
