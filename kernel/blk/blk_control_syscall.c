#include "kernel/blk/blk_control_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/blk/blk_control_core.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/platform/platform_control_syscall.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

static struct micros_blk_control_state blk_control_state;
static struct micros_virtio_blk_dma blk_dma;

struct blk_user_span {
    uintptr_t physical_address;
    size_t length;
};

static uint32_t riscv_mmio_read32(void *context, uintptr_t base, uint32_t offset)
{
    (void)context;
    return *(const volatile uint32_t *)(micros_mmio_phys_to_virt((uint64_t)base) + (uintptr_t)offset);
}

static void riscv_mmio_write32(
    void *context,
    uintptr_t base,
    uint32_t offset,
    uint32_t value
)
{
    (void)context;
    *(volatile uint32_t *)(micros_mmio_phys_to_virt((uint64_t)base) + (uintptr_t)offset) = value;
}

static void riscv_blk_fence(void *context)
{
    (void)context;
    riscv_mmio_fence();
}

static uint64_t riscv_identity_virt_to_phys(void *context, const void *ptr)
{
    (void)context;
    return micros_kernel_virt_to_phys(ptr);
}

static const struct micros_virtio_mmio_ops k_riscv_virtio_ops = {
    .context = NULL,
    .read32 = riscv_mmio_read32,
    .write32 = riscv_mmio_write32,
    .fence = riscv_blk_fence,
    .virt_to_phys = riscv_identity_virt_to_phys,
};

void micros_blk_control_runtime_reset(void)
{
    micros_blk_control_reset(&blk_control_state);
}

uintptr_t micros_blk_control_claimed_mmio_base(void)
{
    return blk_control_state.device.initialized
        ? blk_control_state.device.mmio_base
        : 0U;
}

static enum micros_syscall_abi_result resolve_user_spans(
    struct micros_process_handle caller_process,
    uint64_t user_address,
    size_t length,
    uint32_t required_perm,
    struct blk_user_span spans[2],
    size_t *span_count_out
)
{
    size_t remaining = length;
    uint64_t virtual_cursor = user_address;
    size_t span_count = 0;

    if (
        length == 0
        || length > MICROS_BLK_MAX_TRANSFER_BYTES
        || user_address < MICROS_USER_VIRTUAL_BASE
        || length > MICROS_USER_VIRTUAL_END
        || user_address > MICROS_USER_VIRTUAL_END - length
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    while (remaining != 0) {
        uint64_t physical_address;
        uint32_t permissions;
        size_t contiguous;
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

static void copy_from_spans(
    uint8_t *dst,
    const struct blk_user_span *spans,
    size_t span_count
)
{
    size_t offset = 0;
    size_t i;

    for (i = 0; i < span_count; ++i) {
        const uint8_t *src =
            (const uint8_t *)micros_phys_to_virt_const((uint64_t)spans[i].physical_address);
        size_t j;

        for (j = 0; j < spans[i].length; ++j) {
            dst[offset + j] = src[j];
        }
        offset += spans[i].length;
    }
}

static void copy_to_spans(
    const struct blk_user_span *spans,
    size_t span_count,
    const uint8_t *src
)
{
    size_t offset = 0;
    size_t i;

    for (i = 0; i < span_count; ++i) {
        uint8_t *dst = (uint8_t *)micros_phys_to_virt((uint64_t)spans[i].physical_address);
        size_t j;

        for (j = 0; j < spans[i].length; ++j) {
            dst[j] = src[offset + j];
        }
        offset += spans[i].length;
    }
}

enum micros_syscall_return micros_blk_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct micros_syscall_arguments *arguments
)
{
    const struct micros_endpoint_registry *registry =
        micros_ipc_runtime_registry();
    const struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_registry();
    enum micros_syscall_abi_result result = MICROS_SYSCALL_ABI_ARGUMENT;

    (void)hart;
    if (frame == NULL || context == NULL || arguments == NULL) {
        return MICROS_SYSCALL_RETURN_NORMAL;
    }
    if (arguments->a5 != 0 || arguments->a6 != 0) {
        frame->a0 = (uint64_t)(int64_t)MICROS_SYSCALL_ABI_ARGUMENT;
        return MICROS_SYSCALL_RETURN_NORMAL;
    }

    switch (arguments->a0) {
    case MICROS_BLK_CONTROL_IDENTIFY: {
        struct blk_user_span spans[2];
        size_t span_count = 0;
        struct micros_blk_device_info info;

        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_blk_control_authorize(
            registry,
            objects,
            context->process
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = resolve_user_spans(
            context->process,
            arguments->a1,
            sizeof(info),
            MICROS_SV39_PERMISSION_WRITE,
            spans,
            &span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        struct micros_fdt_virtio_slot filtered[MICROS_FDT_MAX_VIRTIO_SLOTS];
        size_t fcount = micros_platform_virtio_slot_count();

        if (fcount > MICROS_FDT_MAX_VIRTIO_SLOTS) {
            fcount = MICROS_FDT_MAX_VIRTIO_SLOTS;
        }
        for (size_t fi = 0U; fi < fcount; ++fi) {
            filtered[fi] = micros_platform_info()->virtio_slots[fi];
            if (filtered[fi].base != 0U
                && micros_platform_control_slot_is_bound((uintptr_t)filtered[fi].base)) {
                filtered[fi].base = 0U;
            }
        }
        result = micros_blk_control_identify_slots(
            &blk_control_state,
            &blk_dma,
            &k_riscv_virtio_ops,
            filtered,
            fcount,
            registry,
            objects,
            context->process,
            &info
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, (const uint8_t *)&info);
        }
        break;
    }
    case MICROS_BLK_CONTROL_TRANSFER: {
        uint64_t direction = arguments->a1;
        uint64_t lba = arguments->a2;
        uint64_t sector_count = arguments->a3;
        uint64_t user_buffer = arguments->a4;
        struct blk_user_span spans[2];
        size_t span_count = 0;
        size_t byte_length;
        uint32_t perm;

        result = micros_blk_control_validate_transfer(
            &blk_control_state,
            registry,
            objects,
            context->process,
            direction,
            lba,
            sector_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        byte_length = (size_t)sector_count * MICROS_BLK_SECTOR_SIZE;
        perm = direction == MICROS_BLK_TRANSFER_READ
            ? MICROS_SV39_PERMISSION_WRITE
            : MICROS_SV39_PERMISSION_READ;
        result = resolve_user_spans(
            context->process,
            user_buffer,
            byte_length,
            perm,
            spans,
            &span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (direction == MICROS_BLK_TRANSFER_WRITE) {
            copy_from_spans(blk_dma.bounce, spans, span_count);
        }
        if (
            !micros_virtio_blk_transfer(
                &blk_control_state.device,
                &k_riscv_virtio_ops,
                (enum micros_blk_transfer_direction)direction,
                lba,
                (uint32_t)sector_count
            )
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        if (direction == MICROS_BLK_TRANSFER_READ) {
            copy_to_spans(spans, span_count, blk_dma.bounce);
        }
        result = MICROS_SYSCALL_ABI_OK;
        break;
    }
    case MICROS_BLK_CONTROL_FLUSH:
        if (
            arguments->a1 != 0
            || arguments->a2 != 0
            || arguments->a3 != 0
            || arguments->a4 != 0
        ) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_blk_control_flush(
            &blk_control_state,
            &k_riscv_virtio_ops,
            registry,
            objects,
            context->process
        );
        break;
    case MICROS_BLK_CONTROL_IRQ_INFO: {
        struct blk_user_span spans[2];
        size_t span_count = 0;
        uint32_t irq_source = 0;

        if (arguments->a2 != 0 || arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_blk_control_irq_source(
            &blk_control_state, registry, objects, context->process, &irq_source
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = resolve_user_spans(
            context->process, arguments->a1, sizeof(irq_source),
            MICROS_SV39_PERMISSION_WRITE, spans, &span_count
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, (const uint8_t *)&irq_source);
        }
        break;
    }
    case MICROS_BLK_CONTROL_SUBMIT_READ: {
        uint64_t lba = arguments->a1;
        uint64_t sector_count = arguments->a2;

        if (arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_blk_control_validate_transfer(
            &blk_control_state, registry, objects, context->process,
            MICROS_BLK_TRANSFER_READ, lba, sector_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = micros_virtio_blk_submit_read(
            &blk_control_state.device, &k_riscv_virtio_ops, lba, (uint32_t)sector_count
        ) ? MICROS_SYSCALL_ABI_OK : MICROS_SYSCALL_ABI_STATE;
        break;
    }
    case MICROS_BLK_CONTROL_COMPLETE_READ: {
        struct blk_user_span spans[2];
        size_t span_count = 0;
        uint32_t sectors = 0;
        size_t byte_length;
        enum micros_virtio_blk_async_status async_status;

        if (arguments->a3 != 0 || arguments->a4 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_blk_control_authorize(registry, objects, context->process);
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (!blk_control_state.device.initialized || !blk_control_state.device.async_pending) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        if (arguments->a1 != blk_control_state.device.async_sector_count) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        byte_length = (size_t)blk_control_state.device.async_sector_count * MICROS_BLK_SECTOR_SIZE;
        result = resolve_user_spans(
            context->process, arguments->a2, byte_length,
            MICROS_SV39_PERMISSION_WRITE, spans, &span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        async_status = micros_virtio_blk_complete_read(
            &blk_control_state.device, &k_riscv_virtio_ops, &sectors
        );
        if (async_status == MICROS_VIRTIO_BLK_ASYNC_OK) {
            copy_to_spans(spans, span_count, blk_dma.bounce);
            result = MICROS_SYSCALL_ABI_OK;
        } else {
            result = MICROS_SYSCALL_ABI_STATE;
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
