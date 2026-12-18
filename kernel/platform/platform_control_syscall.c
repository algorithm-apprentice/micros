#include "kernel/platform/platform_control_syscall.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/blk/blk_control_syscall.h"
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

static struct micros_platform_control_state platform_control_state;
static struct micros_virtio_rng_dma platform_rng_dma;
static struct micros_virtio_9p_queue_dma platform_p9_qdmas[MICROS_PLATFORM_MAX_P9_DEVICES];
static struct micros_virtio_9p_bounce platform_p9_bounce;
static struct micros_virtio_blk_dma platform_blk_dmas[MICROS_PLATFORM_MAX_BLK_DEVICES];
static struct micros_platform_snapshot platform_snapshot_scratch;

enum {
    PLATFORM_USER_MAX_SPANS = 4,
};

struct platform_user_span {
    uintptr_t physical_address;
    size_t length;
};

static uint8_t riscv_platform_mmio_read8(void *context, uintptr_t base, uint32_t offset)
{
    (void)context;
    return *(const volatile uint8_t *)(micros_mmio_phys_to_virt((uint64_t)base) + (uintptr_t)offset);
}

static uint32_t riscv_platform_mmio_read32(void *context, uintptr_t base, uint32_t offset)
{
    (void)context;
    return *(const volatile uint32_t *)(micros_mmio_phys_to_virt((uint64_t)base) + (uintptr_t)offset);
}

static void riscv_platform_mmio_write32(
    void *context,
    uintptr_t base,
    uint32_t offset,
    uint32_t value
)
{
    (void)context;
    *(volatile uint32_t *)(micros_mmio_phys_to_virt((uint64_t)base) + (uintptr_t)offset) = value;
}

static void riscv_platform_fence(void *context)
{
    (void)context;
    riscv_mmio_fence();
}

static uint64_t riscv_platform_virt_to_phys(void *context, const void *ptr)
{
    (void)context;
    return micros_kernel_virt_to_phys(ptr);
}

static const struct micros_virtio_mmio_ops k_riscv_platform_virtio_ops = {
    .context = NULL,
    .read8 = riscv_platform_mmio_read8,
    .read32 = riscv_platform_mmio_read32,
    .write32 = riscv_platform_mmio_write32,
    .fence = riscv_platform_fence,
    .virt_to_phys = riscv_platform_virt_to_phys,
};

void micros_platform_control_runtime_reset(void)
{
    if (platform_control_state.rng.initialized && platform_control_state.rng.mmio_base != 0U) {
        riscv_platform_mmio_write32(
            NULL, platform_control_state.rng.mmio_base, MICROS_VIRTIO_MMIO_REG_STATUS, 0U
        );
        riscv_platform_fence(NULL);
    }
    for (uint32_t i = 0U; i < platform_control_state.p9_count && i < MICROS_PLATFORM_MAX_P9_DEVICES; ++i) {
        if (
            platform_control_state.p9_devices[i].initialized
            && platform_control_state.p9_devices[i].mmio_base != 0U
        ) {
            riscv_platform_mmio_write32(
                NULL, platform_control_state.p9_devices[i].mmio_base, MICROS_VIRTIO_MMIO_REG_STATUS, 0U
            );
            riscv_platform_fence(NULL);
        }
    }
    for (uint32_t i = 0U; i < platform_control_state.blk_count && i < MICROS_PLATFORM_MAX_BLK_DEVICES; ++i) {
        if (
            platform_control_state.blk_devices[i].initialized
            && platform_control_state.blk_devices[i].mmio_base != 0U
        ) {
            riscv_platform_mmio_write32(
                NULL, platform_control_state.blk_devices[i].mmio_base, MICROS_VIRTIO_MMIO_REG_STATUS, 0U
            );
            riscv_platform_fence(NULL);
        }
    }
    micros_platform_control_reset(&platform_control_state);
}

bool micros_platform_control_slot_is_bound(uintptr_t mmio_base)
{
    return micros_platform_control_state_slot_is_bound(&platform_control_state, mmio_base);
}

void micros_platform_control_probe_devices(void)
{
    micros_platform_control_probe_slots(
        &platform_control_state,
        &platform_rng_dma,
        platform_p9_qdmas,
        &k_riscv_platform_virtio_ops,
        micros_platform_info()
    );
}

bool micros_platform_control_read_hw_entropy(uint8_t *out, size_t length)
{
    return micros_platform_control_read_entropy(
        &platform_control_state,
        &k_riscv_platform_virtio_ops,
        out,
        length
    ) == MICROS_SYSCALL_ABI_OK;
}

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
        || length > MICROS_P9_MAX_MESSAGE_SIZE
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

static void copy_from_spans(
    uint8_t *dst,
    const struct platform_user_span *spans,
    size_t span_count
)
{
    size_t offset = 0U;

    for (size_t i = 0U; i < span_count; ++i) {
        const uint8_t *src =
            (const uint8_t *)micros_phys_to_virt_const((uint64_t)spans[i].physical_address);

        for (size_t j = 0U; j < spans[i].length; ++j) {
            dst[offset + j] = src[j];
        }
        offset += spans[i].length;
    }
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

static void wipe_volatile_bytes(void *dst, size_t len)
{
    volatile uint8_t *b = dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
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

    switch (arguments->a0) {
    case MICROS_PLATFORM_CONTROL_QUERY_INFO: {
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
            break;
        }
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
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = micros_platform_control_fill_snapshot(
            &platform_control_state,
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
        break;
    }
    case MICROS_PLATFORM_CONTROL_READ_ENTROPY: {
        struct platform_user_span spans[PLATFORM_USER_MAX_SPANS];
        size_t span_count = 0U;
        uint8_t entropy_buf[MICROS_PLATFORM_ENTROPY_MAX_BYTES];
        uint64_t len = arguments->a2;

        if (
            arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
            || len == 0U
            || len > MICROS_PLATFORM_ENTROPY_MAX_BYTES
        ) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = resolve_user_spans(
            context->process,
            arguments->a1,
            (size_t)len,
            MICROS_SV39_PERMISSION_WRITE,
            spans,
            &span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = micros_platform_control_read_entropy(
            &platform_control_state,
            &k_riscv_platform_virtio_ops,
            entropy_buf,
            (size_t)len
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, entropy_buf, (size_t)len);
        }
        wipe_volatile_bytes(entropy_buf, sizeof(entropy_buf));
        break;
    }
    case MICROS_PLATFORM_CONTROL_P9_INFO: {
        struct platform_user_span spans[PLATFORM_USER_MAX_SPANS];
        size_t span_count = 0U;
        struct micros_p9_device_info info;

        if (
            arguments->a1 > UINT32_MAX
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = resolve_user_spans(
            context->process,
            arguments->a2,
            sizeof(info),
            MICROS_SV39_PERMISSION_WRITE,
            spans,
            &span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = micros_platform_control_get_p9_info(
            &platform_control_state, (uint32_t)arguments->a1, &info
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, (const uint8_t *)&info, sizeof(info));
        }
        break;
    }
    case MICROS_PLATFORM_CONTROL_P9_TRANSACT: {
        struct platform_user_span tx_spans[PLATFORM_USER_MAX_SPANS];
        struct platform_user_span rx_spans[PLATFORM_USER_MAX_SPANS];
        struct platform_user_span len_spans[PLATFORM_USER_MAX_SPANS];
        size_t tx_span_count = 0U;
        size_t rx_span_count = 0U;
        size_t len_span_count = 0U;
        uint32_t rx_len = 0U;

        if (arguments->a1 > UINT32_MAX) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_platform_control_validate_p9_transact(
            &platform_control_state,
            (uint32_t)arguments->a1,
            arguments->a3,
            arguments->a5
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = resolve_user_spans(
            context->process,
            arguments->a2,
            (size_t)arguments->a3,
            MICROS_SV39_PERMISSION_READ,
            tx_spans,
            &tx_span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = resolve_user_spans(
            context->process,
            arguments->a4,
            (size_t)arguments->a5,
            MICROS_SV39_PERMISSION_WRITE,
            rx_spans,
            &rx_span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        result = resolve_user_spans(
            context->process,
            arguments->a6,
            sizeof(rx_len),
            MICROS_SV39_PERMISSION_WRITE,
            len_spans,
            &len_span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        copy_from_spans(platform_p9_bounce.tx, tx_spans, tx_span_count);
        if (!micros_virtio_9p_transact(
                &platform_control_state.p9_devices[(uint32_t)arguments->a1],
                &platform_p9_bounce,
                &k_riscv_platform_virtio_ops,
                (uint32_t)arguments->a3,
                (uint32_t)arguments->a5,
                &rx_len
            )) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        copy_to_spans(rx_spans, rx_span_count, platform_p9_bounce.rx, rx_len);
        copy_to_spans(len_spans, len_span_count, (const uint8_t *)&rx_len, sizeof(rx_len));
        result = MICROS_SYSCALL_ABI_OK;
        break;
    }
    case MICROS_PLATFORM_CONTROL_BLK_INFO: {
        struct platform_user_span spans[PLATFORM_USER_MAX_SPANS];
        size_t span_count = 0U;
        struct micros_platform_blk_info info;

        if (
            arguments->a1 > UINT32_MAX
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = resolve_user_spans(
            context->process,
            arguments->a2,
            sizeof(info),
            MICROS_SV39_PERMISSION_WRITE,
            spans,
            &span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (!platform_control_state.blk_probed) {
            micros_platform_control_probe_blk_slots(
                &platform_control_state,
                platform_blk_dmas,
                &k_riscv_platform_virtio_ops,
                micros_platform_info(),
                micros_blk_control_claimed_mmio_base()
            );
        }
        result = micros_platform_control_get_blk_info(
            &platform_control_state, (uint32_t)arguments->a1, &info
        );
        if (result == MICROS_SYSCALL_ABI_OK) {
            copy_to_spans(spans, span_count, (const uint8_t *)&info, sizeof(info));
        }
        break;
    }
    case MICROS_PLATFORM_CONTROL_BLK_TRANSFER: {
        struct platform_user_span spans[PLATFORM_USER_MAX_SPANS];
        size_t span_count = 0U;
        uint32_t dev_index;
        uint64_t direction = arguments->a2;
        uint64_t lba = arguments->a3;
        uint64_t sector_count = arguments->a4;
        uint64_t user_buf = arguments->a5;
        size_t byte_length;
        uint32_t perm;

        if (arguments->a1 > UINT32_MAX || arguments->a6 != 0U) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        dev_index = (uint32_t)arguments->a1;
        result = micros_platform_control_validate_blk_transfer(
            &platform_control_state, dev_index, direction, lba, sector_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        byte_length = (size_t)sector_count * MICROS_BLK_SECTOR_SIZE;
        perm = direction == MICROS_BLK_TRANSFER_READ
            ? MICROS_SV39_PERMISSION_WRITE
            : MICROS_SV39_PERMISSION_READ;
        result = resolve_user_spans(
            context->process, user_buf, byte_length, perm, spans, &span_count
        );
        if (result != MICROS_SYSCALL_ABI_OK) {
            break;
        }
        if (direction == MICROS_BLK_TRANSFER_WRITE) {
            copy_from_spans(platform_blk_dmas[dev_index].bounce, spans, span_count);
        }
        if (!micros_virtio_blk_transfer(
                &platform_control_state.blk_devices[dev_index],
                &k_riscv_platform_virtio_ops,
                (enum micros_blk_transfer_direction)direction,
                lba,
                (uint32_t)sector_count
            )) {
            result = MICROS_SYSCALL_ABI_STATE;
            break;
        }
        if (direction == MICROS_BLK_TRANSFER_READ) {
            copy_to_spans(spans, span_count, platform_blk_dmas[dev_index].bounce, byte_length);
        }
        result = MICROS_SYSCALL_ABI_OK;
        break;
    }
    case MICROS_PLATFORM_CONTROL_BLK_FLUSH: {
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
            break;
        }
        result = micros_platform_control_flush_blk(
            &platform_control_state, &k_riscv_platform_virtio_ops, (uint32_t)arguments->a1
        );
        break;
    }
    default:
        result = MICROS_SYSCALL_ABI_ARGUMENT;
        break;
    }

    frame->a0 = (uint64_t)(int64_t)result;
    return MICROS_SYSCALL_RETURN_NORMAL;
}
