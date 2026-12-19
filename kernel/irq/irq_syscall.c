#include "kernel/irq/irq_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/irq/irq_core.h"
#include "kernel/irq/irq_runtime.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

struct irq_user_span {
    uintptr_t physical_address;
    size_t length;
};

static enum micros_syscall_abi_result resolve_user_write_spans(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    size_t length,
    struct irq_user_span spans[2],
    size_t *span_count_out
)
{
    size_t remaining = length;
    uint64_t virtual_cursor = user_address;
    size_t span_count = 0;

    if (
        length == 0
        || length > sizeof(struct micros_irq_source_info)
        || user_address < MICROS_USER_VIRTUAL_BASE
        || length > MICROS_USER_VIRTUAL_END
        || user_address > MICROS_USER_VIRTUAL_END - length
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0) {
        uint64_t physical_address = 0;
        uint32_t permissions = 0;
        size_t contiguous = 0;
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
            || (permissions & MICROS_SV39_PERMISSION_WRITE) != MICROS_SV39_PERMISSION_WRITE
            || contiguous == 0
            || span_count >= 2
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
    const struct irq_user_span *spans,
    size_t span_count,
    const uint8_t *src
)
{
    size_t offset = 0;

    for (size_t i = 0; i < span_count; ++i) {
        uint8_t *dst = (uint8_t *)micros_phys_to_virt((uint64_t)spans[i].physical_address);

        for (size_t j = 0; j < spans[i].length; ++j) {
            dst[j] = src[offset + j];
        }
        offset += spans[i].length;
    }
}

enum micros_syscall_return micros_irq_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    struct micros_irq_router *router = micros_irq_runtime_router();
    const struct micros_irq_ops *ops = micros_irq_runtime_ops();
    const struct micros_endpoint_registry *registry = micros_ipc_runtime_registry();
    const struct micros_kernel_objects *objects = micros_kernel_object_runtime_registry();
    micros_endpoint_t caller_endpoint = MICROS_ENDPOINT_NONE;
    enum micros_syscall_abi_result result = MICROS_SYSCALL_ABI_ARGUMENT;

    (void)hart;
    if (frame == NULL || context == NULL || arguments == NULL) {
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    if (router == NULL || registry == NULL || objects == NULL) {
        frame->a0 = (uint64_t)(int64_t)MICROS_SYSCALL_ABI_STATE;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    if (micros_endpoint_pack(context->process, &caller_endpoint) != MICROS_ENDPOINT_OK) {
        frame->a0 = (uint64_t)(int64_t)MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    if (arguments->a5 != 0 || arguments->a6 != 0) {
        frame->a0 = (uint64_t)(int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }

    switch (arguments->a0) {
    case MICROS_IRQ_CONTROL_REGISTER: {
        struct irq_user_span spans[2];
        size_t span_count = 0;
        micros_irq_hook_t hook = MICROS_IRQ_HOOK_NONE;

        if (arguments->a1 > UINT32_MAX || arguments->a2 > UINT32_MAX) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = resolve_user_write_spans(
            context->process, arguments->a4, sizeof(hook), spans, &span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = micros_irq_router_register(
            router,
            registry,
            objects,
            context->process,
            caller_endpoint,
            (uint32_t)arguments->a1,
            (uint32_t)arguments->a2,
            arguments->a3,
            ops,
            &hook
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, (const uint8_t *)&hook);
        }
        break;
    }
    case MICROS_IRQ_CONTROL_UNREGISTER:
        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_irq_router_unregister(
            router, context->process, caller_endpoint, arguments->a1, ops
        );
        break;
    case MICROS_IRQ_CONTROL_REENABLE:
        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_irq_router_reenable(
            router, context->process, caller_endpoint, arguments->a1, ops
        );
        break;
    case MICROS_IRQ_CONTROL_MASK:
        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_irq_router_mask(
            router, context->process, caller_endpoint, arguments->a1, ops
        );
        break;
    case MICROS_IRQ_CONTROL_SET_POLICY:
        if (arguments->a1 > UINT32_MAX || arguments->a2 > UINT32_MAX
            || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_irq_router_set_policy(
            router,
            registry,
            objects,
            context->process,
            (micros_endpoint_t)arguments->a1,
            (uint32_t)arguments->a2,
            ops
        );
        break;
    case MICROS_IRQ_CONTROL_QUERY: {
        struct irq_user_span spans[2];
        size_t span_count = 0;
        struct micros_irq_source_info info = {0};

        if (arguments->a1 > UINT32_MAX || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_irq_router_query(
            router,
            registry,
            objects,
            context->process,
            caller_endpoint,
            (uint32_t)arguments->a1,
            &info
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = resolve_user_write_spans(
            context->process, arguments->a2, sizeof(info), spans, &span_count
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, (const uint8_t *)&info);
        }
        break;
    }
    case MICROS_IRQ_CONTROL_SET_AFFINITY:
        if (arguments->a1 > UINT32_MAX || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_irq_router_set_affinity(
            router,
            registry,
            objects,
            context->process,
            caller_endpoint,
            (uint32_t)arguments->a1,
            arguments->a2,
            ops
        );
        break;
    case MICROS_IRQ_CONTROL_GET_AFFINITY: {
        struct irq_user_span spans[2];
        size_t span_count = 0;
        struct micros_irq_affinity_info info;

        if (arguments->a1 > UINT32_MAX || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_irq_router_get_affinity(
            router,
            registry,
            objects,
            context->process,
            caller_endpoint,
            (uint32_t)arguments->a1,
            ops,
            &info
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = resolve_user_write_spans(
            context->process, arguments->a2, sizeof(info), spans, &span_count
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, (const uint8_t *)&info);
        }
        break;
    }
    default:
        result = MICROS_SYSCALL_ABI_ARGUMENT;
        break;
    }

    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}
