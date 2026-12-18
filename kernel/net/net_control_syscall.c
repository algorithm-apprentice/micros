#include "kernel/net/net_control_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/net/net_control_core.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static struct micros_net_control_state net_control_state;
static struct micros_virtio_net_dma net_dma;
static uint8_t net_frame_staging[MICROS_NET_ETH_FRAME_MAX];

struct net_user_span {
    uintptr_t physical_address;
    size_t length;
};

static uint32_t riscv_net_mmio_read32(void *context, uintptr_t base, uint32_t offset)
{
    (void)context;
    return *(const volatile uint32_t *)(micros_mmio_phys_to_virt((uint64_t)base) + (uintptr_t)offset);
}

static void riscv_net_mmio_write32(
    void *context,
    uintptr_t base,
    uint32_t offset,
    uint32_t value
)
{
    (void)context;
    *(volatile uint32_t *)(micros_mmio_phys_to_virt((uint64_t)base) + (uintptr_t)offset) = value;
}

static void riscv_net_fence(void *context)
{
    (void)context;
    riscv_mmio_fence();
}

static uint64_t riscv_net_identity_virt_to_phys(void *context, const void *ptr)
{
    (void)context;
    return micros_kernel_virt_to_phys(ptr);
}

static const struct micros_virtio_mmio_ops k_riscv_virtio_net_ops = {
    .context = NULL,
    .read32 = riscv_net_mmio_read32,
    .write32 = riscv_net_mmio_write32,
    .fence = riscv_net_fence,
    .virt_to_phys = riscv_net_identity_virt_to_phys,
};

void micros_net_control_runtime_reset(void)
{
    if (net_control_state.device.initialized && net_control_state.device.mmio_base != 0U) {
        riscv_net_mmio_write32(
            NULL,
            net_control_state.device.mmio_base,
            MICROS_VIRTIO_MMIO_REG_STATUS,
            0U
        );
        riscv_net_fence(NULL);
    }
    micros_net_control_reset(&net_control_state);
}

static enum micros_syscall_abi_result resolve_user_spans(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    size_t length,
    uint32_t required_perm,
    struct net_user_span spans[2],
    size_t *span_count_out
)
{
    size_t remaining = length;
    uint64_t virtual_cursor = user_address;
    size_t span_count = 0U;

    if (
        length == 0U
        || length > MICROS_NET_ETH_FRAME_MAX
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
            || span_count >= 2U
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

static void copy_from_spans(
    uint8_t *dst,
    const struct net_user_span *spans,
    size_t span_count
)
{
    size_t offset = 0U;

    for (size_t i = 0; i < span_count; ++i) {
        const uint8_t *src =
            (const uint8_t *)micros_phys_to_virt_const((uint64_t)spans[i].physical_address);

        for (size_t j = 0; j < spans[i].length; ++j) {
            dst[offset + j] = src[j];
        }
        offset += spans[i].length;
    }
}

static void copy_to_spans(
    const struct net_user_span *spans,
    size_t span_count,
    const uint8_t *src,
    size_t length
)
{
    size_t offset = 0U;

    for (size_t i = 0; i < span_count && offset < length; ++i) {
        uint8_t *dst = (uint8_t *)micros_phys_to_virt((uint64_t)spans[i].physical_address);
        size_t take = spans[i].length < (length - offset) ? spans[i].length : (length - offset);

        for (size_t j = 0; j < take; ++j) {
            dst[j] = src[offset + j];
        }
        offset += take;
    }
}

enum micros_syscall_return micros_net_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    const struct micros_endpoint_registry *registry = micros_ipc_runtime_registry();
    const struct micros_kernel_objects *objects = micros_kernel_object_runtime_registry();
    int64_t retval = (int64_t)MICROS_SYSCALL_ABI_ARGUMENT;

    (void)hart;
    if (frame == NULL || context == NULL || arguments == NULL) {
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    if (arguments->a3 != 0U || arguments->a4 != 0U || arguments->a5 != 0U || arguments->a6 != 0U) {
        frame->a0 = (uint64_t)(int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    switch (arguments->a0) {
    case MICROS_NET_CONTROL_IDENTIFY: {
        struct net_user_span spans[2];
        size_t span_count = 0U;
        struct micros_net_device_info info;
        enum micros_syscall_abi_result auth;

        if (arguments->a2 != 0U) {
            retval = (int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        auth = micros_net_control_authorize(registry, objects, context->process);
        if (auth != MICROS_SYSCALL_ABI_OK) {
            retval = (int64_t)auth;
            break;
        }
        auth = resolve_user_spans(
            context->process,
            arguments->a1,
            sizeof(info),
            MICROS_SV39_PERMISSION_WRITE,
            spans,
            &span_count
        );
        if (auth != MICROS_SYSCALL_ABI_OK) {
            retval = (int64_t)auth;
            break;
        }
        auth = micros_net_control_identify_slots(
            &net_control_state,
            &net_dma,
            &k_riscv_virtio_net_ops,
            micros_platform_info()->virtio_slots,
            micros_platform_virtio_slot_count(),
            registry,
            objects,
            context->process,
            &info
        );
        if (auth == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, (const uint8_t *)&info, sizeof(info));
        }
        retval = (int64_t)auth;
        break;
    }
    case MICROS_NET_CONTROL_TX: {
        struct net_user_span spans[2];
        size_t span_count = 0U;
        enum micros_syscall_abi_result res;
        size_t len;

        res = micros_net_control_authorize(registry, objects, context->process);
        if (res != MICROS_SYSCALL_ABI_OK) {
            retval = (int64_t)res;
            break;
        }
        if (!net_control_state.device.initialized) {
            retval = (int64_t)MICROS_SYSCALL_ABI_STATE;
            break;
        }
        if (
            arguments->a2 < MICROS_NET_ETH_FRAME_MIN
            || arguments->a2 > MICROS_NET_ETH_FRAME_MAX
        ) {
            retval = (int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        len = (size_t)arguments->a2;
        res = resolve_user_spans(
            context->process,
            arguments->a1,
            len,
            MICROS_SV39_PERMISSION_READ,
            spans,
            &span_count
        );
        if (res != MICROS_SYSCALL_ABI_OK) {
            retval = (int64_t)res;
            break;
        }
        copy_from_spans(net_frame_staging, spans, span_count);
        retval = micros_virtio_net_transmit(
            &net_control_state.device, &k_riscv_virtio_net_ops, net_frame_staging, len
        )
            ? (int64_t)MICROS_SYSCALL_ABI_OK
            : (int64_t)MICROS_SYSCALL_ABI_STATE;
        break;
    }
    case MICROS_NET_CONTROL_RX: {
        struct net_user_span spans[2];
        size_t span_count = 0U;
        enum micros_syscall_abi_result res;
        size_t cap;
        size_t got = 0U;
        enum micros_virtio_net_rx_status rx_status;

        res = micros_net_control_authorize(registry, objects, context->process);
        if (res != MICROS_SYSCALL_ABI_OK) {
            retval = (int64_t)res;
            break;
        }
        if (!net_control_state.device.initialized) {
            retval = (int64_t)MICROS_SYSCALL_ABI_STATE;
            break;
        }
        if (
            arguments->a2 < MICROS_NET_ETH_FRAME_MIN
            || arguments->a2 > MICROS_NET_ETH_FRAME_MAX
        ) {
            retval = (int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        cap = (size_t)arguments->a2;
        res = resolve_user_spans(
            context->process,
            arguments->a1,
            cap,
            MICROS_SV39_PERMISSION_WRITE,
            spans,
            &span_count
        );
        if (res != MICROS_SYSCALL_ABI_OK) {
            retval = (int64_t)res;
            break;
        }
        rx_status = micros_virtio_net_receive(
            &net_control_state.device,
            &k_riscv_virtio_net_ops,
            net_frame_staging,
            cap,
            &got
        );
        if (rx_status == MICROS_VIRTIO_NET_RX_OK) {
            copy_to_spans(spans, span_count, net_frame_staging, got);
            retval = (int64_t)got;
        } else if (rx_status == MICROS_VIRTIO_NET_RX_EMPTY) {
            retval = (int64_t)MICROS_SYSCALL_ABI_WOULD_BLOCK;
        } else if (rx_status == MICROS_VIRTIO_NET_RX_TOO_LARGE) {
            retval = (int64_t)MICROS_SYSCALL_ABI_RANGE;
        } else {
            retval = (int64_t)MICROS_SYSCALL_ABI_STATE;
        }
        break;
    }
    case MICROS_NET_CONTROL_IRQ_INFO: {
        uint32_t irq_source = 0U;
        enum micros_syscall_abi_result res;

        if (arguments->a1 != 0U || arguments->a2 != 0U) {
            retval = (int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        res = micros_net_control_irq_source(
            &net_control_state, registry, objects, context->process, &irq_source
        );
        retval = (res == MICROS_SYSCALL_ABI_OK) ? (int64_t)irq_source : (int64_t)res;
        break;
    }
    case MICROS_NET_CONTROL_LINK_STATUS: {
        uint32_t flags = 0U;
        enum micros_syscall_abi_result res;

        if (arguments->a1 != 0U || arguments->a2 != 0U) {
            retval = (int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        res = micros_net_control_link_status(
            &net_control_state,
            &k_riscv_virtio_net_ops,
            registry,
            objects,
            context->process,
            &flags
        );
        retval = (res == MICROS_SYSCALL_ABI_OK) ? (int64_t)flags : (int64_t)res;
        break;
    }
    case MICROS_NET_CONTROL_CLOCK_MS: {
        enum micros_syscall_abi_result auth;

        if (arguments->a1 != 0U || arguments->a2 != 0U) {
            retval = (int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        auth = micros_net_control_authorize(registry, objects, context->process);
        if (auth != MICROS_SYSCALL_ABI_OK) {
            retval = (int64_t)auth;
            break;
        }
        retval = (int64_t)(
            micros_platform_ticks_to_ns(riscv_read_time()) / UINT64_C(1000000)
        );
        break;
    }
    default:
        retval = (int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
        break;
    }
    frame->a0 = (uint64_t)retval;
    return MICROS_SYSCALL_RETURN_NORMAL;
}
