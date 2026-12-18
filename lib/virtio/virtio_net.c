#include "lib/virtio/virtio_net.h"

static void vnet_clear_bytes(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0; i < len; ++i) {
        b[i] = 0;
    }
}

static void vnet_copy_bytes(void *dst, const void *src, size_t len)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
}

static bool vnet_reset_slot(
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base
)
{
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, 0U);
    ops->fence(ops->context);
    for (uint32_t poll = 0; poll < MICROS_VIRTIO_NET_RESET_POLL_LIMIT; ++poll) {
        if (ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS) == 0U) {
            return true;
        }
        ops->fence(ops->context);
    }
    return false;
}

static void vnet_fail_closed(
    struct micros_virtio_net_device *device,
    const struct micros_virtio_mmio_ops *ops
)
{
    (void)vnet_reset_slot(ops, device->mmio_base);
    device->initialized = false;
}

static void vnet_ack_isr(
    const struct micros_virtio_net_device *device,
    const struct micros_virtio_mmio_ops *ops
)
{
    uint32_t isr = ops->read32(
        ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS
    );

    if (isr != 0U) {
        ops->write32(
            ops->context, device->mmio_base, MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK, isr
        );
        ops->fence(ops->context);
    }
}

static bool vnet_read_mac_and_status(
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base,
    bool has_mac,
    bool has_status,
    uint8_t mac_out[6],
    uint32_t *flags_out
)
{
    for (uint32_t attempt = 0; attempt < MICROS_VIRTIO_NET_CONFIG_RETRIES; ++attempt) {
        uint32_t gen0 = ops->read32(
            ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION
        );
        uint32_t w0;
        uint32_t w1;
        uint32_t gen1;

        ops->fence(ops->context);
        w0 = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG);
        w1 = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG + 4U);
        ops->fence(ops->context);
        gen1 = ops->read32(
            ops->context, base, MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION
        );
        if (gen0 == gen1) {
            uint32_t flags = 0U;

            if (has_mac) {
                mac_out[0] = (uint8_t)(w0 & 0xffU);
                mac_out[1] = (uint8_t)((w0 >> 8) & 0xffU);
                mac_out[2] = (uint8_t)((w0 >> 16) & 0xffU);
                mac_out[3] = (uint8_t)((w0 >> 24) & 0xffU);
                mac_out[4] = (uint8_t)(w1 & 0xffU);
                mac_out[5] = (uint8_t)((w1 >> 8) & 0xffU);
                flags |= MICROS_NET_INFO_FLAG_HAS_MAC;
            } else {
                mac_out[0] = 0x52U;
                mac_out[1] = 0x54U;
                mac_out[2] = 0x00U;
                mac_out[3] = 0x12U;
                mac_out[4] = 0x34U;
                mac_out[5] = 0x56U;
            }
            if (!has_status || (((w1 >> 16) & MICROS_VIRTIO_NET_S_LINK_UP) != 0U)) {
                flags |= MICROS_NET_INFO_FLAG_LINK_UP;
            }
            *flags_out = flags;
            return true;
        }
    }
    return false;
}

static bool vnet_setup_queue(
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base,
    uint32_t queue_index,
    uint32_t queue_size,
    uint64_t desc_pa,
    uint64_t avail_pa,
    uint64_t used_pa
)
{
    uint32_t qmax;

    if (desc_pa == 0U || avail_pa == 0U || used_pa == 0U) {
        return false;
    }
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_SEL, queue_index);
    ops->fence(ops->context);
    if (ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY) != 0U) {
        return false;
    }
    qmax = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_NUM_MAX);
    if (qmax < queue_size) {
        return false;
    }
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_NUM, queue_size);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_LOW, (uint32_t)desc_pa);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_HIGH, (uint32_t)(desc_pa >> 32)
    );
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW, (uint32_t)avail_pa
    );
    ops->write32(
        ops->context,
        base,
        MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH,
        (uint32_t)(avail_pa >> 32)
    );
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW, (uint32_t)used_pa);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH, (uint32_t)(used_pa >> 32)
    );
    ops->fence(ops->context);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY, 1U);
    ops->fence(ops->context);
    return ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_READY) == 1U;
}

static bool vnet_init_slot(
    struct micros_virtio_net_device *device,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t base,
    uint32_t slot_index
)
{
    uint32_t feat_lo;
    uint32_t feat_hi;
    uint32_t drv_lo = 0U;
    uint32_t status;
    uint8_t mac[6] = {0};
    uint32_t info_flags = 0U;

    if (!vnet_reset_slot(ops, base)) {
        return false;
    }
    status = MICROS_VIRTIO_STATUS_ACKNOWLEDGE;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    status |= MICROS_VIRTIO_STATUS_DRIVER;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL, 0U);
    ops->fence(ops->context);
    feat_lo = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES);

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL, 1U);
    ops->fence(ops->context);
    feat_hi = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES);

    if ((feat_hi & MICROS_VIRTIO_F_VERSION_1_HI) == 0U) {
        (void)vnet_reset_slot(ops, base);
        return false;
    }
    if ((feat_lo & MICROS_VIRTIO_NET_F_MAC) != 0U) {
        drv_lo |= MICROS_VIRTIO_NET_F_MAC;
    }
    if ((feat_lo & MICROS_VIRTIO_NET_F_STATUS) != 0U) {
        drv_lo |= MICROS_VIRTIO_NET_F_STATUS;
    }

    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 0U);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES, drv_lo);
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 1U);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES, MICROS_VIRTIO_F_VERSION_1_HI
    );
    ops->fence(ops->context);

    status |= MICROS_VIRTIO_STATUS_FEATURES_OK;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);
    if ((ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS)
            & MICROS_VIRTIO_STATUS_FEATURES_OK) == 0U) {
        (void)vnet_reset_slot(ops, base);
        return false;
    }

    if (
        !vnet_read_mac_and_status(
            ops,
            base,
            (drv_lo & MICROS_VIRTIO_NET_F_MAC) != 0U,
            (drv_lo & MICROS_VIRTIO_NET_F_STATUS) != 0U,
            mac,
            &info_flags
        )
    ) {
        (void)vnet_reset_slot(ops, base);
        return false;
    }

    vnet_clear_bytes(dma, sizeof(*dma));
    for (uint16_t i = 0; i < MICROS_VIRTIO_NET_RX_QUEUE_SIZE; ++i) {
        uint64_t rx_pa = ops->virt_to_phys(ops->context, &dma->rx_buf[i][0]);

        if (rx_pa == 0U) {
            (void)vnet_reset_slot(ops, base);
            return false;
        }
        dma->rx_desc[i].addr = rx_pa;
        dma->rx_desc[i].len = MICROS_VIRTIO_NET_BUF_SIZE;
        dma->rx_desc[i].flags = MICROS_VIRTQ_DESC_F_WRITE;
        dma->rx_desc[i].next = 0U;
        dma->rx_avail.ring[i] = i;
    }
    dma->rx_avail.idx = MICROS_VIRTIO_NET_RX_QUEUE_SIZE;
    dma->tx_avail.flags = 1U;

    if (
        !vnet_setup_queue(
            ops,
            base,
            MICROS_VIRTIO_NET_RX_QUEUE_INDEX,
            MICROS_VIRTIO_NET_RX_QUEUE_SIZE,
            ops->virt_to_phys(ops->context, dma->rx_desc),
            ops->virt_to_phys(ops->context, &dma->rx_avail),
            ops->virt_to_phys(ops->context, &dma->rx_used)
        )
        || !vnet_setup_queue(
               ops,
               base,
               MICROS_VIRTIO_NET_TX_QUEUE_INDEX,
               MICROS_VIRTIO_NET_TX_QUEUE_SIZE,
               ops->virt_to_phys(ops->context, dma->tx_desc),
               ops->virt_to_phys(ops->context, &dma->tx_avail),
               ops->virt_to_phys(ops->context, &dma->tx_used)
           )
    ) {
        (void)vnet_reset_slot(ops, base);
        return false;
    }

    status |= MICROS_VIRTIO_STATUS_DRIVER_OK;
    ops->write32(ops->context, base, MICROS_VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);
    ops->write32(
        ops->context, base, MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY, MICROS_VIRTIO_NET_RX_QUEUE_INDEX
    );
    ops->fence(ops->context);

    device->initialized = true;
    device->has_status = (drv_lo & MICROS_VIRTIO_NET_F_STATUS) != 0U;
    device->slot_index = slot_index;
    device->mmio_base = base;
    device->dma = dma;
    device->rx_avail_idx = MICROS_VIRTIO_NET_RX_QUEUE_SIZE;
    device->rx_last_used_idx = 0U;
    device->tx_avail_idx = 0U;
    device->tx_last_used_idx = 0U;
    vnet_clear_bytes(&device->info, sizeof(device->info));
    device->info.version = MICROS_NET_DEVICE_INFO_VERSION;
    device->info.flags = info_flags;
    device->info.mtu = MICROS_NET_MTU_DEFAULT;
    device->info.irq_source = slot_index + 1U;
    vnet_copy_bytes(device->info.mac, mac, sizeof(mac));
    return true;
}

void micros_virtio_net_reset(struct micros_virtio_net_device *device)
{
    if (device != NULL) {
        vnet_clear_bytes(device, sizeof(*device));
    }
}

bool micros_virtio_net_init_mapped(
    struct micros_virtio_net_device *device,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint32_t slot_index,
    uint32_t irq_source
)
{
    uint32_t magic;
    uint32_t version;
    uint32_t dev_id;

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
    magic = ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE);
    version = ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_VERSION);
    dev_id = ops->read32(ops->context, mapped_base, MICROS_VIRTIO_MMIO_REG_DEVICE_ID);
    if (
        magic != MICROS_VIRTIO_MMIO_MAGIC
        || version != MICROS_VIRTIO_MMIO_VERSION_MODERN
        || dev_id != MICROS_VIRTIO_DEVICE_ID_NET
    ) {
        return false;
    }
    micros_virtio_net_reset(device);
    if (!vnet_init_slot(device, dma, ops, mapped_base, slot_index)) {
        return false;
    }
    if (irq_source != 0U) {
        device->info.irq_source = irq_source;
    }
    return true;
}

bool micros_virtio_net_probe_and_init(
    struct micros_virtio_net_device *device,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mmio_base,
    size_t slot_stride,
    size_t slot_count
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
        || slot_count == 0U
    ) {
        return false;
    }
    if (device->initialized) {
        return true;
    }
    micros_virtio_net_reset(device);
    for (size_t i = 0; i < slot_count; ++i) {
        uintptr_t base = mmio_base + i * slot_stride;
        uint32_t magic = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE);
        uint32_t version = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_VERSION);
        uint32_t dev_id = ops->read32(ops->context, base, MICROS_VIRTIO_MMIO_REG_DEVICE_ID);

        if (
            magic == MICROS_VIRTIO_MMIO_MAGIC
            && version == MICROS_VIRTIO_MMIO_VERSION_MODERN
            && dev_id == MICROS_VIRTIO_DEVICE_ID_NET
        ) {
            return vnet_init_slot(device, dma, ops, base, (uint32_t)i);
        }
    }
    return false;
}

bool micros_virtio_net_probe_and_init_slots(
    struct micros_virtio_net_device *device,
    struct micros_virtio_net_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_fdt_virtio_slot *slots,
    size_t slot_count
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
        || slots == NULL
        || slot_count == 0U
    ) {
        return false;
    }
    if (device->initialized) {
        return true;
    }
    micros_virtio_net_reset(device);
    for (size_t i = 0; i < slot_count; ++i) {
        if (
            micros_virtio_net_init_mapped(
                device, dma, ops, (uintptr_t)slots[i].base, (uint32_t)i, slots[i].irq_source
            )
        ) {
            return true;
        }
    }
    return false;
}

bool micros_virtio_net_transmit(
    struct micros_virtio_net_device *device,
    const struct micros_virtio_mmio_ops *ops,
    const uint8_t *frame,
    size_t length
)
{
    struct micros_virtio_net_dma *dma;
    volatile const struct micros_virtio_net_tx_used *used;
    uint16_t prev_used;
    uint16_t expected_used;
    uint64_t tx_pa;

    if (
        device == NULL
        || !device->initialized
        || device->dma == NULL
        || ops == NULL
        || frame == NULL
        || length < MICROS_NET_ETH_FRAME_MIN
        || length > MICROS_NET_ETH_FRAME_MAX
    ) {
        return false;
    }
    dma = device->dma;
    tx_pa = ops->virt_to_phys(ops->context, &dma->tx_buf[0]);
    if (tx_pa == 0U) {
        return false;
    }
    used = &dma->tx_used;
    prev_used = device->tx_last_used_idx;
    expected_used = (uint16_t)(prev_used + 1U);

    vnet_clear_bytes(&dma->tx_buf[0], MICROS_VIRTIO_NET_HDR_SIZE);
    vnet_copy_bytes(&dma->tx_buf[MICROS_VIRTIO_NET_HDR_SIZE], frame, length);

    dma->tx_desc[0].addr = tx_pa;
    dma->tx_desc[0].len = (uint32_t)(MICROS_VIRTIO_NET_HDR_SIZE + length);
    dma->tx_desc[0].flags = 0U;
    dma->tx_desc[0].next = 0U;

    dma->tx_avail.ring[device->tx_avail_idx % MICROS_VIRTIO_NET_TX_QUEUE_SIZE] = 0U;
    ops->fence(ops->context);
    device->tx_avail_idx = (uint16_t)(device->tx_avail_idx + 1U);
    dma->tx_avail.idx = device->tx_avail_idx;
    ops->fence(ops->context);

    ops->write32(
        ops->context,
        device->mmio_base,
        MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY,
        MICROS_VIRTIO_NET_TX_QUEUE_INDEX
    );

    for (uint32_t poll = 0; poll < MICROS_VIRTIO_NET_POLL_LIMIT; ++poll) {
        if (used->idx == expected_used) {
            uint32_t used_id;

            ops->fence(ops->context);
            used_id = used->ring[prev_used % MICROS_VIRTIO_NET_TX_QUEUE_SIZE].id;
            if (used_id != 0U) {
                vnet_fail_closed(device, ops);
                return false;
            }
            device->tx_last_used_idx = expected_used;
            return true;
        }
        ops->fence(ops->context);
    }
    vnet_fail_closed(device, ops);
    return false;
}

enum micros_virtio_net_rx_status micros_virtio_net_receive(
    struct micros_virtio_net_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint8_t *frame_out,
    size_t capacity,
    size_t *length_out
)
{
    struct micros_virtio_net_dma *dma;
    volatile const struct micros_virtio_net_rx_used *used;
    uint16_t cur_used;
    uint32_t desc_id;
    uint32_t total_len;
    size_t payload_len;
    uint64_t rx_pa;
    enum micros_virtio_net_rx_status status = MICROS_VIRTIO_NET_RX_OK;

    if (length_out != NULL) {
        *length_out = 0U;
    }
    if (
        device == NULL
        || !device->initialized
        || device->dma == NULL
        || ops == NULL
        || frame_out == NULL
        || length_out == NULL
        || capacity < MICROS_NET_ETH_FRAME_MIN
    ) {
        return MICROS_VIRTIO_NET_RX_ERROR;
    }
    dma = device->dma;
    used = &dma->rx_used;
    vnet_ack_isr(device, ops);
    ops->fence(ops->context);
    cur_used = used->idx;
    if (cur_used == device->rx_last_used_idx) {
        return MICROS_VIRTIO_NET_RX_EMPTY;
    }
    ops->fence(ops->context);
    desc_id = used->ring[device->rx_last_used_idx % MICROS_VIRTIO_NET_RX_QUEUE_SIZE].id;
    total_len = used->ring[device->rx_last_used_idx % MICROS_VIRTIO_NET_RX_QUEUE_SIZE].len;
    device->rx_last_used_idx = (uint16_t)(device->rx_last_used_idx + 1U);

    if (desc_id >= MICROS_VIRTIO_NET_RX_QUEUE_SIZE) {
        vnet_fail_closed(device, ops);
        return MICROS_VIRTIO_NET_RX_ERROR;
    }
    if (
        total_len < MICROS_VIRTIO_NET_HDR_SIZE + MICROS_NET_ETH_FRAME_MIN
        || total_len > MICROS_VIRTIO_NET_HDR_SIZE + MICROS_NET_ETH_FRAME_MAX
    ) {
        status = MICROS_VIRTIO_NET_RX_TOO_LARGE;
    } else {
        payload_len = (size_t)(total_len - MICROS_VIRTIO_NET_HDR_SIZE);
        if (payload_len > capacity) {
            status = MICROS_VIRTIO_NET_RX_TOO_LARGE;
        } else {
            vnet_copy_bytes(
                frame_out,
                &dma->rx_buf[desc_id][MICROS_VIRTIO_NET_HDR_SIZE],
                payload_len
            );
            *length_out = payload_len;
        }
    }

    rx_pa = ops->virt_to_phys(ops->context, &dma->rx_buf[desc_id][0]);
    if (rx_pa == 0U) {
        vnet_fail_closed(device, ops);
        return MICROS_VIRTIO_NET_RX_ERROR;
    }
    dma->rx_desc[desc_id].addr = rx_pa;
    dma->rx_desc[desc_id].len = MICROS_VIRTIO_NET_BUF_SIZE;
    dma->rx_desc[desc_id].flags = MICROS_VIRTQ_DESC_F_WRITE;
    dma->rx_desc[desc_id].next = 0U;
    dma->rx_avail.ring[device->rx_avail_idx % MICROS_VIRTIO_NET_RX_QUEUE_SIZE] = (uint16_t)desc_id;
    ops->fence(ops->context);
    device->rx_avail_idx = (uint16_t)(device->rx_avail_idx + 1U);
    dma->rx_avail.idx = device->rx_avail_idx;
    ops->fence(ops->context);
    ops->write32(
        ops->context,
        device->mmio_base,
        MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY,
        MICROS_VIRTIO_NET_RX_QUEUE_INDEX
    );
    return status;
}

uint32_t micros_virtio_net_read_link_flags(
    const struct micros_virtio_net_device *device,
    const struct micros_virtio_mmio_ops *ops
)
{
    uint8_t ignored_mac[6];
    uint32_t flags = 0U;

    if (device == NULL || !device->initialized || ops == NULL) {
        return 0U;
    }
    if (
        !vnet_read_mac_and_status(
            ops,
            device->mmio_base,
            (device->info.flags & MICROS_NET_INFO_FLAG_HAS_MAC) != 0U,
            device->has_status,
            ignored_mac,
            &flags
        )
    ) {
        return device->info.flags;
    }
    return flags;
}
