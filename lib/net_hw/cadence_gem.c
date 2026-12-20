#include "lib/net_hw/cadence_gem.h"

enum {
    GEM_TX_POLL_LIMIT = 4000000U,
    GEM_ETH_MIN_TX_LEN = 60U,
};

static void gem_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void gem_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static bool gem_ops_valid(const struct cadence_gem_ops *ops)
{
    return ops != NULL
        && ops->read32 != NULL
        && ops->write32 != NULL
        && ops->fence != NULL
        && ops->virt_to_phys != NULL;
}

static bool gem_mac_is_usable(const uint8_t mac[6])
{
    bool all_zero = true;
    bool all_ff = true;

    for (size_t i = 0U; i < 6U; ++i) {
        if (mac[i] != 0U) {
            all_zero = false;
        }
        if (mac[i] != 0xffU) {
            all_ff = false;
        }
    }
    /* Reject multicast, broadcast, or all-zero station MACs. */
    return !all_zero && !all_ff && (mac[0] & 1U) == 0U;
}

static void gem_fail_closed(
    struct cadence_gem_device *dev,
    const struct cadence_gem_ops *ops
)
{
    ops->write32(ops->context, dev->mmio_base, GEM_REG_IDR, 0xffffffffU);
    ops->write32(ops->context, dev->mmio_base, GEM_REG_NWCTRL, 0U);
    ops->fence(ops->context);
    dev->initialized = false;
}

static uint32_t gem_desc_stride_words(const struct cadence_gem_device *dev)
{
    return dev->use_64bit_dma ? 4U : 2U;
}

static bool gem_pa_valid(const struct cadence_gem_device *dev, uint64_t pa)
{
    if (pa == 0U || (pa & 3U) != 0U) {
        return false;
    }
    if (!dev->use_64bit_dma && pa > UINT32_MAX) {
        return false;
    }
    return true;
}

bool cadence_gem_init(
    struct cadence_gem_device *dev,
    struct cadence_gem_dma *dma,
    const struct cadence_gem_ops *ops,
    uintptr_t mmio_base,
    uint32_t irq_source,
    const uint8_t mac_opt[6],
    bool has_mac
)
{
    uint32_t dcfg6;
    uint32_t stride;
    uint64_t rx_desc_pa;
    uint64_t tx_desc_pa;
    uint64_t tx_buf_pa;
    uint8_t mac[6];
    uint32_t dmacfg;
    uint32_t nwcfg;

    if (dev == NULL || dma == NULL || !gem_ops_valid(ops) || mmio_base == 0U) {
        return false;
    }
    gem_zero(dev, sizeof(*dev));
    dev->dma = dma;
    dev->mmio_base = mmio_base;
    dev->irq_source = irq_source;

    /* 1. Halt controller and confirm posted-write completion before touching DMA memory. */
    ops->write32(ops->context, mmio_base, GEM_REG_IDR, 0xffffffffU);
    ops->write32(ops->context, mmio_base, GEM_REG_NWCTRL, GEM_NWCTRL_CLRSTAT);
    (void)ops->read32(ops->context, mmio_base, GEM_REG_NWCTRL);
    ops->write32(ops->context, mmio_base, GEM_REG_TXSTATUS, GEM_TXSTATUS_CLEAR_ALL);
    ops->write32(ops->context, mmio_base, GEM_REG_RXSTATUS, GEM_RXSTATUS_CLEAR_ALL);
    {
        uint32_t isr = ops->read32(ops->context, mmio_base, GEM_REG_ISR);

        if (isr != 0U) {
            ops->write32(ops->context, mmio_base, GEM_REG_ISR, isr);
        }
    }
    ops->fence(ops->context);
    gem_zero(dma, sizeof(*dma));

    /* 2. Detect 64-bit DMA address support via DCFG6.DAW64. */
    dcfg6 = ops->read32(ops->context, mmio_base, GEM_REG_DCFG6);
    dev->use_64bit_dma = (dcfg6 & GEM_DCFG6_DAW64) != 0U;
    stride = gem_desc_stride_words(dev);

    /* 3. Resolve station MAC: FDT local-mac-address -> hardware SAB1/SAT1 -> deterministic fallback. */
    if (has_mac && mac_opt != NULL && gem_mac_is_usable(mac_opt)) {
        gem_copy(mac, mac_opt, 6U);
    } else {
        uint32_t sab1 = ops->read32(ops->context, mmio_base, GEM_REG_SAB1);
        uint32_t sat1 = ops->read32(ops->context, mmio_base, GEM_REG_SAT1);

        mac[0] = (uint8_t)(sab1 & 0xffU);
        mac[1] = (uint8_t)((sab1 >> 8) & 0xffU);
        mac[2] = (uint8_t)((sab1 >> 16) & 0xffU);
        mac[3] = (uint8_t)((sab1 >> 24) & 0xffU);
        mac[4] = (uint8_t)(sat1 & 0xffU);
        mac[5] = (uint8_t)((sat1 >> 8) & 0xffU);
        if (!gem_mac_is_usable(mac)) {
            mac[0] = 0x52U;
            mac[1] = 0x54U;
            mac[2] = 0x00U;
            mac[3] = 0x12U;
            mac[4] = 0x34U;
            mac[5] = 0x56U;
        }
    }

    /* 4. Validate DMA physical addresses and initialize RX/TX descriptor rings. */
    rx_desc_pa = ops->virt_to_phys(ops->context, &dma->rx_desc[0]);
    tx_desc_pa = ops->virt_to_phys(ops->context, &dma->tx_desc[0]);
    tx_buf_pa = ops->virt_to_phys(ops->context, &dma->tx_buf[0]);
    if (
        !gem_pa_valid(dev, rx_desc_pa)
        || !gem_pa_valid(dev, tx_desc_pa)
        || !gem_pa_valid(dev, tx_buf_pa)
    ) {
        return false;
    }

    for (uint32_t i = 0U; i < CADENCE_GEM_RX_RING_SIZE; ++i) {
        uint64_t pa = ops->virt_to_phys(ops->context, &dma->rx_buf[i][0]);
        uint32_t base = i * stride;
        uint32_t wrap = (i + 1U == CADENCE_GEM_RX_RING_SIZE) ? GEM_RXDESC_WRAP : 0U;

        if (!gem_pa_valid(dev, pa)) {
            return false;
        }
        dma->rx_desc[base + 0U] = ((uint32_t)pa & ~UINT32_C(3)) | wrap;
        dma->rx_desc[base + 1U] = 0U;
        if (dev->use_64bit_dma) {
            dma->rx_desc[base + 2U] = (uint32_t)(pa >> 32);
            dma->rx_desc[base + 3U] = 0U;
        }
    }
    for (uint32_t i = 0U; i < CADENCE_GEM_TX_RING_SIZE; ++i) {
        uint32_t base = i * stride;
        uint32_t wrap = (i + 1U == CADENCE_GEM_TX_RING_SIZE) ? GEM_TXDESC_WRAP : 0U;

        dma->tx_desc[base + 0U] = (uint32_t)tx_buf_pa;
        dma->tx_desc[base + 1U] = GEM_TXDESC_USED | wrap;
        if (dev->use_64bit_dma) {
            dma->tx_desc[base + 2U] = (uint32_t)(tx_buf_pa >> 32);
            dma->tx_desc[base + 3U] = 0U;
        }
    }
    ops->fence(ops->context);

    /* 5. Program NWCFG, DMACFG, MAC filter, multicast hash (for IPv6 NDP), and queue bases. */
    nwcfg = GEM_NWCFG_SPEED
        | GEM_NWCFG_FD
        | GEM_NWCFG_GIGE
        | GEM_NWCFG_MAXFS
        | GEM_NWCFG_FCS_REMOVE
        | GEM_NWCFG_MULTI_HASH_EN
        | GEM_NWCFG_CLK_DIV32;
    dmacfg = GEM_DMACFG_BLENGTH_16
        | GEM_DMACFG_RX_PBUF_FULL
        | GEM_DMACFG_TX_PBUF_FULL
        | GEM_DMACFG_RX_BUF_2048
        | (dev->use_64bit_dma ? GEM_DMACFG_ADDR64 : 0U);

    ops->write32(ops->context, mmio_base, GEM_REG_NWCFG, nwcfg);
    ops->write32(ops->context, mmio_base, GEM_REG_DMACFG, dmacfg);
    ops->write32(ops->context, mmio_base, GEM_REG_HASH_BOT, 0xffffffffU);
    ops->write32(ops->context, mmio_base, GEM_REG_HASH_TOP, 0xffffffffU);
    /* Write SAB1 before SAT1 so Specific Address 1 matching is enabled atomically on SAT1 write. */
    ops->write32(
        ops->context, mmio_base, GEM_REG_SAB1,
        (uint32_t)mac[0]
            | ((uint32_t)mac[1] << 8)
            | ((uint32_t)mac[2] << 16)
            | ((uint32_t)mac[3] << 24)
    );
    ops->write32(
        ops->context, mmio_base, GEM_REG_SAT1,
        (uint32_t)mac[4] | ((uint32_t)mac[5] << 8)
    );
    if (dev->use_64bit_dma) {
        ops->write32(ops->context, mmio_base, GEM_REG_RXQBASE_HI, (uint32_t)(rx_desc_pa >> 32));
        ops->write32(ops->context, mmio_base, GEM_REG_TXQBASE_HI, (uint32_t)(tx_desc_pa >> 32));
    }
    ops->write32(ops->context, mmio_base, GEM_REG_RXQBASE, (uint32_t)rx_desc_pa);
    ops->write32(ops->context, mmio_base, GEM_REG_TXQBASE, (uint32_t)tx_desc_pa);
    ops->fence(ops->context);

    /* 6. Enable RX interrupts and bring up RX/TX engines. */
    ops->write32(
        ops->context, mmio_base, GEM_REG_IER,
        GEM_INT_RXCMPLT | GEM_INT_RXUSED | GEM_INT_RXOVR
    );
    ops->write32(ops->context, mmio_base, GEM_REG_NWCTRL, GEM_NWCTRL_RXEN | GEM_NWCTRL_TXEN);
    ops->fence(ops->context);

    dev->info.version = NET_DEVICE_INFO_VERSION;
    dev->info.flags = NET_INFO_FLAG_LINK_UP | NET_INFO_FLAG_HAS_MAC;
    dev->info.mtu = NET_MTU_DEFAULT;
    dev->info.irq_source = irq_source;
    gem_copy(dev->info.mac, mac, 6U);
    dev->rx_index = 0U;
    dev->tx_index = 0U;
    dev->initialized = true;
    return true;
}

bool cadence_gem_transmit(
    struct cadence_gem_device *dev,
    const struct cadence_gem_ops *ops,
    const uint8_t *frame,
    size_t len
)
{
    volatile uint32_t *tx_desc;
    uint32_t stride;
    uint32_t idx;
    uint32_t base;
    uint32_t wrap;
    uint64_t tx_pa;
    size_t send_len;
    bool completed = false;

    if (
        dev == NULL
        || !dev->initialized
        || !gem_ops_valid(ops)
        || frame == NULL
        || len < NET_ETH_FRAME_MIN
        || len > NET_ETH_FRAME_MAX
    ) {
        return false;
    }
    tx_desc = dev->dma->tx_desc;
    stride = gem_desc_stride_words(dev);
    idx = dev->tx_index;
    base = idx * stride;
    wrap = (idx + 1U == CADENCE_GEM_TX_RING_SIZE) ? GEM_TXDESC_WRAP : 0U;

    if ((tx_desc[base + 1U] & GEM_TXDESC_USED) == 0U) {
        gem_fail_closed(dev, ops);
        return false;
    }
    tx_pa = ops->virt_to_phys(ops->context, &dev->dma->tx_buf[0]);
    if (!gem_pa_valid(dev, tx_pa)) {
        gem_fail_closed(dev, ops);
        return false;
    }

    send_len = len < GEM_ETH_MIN_TX_LEN ? GEM_ETH_MIN_TX_LEN : len;
    gem_copy(dev->dma->tx_buf, frame, len);
    if (send_len > len) {
        gem_zero(dev->dma->tx_buf + len, send_len - len);
    }

    tx_desc[base + 0U] = (uint32_t)tx_pa;
    if (dev->use_64bit_dma) {
        tx_desc[base + 2U] = (uint32_t)(tx_pa >> 32);
        tx_desc[base + 3U] = 0U;
    }
    /* Release payload & address writes before clearing USED bit to hand descriptor to GEM. */
    ops->fence(ops->context);
    tx_desc[base + 1U] = ((uint32_t)send_len & GEM_TXDESC_LEN_MASK) | GEM_TXDESC_LAST | wrap;
    ops->fence(ops->context);

    ops->write32(ops->context, dev->mmio_base, GEM_REG_TXSTATUS, GEM_TXSTATUS_CLEAR_ALL);
    ops->write32(
        ops->context, dev->mmio_base, GEM_REG_NWCTRL,
        GEM_NWCTRL_RXEN | GEM_NWCTRL_TXEN | GEM_NWCTRL_STARTTX
    );
    ops->fence(ops->context);

    for (uint32_t i = 0U; i < GEM_TX_POLL_LIMIT; ++i) {
        if ((tx_desc[base + 1U] & GEM_TXDESC_USED) != 0U) {
            completed = true;
            break;
        }
        if ((i & 0x3ffU) == 0x3ffU) {
            uint32_t ts = ops->read32(ops->context, dev->mmio_base, GEM_REG_TXSTATUS);

            if ((ts & (GEM_TXSTATUS_AMBA_ERR | GEM_TXSTATUS_UNDERRUN | GEM_TXSTATUS_HRESP)) != 0U) {
                gem_fail_closed(dev, ops);
                return false;
            }
        }
    }
    if (!completed) {
        gem_fail_closed(dev, ops);
        return false;
    }
    /* Acquire completion before reusing tx_buf on the next transmit call. */
    ops->fence(ops->context);
    ops->write32(ops->context, dev->mmio_base, GEM_REG_TXSTATUS, GEM_TXSTATUS_CLEAR_ALL);
    dev->tx_index = (idx + 1U) % CADENCE_GEM_TX_RING_SIZE;
    return true;
}

enum cadence_gem_rx_status cadence_gem_receive(
    struct cadence_gem_device *dev,
    const struct cadence_gem_ops *ops,
    uint8_t *dst,
    size_t dst_cap,
    size_t *len_out
)
{
    volatile uint32_t *rx_desc;
    uint32_t stride;
    uint32_t idx;
    uint32_t base;
    uint32_t word0;
    uint32_t word1;
    uint32_t frame_len;
    uint64_t buf_pa;
    uint32_t wrap;
    enum cadence_gem_rx_status result;
    uint32_t rx_stat;

    if (
        dev == NULL
        || !dev->initialized
        || !gem_ops_valid(ops)
        || dst == NULL
        || len_out == NULL
    ) {
        return CADENCE_GEM_RX_ERROR;
    }
    rx_desc = dev->dma->rx_desc;
    stride = gem_desc_stride_words(dev);
    idx = dev->rx_index;
    base = idx * stride;

    word0 = rx_desc[base + 0U];
    if ((word0 & GEM_RXDESC_OWN) == 0U) {
        rx_stat = ops->read32(ops->context, dev->mmio_base, GEM_REG_RXSTATUS);
        if ((rx_stat & (GEM_RXSTATUS_BUFNOTAVAIL | GEM_RXSTATUS_RXOVR)) != 0U) {
            ops->write32(ops->context, dev->mmio_base, GEM_REG_RXSTATUS, GEM_RXSTATUS_CLEAR_ALL);
            ops->write32(ops->context, dev->mmio_base, GEM_REG_NWCTRL, GEM_NWCTRL_RXEN | GEM_NWCTRL_TXEN);
            ops->fence(ops->context);
        }
        return CADENCE_GEM_RX_EMPTY;
    }
    /* Acquire barrier: order DMA buffer/descriptor writes before loading word1 and payload. */
    ops->fence(ops->context);
    word1 = rx_desc[base + 1U];
    frame_len = word1 & GEM_RXDESC_LEN_MASK;

    if (
        (word1 & (GEM_RXDESC_SOF | GEM_RXDESC_EOF)) == (GEM_RXDESC_SOF | GEM_RXDESC_EOF)
        && frame_len >= NET_ETH_FRAME_MIN
        && frame_len <= dst_cap
        && frame_len <= CADENCE_GEM_BUF_SIZE
    ) {
        gem_copy(dst, dev->dma->rx_buf[idx], frame_len);
        *len_out = frame_len;
        result = CADENCE_GEM_RX_OK;
    } else {
        *len_out = 0U;
        result = CADENCE_GEM_RX_TOO_LARGE;
    }

    /* Release barrier: finish reading rx_buf before returning descriptor ownership to GEM. */
    ops->fence(ops->context);
    buf_pa = ops->virt_to_phys(ops->context, &dev->dma->rx_buf[idx][0]);
    if (!gem_pa_valid(dev, buf_pa)) {
        gem_fail_closed(dev, ops);
        return CADENCE_GEM_RX_ERROR;
    }
    wrap = (idx + 1U == CADENCE_GEM_RX_RING_SIZE) ? GEM_RXDESC_WRAP : 0U;
    rx_desc[base + 1U] = 0U;
    if (dev->use_64bit_dma) {
        rx_desc[base + 2U] = (uint32_t)(buf_pa >> 32);
        rx_desc[base + 3U] = 0U;
    }
    ops->fence(ops->context);
    rx_desc[base + 0U] = ((uint32_t)buf_pa & ~UINT32_C(3)) | wrap;
    ops->fence(ops->context);

    dev->rx_index = (idx + 1U) % CADENCE_GEM_RX_RING_SIZE;
    /* Clear FRMRX only; preserve BUFNOTAVAIL/RXOVR until empty-ring recovery kicks NWCTRL. */
    ops->write32(ops->context, dev->mmio_base, GEM_REG_RXSTATUS, GEM_RXSTATUS_FRMRX);
    return result;
}

void cadence_gem_ack_irq(
    struct cadence_gem_device *dev,
    const struct cadence_gem_ops *ops
)
{
    uint32_t isr;

    if (dev == NULL || !dev->initialized || !gem_ops_valid(ops)) {
        return;
    }
    isr = ops->read32(ops->context, dev->mmio_base, GEM_REG_ISR);
    if (isr != 0U) {
        ops->write32(ops->context, dev->mmio_base, GEM_REG_ISR, isr);
    }
    ops->fence(ops->context);
}
