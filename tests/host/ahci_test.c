#include "lib/ahci/ahci.h"
#include "lib/pcie/pcie.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "ahci_test FAIL at %s:%d: %s\n",                   \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

#define MOCK_DISK_SECTORS 128U

struct mock_ahci {
    uint32_t cap;
    uint32_t ghc;
    uint32_t hr_countdown;
    uint32_t pi;
    uint32_t vs;
    uint32_t port_clb;
    uint32_t port_clbu;
    uint32_t port_fb;
    uint32_t port_fbu;
    uint32_t port_is;
    uint32_t port_cmd;
    uint32_t port_tfd;
    uint32_t port_sig;
    uint32_t port_ssts;
    uint32_t port_ci;
    uint32_t flush_calls;
    uint64_t dma_pa_base;
    uint64_t now_ms;
    bool fail_next_io;
    bool hang_next_io;
    bool saw_bad_stop_order;
    struct ahci_dma *dma;
    uint8_t disk[MOCK_DISK_SECTORS * BLK_SECTOR_SIZE];
};

static uint64_t mock_v2p(void *ctx, const void *va_ptr)
{
    struct mock_ahci *m = (struct mock_ahci *)ctx;
    uintptr_t base = (uintptr_t)m->dma;
    uintptr_t va = (uintptr_t)va_ptr;

    if (va < base || va >= base + sizeof(*m->dma)) {
        return 0U;
    }
    return m->dma_pa_base + (uint64_t)(va - base);
}

static void *mock_p2v(struct mock_ahci *m, uint64_t pa)
{
    if (pa < m->dma_pa_base || pa >= m->dma_pa_base + sizeof(*m->dma)) {
        return NULL;
    }
    return (uint8_t *)m->dma + (size_t)(pa - m->dma_pa_base);
}

static void mock_fence(void *ctx)
{
    (void)ctx;
}

static uint64_t mock_now_ms(void *ctx)
{
    struct mock_ahci *m = (struct mock_ahci *)ctx;

    if (m->hang_next_io) {
        m->now_ms += 1000U;
    }
    return m->now_ms;
}

static void mock_exec_port0(struct mock_ahci *m)
{
    uint64_t clb = ((uint64_t)m->port_clbu << 32) | m->port_clb;
    const struct ahci_cmd_header *hdr = (const struct ahci_cmd_header *)mock_p2v(m, clb);
    const struct ahci_cmd_table *tbl;
    uint8_t cmd;
    uint64_t lba;
    uint32_t count;

    if (m->hang_next_io) {
        /* Leave CI bit 0 set to simulate DMA timeout */
        return;
    }
    if (hdr == NULL || m->fail_next_io) {
        m->fail_next_io = false;
        m->port_is |= AHCI_PXIS_TFES;
        /* Keep CI=1 on TFES like real AHCI hardware until Section 6.2.2.1 ST=0 recovery! */
        m->port_tfd = AHCI_PXTFD_ERR;
        return;
    }
    tbl = (const struct ahci_cmd_table *)mock_p2v(m, ((uint64_t)hdr->ctbau << 32) | hdr->ctba);
    if (tbl == NULL || tbl->cfis[0] != AHCI_FIS_TYPE_REG_H2D || tbl->cfis[1] != 0x80U) {
        m->port_is |= AHCI_PXIS_TFES;
        return;
    }
    cmd = tbl->cfis[2];
    lba = (uint64_t)tbl->cfis[4]
        | ((uint64_t)tbl->cfis[5] << 8)
        | ((uint64_t)tbl->cfis[6] << 16)
        | ((uint64_t)tbl->cfis[8] << 24)
        | ((uint64_t)tbl->cfis[9] << 32)
        | ((uint64_t)tbl->cfis[10] << 40);
    count = (uint32_t)tbl->cfis[12] | ((uint32_t)tbl->cfis[13] << 8);

    if (cmd == ATA_CMD_IDENTIFY) {
        uint8_t *dst = (uint8_t *)mock_p2v(
            m, ((uint64_t)tbl->prdt[0].dbau << 32) | tbl->prdt[0].dba
        );
        memset(dst, 0, BLK_SECTOR_SIZE);
        /* Word 83 bit 10 = LBA48 supported; words 100..103 = capacity */
        dst[83U * 2U + 1U] = 0x04U;
        dst[100U * 2U] = (uint8_t)(MOCK_DISK_SECTORS & 0xffU);
        dst[100U * 2U + 1U] = (uint8_t)((MOCK_DISK_SECTORS >> 8) & 0xffU);
    } else if (cmd == ATA_CMD_READ_DMA_EXT || cmd == ATA_CMD_WRITE_DMA_EXT) {
        size_t disk_off = (size_t)lba * BLK_SECTOR_SIZE;
        size_t total = (size_t)count * BLK_SECTOR_SIZE;
        size_t done = 0U;

        for (uint16_t p = 0U; p < hdr->prdtl && done < total; ++p) {
            uint32_t chunk = (tbl->prdt[p].dbc & 0x3fffffU) + 1U;
            uint8_t *buf = (uint8_t *)mock_p2v(
                m, ((uint64_t)tbl->prdt[p].dbau << 32) | tbl->prdt[p].dba
            );
            if (cmd == ATA_CMD_READ_DMA_EXT) {
                memcpy(buf, &m->disk[disk_off + done], chunk);
            } else {
                memcpy(&m->disk[disk_off + done], buf, chunk);
            }
            done += chunk;
        }
    } else if (cmd == ATA_CMD_FLUSH_CACHE_EXT) {
        ++m->flush_calls;
    }
    m->port_tfd = 0U;
    m->port_ci = 0U;
}

static uint32_t mock_rd32(void *ctx, uintptr_t base, uint32_t off)
{
    struct mock_ahci *m = (struct mock_ahci *)ctx;
    (void)base;
    if (off == AHCI_REG_CAP) return m->cap;
    if (off == AHCI_REG_GHC) {
        if (m->hr_countdown > 0U) {
            --m->hr_countdown;
            if (m->hr_countdown == 0U) {
                m->ghc &= ~AHCI_GHC_HR;
            }
        }
        return m->ghc;
    }
    if (off == AHCI_REG_PI) return m->pi;
    if (off == AHCI_REG_VS) return m->vs;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_CLB)) return m->port_clb;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_CLBU)) return m->port_clbu;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_FB)) return m->port_fb;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_FBU)) return m->port_fbu;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_IS)) return m->port_is;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_CMD)) return m->port_cmd;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_TFD)) return m->port_tfd;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_SIG)) return m->port_sig;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_SSTS)) return m->port_ssts;
    if (off == ahci_port_reg_offset(0U, AHCI_PORT_CI)) return m->port_ci;
    return 0U;
}

static void mock_wr32(void *ctx, uintptr_t base, uint32_t off, uint32_t val)
{
    struct mock_ahci *m = (struct mock_ahci *)ctx;
    (void)base;
    if (off == AHCI_REG_GHC) m->ghc = val;
    else if (off == ahci_port_reg_offset(0U, AHCI_PORT_CLB)) m->port_clb = val;
    else if (off == ahci_port_reg_offset(0U, AHCI_PORT_CLBU)) m->port_clbu = val;
    else if (off == ahci_port_reg_offset(0U, AHCI_PORT_FB)) m->port_fb = val;
    else if (off == ahci_port_reg_offset(0U, AHCI_PORT_FBU)) m->port_fbu = val;
    else if (off == ahci_port_reg_offset(0U, AHCI_PORT_IS)) m->port_is &= ~val;
    else if (off == ahci_port_reg_offset(0U, AHCI_PORT_CMD)) {
        /* AHCI 1.3.1 Section 10.3.2: software must not clear FRE while CR == 1. */
        if ((m->port_cmd & AHCI_PXCMD_CR) != 0U && (val & AHCI_PXCMD_FRE) == 0U) {
            m->saw_bad_stop_order = true;
        }
        m->port_cmd = val & ~(AHCI_PXCMD_CR | AHCI_PXCMD_FR);
        if ((val & AHCI_PXCMD_ST) != 0U) {
            m->port_cmd |= AHCI_PXCMD_CR;
        } else {
            /* Clearing ST aborts active command list per AHCI Section 6.2.2.1 */
            m->port_ci = 0U;
            m->port_tfd = 0U;
        }
        if ((val & AHCI_PXCMD_FRE) != 0U) m->port_cmd |= AHCI_PXCMD_FR;
    } else if (off == ahci_port_reg_offset(0U, AHCI_PORT_CI)) {
        m->port_ci = val;
        if ((val & 1U) != 0U) {
            mock_exec_port0(m);
        }
    }
}

/* Mock PCIe BAR5 (0x24) config space for pcie_assign_bar_and_enable(..., 5, ...) */
struct mock_bar5_pci {
    uint32_t cmd;
    uint32_t bar5_val;
    uint32_t bar5_mask;
    bool probing;
};

static uint32_t bar5_cfg_rd(void *ctx, uint8_t b, uint8_t d, uint8_t f, uint16_t reg)
{
    struct mock_bar5_pci *p = (struct mock_bar5_pci *)ctx;
    (void)b; (void)d; (void)f;
    if (reg == PCIE_REG_COMMAND_STATUS) return p->cmd;
    if (reg == PCIE_REG_BAR5) return p->probing ? p->bar5_mask : p->bar5_val;
    return 0U;
}

static void bar5_cfg_wr(void *ctx, uint8_t b, uint8_t d, uint8_t f, uint16_t reg, uint32_t val)
{
    struct mock_bar5_pci *p = (struct mock_bar5_pci *)ctx;
    (void)b; (void)d; (void)f;
    if (reg == PCIE_REG_COMMAND_STATUS) {
        p->cmd = val;
    } else if (reg == PCIE_REG_BAR5) {
        if (val == UINT32_C(0xffffffff)) {
            p->probing = true;
        } else {
            p->probing = false;
            p->bar5_val = val & p->bar5_mask;
        }
    }
}

static bool test_ahci_init_rw_flush_and_bar5(void)
{
    static struct ahci_dma dma;
    static struct mock_ahci mock;
    struct ahci_device dev;
    struct ahci_mmio_ops ops = {
        .context = &mock,
        .read32 = mock_rd32,
        .write32 = mock_wr32,
        .fence = mock_fence,
        .virt_to_phys = mock_v2p,
        .now_ms = mock_now_ms,
    };
    uint8_t tx[10 * BLK_SECTOR_SIZE];
    uint8_t rx[10 * BLK_SECTOR_SIZE];

    memset(&mock, 0, sizeof(mock));
    mock.dma = &dma;
    mock.dma_pa_base = UINT64_C(0x88000000);
    mock.cap = AHCI_CAP_S64A;
    /* Simulate warm restart after kernel quiesce wrote GHC = AE | HR */
    mock.ghc = AHCI_GHC_AE | AHCI_GHC_HR;
    mock.hr_countdown = 3U;
    mock.pi = 1U;
    mock.vs = 0x00010301U;
    mock.port_cmd = AHCI_PXCMD_ST | AHCI_PXCMD_CR | AHCI_PXCMD_FRE | AHCI_PXCMD_FR;
    mock.port_ssts = 0x103U; /* IPM=1, DET=3 */
    mock.port_sig = AHCI_SIG_ATA;
    mock.now_ms = 100U;

    CHECK(ahci_init(&dev, &dma, &ops, 0x1000U, 0x1000U, 33U));
    CHECK(!mock.saw_bad_stop_order);
    CHECK(mock.hr_countdown == 0U);
    CHECK(dev.info.version == BLK_DEVICE_INFO_VERSION);
    CHECK(dev.info.capacity_sectors == MOCK_DISK_SECTORS);
    CHECK(dev.info.sector_size == BLK_SECTOR_SIZE);
    CHECK(dev.info.max_transfer_sectors == BLK_MAX_TRANSFER_SECTORS);
    CHECK(dev.port_index == 0U);

    /* Multi-page PRDT write (10 sectors = 5120 B across 2 pages) and readback */
    for (size_t i = 0U; i < sizeof(tx); ++i) {
        tx[i] = (uint8_t)((i * 37U + 11U) & 0xffU);
    }
    CHECK(ahci_write(&dev, &ops, 4U, 10U, tx));
    memset(rx, 0, sizeof(rx));
    CHECK(ahci_read(&dev, &ops, 4U, 10U, rx));
    CHECK(memcmp(tx, rx, sizeof(tx)) == 0);

    CHECK(ahci_flush(&dev, &ops));
    CHECK(mock.flush_calls == 1U);

    /* TFES triggers AHCI Section 6.2.2.1 recovery so subsequent reads still succeed! */
    mock.fail_next_io = true;
    CHECK(!ahci_read(&dev, &ops, 0U, 1U, rx));
    CHECK(dev.initialized);
    CHECK(ahci_read(&dev, &ops, 4U, 1U, rx));
    CHECK(memcmp(tx, rx, BLK_SECTOR_SIZE) == 0);

    /* Bounds rejections */
    CHECK(!ahci_read(&dev, &ops, MOCK_DISK_SECTORS, 1U, rx));
    CHECK(!ahci_write(&dev, &ops, 0U, AHCI_MAX_TRANSFER_SECTORS + 1U, tx));

    /* Timeout fails closed so DMA bounce memory cannot be overwritten while active */
    mock.hang_next_io = true;
    CHECK(!ahci_read(&dev, &ops, 0U, 1U, rx));
    CHECK(!dev.initialized);
    CHECK((mock.port_cmd & (AHCI_PXCMD_ST | AHCI_PXCMD_FRE)) == 0U);
    mock.hang_next_io = false;

    /* CAP.S64A == 0 must reject > 4 GiB DMA physical addresses */
    mock.cap = 0U;
    mock.dma_pa_base = UINT64_C(0x188000000);
    CHECK(!ahci_init(&dev, &dma, &ops, 0x1000U, 0x1000U, 33U));
    mock.cap = AHCI_CAP_S64A;
    CHECK(ahci_init(&dev, &dma, &ops, 0x1000U, 0x1000U, 33U));

    /* Real BAR5 (0x24) assignment via pcie_assign_bar_and_enable(..., 5, ...) */
    {
        struct mock_bar5_pci mp = { .bar5_mask = UINT32_C(0xfffff000) }; /* 4 KiB 32-bit BAR5 */
        struct pcie_ops pops = { .context = &mp, .cfg_read32 = bar5_cfg_rd, .cfg_write32 = bar5_cfg_wr };
        struct pcie_bus_info bi = {
            .mmio32_base = UINT64_C(0x40000000),
            .mmio32_size = UINT64_C(0x40000000),
            .bus_start = 0U,
        };
        struct pcie_device_info d1 = {.bus = 0U, .dev = 1U, .func = 0U, .header_type = 0U};
        uint64_t cur = pcie_bdf_mmio32_slot(&bi, &d1);

        CHECK(pcie_assign_bar_and_enable(&pops, &bi, &cur, &d1, 5U, true));
        CHECK(d1.bar0_base == UINT64_C(0x41000000) && d1.bar0_size == UINT64_C(0x1000));
        CHECK((mp.cmd & (PCIE_CMD_MEM_SPACE | PCIE_CMD_BUS_MASTER)) != 0U);

        /* 64-bit BAR5 is illegal in PCIe Type 0 header and must be rejected */
        mp.bar5_val = 0x04U;
        mp.bar5_mask = UINT32_C(0xfffff004);
        CHECK(!pcie_assign_bar_and_enable(&pops, &bi, &cur, &d1, 5U, true));
    }

    /* Verify pcie_bdf_mmio32_slot produces disjoint slices across bus 0 and secondary bus 1 */
    {
        struct pcie_bus_info bi_1g = {
            .mmio32_base = UINT64_C(0x40000000),
            .mmio32_size = UINT64_C(0x40000000),
            .bus_start = 0U,
        };
        struct pcie_bus_info bi_256m = {
            .mmio32_base = UINT64_C(0x40000000),
            .mmio32_size = UINT64_C(0x10000000),
            .bus_start = 0U,
        };
        struct pcie_device_info b0d1 = {.bus = 0U, .dev = 1U, .func = 0U};
        struct pcie_device_info b0d2 = {.bus = 0U, .dev = 2U, .func = 0U};
        struct pcie_device_info b1d2 = {.bus = 1U, .dev = 2U, .func = 0U};

        CHECK(pcie_bdf_mmio32_slot(&bi_1g, &b0d1) == UINT64_C(0x41000000));
        CHECK(pcie_bdf_mmio32_slot(&bi_1g, &b0d2) == UINT64_C(0x42000000));
        CHECK(pcie_bdf_mmio32_slot(&bi_1g, &b1d2) == UINT64_C(0x60800000));
        CHECK(pcie_bdf_mmio32_slot(&bi_256m, &b0d1) == UINT64_C(0x40400000));
        CHECK(pcie_bdf_mmio32_slot(&bi_256m, &b0d2) == UINT64_C(0x40800000));
        CHECK(pcie_bdf_mmio32_slot(&bi_256m, &b1d2) == UINT64_C(0x48200000));
    }
    return true;
}

int main(void)
{
    if (!test_ahci_init_rw_flush_and_bar5()) {
        return 1;
    }
    printf("ahci_test: PASS\n");
    return 0;
}
