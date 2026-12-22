#include "lib/ahci/ahci.h"

#define AHCI_POLL_LIMIT 500000U
#define AHCI_CLOCK_POLL_GUARD UINT32_C(0x40000000)
#define AHCI_TIMEOUT_MS UINT64_C(5000)

static void ahci_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void ahci_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static bool ahci_ops_valid(const struct ahci_mmio_ops *ops)
{
    return ops != NULL
        && ops->read32 != NULL
        && ops->write32 != NULL
        && ops->fence != NULL
        && ops->virt_to_phys != NULL;
}

static uint32_t ahci_rd32(const struct ahci_device *dev, const struct ahci_mmio_ops *ops, uint32_t off)
{
    return ops->read32(ops->context, dev->bar_base, off);
}

static void ahci_wr32(
    const struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint32_t off,
    uint32_t val
)
{
    ops->write32(ops->context, dev->bar_base, off, val);
    ops->fence(ops->context);
}

static uint32_t ahci_prd32(
    const struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint32_t port,
    uint32_t reg
)
{
    return ahci_rd32(dev, ops, ahci_port_reg_offset(port, reg));
}

static void ahci_pwr32(
    const struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint32_t port,
    uint32_t reg,
    uint32_t val
)
{
    ahci_wr32(dev, ops, ahci_port_reg_offset(port, reg), val);
}

static bool ahci_pa_valid(uint32_t cap, uint64_t pa, uint64_t align)
{
    if (pa == 0U || (pa & (align - 1U)) != 0U) {
        return false;
    }
    if ((pa >> 32) != 0U && (cap & AHCI_CAP_S64A) == 0U) {
        return false;
    }
    return true;
}

static bool ahci_timed_out(
    const struct ahci_mmio_ops *ops,
    uint64_t start_ms,
    uint32_t iter
)
{
    if (ops->now_ms != NULL) {
        if ((iter & 0xffU) == 0xffU) {
            uint64_t now = ops->now_ms(ops->context);

            if (now >= start_ms && now - start_ms >= AHCI_TIMEOUT_MS) {
                return true;
            }
        }
        return iter >= AHCI_CLOCK_POLL_GUARD;
    }
    return iter >= AHCI_POLL_LIMIT;
}

static bool ahci_port_stop(
    const struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint32_t port
)
{
    uint32_t cmd = ahci_prd32(dev, ops, port, AHCI_PORT_CMD);
    uint64_t t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;

    /* AHCI 1.3.1 Section 10.3.2: clear ST first and wait for CR == 0 before clearing FRE. */
    if ((cmd & (AHCI_PXCMD_ST | AHCI_PXCMD_CR)) != 0U) {
        cmd &= ~AHCI_PXCMD_ST;
        ahci_pwr32(dev, ops, port, AHCI_PORT_CMD, cmd);
        for (uint32_t i = 0U; ; ++i) {
            if ((ahci_prd32(dev, ops, port, AHCI_PORT_CMD) & AHCI_PXCMD_CR) == 0U) {
                break;
            }
            if (ahci_timed_out(ops, t0, i)) {
                return false;
            }
        }
    }
    cmd = ahci_prd32(dev, ops, port, AHCI_PORT_CMD);
    if ((cmd & (AHCI_PXCMD_FRE | AHCI_PXCMD_FR)) != 0U) {
        cmd &= ~AHCI_PXCMD_FRE;
        ahci_pwr32(dev, ops, port, AHCI_PORT_CMD, cmd);
        t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;
        for (uint32_t i = 0U; ; ++i) {
            if ((ahci_prd32(dev, ops, port, AHCI_PORT_CMD) & AHCI_PXCMD_FR) == 0U) {
                break;
            }
            if (ahci_timed_out(ops, t0, i)) {
                return false;
            }
        }
    }
    return true;
}

static bool ahci_port_start(
    const struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint32_t port
)
{
    uint64_t t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;
    uint32_t cmd;

    /* AHCI 1.3.1 Section 10.3.1: require CR == 0, enable FRE and wait FR == 1, check !BSY && !DRQ, then ST = 1. */
    for (uint32_t i = 0U; ; ++i) {
        if ((ahci_prd32(dev, ops, port, AHCI_PORT_CMD) & AHCI_PXCMD_CR) == 0U) {
            break;
        }
        if (ahci_timed_out(ops, t0, i)) {
            return false;
        }
    }
    cmd = ahci_prd32(dev, ops, port, AHCI_PORT_CMD);
    cmd |= AHCI_PXCMD_FRE | AHCI_PXCMD_SUD | AHCI_PXCMD_POD;
    ahci_pwr32(dev, ops, port, AHCI_PORT_CMD, cmd);
    t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;
    for (uint32_t i = 0U; ; ++i) {
        if ((ahci_prd32(dev, ops, port, AHCI_PORT_CMD) & AHCI_PXCMD_FR) != 0U) {
            break;
        }
        if (ahci_timed_out(ops, t0, i)) {
            return false;
        }
    }
    t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;
    for (uint32_t i = 0U; ; ++i) {
        if ((ahci_prd32(dev, ops, port, AHCI_PORT_TFD) & (AHCI_PXTFD_BSY | AHCI_PXTFD_DRQ)) == 0U) {
            break;
        }
        if (ahci_timed_out(ops, t0, i)) {
            return false;
        }
    }
    cmd = ahci_prd32(dev, ops, port, AHCI_PORT_CMD);
    cmd |= AHCI_PXCMD_ST;
    ahci_pwr32(dev, ops, port, AHCI_PORT_CMD, cmd);
    return true;
}

static void ahci_port_error_recover(
    struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint32_t port
)
{
    uint32_t cmd = ahci_prd32(dev, ops, port, AHCI_PORT_CMD);
    uint64_t t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;

    /* AHCI 1.3.1 Section 6.2.2.1: clear ST, wait CR == 0, clear PxSERR/PxIS, restart ST if idle. */
    cmd &= ~AHCI_PXCMD_ST;
    ahci_pwr32(dev, ops, port, AHCI_PORT_CMD, cmd);
    for (uint32_t i = 0U; ; ++i) {
        if ((ahci_prd32(dev, ops, port, AHCI_PORT_CMD) & AHCI_PXCMD_CR) == 0U) {
            break;
        }
        if (ahci_timed_out(ops, t0, i)) {
            dev->initialized = false;
            return;
        }
    }
    ahci_pwr32(dev, ops, port, AHCI_PORT_SERR, UINT32_C(0xffffffff));
    ahci_pwr32(dev, ops, port, AHCI_PORT_IS, UINT32_C(0xffffffff));
    if ((ahci_prd32(dev, ops, port, AHCI_PORT_TFD) & (AHCI_PXTFD_BSY | AHCI_PXTFD_DRQ)) != 0U) {
        (void)ahci_port_stop(dev, ops, port);
        dev->initialized = false;
        return;
    }
    cmd = ahci_prd32(dev, ops, port, AHCI_PORT_CMD);
    cmd |= AHCI_PXCMD_ST;
    ahci_pwr32(dev, ops, port, AHCI_PORT_CMD, cmd);
}

static bool ahci_issue_cmd(
    struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint8_t ata_cmd,
    uint64_t lba,
    uint16_t sector_count,
    uint32_t byte_len,
    bool is_write
)
{
    uint32_t port = dev->port_index;
    struct ahci_dma *dma = dev->dma;
    struct ahci_cmd_header *hdr = &dma->cmd_list[0];
    struct ahci_cmd_table *tbl = &dma->cmd_table;
    uint64_t ct_pa;
    uint32_t prdt_cnt = 0U;
    uint64_t t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;

    if (byte_len > AHCI_BOUNCE_BYTES) {
        return false;
    }

    /* Wait until port is not busy (BSY | DRQ == 0) and slot 0 is free. */
    for (uint32_t i = 0U; ; ++i) {
        uint32_t tfd = ahci_prd32(dev, ops, port, AHCI_PORT_TFD);
        uint32_t ci = ahci_prd32(dev, ops, port, AHCI_PORT_CI);

        if ((tfd & (AHCI_PXTFD_BSY | AHCI_PXTFD_DRQ)) == 0U && (ci & 1U) == 0U) {
            break;
        }
        if (ahci_timed_out(ops, t0, i)) {
            (void)ahci_port_stop(dev, ops, port);
            dev->initialized = false;
            return false;
        }
    }

    ahci_pwr32(dev, ops, port, AHCI_PORT_IS, UINT32_C(0xffffffff));
    ahci_zero(hdr, sizeof(*hdr));
    ahci_zero(tbl, sizeof(*tbl));

    /* Build PRDT entries covering each 4 KiB page of the bounce buffer (handles non-contiguous PA). */
    if (byte_len > 0U) {
        uint32_t remaining = byte_len;
        uintptr_t va = (uintptr_t)dma->bounce;

        while (remaining > 0U) {
            uint32_t chunk = remaining > AHCI_PAGE_SIZE ? AHCI_PAGE_SIZE : remaining;
            uint64_t pa = ops->virt_to_phys(ops->context, (const void *)va);

            if (!ahci_pa_valid(dev->cap, pa, 2U) || prdt_cnt >= AHCI_PRDT_ENTRIES) {
                return false;
            }
            tbl->prdt[prdt_cnt].dba = (uint32_t)(pa & UINT32_C(0xffffffff));
            tbl->prdt[prdt_cnt].dbau = (uint32_t)(pa >> 32);
            tbl->prdt[prdt_cnt].reserved = 0U;
            tbl->prdt[prdt_cnt].dbc = (chunk - 1U) | (remaining == chunk ? (UINT32_C(1) << 31) : 0U);
            ++prdt_cnt;
            va += chunk;
            remaining -= chunk;
        }
    }

    /* Register H2D FIS (5 dwords = 20 bytes) */
    tbl->cfis[0] = AHCI_FIS_TYPE_REG_H2D;
    tbl->cfis[1] = 0x80U; /* C = 1 (Command register update) */
    tbl->cfis[2] = ata_cmd;
    tbl->cfis[4] = (uint8_t)(lba & 0xffU);
    tbl->cfis[5] = (uint8_t)((lba >> 8) & 0xffU);
    tbl->cfis[6] = (uint8_t)((lba >> 16) & 0xffU);
    tbl->cfis[7] = 0x40U; /* LBA mode */
    tbl->cfis[8] = (uint8_t)((lba >> 24) & 0xffU);
    tbl->cfis[9] = (uint8_t)((lba >> 32) & 0xffU);
    tbl->cfis[10] = (uint8_t)((lba >> 40) & 0xffU);
    tbl->cfis[12] = (uint8_t)(sector_count & 0xffU);
    tbl->cfis[13] = (uint8_t)((sector_count >> 8) & 0xffU);

    ct_pa = ops->virt_to_phys(ops->context, tbl);
    if (!ahci_pa_valid(dev->cap, ct_pa, 128U)) {
        return false;
    }
    hdr->flags = (uint16_t)(5U | (is_write ? (1U << 6) : 0U)); /* CFL=5 dwords, W bit */
    hdr->prdtl = (uint16_t)prdt_cnt;
    hdr->prdbc = 0U;
    hdr->ctba = (uint32_t)(ct_pa & UINT32_C(0xffffffff));
    hdr->ctbau = (uint32_t)(ct_pa >> 32);

    ops->fence(ops->context);
    ahci_pwr32(dev, ops, port, AHCI_PORT_CI, 1U);

    t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;
    for (uint32_t i = 0U; ; ++i) {
        uint32_t is = ahci_prd32(dev, ops, port, AHCI_PORT_IS);
        uint32_t ci = ahci_prd32(dev, ops, port, AHCI_PORT_CI);

        if ((is & AHCI_PXIS_FATAL_MASK) != 0U) {
            ahci_port_error_recover(dev, ops, port);
            return false;
        }
        if ((ci & 1U) == 0U) {
            uint32_t tfd = ahci_prd32(dev, ops, port, AHCI_PORT_TFD);

            ops->fence(ops->context);
            return (tfd & (AHCI_PXTFD_ERR | AHCI_PXTFD_BSY)) == 0U;
        }
        if (ahci_timed_out(ops, t0, i)) {
            (void)ahci_port_stop(dev, ops, port);
            dev->initialized = false;
            return false;
        }
    }
}

static uint16_t ahci_id_word(const uint8_t *buf, size_t word_index)
{
    size_t off = word_index * 2U;

    return (uint16_t)buf[off] | ((uint16_t)buf[off + 1U] << 8);
}

bool ahci_init(
    struct ahci_device *dev,
    struct ahci_dma *dma,
    const struct ahci_mmio_ops *ops,
    uintptr_t bar_base,
    uint32_t bar_size,
    uint32_t irq_source
)
{
    uint32_t pi;
    uint32_t chosen_port = AHCI_MAX_PORTS;
    uint64_t clb_pa;
    uint64_t fb_pa;
    uint64_t capacity = 0U;

    if (
        dev == NULL
        || dma == NULL
        || !ahci_ops_valid(ops)
        || bar_base == 0U
        || bar_size < 0x180U
    ) {
        return false;
    }
    ahci_zero(dev, sizeof(*dev));
    ahci_zero(dma, sizeof(*dma));
    dev->bar_base = bar_base;
    dev->bar_size = bar_size;
    dev->irq_source = irq_source;
    dev->dma = dma;

    /* AHCI 1.3.1 Section 10.4.3: wait for any in-progress HBA reset (GHC.HR) to clear. */
    {
        uint64_t t0 = ops->now_ms != NULL ? ops->now_ms(ops->context) : 0U;

        for (uint32_t i = 0U; ; ++i) {
            if ((ahci_rd32(dev, ops, AHCI_REG_GHC) & AHCI_GHC_HR) == 0U) {
                break;
            }
            if (ahci_timed_out(ops, t0, i)) {
                return false;
            }
        }
    }

    /* Enable AHCI mode (GHC.AE = 1), disable global interrupts (polling I/O). */
    ahci_wr32(dev, ops, AHCI_REG_GHC, AHCI_GHC_AE);
    dev->cap = ahci_rd32(dev, ops, AHCI_REG_CAP);
    dev->version = ahci_rd32(dev, ops, AHCI_REG_VS);
    pi = ahci_rd32(dev, ops, AHCI_REG_PI);

    /* Find first implemented port with an attached active ATA disk (DET=3, IPM=1, SIG=ATA). */
    for (uint32_t p = 0U; p < AHCI_MAX_PORTS; ++p) {
        uint32_t ssts;
        uint32_t sig;

        if ((pi & (UINT32_C(1) << p)) == 0U) {
            continue;
        }
        if (ahci_port_reg_offset(p, AHCI_PORT_CI) + 4U > bar_size) {
            break;
        }
        ssts = ahci_prd32(dev, ops, p, AHCI_PORT_SSTS);
        if ((ssts & 0x0fU) != 0x03U || ((ssts >> 8) & 0x0fU) != 0x01U) {
            continue;
        }
        sig = ahci_prd32(dev, ops, p, AHCI_PORT_SIG);
        if (sig == AHCI_SIG_ATA || sig == 0U || sig == UINT32_C(0xffffffff)) {
            chosen_port = p;
            break;
        }
    }
    if (chosen_port >= AHCI_MAX_PORTS) {
        return false;
    }
    dev->port_index = chosen_port;

    if (!ahci_port_stop(dev, ops, chosen_port)) {
        return false;
    }

    clb_pa = ops->virt_to_phys(ops->context, dma->cmd_list);
    fb_pa = ops->virt_to_phys(ops->context, dma->received_fis);
    if (!ahci_pa_valid(dev->cap, clb_pa, 1024U) || !ahci_pa_valid(dev->cap, fb_pa, 256U)) {
        return false;
    }
    ahci_pwr32(dev, ops, chosen_port, AHCI_PORT_CLB, (uint32_t)(clb_pa & UINT32_C(0xffffffff)));
    ahci_pwr32(dev, ops, chosen_port, AHCI_PORT_CLBU, (uint32_t)(clb_pa >> 32));
    ahci_pwr32(dev, ops, chosen_port, AHCI_PORT_FB, (uint32_t)(fb_pa & UINT32_C(0xffffffff)));
    ahci_pwr32(dev, ops, chosen_port, AHCI_PORT_FBU, (uint32_t)(fb_pa >> 32));
    ahci_pwr32(dev, ops, chosen_port, AHCI_PORT_IE, 0U);
    ahci_pwr32(dev, ops, chosen_port, AHCI_PORT_SERR, UINT32_C(0xffffffff));
    ahci_pwr32(dev, ops, chosen_port, AHCI_PORT_IS, UINT32_C(0xffffffff));

    if (!ahci_port_start(dev, ops, chosen_port)) {
        return false;
    }

    /* Issue ATA IDENTIFY DEVICE (512 bytes); require LBA48 since I/O uses *_EXT commands. */
    if (!ahci_issue_cmd(dev, ops, ATA_CMD_IDENTIFY, 0U, 0U, BLK_SECTOR_SIZE, false)) {
        (void)ahci_port_stop(dev, ops, chosen_port);
        return false;
    }
    if ((ahci_id_word(dma->bounce, 83U) & (1U << 10)) == 0U) {
        (void)ahci_port_stop(dev, ops, chosen_port);
        return false;
    }
    capacity = (uint64_t)ahci_id_word(dma->bounce, 100U)
        | ((uint64_t)ahci_id_word(dma->bounce, 101U) << 16)
        | ((uint64_t)ahci_id_word(dma->bounce, 102U) << 32)
        | ((uint64_t)ahci_id_word(dma->bounce, 103U) << 48);
    if (capacity == 0U || capacity > (UINT64_C(1) << 48)) {
        (void)ahci_port_stop(dev, ops, chosen_port);
        return false;
    }

    dev->info.version = BLK_DEVICE_INFO_VERSION;
    dev->info.capacity_sectors = capacity;
    dev->info.sector_size = BLK_SECTOR_SIZE;
    dev->info.max_transfer_sectors = BLK_MAX_TRANSFER_SECTORS;
    dev->info.flags = BLK_INFO_FLAG_FLUSH;
    dev->initialized = true;
    return true;
}

bool ahci_read(
    struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *dst
)
{
    uint32_t bytes;

    if (
        dev == NULL
        || !dev->initialized
        || !ahci_ops_valid(ops)
        || dst == NULL
        || sector_count == 0U
        || sector_count > AHCI_MAX_TRANSFER_SECTORS
        || lba >= dev->info.capacity_sectors
        || sector_count > dev->info.capacity_sectors - lba
    ) {
        return false;
    }
    bytes = sector_count * BLK_SECTOR_SIZE;
    if (!ahci_issue_cmd(dev, ops, ATA_CMD_READ_DMA_EXT, lba, (uint16_t)sector_count, bytes, false)) {
        return false;
    }
    ahci_copy(dst, dev->dma->bounce, bytes);
    return true;
}

bool ahci_write(
    struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint64_t lba,
    uint32_t sector_count,
    const uint8_t *src
)
{
    uint32_t bytes;

    if (
        dev == NULL
        || !dev->initialized
        || !ahci_ops_valid(ops)
        || src == NULL
        || sector_count == 0U
        || sector_count > AHCI_MAX_TRANSFER_SECTORS
        || lba >= dev->info.capacity_sectors
        || sector_count > dev->info.capacity_sectors - lba
    ) {
        return false;
    }
    bytes = sector_count * BLK_SECTOR_SIZE;
    ahci_copy(dev->dma->bounce, src, bytes);
    return ahci_issue_cmd(dev, ops, ATA_CMD_WRITE_DMA_EXT, lba, (uint16_t)sector_count, bytes, true);
}

bool ahci_flush(struct ahci_device *dev, const struct ahci_mmio_ops *ops)
{
    if (dev == NULL || !dev->initialized || !ahci_ops_valid(ops)) {
        return false;
    }
    return ahci_issue_cmd(dev, ops, ATA_CMD_FLUSH_CACHE_EXT, 0U, 0U, 0U, false);
}
