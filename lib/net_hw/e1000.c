#include "lib/net_hw/e1000.h"

#define E1000_POLL_LIMIT 200000U

static void e1000_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void e1000_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static bool e1000_ops_valid(const struct e1000_ops *ops)
{
    return ops != NULL
        && ops->read32 != NULL
        && ops->write32 != NULL
        && ops->fence != NULL
        && ops->virt_to_phys != NULL;
}

static uint32_t e1000_rd32(const struct e1000_device *dev, const struct e1000_ops *ops, uint32_t off)
{
    return ops->read32(ops->context, dev->bar_base, off);
}

static void e1000_wr32(
    const struct e1000_device *dev,
    const struct e1000_ops *ops,
    uint32_t off,
    uint32_t val
)
{
    ops->write32(ops->context, dev->bar_base, off, val);
    ops->fence(ops->context);
}

static bool e1000_read_eeprom_word(
    const struct e1000_device *dev,
    const struct e1000_ops *ops,
    uint8_t addr,
    uint16_t *word_out
)
{
    e1000_wr32(dev, ops, E1000_REG_EERD, ((uint32_t)addr << 8) | E1000_EERD_START);
    for (uint32_t i = 0U; i < 10000U; ++i) {
        uint32_t v = e1000_rd32(dev, ops, E1000_REG_EERD);

        if ((v & E1000_EERD_DONE) != 0U) {
            *word_out = (uint16_t)((v >> 16) & 0xffffU);
            return true;
        }
    }
    return false;
}

static bool e1000_mac_is_valid(const uint8_t mac[6])
{
    bool all_zero = true;
    bool all_ff = true;

    for (size_t i = 0U; i < 6U; ++i) {
        if (mac[i] != 0x00U) {
            all_zero = false;
        }
        if (mac[i] != 0xffU) {
            all_ff = false;
        }
    }
    return !all_zero && !all_ff && (mac[0] & 1U) == 0U;
}

static void e1000_detect_mac(
    const struct e1000_device *dev,
    const struct e1000_ops *ops,
    uint8_t mac_out[6]
)
{
    uint16_t w0 = 0U;
    uint16_t w1 = 0U;
    uint16_t w2 = 0U;
    uint32_t ral;
    uint32_t rah;

    if (
        e1000_read_eeprom_word(dev, ops, 0U, &w0)
        && e1000_read_eeprom_word(dev, ops, 1U, &w1)
        && e1000_read_eeprom_word(dev, ops, 2U, &w2)
    ) {
        mac_out[0] = (uint8_t)(w0 & 0xffU);
        mac_out[1] = (uint8_t)(w0 >> 8);
        mac_out[2] = (uint8_t)(w1 & 0xffU);
        mac_out[3] = (uint8_t)(w1 >> 8);
        mac_out[4] = (uint8_t)(w2 & 0xffU);
        mac_out[5] = (uint8_t)(w2 >> 8);
        if (e1000_mac_is_valid(mac_out)) {
            return;
        }
    }
    ral = e1000_rd32(dev, ops, E1000_REG_RAL0);
    rah = e1000_rd32(dev, ops, E1000_REG_RAH0);
    mac_out[0] = (uint8_t)(ral & 0xffU);
    mac_out[1] = (uint8_t)((ral >> 8) & 0xffU);
    mac_out[2] = (uint8_t)((ral >> 16) & 0xffU);
    mac_out[3] = (uint8_t)((ral >> 24) & 0xffU);
    mac_out[4] = (uint8_t)(rah & 0xffU);
    mac_out[5] = (uint8_t)((rah >> 8) & 0xffU);
    if (!e1000_mac_is_valid(mac_out)) {
        mac_out[0] = 0x52U;
        mac_out[1] = 0x54U;
        mac_out[2] = 0x00U;
        mac_out[3] = 0x12U;
        mac_out[4] = 0x34U;
        mac_out[5] = 0x56U;
    }
}

bool e1000_init(
    struct e1000_device *dev,
    struct e1000_dma *dma,
    const struct e1000_ops *ops,
    uintptr_t bar_base,
    uint32_t bar_size,
    uint32_t irq_source
)
{
    uint32_t ctrl;
    uint32_t ral;
    uint32_t rah;
    uint64_t rx_pa;
    uint64_t tx_pa;
    bool reset_done = false;

    if (
        dev == NULL
        || dma == NULL
        || !e1000_ops_valid(ops)
        || bar_base == 0U
        || bar_size < E1000_MIN_BAR_SIZE
    ) {
        return false;
    }
    e1000_zero(dev, sizeof(*dev));
    e1000_zero(dma, sizeof(*dma));
    dev->bar_base = bar_base;
    dev->bar_size = bar_size;
    dev->irq_source = irq_source;
    dev->dma = dma;

    /* Mask all interrupts and issue software reset; fail closed if RST never clears. */
    e1000_wr32(dev, ops, E1000_REG_IMC, UINT32_C(0xffffffff));
    (void)e1000_rd32(dev, ops, E1000_REG_ICR);
    ctrl = e1000_rd32(dev, ops, E1000_REG_CTRL);
    e1000_wr32(dev, ops, E1000_REG_CTRL, ctrl | E1000_CTRL_RST);
    for (uint32_t i = 0U; i < E1000_POLL_LIMIT; ++i) {
        if ((e1000_rd32(dev, ops, E1000_REG_CTRL) & E1000_CTRL_RST) == 0U) {
            reset_done = true;
            break;
        }
    }
    if (!reset_done) {
        return false;
    }
    e1000_wr32(dev, ops, E1000_REG_IMC, UINT32_C(0xffffffff));
    (void)e1000_rd32(dev, ops, E1000_REG_ICR);
    e1000_wr32(dev, ops, E1000_REG_CTRL, E1000_CTRL_SLU | E1000_CTRL_ASDE);

    /* Detect and program station MAC address into RAL0/RAH0; clear multicast table. */
    e1000_detect_mac(dev, ops, dev->info.mac);
    ral = (uint32_t)dev->info.mac[0]
        | ((uint32_t)dev->info.mac[1] << 8)
        | ((uint32_t)dev->info.mac[2] << 16)
        | ((uint32_t)dev->info.mac[3] << 24);
    rah = (uint32_t)dev->info.mac[4]
        | ((uint32_t)dev->info.mac[5] << 8)
        | E1000_RAH_AV;
    e1000_wr32(dev, ops, E1000_REG_RAL0, ral);
    e1000_wr32(dev, ops, E1000_REG_RAH0, rah);
    for (uint32_t i = 0U; i < 128U; ++i) {
        e1000_wr32(dev, ops, E1000_REG_MTA + i * 4U, 0U);
    }

    /* Program RX descriptor ring. */
    for (uint32_t i = 0U; i < E1000_RX_RING_SIZE; ++i) {
        uint64_t bpa = ops->virt_to_phys(ops->context, dma->rx_bufs[i]);

        if (bpa == 0U) {
            return false;
        }
        dma->rx_ring[i].addr = bpa;
        dma->rx_ring[i].status = 0U;
    }
    rx_pa = ops->virt_to_phys(ops->context, dma->rx_ring);
    tx_pa = ops->virt_to_phys(ops->context, dma->tx_ring);
    if (rx_pa == 0U || tx_pa == 0U) {
        return false;
    }
    e1000_wr32(dev, ops, E1000_REG_RDBAL, (uint32_t)(rx_pa & UINT32_C(0xffffffff)));
    e1000_wr32(dev, ops, E1000_REG_RDBAH, (uint32_t)(rx_pa >> 32));
    e1000_wr32(dev, ops, E1000_REG_RDLEN, (uint32_t)sizeof(dma->rx_ring));
    e1000_wr32(dev, ops, E1000_REG_RDH, 0U);
    e1000_wr32(dev, ops, E1000_REG_RDT, E1000_RX_RING_SIZE - 1U);
    e1000_wr32(dev, ops, E1000_REG_RDTR, 0U);
    e1000_wr32(dev, ops, E1000_REG_RADV, 0U);
    e1000_wr32(
        dev, ops, E1000_REG_RCTL,
        E1000_RCTL_EN | E1000_RCTL_UPE | E1000_RCTL_MPE
            | E1000_RCTL_BAM | E1000_RCTL_BSIZE_2048 | E1000_RCTL_SECRC
    );

    /* Program TX descriptor ring. */
    e1000_wr32(dev, ops, E1000_REG_TDBAL, (uint32_t)(tx_pa & UINT32_C(0xffffffff)));
    e1000_wr32(dev, ops, E1000_REG_TDBAH, (uint32_t)(tx_pa >> 32));
    e1000_wr32(dev, ops, E1000_REG_TDLEN, (uint32_t)sizeof(dma->tx_ring));
    e1000_wr32(dev, ops, E1000_REG_TDH, 0U);
    e1000_wr32(dev, ops, E1000_REG_TDT, 0U);
    e1000_wr32(dev, ops, E1000_REG_TIPG, 10U | (8U << 10) | (6U << 20));
    e1000_wr32(
        dev, ops, E1000_REG_TCTL,
        E1000_TCTL_EN | E1000_TCTL_PSP | (0x10U << 4) | (0x40U << 12)
    );

    /* Enable RX/link interrupts for PLIC delivery. */
    e1000_wr32(dev, ops, E1000_REG_IMS, E1000_IMS_RXT0 | E1000_IMS_RXO | E1000_IMS_LSC);
    (void)e1000_rd32(dev, ops, E1000_REG_ICR);

    dev->info.version = NET_DEVICE_INFO_VERSION;
    dev->info.flags = NET_INFO_FLAG_LINK_UP | NET_INFO_FLAG_HAS_MAC;
    dev->info.mtu = NET_MTU_DEFAULT;
    dev->info.irq_source = irq_source;
    dev->initialized = true;
    return true;
}

bool e1000_transmit(
    struct e1000_device *dev,
    const struct e1000_ops *ops,
    const uint8_t *frame,
    size_t len
)
{
    uint32_t idx;
    volatile struct e1000_tx_desc *desc;
    uint64_t buf_pa;

    if (
        dev == NULL
        || !dev->initialized
        || !e1000_ops_valid(ops)
        || frame == NULL
        || len == 0U
        || len > E1000_BUF_SIZE
    ) {
        return false;
    }
    e1000_copy(dev->dma->tx_buf, frame, len);
    buf_pa = ops->virt_to_phys(ops->context, dev->dma->tx_buf);
    if (buf_pa == 0U) {
        return false;
    }
    idx = dev->tx_tail;
    desc = &dev->dma->tx_ring[idx];
    desc->addr = buf_pa;
    desc->length = (uint16_t)len;
    desc->cso = 0U;
    desc->css = 0U;
    desc->special = 0U;
    desc->status = 0U;
    desc->cmd = (uint8_t)(E1000_TXD_CMD_EOP | E1000_TXD_CMD_IFCS | E1000_TXD_CMD_RS);
    ops->fence(ops->context);

    dev->tx_tail = (idx + 1U) % E1000_TX_RING_SIZE;
    e1000_wr32(dev, ops, E1000_REG_TDT, dev->tx_tail);

    for (uint32_t i = 0U; i < E1000_POLL_LIMIT; ++i) {
        ops->fence(ops->context);
        if ((desc->status & E1000_TXD_STAT_DD) != 0U) {
            return true;
        }
    }
    /* Fail closed on TX timeout so subsequent calls never overwrite live DMA bounce memory. */
    e1000_wr32(dev, ops, E1000_REG_IMC, UINT32_C(0xffffffff));
    e1000_wr32(dev, ops, E1000_REG_CTRL, E1000_CTRL_RST);
    dev->initialized = false;
    return false;
}

enum e1000_rx_status e1000_receive(
    struct e1000_device *dev,
    const struct e1000_ops *ops,
    uint8_t *buf,
    size_t cap,
    size_t *len_out
)
{
    uint32_t idx;
    volatile struct e1000_rx_desc *desc;
    uint8_t status;
    uint8_t errors;
    uint16_t flen;
    enum e1000_rx_status result = E1000_RX_OK;

    if (
        dev == NULL
        || !dev->initialized
        || !e1000_ops_valid(ops)
        || buf == NULL
        || len_out == NULL
    ) {
        return E1000_RX_ERROR;
    }
    idx = dev->rx_cur;
    desc = &dev->dma->rx_ring[idx];
    ops->fence(ops->context);
    status = desc->status;
    if ((status & E1000_RXD_STAT_DD) == 0U) {
        return E1000_RX_EMPTY;
    }
    ops->fence(ops->context);
    errors = desc->errors;
    flen = desc->length;

    if (dev->rx_drop_until_eop) {
        if ((status & E1000_RXD_STAT_EOP) != 0U) {
            dev->rx_drop_until_eop = false;
        }
        result = E1000_RX_DROPPED;
    } else if ((status & E1000_RXD_STAT_EOP) == 0U) {
        dev->rx_drop_until_eop = true;
        result = E1000_RX_DROPPED;
    } else if (errors != 0U || flen < NET_ETH_FRAME_MIN || flen > E1000_BUF_SIZE) {
        result = E1000_RX_DROPPED;
    } else if ((size_t)flen > cap) {
        result = E1000_RX_TOO_LARGE;
    } else {
        e1000_copy(buf, dev->dma->rx_bufs[idx], (size_t)flen);
        *len_out = (size_t)flen;
        result = E1000_RX_OK;
    }

    desc->status = 0U;
    desc->errors = 0U;
    desc->length = 0U;
    ops->fence(ops->context);
    e1000_wr32(dev, ops, E1000_REG_RDT, idx);
    dev->rx_cur = (idx + 1U) % E1000_RX_RING_SIZE;
    return result;
}

void e1000_ack_irq(struct e1000_device *dev, const struct e1000_ops *ops)
{
    if (dev == NULL || !dev->initialized || !e1000_ops_valid(ops)) {
        return;
    }
    (void)e1000_rd32(dev, ops, E1000_REG_ICR);
}
