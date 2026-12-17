#include "kernel/platform/virtio_9p_mmio.h"

static void p9_clear_bytes(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0; i < len; ++i) {
        b[i] = 0;
    }
}

static bool p9_reset_slot(
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base
)
{
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, 0U);
    ops->fence(ops->context);
    for (uint32_t poll = 0U; poll < MICROS_VIRTIO_9P_RESET_POLL_LIMIT; ++poll) {
        if (ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS) == 0U) {
            return true;
        }
        ops->fence(ops->context);
    }
    return false;
}

static void p9_fail_closed(
    struct micros_virtio_9p_device *device,
    const struct micros_virtio_mmio_ops *ops
)
{
    (void)p9_reset_slot(ops, device->mmio_base);
    device->initialized = false;
}

static bool p9_read_mount_tag(
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base,
    char tag_out[MICROS_P9_MOUNT_TAG_BUF],
    uint32_t *tag_len_out
)
{
    for (uint32_t attempt = 0U; attempt < MICROS_VIRTIO_9P_CONFIG_RETRIES; ++attempt) {
        uint32_t gen0 = ops->read32(
            ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION
        );
        uint8_t raw[36];
        uint32_t w0;
        uint32_t tag_len;
        uint32_t total_bytes;
        uint32_t word_count;
        uint32_t gen1;

        ops->fence(ops->context);
        w0 = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG);
        tag_len = w0 & UINT32_C(0xffff);
        if (tag_len == 0U || tag_len > MICROS_P9_MOUNT_TAG_MAX) {
            ops->fence(ops->context);
            gen1 = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION);
            if (gen0 == gen1) {
                return false;
            }
            continue;
        }
        raw[0] = (uint8_t)(w0 & 0xffU);
        raw[1] = (uint8_t)((w0 >> 8) & 0xffU);
        raw[2] = (uint8_t)((w0 >> 16) & 0xffU);
        raw[3] = (uint8_t)((w0 >> 24) & 0xffU);
        total_bytes = 2U + tag_len;
        word_count = (total_bytes + 3U) / 4U;
        for (uint32_t wi = 1U; wi < word_count; ++wi) {
            uint32_t w = ops->read32(
                ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG + wi * 4U
            );

            raw[wi * 4U + 0U] = (uint8_t)(w & 0xffU);
            raw[wi * 4U + 1U] = (uint8_t)((w >> 8) & 0xffU);
            raw[wi * 4U + 2U] = (uint8_t)((w >> 16) & 0xffU);
            raw[wi * 4U + 3U] = (uint8_t)((w >> 24) & 0xffU);
        }
        ops->fence(ops->context);
        gen1 = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION);
        if (gen0 != gen1) {
            continue;
        }
        p9_clear_bytes(tag_out, MICROS_P9_MOUNT_TAG_BUF);
        for (uint32_t i = 0U; i < tag_len; ++i) {
            uint8_t ch = raw[2U + i];

            if (ch < 0x20U || ch > 0x7eU || ch == (uint8_t)'/') {
                p9_clear_bytes(tag_out, MICROS_P9_MOUNT_TAG_BUF);
                return false;
            }
            tag_out[i] = (char)ch;
        }
        tag_out[tag_len] = '\0';
        *tag_len_out = tag_len;
        return true;
    }
    return false;
}

void micros_virtio_9p_reset(struct micros_virtio_9p_device *device)
{
    if (device != NULL) {
        p9_clear_bytes(device, sizeof(*device));
    }
}

bool micros_virtio_9p_init_slot(
    struct micros_virtio_9p_device *device,
    struct micros_virtio_9p_queue_dma *queue_dma,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t device_index,
    uint32_t slot_index,
    const struct micros_fdt_virtio_slot *slot
)
{
    uintptr_t base;
    uint32_t status;
    uint32_t features_lo;
    uint32_t features_hi;
    uint32_t queue_max;
    uint64_t desc_pa;
    uint64_t avail_pa;
    uint64_t used_pa;
    char tag[MICROS_P9_MOUNT_TAG_BUF];
    uint32_t tag_len = 0U;

    if (
        device == NULL
        || queue_dma == NULL
        || ops == NULL
        || ops->read32 == NULL
        || ops->write32 == NULL
        || ops->fence == NULL
        || ops->virt_to_phys == NULL
        || slot == NULL
        || slot->base == 0U
    ) {
        return false;
    }
    base = (uintptr_t)slot->base;
    if (
        ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE)
            != MICROS_VIRTIO_MMIO_MAGIC
        || ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_VERSION)
            != MICROS_VIRTIO_MMIO_VERSION_MODERN
        || ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_ID)
            != MICROS_VIRTIO_DEVICE_ID_9P
    ) {
        return false;
    }

    if (!p9_reset_slot(ops, base)) {
        return false;
    }
    status = MICROS_VIRTIO_STATUS_ACKNOWLEDGE;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    status |= MICROS_VIRTIO_STATUS_DRIVER;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL, 0U);
    ops->fence(ops->context);
    features_lo = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL, 1U);
    ops->fence(ops->context);
    features_hi = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES);

    if (
        (features_hi & MICROS_VIRTIO_F_VERSION_1_HI) == 0U
        || (features_lo & MICROS_VIRTIO_9P_F_MOUNT_TAG) == 0U
    ) {
        (void)p9_reset_slot(ops, base);
        return false;
    }

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 0U);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES,
        MICROS_VIRTIO_9P_F_MOUNT_TAG
    );
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 1U);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES,
        MICROS_VIRTIO_F_VERSION_1_HI
    );

    status |= MICROS_VIRTIO_STATUS_FEATURES_OK;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);
    if ((ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS)
         & MICROS_VIRTIO_STATUS_FEATURES_OK) == 0U) {
        (void)p9_reset_slot(ops, base);
        return false;
    }

    if (!p9_read_mount_tag(ops, base, tag, &tag_len)) {
        (void)p9_reset_slot(ops, base);
        return false;
    }

    p9_clear_bytes(queue_dma, sizeof(*queue_dma));
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_SEL, 0U);
    ops->fence(ops->context);
    if (ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY) != 0U) {
        (void)p9_reset_slot(ops, base);
        return false;
    }
    queue_max = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_NUM_MAX);
    if (queue_max < MICROS_VIRTIO_9P_QUEUE_SIZE) {
        (void)p9_reset_slot(ops, base);
        return false;
    }
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_NUM, MICROS_VIRTIO_9P_QUEUE_SIZE
    );
    desc_pa = ops->virt_to_phys(ops->context, queue_dma->desc);
    avail_pa = ops->virt_to_phys(ops->context, &queue_dma->avail);
    used_pa = ops->virt_to_phys(ops->context, &queue_dma->used);

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_LOW, (uint32_t)desc_pa);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_HIGH, (uint32_t)(desc_pa >> 32)
    );
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW, (uint32_t)avail_pa);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH, (uint32_t)(avail_pa >> 32)
    );
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW, (uint32_t)used_pa);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH, (uint32_t)(used_pa >> 32)
    );
    ops->fence(ops->context);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY, 1U);
    ops->fence(ops->context);
    if (ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY) != 1U) {
        (void)p9_reset_slot(ops, base);
        return false;
    }

    status |= MICROS_VIRTIO_STATUS_DRIVER_OK;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);

    micros_virtio_9p_reset(device);
    device->initialized = true;
    device->mmio_base = base;
    device->queue_dma = queue_dma;
    device->info.version = MICROS_PLATFORM_CONTROL_VERSION;
    device->info.device_index = device_index;
    device->info.slot_index = slot_index;
    device->info.irq_source = slot->irq_source;
    device->info.mmio_base = slot->base;
    device->info.max_message_size = MICROS_P9_MAX_MESSAGE_SIZE;
    device->info.tag_len = tag_len;
    for (uint32_t i = 0U; i < MICROS_P9_MOUNT_TAG_BUF; ++i) {
        device->info.tag[i] = tag[i];
    }
    return true;
}

bool micros_virtio_9p_transact(
    struct micros_virtio_9p_device *device,
    struct micros_virtio_9p_bounce *bounce,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t tx_len,
    uint32_t rx_cap,
    uint32_t *rx_len_out
)
{
    struct micros_virtio_9p_queue_dma *qdma;
    volatile const struct micros_virtio_9p_used *used;
    uint16_t prev_used;
    uint16_t expected_used;

    if (
        device == NULL
        || !device->initialized
        || device->queue_dma == NULL
        || bounce == NULL
        || ops == NULL
        || ops->read32 == NULL
        || ops->write32 == NULL
        || ops->fence == NULL
        || ops->virt_to_phys == NULL
        || rx_len_out == NULL
        || tx_len < MICROS_P9_MIN_MESSAGE_SIZE
        || tx_len > MICROS_P9_MAX_MESSAGE_SIZE
        || rx_cap < MICROS_P9_MIN_MESSAGE_SIZE
        || rx_cap > MICROS_P9_MAX_MESSAGE_SIZE
    ) {
        return false;
    }

    qdma = device->queue_dma;
    used = &qdma->used;
    prev_used = device->last_used_idx;
    expected_used = (uint16_t)(prev_used + 1U);

    qdma->desc[0].addr = ops->virt_to_phys(ops->context, bounce->tx);
    qdma->desc[0].len = tx_len;
    qdma->desc[0].flags = MICROS_VIRTQ_DESC_F_NEXT;
    qdma->desc[0].next = 1U;

    qdma->desc[1].addr = ops->virt_to_phys(ops->context, bounce->rx);
    qdma->desc[1].len = rx_cap;
    qdma->desc[1].flags = MICROS_VIRTQ_DESC_F_WRITE;
    qdma->desc[1].next = 0U;

    qdma->avail.ring[device->avail_idx % MICROS_VIRTIO_9P_QUEUE_SIZE] = 0U;
    ops->fence(ops->context);
    device->avail_idx = (uint16_t)(device->avail_idx + 1U);
    qdma->avail.idx = device->avail_idx;
    ops->fence(ops->context);
    ops->write32(ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY, 0U);

    for (uint32_t poll = 0U; poll < MICROS_VIRTIO_9P_POLL_LIMIT; ++poll) {
        if (used->idx == expected_used) {
            uint32_t used_id;
            uint32_t used_len;
            uint32_t isr;

            ops->fence(ops->context);
            used_id = used->ring[prev_used % MICROS_VIRTIO_9P_QUEUE_SIZE].id;
            used_len = used->ring[prev_used % MICROS_VIRTIO_9P_QUEUE_SIZE].len;
            isr = ops->read32(
                ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS
            );
            if (isr != 0U) {
                ops->write32(
                    ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK, isr
                );
            }
            if (
                used_id != 0U
                || used_len < MICROS_P9_MIN_MESSAGE_SIZE
                || used_len > rx_cap
            ) {
                p9_fail_closed(device, ops);
                return false;
            }
            device->last_used_idx = expected_used;
            *rx_len_out = used_len;
            return true;
        }
        ops->fence(ops->context);
    }

    p9_fail_closed(device, ops);
    return false;
}
