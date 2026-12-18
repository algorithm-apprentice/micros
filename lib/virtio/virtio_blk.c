#include "lib/virtio/virtio_blk.h"

static void virtio_clear_bytes(void *dst, size_t len)
{
    uint8_t *bytes = dst;
    size_t i;

    for (i = 0; i < len; ++i) {
        bytes[i] = 0;
    }
}

static bool virtio_reset_slot(
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base
)
{
    uint32_t poll;

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, 0);
    ops->fence(ops->context);
    for (poll = 0; poll < MICROS_VIRTIO_BLK_RESET_POLL_LIMIT; ++poll) {
        if (ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS) == 0) {
            return true;
        }
        ops->fence(ops->context);
    }
    return false;
}

static bool virtio_read_capacity(
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base,
    uint64_t *capacity_out
)
{
    uint32_t attempt;

    for (attempt = 0; attempt < MICROS_VIRTIO_BLK_CONFIG_RETRIES; ++attempt) {
        uint32_t gen0 = ops->read32(
            ops->context,
            base,
            MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION
        );
        uint64_t cap_lo;
        uint64_t cap_hi;
        uint32_t gen1;

        ops->fence(ops->context);
        cap_lo = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG);
        cap_hi = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG + 4);
        ops->fence(ops->context);
        gen1 = ops->read32(
            ops->context,
            base,
            MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION
        );
        if (gen0 == gen1) {
            uint64_t cap = cap_lo | (cap_hi << 32);

            if (cap == 0) {
                return false;
            }
            *capacity_out = cap;
            return true;
        }
    }
    return false;
}

static void virtio_fail_closed(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops
)
{
    (void)virtio_reset_slot(ops, device->mmio_base);
    device->initialized = false;
}

static bool virtio_submit_and_wait(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint16_t head_desc
)
{
    struct micros_virtio_blk_dma *dma = device->dma;
    volatile const struct micros_virtq_used *used = &dma->used;
    uint16_t prev_used = device->last_used_idx;
    uint16_t expected_used = (uint16_t)(prev_used + 1u);
    uint32_t poll;

    dma->avail.ring[device->avail_idx % MICROS_VIRTIO_BLK_QUEUE_SIZE] = head_desc;
    ops->fence(ops->context);
    device->avail_idx = (uint16_t)(device->avail_idx + 1u);
    dma->avail.idx = device->avail_idx;
    ops->fence(ops->context);

    ops->write32(ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY, 0);

    for (poll = 0; poll < MICROS_VIRTIO_BLK_POLL_LIMIT; ++poll) {
        if (used->idx == expected_used) {
            uint32_t used_id;
            uint8_t status_val;
            uint32_t isr;

            /* Acquire fence after observing used->idx before reading DMA outputs */
            ops->fence(ops->context);
            used_id = used->ring[prev_used % MICROS_VIRTIO_BLK_QUEUE_SIZE].id;
            status_val = *(const volatile uint8_t *)&dma->status;
            isr = ops->read32(
                ops->context,
                device->mmio_base,
                MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS
            );
            if (isr != 0) {
                ops->write32(
                    ops->context,
                    device->mmio_base,
                    MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK,
                    isr
                );
            }
            if (used_id != (uint32_t)head_desc) {
                virtio_fail_closed(device, ops);
                return false;
            }
            device->last_used_idx = expected_used;
            return status_val == MICROS_VIRTIO_BLK_S_OK;
        }
        ops->fence(ops->context);
    }
    virtio_fail_closed(device, ops);
    return false;
}

static bool virtio_init_slot(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base
)
{
    uint32_t magic;
    uint32_t version;
    uint32_t device_id;
    uint32_t features_lo;
    uint32_t features_hi;
    uint32_t driver_lo;
    uint32_t queue_max;
    uint32_t status;
    uint64_t capacity = 0;
    uint64_t desc_pa;
    uint64_t avail_pa;
    uint64_t used_pa;

    magic = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE);
    if (magic != MICROS_VIRTIO_MMIO_MAGIC) {
        return false;
    }
    version = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_VERSION);
    device_id = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_ID);
    if (
        version != MICROS_VIRTIO_MMIO_VERSION_MODERN
        || device_id != MICROS_VIRTIO_DEVICE_ID_BLOCK
    ) {
        return false;
    }

    if (!virtio_reset_slot(ops, base)) {
        return false;
    }

    status = MICROS_VIRTIO_STATUS_ACKNOWLEDGE;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    status |= MICROS_VIRTIO_STATUS_DRIVER;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL, 0);
    features_lo = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL, 1);
    features_hi = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES);
    if ((features_hi & MICROS_VIRTIO_F_VERSION_1_HI) == 0) {
        (void)virtio_reset_slot(ops, base);
        return false;
    }

    driver_lo = features_lo & (MICROS_VIRTIO_BLK_F_RO | MICROS_VIRTIO_BLK_F_FLUSH);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 0);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES, driver_lo);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 1);
    ops->write32(
        ops->context,
        base,
        MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES,
        MICROS_VIRTIO_F_VERSION_1_HI
    );

    status |= MICROS_VIRTIO_STATUS_FEATURES_OK;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);
    if (
        (
            ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS)
            & MICROS_VIRTIO_STATUS_FEATURES_OK
        ) == 0
    ) {
        (void)virtio_reset_slot(ops, base);
        return false;
    }

    if (!virtio_read_capacity(ops, base, &capacity)) {
        (void)virtio_reset_slot(ops, base);
        return false;
    }

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_SEL, 0);
    if (ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY) != 0) {
        (void)virtio_reset_slot(ops, base);
        return false;
    }
    queue_max = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_NUM_MAX);
    if (queue_max < MICROS_VIRTIO_BLK_QUEUE_SIZE) {
        (void)virtio_reset_slot(ops, base);
        return false;
    }

    virtio_clear_bytes(dma, sizeof(*dma));
    desc_pa = ops->virt_to_phys(ops->context, dma->desc);
    avail_pa = ops->virt_to_phys(ops->context, &dma->avail);
    used_pa = ops->virt_to_phys(ops->context, &dma->used);
    if (desc_pa == 0U || avail_pa == 0U || used_pa == 0U) {
        (void)virtio_reset_slot(ops, base);
        return false;
    }

    ops->write32(
        ops->context,
        base,
        MICROS_VIRTIO_MMIO_REG_QUEUE_NUM,
        MICROS_VIRTIO_BLK_QUEUE_SIZE
    );
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_LOW, (uint32_t)desc_pa);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_HIGH, (uint32_t)(desc_pa >> 32));
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW, (uint32_t)avail_pa);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH, (uint32_t)(avail_pa >> 32));
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW, (uint32_t)used_pa);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH, (uint32_t)(used_pa >> 32));
    ops->fence(ops->context);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY, 1);

    status |= MICROS_VIRTIO_STATUS_DRIVER_OK;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);

    virtio_clear_bytes(device, sizeof(*device));
    device->initialized = true;
    device->mmio_base = base;
    device->dma = dma;
    device->info.version = MICROS_BLK_DEVICE_INFO_VERSION;
    device->info.flags =
        ((driver_lo & MICROS_VIRTIO_BLK_F_RO) != 0 ? MICROS_BLK_INFO_FLAG_READ_ONLY : 0)
        | ((driver_lo & MICROS_VIRTIO_BLK_F_FLUSH) != 0 ? MICROS_BLK_INFO_FLAG_FLUSH : 0);
    device->info.capacity_sectors = capacity;
    device->info.sector_size = MICROS_BLK_SECTOR_SIZE;
    device->info.max_transfer_sectors = MICROS_BLK_MAX_TRANSFER_SECTORS;
    device->info.reserved = 0;
    return true;
}

void micros_virtio_blk_reset(struct micros_virtio_blk_device *device)
{
    if (device != NULL) {
        virtio_clear_bytes(device, sizeof(*device));
    }
}

bool micros_virtio_blk_init_mapped(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint32_t slot_index,
    uint32_t irq_source
)
{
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
    if (!virtio_init_slot(device, dma, ops, mapped_base)) {
        return false;
    }
    device->slot_index = slot_index;
    device->irq_source = irq_source != 0U ? irq_source : slot_index + 1U;
    return true;
}

bool micros_virtio_blk_probe_and_init(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mmio_base,
    size_t slot_stride,
    size_t slot_count
)
{
    size_t slot;

    if (
        device == NULL
        || dma == NULL
        || ops == NULL
        || ops->read32 == NULL
        || ops->write32 == NULL
        || ops->fence == NULL
        || ops->virt_to_phys == NULL
        || slot_count == 0
    ) {
        return false;
    }
    if (device->initialized) {
        return true;
    }
    for (slot = 0; slot < slot_count; ++slot) {
        uintptr_t base = mmio_base + (uintptr_t)(slot * slot_stride);

        if (virtio_init_slot(device, dma, ops, base)) {
            device->slot_index = (uint32_t)slot;
            device->irq_source = (uint32_t)slot + 1U;
            return true;
        }
    }
    return false;
}

bool micros_virtio_blk_init_slot(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t slot_index,
    const struct micros_fdt_virtio_slot *slot
)
{
    if (slot == NULL || slot->base == 0U) {
        return false;
    }
    return micros_virtio_blk_init_mapped(
        device, dma, ops, (uintptr_t)slot->base, slot_index, slot->irq_source
    );
}

bool micros_virtio_blk_probe_and_init_slots(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_fdt_virtio_slot *slots,
    size_t slot_count
)
{
    size_t i;

    if (
        device == NULL
        || dma == NULL
        || ops == NULL
        || ops->read32 == NULL
        || ops->write32 == NULL
        || ops->fence == NULL
        || ops->virt_to_phys == NULL
        || slots == NULL
        || slot_count == 0U
    ) {
        return false;
    }
    if (device->initialized) {
        return true;
    }
    for (i = slot_count; i > 0U; --i) {
        size_t slot = i - 1U;

        if (micros_virtio_blk_init_slot(device, dma, ops, (uint32_t)slot, &slots[slot])) {
            return true;
        }
    }
    return false;
}

bool micros_virtio_blk_transfer(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops,
    enum micros_blk_transfer_direction direction,
    uint64_t lba,
    uint32_t sector_count
)
{
    struct micros_virtio_blk_dma *dma;
    uint64_t hdr_pa;
    uint64_t data_pa;
    uint64_t status_pa;

    if (
        device == NULL
        || !device->initialized
        || device->async_pending
        || device->dma == NULL
        || ops == NULL
        || sector_count == 0
        || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS
        || lba > device->info.capacity_sectors
        || (uint64_t)sector_count > device->info.capacity_sectors - lba
    ) {
        return false;
    }
    if (
        direction != MICROS_BLK_TRANSFER_READ
        && direction != MICROS_BLK_TRANSFER_WRITE
    ) {
        return false;
    }
    if (
        direction == MICROS_BLK_TRANSFER_WRITE
        && (device->info.flags & MICROS_BLK_INFO_FLAG_READ_ONLY) != 0
    ) {
        return false;
    }

    dma = device->dma;
    hdr_pa = ops->virt_to_phys(ops->context, &dma->header);
    data_pa = ops->virt_to_phys(ops->context, dma->bounce);
    status_pa = ops->virt_to_phys(ops->context, (const void *)&dma->status);
    if (hdr_pa == 0U || data_pa == 0U || status_pa == 0U) {
        return false;
    }

    dma->header.type = direction == MICROS_BLK_TRANSFER_READ
        ? MICROS_VIRTIO_BLK_T_IN
        : MICROS_VIRTIO_BLK_T_OUT;
    dma->header.reserved = 0;
    dma->header.sector = lba;
    dma->status = 0xff;

    dma->desc[0].addr = hdr_pa;
    dma->desc[0].len = sizeof(dma->header);
    dma->desc[0].flags = MICROS_VIRTQ_DESC_F_NEXT;
    dma->desc[0].next = 1;

    dma->desc[1].addr = data_pa;
    dma->desc[1].len = sector_count * MICROS_BLK_SECTOR_SIZE;
    dma->desc[1].flags = MICROS_VIRTQ_DESC_F_NEXT
        | (direction == MICROS_BLK_TRANSFER_READ ? MICROS_VIRTQ_DESC_F_WRITE : 0);
    dma->desc[1].next = 2;

    dma->desc[2].addr = status_pa;
    dma->desc[2].len = sizeof(dma->status);
    dma->desc[2].flags = MICROS_VIRTQ_DESC_F_WRITE;
    dma->desc[2].next = 0;

    return virtio_submit_and_wait(device, ops, 0);
}

bool micros_virtio_blk_submit_read(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint64_t lba,
    uint32_t sector_count
)
{
    struct micros_virtio_blk_dma *dma;
    uint64_t hdr_pa;
    uint64_t data_pa;
    uint64_t status_pa;

    if (
        device == NULL
        || !device->initialized
        || device->async_pending
        || device->dma == NULL
        || ops == NULL
        || sector_count == 0
        || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS
        || lba > device->info.capacity_sectors
        || (uint64_t)sector_count > device->info.capacity_sectors - lba
    ) {
        return false;
    }
    dma = device->dma;
    hdr_pa = ops->virt_to_phys(ops->context, &dma->header);
    data_pa = ops->virt_to_phys(ops->context, dma->bounce);
    status_pa = ops->virt_to_phys(ops->context, (const void *)&dma->status);
    if (hdr_pa == 0U || data_pa == 0U || status_pa == 0U) {
        return false;
    }

    dma->header.type = MICROS_VIRTIO_BLK_T_IN;
    dma->header.reserved = 0;
    dma->header.sector = lba;
    dma->status = 0xff;

    dma->desc[0].addr = hdr_pa;
    dma->desc[0].len = sizeof(dma->header);
    dma->desc[0].flags = MICROS_VIRTQ_DESC_F_NEXT;
    dma->desc[0].next = 1;

    dma->desc[1].addr = data_pa;
    dma->desc[1].len = sector_count * MICROS_BLK_SECTOR_SIZE;
    dma->desc[1].flags = MICROS_VIRTQ_DESC_F_NEXT | MICROS_VIRTQ_DESC_F_WRITE;
    dma->desc[1].next = 2;

    dma->desc[2].addr = status_pa;
    dma->desc[2].len = sizeof(dma->status);
    dma->desc[2].flags = MICROS_VIRTQ_DESC_F_WRITE;
    dma->desc[2].next = 0;

    dma->avail.ring[device->avail_idx % MICROS_VIRTIO_BLK_QUEUE_SIZE] = 0;
    ops->fence(ops->context);
    device->avail_idx = (uint16_t)(device->avail_idx + 1u);
    dma->avail.idx = device->avail_idx;
    ops->fence(ops->context);
    device->async_pending = true;
    device->async_sector_count = sector_count;
    ops->write32(ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY, 0);
    return true;
}

enum micros_virtio_blk_async_status micros_virtio_blk_complete_read(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t *sector_count_out
)
{
    struct micros_virtio_blk_dma *dma;
    volatile const struct micros_virtq_used *used;
    uint16_t prev_used;
    uint16_t expected_used;
    uint32_t used_id;
    uint8_t status_val;
    uint32_t isr;
    uint32_t sectors;

    if (
        device == NULL
        || !device->initialized
        || !device->async_pending
        || device->dma == NULL
        || ops == NULL
        || sector_count_out == NULL
    ) {
        return MICROS_VIRTIO_BLK_ASYNC_ERROR;
    }
    dma = device->dma;
    used = &dma->used;
    prev_used = device->last_used_idx;
    expected_used = (uint16_t)(prev_used + 1u);
    ops->fence(ops->context);
    if (used->idx != expected_used) {
        return MICROS_VIRTIO_BLK_ASYNC_PENDING;
    }
    ops->fence(ops->context);
    used_id = used->ring[prev_used % MICROS_VIRTIO_BLK_QUEUE_SIZE].id;
    status_val = *(const volatile uint8_t *)&dma->status;
    isr = ops->read32(ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS);
    if (isr != 0) {
        ops->write32(ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK, isr);
        ops->fence(ops->context);
    }
    sectors = device->async_sector_count;
    device->async_pending = false;
    device->async_sector_count = 0;
    if (used_id != 0) {
        virtio_fail_closed(device, ops);
        return MICROS_VIRTIO_BLK_ASYNC_ERROR;
    }
    device->last_used_idx = expected_used;
    if (status_val != MICROS_VIRTIO_BLK_S_OK) {
        return MICROS_VIRTIO_BLK_ASYNC_ERROR;
    }
    *sector_count_out = sectors;
    return MICROS_VIRTIO_BLK_ASYNC_OK;
}

bool micros_virtio_blk_flush(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops
)
{
    struct micros_virtio_blk_dma *dma;
    uint64_t hdr_pa;
    uint64_t status_pa;

    if (device == NULL || !device->initialized || device->async_pending
        || device->dma == NULL || ops == NULL) {
        return false;
    }
    if ((device->info.flags & MICROS_BLK_INFO_FLAG_FLUSH) == 0) {
        return true;
    }
    dma = device->dma;
    hdr_pa = ops->virt_to_phys(ops->context, &dma->header);
    status_pa = ops->virt_to_phys(ops->context, (const void *)&dma->status);
    if (hdr_pa == 0U || status_pa == 0U) {
        return false;
    }

    dma->header.type = MICROS_VIRTIO_BLK_T_FLUSH;
    dma->header.reserved = 0;
    dma->header.sector = 0;
    dma->status = 0xff;

    dma->desc[0].addr = hdr_pa;
    dma->desc[0].len = sizeof(dma->header);
    dma->desc[0].flags = MICROS_VIRTQ_DESC_F_NEXT;
    dma->desc[0].next = 1;

    dma->desc[1].addr = status_pa;
    dma->desc[1].len = sizeof(dma->status);
    dma->desc[1].flags = MICROS_VIRTQ_DESC_F_WRITE;
    dma->desc[1].next = 0;

    return virtio_submit_and_wait(device, ops, 0);
}
