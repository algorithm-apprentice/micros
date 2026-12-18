#include "kernel/platform/platform_control_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/platform/platform_control_core.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/platform_info.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static struct micros_platform_snapshot platform_snapshot_scratch;

enum {
    PLATFORM_USER_MAX_SPANS = 2,
};

struct platform_user_span {
    uintptr_t physical_address;
    size_t length;
};

static enum micros_syscall_abi_result resolve_user_spans(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    size_t length,
    uint32_t required_perm,
    struct platform_user_span spans[PLATFORM_USER_MAX_SPANS],
    size_t *span_count_out
)
{
    size_t remaining = length;
    uint64_t virtual_cursor = user_address;
    size_t span_count = 0U;

    if (
        length == 0U
        || length > sizeof(platform_snapshot_scratch)
        || user_address < MICROS_USER_VIRTUAL_BASE
        || length > MICROS_USER_VIRTUAL_END
        || user_address > MICROS_USER_VIRTUAL_END - length
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0U) {
        uint64_t physical_address = 0U;
        uint32_t permissions = 0U;
        size_t contiguous = 0U;
        size_t chunk;
        enum micros_user_address_space_error error =
            micros_user_address_space_translate(
                caller_process,
                virtual_cursor,
                &physical_address,
                &permissions,
                &contiguous
            );

        if (
            error != MICROS_USER_ADDRESS_SPACE_OK
            || (permissions & required_perm) != required_perm
            || contiguous == 0U
            || span_count >= PLATFORM_USER_MAX_SPANS
        ) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
        chunk = remaining < contiguous ? remaining : contiguous;
        spans[span_count].physical_address = (uintptr_t)physical_address;
        spans[span_count].length = chunk;
        ++span_count;
        virtual_cursor += chunk;
        remaining -= chunk;
    }
    *span_count_out = span_count;
    return MICROS_SYSCALL_ABI_OK;
}

static void copy_to_spans(
    const struct platform_user_span *spans,
    size_t span_count,
    const uint8_t *src,
    size_t length
)
{
    size_t offset = 0U;

    for (size_t i = 0U; i < span_count && offset < length; ++i) {
        uint8_t *dst = (uint8_t *)micros_phys_to_virt((uint64_t)spans[i].physical_address);
        size_t take = length - offset;

        if (take > spans[i].length) {
            take = spans[i].length;
        }
        for (size_t j = 0U; j < take; ++j) {
            dst[j] = src[offset + j];
        }
        offset += take;
    }
}

enum micros_syscall_return micros_platform_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    const struct micros_endpoint_registry *registry = micros_ipc_runtime_registry();
    const struct micros_kernel_objects *objects = micros_kernel_object_runtime_registry();
    enum micros_syscall_abi_result result = MICROS_SYSCALL_ABI_ARGUMENT;

    (void)hart;
    if (frame == NULL || context == NULL || arguments == NULL) {
        return MICROS_SYSCALL_RETURN_NORMAL;
    }

    result = micros_platform_control_authorize(registry, objects, context->process);
    if (result != MICROS_SYSCALL_ABI_OK) {
        frame->a0 = (uint64_t)(int64_t)result;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }

    if (arguments->a0 == MICROS_PLATFORM_CONTROL_QUERY_INFO) {
        struct platform_user_span spans[PLATFORM_USER_MAX_SPANS];
        size_t span_count = 0U;
        const struct micros_hart *boot_hart = micros_kernel_object_runtime_boot_hart();
        uint64_t boot_hart_id = boot_hart != NULL ? boot_hart->hardware_id : 0U;
        uint32_t online_harts = (uint32_t)micros_smp_online_hart_count();

        if (
            arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else {
            if (online_harts == 0U) {
                online_harts = 1U;
            }
            result = resolve_user_spans(
                context->process,
                arguments->a1,
                sizeof(platform_snapshot_scratch),
                MICROS_SV39_PERMISSION_WRITE,
                spans,
                &span_count
            );
            if (result == MICROS_SYSCALL_ABI_OK) {
                result = micros_platform_control_fill_snapshot(
                    micros_platform_info(),
                    boot_hart_id,
                    online_harts,
                    &platform_snapshot_scratch
                );
                if (result == MICROS_SYSCALL_ABI_OK) {
                    copy_to_spans(
                        spans,
                        span_count,
                        (const uint8_t *)&platform_snapshot_scratch,
                        sizeof(platform_snapshot_scratch)
                    );
                }
            }
        }
    } else {
        result = MICROS_SYSCALL_ABI_ARGUMENT;
    }

    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}
