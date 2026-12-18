#include "lib/virtio/virtio_rng.h"

static void rng_clear_bytes(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0; i < len; ++i) {
        b[i] = 0;
    }
}

static void rng_wipe_volatile(void *dst, size_t len)
{
    volatile uint8_t *b = dst;

    for (size_t i = 0; i < len; ++i) {
        b[i] = 0;
    }
}

static bool rng_reset_slot(
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base
)
{
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, 0U);
    ops->fence(ops->context);
    for (uint32_t poll = 0; poll < MICROS_VIRTIO_RNG_RESET_POLL_LIMIT; ++poll) {
        if (ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS) == 0U) {
            return true;
        }
        ops->fence(ops->context);
    }
    return false;
}

static void rng_fail_closed(
    struct micros_virtio_rng_device *device,
    const struct micros_virtio_mmio_ops *ops
)
{
    if (device->dma != NULL) {
        rng_wipe_volatile(device->dma->bounce, sizeof(device->dma->bounce));
    }
    (void)rng_reset_slot(ops, device->mmio_base);
    device->initialized = false;
}

void micros_virtio_rng_reset(struct micros_virtio_rng_device *device)
{
    if (device != NULL) {
        rng_clear_bytes(device, sizeof(*device));
    }
}

void micros_virtio_rng_quiesce(
    struct micros_virtio_rng_device *device,
    const struct micros_virtio_mmio_ops *ops
)
{
    if (device != NULL && device->initialized && ops != NULL && ops->write32 != NULL && ops->read32 != NULL && ops->fence != NULL) {
        rng_fail_closed(device, ops);
    }
}

bool micros_virtio_rng_init_mapped(
    struct micros_virtio_rng_device *device,
    struct micros_virtio_rng_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint32_t slot_index,
    uint32_t irq_source
)
{
    uint32_t status;
    uint32_t features_hi;
    uint32_t queue_max;
    uint64_t desc_pa;
    uint64_t avail_pa;
    uint64_t used_pa;

    if (
        device == NULL
        || dma == NULL
        || ops == NULL
        || ops->read32 == NULL
        || ops->write32 == NULL
        || ops->fence == NULL
        || ops->virt_to_phys == NULL
        || mapped_base == 0U
    ) {
        return false;
    }
    if (
        ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE)
            != MICROS_VIRTIO_MMIO_MAGIC
        || ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_VERSION)
            != MICROS_VIRTIO_MMIO_VERSION_MODERN
        || ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_DEVICE_ID)
            != MICROS_VIRTIO_DEVICE_ID_RNG
    ) {
        return false;
    }

    if (!rng_reset_slot(ops, mapped_base)) {
        return false;
    }
    status = MICROS_VIRTIO_STATUS_ACKNOWLEDGE;
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    status |= MICROS_VIRTIO_STATUS_DRIVER;
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_STATUS, status);

    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL, 1U);
    ops->fence(ops->context);
    features_hi = ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES);
    if ((features_hi & MICROS_VIRTIO_F_VERSION_1_HI) == 0U) {
        (void)rng_reset_slot(ops, mapped_base);
        return false;
    }

    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 0U);
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES, 0U);
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 1U);
    ops->write32(
        ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES,
        MICROS_VIRTIO_F_VERSION_1_HI
    );

    status |= MICROS_VIRTIO_STATUS_FEATURES_OK;
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);
    if ((ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_STATUS)
         & MICROS_VIRTIO_STATUS_FEATURES_OK) == 0U) {
        (void)rng_reset_slot(ops, mapped_base);
        return false;
    }

    rng_clear_bytes(dma, sizeof(*dma));
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_SEL, 0U);
    ops->fence(ops->context);
    if (ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY) != 0U) {
        (void)rng_reset_slot(ops, mapped_base);
        return false;
    }
    queue_max = ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_NUM_MAX);
    if (queue_max < MICROS_VIRTIO_RNG_QUEUE_SIZE) {
        (void)rng_reset_slot(ops, mapped_base);
        return false;
    }
    ops->write32(
        ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_NUM, MICROS_VIRTIO_RNG_QUEUE_SIZE
    );
    desc_pa = ops->virt_to_phys(ops->context, dma->desc);
    avail_pa = ops->virt_to_phys(ops->context, &dma->avail);
    used_pa = ops->virt_to_phys(ops->context, &dma->used);
    if (desc_pa == 0U || avail_pa == 0U || used_pa == 0U) {
        (void)rng_reset_slot(ops, mapped_base);
        return false;
    }

    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_LOW, (uint32_t)desc_pa);
    ops->write32(
        ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_HIGH, (uint32_t)(desc_pa >> 32)
    );
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW, (uint32_t)avail_pa);
    ops->write32(
        ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH, (uint32_t)(avail_pa >> 32)
    );
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW, (uint32_t)used_pa);
    ops->write32(
        ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH, (uint32_t)(used_pa >> 32)
    );
    ops->fence(ops->context);
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY, 1U);
    ops->fence(ops->context);
    if (ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY) != 1U) {
        (void)rng_reset_slot(ops, mapped_base);
        return false;
    }

    status |= MICROS_VIRTIO_STATUS_DRIVER_OK;
    ops->write32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);

    micros_virtio_rng_reset(device);
    device->initialized = true;
    device->slot_index = slot_index;
    device->irq_source = irq_source;
    device->mmio_base = mapped_base;
    device->dma = dma;
    return true;
}

bool micros_virtio_rng_init_slot(
    struct micros_virtio_rng_device *device,
    struct micros_virtio_rng_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t slot_index,
    const struct micros_fdt_virtio_slot *slot
)
{
    if (slot == NULL || slot->base == 0U) {
        return false;
    }
    return micros_virtio_rng_init_mapped(
        device, dma, ops, (uintptr_t)slot->base, slot_index, slot->irq_source
    );
}

bool micros_virtio_rng_probe_slots(
    struct micros_virtio_rng_device *device,
    struct micros_virtio_rng_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_fdt_virtio_slot *slots,
    size_t slot_count
)
{
    if (device == NULL || slots == NULL) {
        return false;
    }
    micros_virtio_rng_reset(device);
    for (size_t i = 0; i < slot_count; ++i) {
        if (micros_virtio_rng_init_slot(device, dma, ops, (uint32_t)i, &slots[i])) {
            return true;
        }
    }
    return false;
}

bool micros_virtio_rng_read_bytes(
    struct micros_virtio_rng_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint8_t *out,
    size_t length
)
{
    size_t done = 0U;

    if (
        device == NULL
        || !device->initialized
        || device->dma == NULL
        || ops == NULL
        || ops->read32 == NULL
        || ops->write32 == NULL
        || ops->fence == NULL
        || ops->virt_to_phys == NULL
        || out == NULL
        || length == 0U
        || length > MICROS_PLATFORM_ENTROPY_MAX_BYTES
    ) {
        return false;
    }

    for (uint32_t chunk = 0U; chunk < MICROS_VIRTIO_RNG_MAX_CHUNKS && done < length; ++chunk) {
        struct micros_virtio_rng_dma *dma = device->dma;
        volatile const struct micros_virtio_rng_used *used = &dma->used;
        uint32_t want = (uint32_t)(length - done);
        uint16_t prev_used = device->last_used_idx;
        uint16_t expected_used = (uint16_t)(prev_used + 1U);
        uint64_t bounce_pa = ops->virt_to_phys(ops->context, dma->bounce);
        bool completed = false;

        if (bounce_pa == 0U) {
            rng_wipe_volatile(out, done);
            return false;
        }
        dma->desc[0].addr = bounce_pa;
        dma->desc[0].len = want;
        dma->desc[0].flags = MICROS_VIRTQ_DESC_F_WRITE;
        dma->desc[0].next = 0U;

        dma->avail.ring[device->avail_idx % MICROS_VIRTIO_RNG_QUEUE_SIZE] = 0U;
        ops->fence(ops->context);
        device->avail_idx = (uint16_t)(device->avail_idx + 1U);
        dma->avail.idx = device->avail_idx;
        ops->fence(ops->context);
        ops->write32(ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY, 0U);

        for (uint32_t poll = 0U; poll < MICROS_VIRTIO_RNG_POLL_LIMIT; ++poll) {
            if (used->idx == expected_used) {
                uint32_t used_id;
                uint32_t used_len;
                uint32_t isr;

                ops->fence(ops->context);
                used_id = used->ring[prev_used % MICROS_VIRTIO_RNG_QUEUE_SIZE].id;
                used_len = used->ring[prev_used % MICROS_VIRTIO_RNG_QUEUE_SIZE].len;
                isr = ops->read32(
                    ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS
                );
                if (isr != 0U) {
                    ops->write32(
                        ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK, isr
                    );
                }
                if (used_id != 0U || used_len == 0U || used_len > want) {
                    rng_wipe_volatile(out, done);
                    rng_fail_closed(device, ops);
                    return false;
                }
                for (uint32_t i = 0U; i < used_len; ++i) {
                    out[done + i] = ((const volatile uint8_t *)dma->bounce)[i];
                }
                rng_wipe_volatile(dma->bounce, used_len);
                device->last_used_idx = expected_used;
                device->bytes_generated += used_len;
                done += used_len;
                completed = true;
                break;
            }
            ops->fence(ops->context);
        }
        if (!completed) {
            rng_wipe_volatile(out, done);
            rng_fail_closed(device, ops);
            return false;
        }
    }
    if (done != length) {
        rng_wipe_volatile(out, done);
        return false;
    }
    return true;
}
