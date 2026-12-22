#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/nvme/nvme.h"
#include "lib/pcie/pcie.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

/* ---------- Mock PCIe ECAM Bus ---------- */

struct mock_pci_func {
    bool present;
    uint32_t cfg[64];
    uint32_t bar0_mask;
    uint32_t bar1_mask;
    bool bar0_64bit;
    uint32_t bar0_flags;
};

struct mock_ecam {
    struct mock_pci_func funcs[PCIE_MAX_DEVICES][PCIE_MAX_FUNCTIONS];
    bool bar_probe_cmd_checked;
    bool bar_probe_cmd_safe;
};

static uint32_t mock_cfg_read32(
    void *ctx, uint8_t bus, uint8_t dev, uint8_t func, uint16_t reg
)
{
    const struct mock_ecam *e = ctx;

    if (bus != 0U || dev >= PCIE_MAX_DEVICES || func >= PCIE_MAX_FUNCTIONS || reg >= 256U) {
        return 0xffffffffU;
    }
    if (!e->funcs[dev][func].present) {
        return 0xffffffffU;
    }
    return e->funcs[dev][func].cfg[reg / 4U];
}

static void mock_cfg_write32(
    void *ctx, uint8_t bus, uint8_t dev, uint8_t func, uint16_t reg, uint32_t val
)
{
    struct mock_ecam *e = ctx;
    struct mock_pci_func *f;

    if (bus != 0U || dev >= PCIE_MAX_DEVICES || func >= PCIE_MAX_FUNCTIONS || reg >= 256U) {
        return;
    }
    f = &e->funcs[dev][func];
    if (!f->present) {
        return;
    }
    if (reg == PCIE_REG_BAR0) {
        if (val == 0xffffffffU) {
            e->bar_probe_cmd_checked = true;
            e->bar_probe_cmd_safe = (
                (f->cfg[1] & (PCIE_CMD_IO_SPACE | PCIE_CMD_MEM_SPACE | PCIE_CMD_BUS_MASTER)) == 0U
            );
        }
        f->cfg[reg / 4U] = (val & f->bar0_mask) | f->bar0_flags;
    } else if (reg == PCIE_REG_BAR1 && f->bar0_64bit) {
        f->cfg[reg / 4U] = val & f->bar1_mask;
    } else {
        f->cfg[reg / 4U] = val;
    }
}

static bool test_pcie_enumeration_and_bar_assignment(void)
{
    struct mock_ecam ecam;
    struct pcie_ops ops = {
        .context = &ecam,
        .cfg_read32 = mock_cfg_read32,
        .cfg_write32 = mock_cfg_write32,
    };
    struct pcie_bus_info bus = {
        .ecam_base = UINT64_C(0x30000000),
        .ecam_size = UINT64_C(0x10000000),
        .mmio32_base = UINT64_C(0x40000000),
        .mmio32_size = UINT64_C(0x00100000), /* 1 MiB aperture */
        .bus_start = 0U,
        .bus_end = 0xffU,
        .intx_irqs = {32U, 33U, 34U, 35U},
    };
    struct pcie_device_info devs[8];
    struct pcie_device_info nvme;
    uint64_t cursor = bus.mmio32_base + 0x1000U; /* intentionally unaligned for 16 KiB BAR */

    memset(&ecam, 0, sizeof(ecam));
    /* Dev 0 Fn 0: Host Bridge (Red Hat 0x1b36:0x0008, header type 0) */
    ecam.funcs[0][0].present = true;
    ecam.funcs[0][0].cfg[0] = (0x0008U << 16) | 0x1b36U;
    ecam.funcs[0][0].cfg[2] = (0x06U << 24);
    ecam.funcs[0][0].cfg[3] = 0x00U << 16;

    /* Dev 2 Fn 0 & Fn 3: Multi-function device (Fn 3 is NVMe 64-bit 16 KiB BAR0, INTB) */
    ecam.funcs[2][0].present = true;
    ecam.funcs[2][0].cfg[0] = (0x1000U << 16) | 0x1af4U;
    ecam.funcs[2][0].cfg[2] = (0x02U << 24);
    ecam.funcs[2][0].cfg[3] = 0x80U << 16; /* multi-function */
    ecam.funcs[2][0].cfg[15] = 1U << 8;    /* INTA -> swizzle (2+1-1)&3 = 2 -> IRQ 34 */

    ecam.funcs[2][3].present = true;
    ecam.funcs[2][3].cfg[0] = (0x0010U << 16) | 0x1b36U;
    ecam.funcs[2][3].cfg[2] = (PCIE_CLASS_MASS_STORAGE << 24)
        | (PCIE_SUBCLASS_NVM << 16) | (PCIE_PROGIF_NVME << 8);
    ecam.funcs[2][3].cfg[3] = 0x00U << 16;
    ecam.funcs[2][3].cfg[15] = 2U << 8; /* INTB -> swizzle (2+2-1)&3 = 3 -> IRQ 35 */
    ecam.funcs[2][3].bar0_64bit = true;
    ecam.funcs[2][3].bar0_flags = 0x4U; /* 64-bit memory BAR */
    ecam.funcs[2][3].bar0_mask = ~(UINT32_C(0x4000) - 1U); /* 16 KiB */
    ecam.funcs[2][3].bar1_mask = 0xffffffffU;
    ecam.funcs[2][3].cfg[4] = ecam.funcs[2][3].bar0_flags;

    CHECK(pcie_swizzle_intx(bus.intx_irqs, 0U, 1U) == 32U);
    CHECK(pcie_swizzle_intx(bus.intx_irqs, 1U, 1U) == 33U);
    CHECK(pcie_swizzle_intx(bus.intx_irqs, 2U, 2U) == 35U);
    CHECK(pcie_swizzle_intx(bus.intx_irqs, 0U, 0U) == 0U);

    CHECK(pcie_enumerate_bus(&ops, &bus, 0U, devs, 8U) == 3U);
    CHECK(devs[0].dev == 0U && devs[0].vendor_id == 0x1b36U);
    CHECK(devs[1].dev == 2U && devs[1].func == 0U && devs[1].irq_source == 34U);
    CHECK(devs[2].dev == 2U && devs[2].func == 3U && devs[2].irq_source == 35U);

    CHECK(pcie_find_class(
        &ops, &bus, PCIE_CLASS_MASS_STORAGE, PCIE_SUBCLASS_NVM, PCIE_PROGIF_NVME, &nvme
    ));
    CHECK(nvme.dev == 2U && nvme.func == 3U && nvme.irq_source == 35U);

    /* Cold boot BAR0 assignment aligns cursor 0x40001000 up to 0x40004000 (16 KiB aligned). */
    CHECK(pcie_assign_bar0_and_enable(&ops, &bus, &cursor, &nvme, true));
    CHECK(nvme.bar0_base == UINT64_C(0x40004000));
    CHECK(nvme.bar0_size == 0x4000U && nvme.bar0_is_64bit);
    CHECK(cursor == UINT64_C(0x40008000));
    CHECK((ecam.funcs[2][3].cfg[1] & (PCIE_CMD_MEM_SPACE | PCIE_CMD_BUS_MASTER | PCIE_CMD_INTX_DISABLE))
          == (PCIE_CMD_MEM_SPACE | PCIE_CMD_BUS_MASTER | PCIE_CMD_INTX_DISABLE));

    /* Warm restart (RS reincarnation): preserves existing programmed BAR0 at 0x40004000! */
    {
        uint64_t fresh_cursor = bus.mmio32_base;

        ecam.bar_probe_cmd_checked = false;
        ecam.bar_probe_cmd_safe = false;
        CHECK(pcie_assign_bar0_and_enable(&ops, &bus, &fresh_cursor, &nvme, false));
        CHECK(ecam.bar_probe_cmd_checked && ecam.bar_probe_cmd_safe);
        CHECK(nvme.bar0_base == UINT64_C(0x40004000));
        CHECK(fresh_cursor == bus.mmio32_base);
        CHECK((ecam.funcs[2][3].cfg[1] & PCIE_CMD_INTX_DISABLE) == 0U);
    }

    /* Firmware pre-programmed 64-bit BAR0 above mmio32 aperture must reallocate (no underflow). */
    {
        uint64_t fresh_cursor = bus.mmio32_base;

        ecam.funcs[2][3].cfg[4] = ecam.funcs[2][3].bar0_flags;
        ecam.funcs[2][3].cfg[5] = 0x00000004U; /* 0x400000000 > aperture_end */
        CHECK(pcie_assign_bar0_and_enable(&ops, &bus, &fresh_cursor, &nvme, true));
        CHECK(nvme.bar0_base == UINT64_C(0x40000000));
        CHECK(ecam.funcs[2][3].cfg[5] == 0U);
        CHECK(fresh_cursor == UINT64_C(0x40004000));
    }

    /* Unaligned pre-programmed BAR0 inside mmio32 must reallocate to aligned address. */
    {
        uint64_t fresh_cursor = bus.mmio32_base + 0x4000U;

        ecam.funcs[2][3].cfg[4] = 0x40001000U | ecam.funcs[2][3].bar0_flags;
        ecam.funcs[2][3].cfg[5] = 0U;
        CHECK(pcie_assign_bar0_and_enable(&ops, &bus, &fresh_cursor, &nvme, true));
        CHECK(nvme.bar0_base == UINT64_C(0x40004000));
        CHECK(fresh_cursor == UINT64_C(0x40008000));
    }

    /* Out-of-bounds cursor > aperture_end rejects cleanly without underflow and restores BAR0. */
    {
        uint32_t saved_bar0 = ecam.funcs[2][3].bar0_flags;

        ecam.funcs[2][3].cfg[4] = saved_bar0;
        ecam.funcs[2][3].cfg[5] = 0U;
        cursor = bus.mmio32_base + bus.mmio32_size + 0x4000U;
        CHECK(!pcie_assign_bar0_and_enable(&ops, &bus, &cursor, &nvme, true));
        CHECK(ecam.funcs[2][3].cfg[4] == saved_bar0);
    }

    /* Aperture exhaustion rejects cleanly and restores original BAR0. */
    ecam.funcs[2][3].cfg[4] = ecam.funcs[2][3].bar0_flags;
    cursor = bus.mmio32_base + bus.mmio32_size - 0x2000U;
    CHECK(!pcie_assign_bar0_and_enable(&ops, &bus, &cursor, &nvme, true));
    CHECK(ecam.funcs[2][3].cfg[4] == ecam.funcs[2][3].bar0_flags);
    return true;
}

/* ---------- Mock NVMe Controller with Scattered Physical DMA Pages ---------- */

enum {
    MOCK_NVME_DISK_BYTES = 256 * 1024, /* 256 KiB backing disk */
};

struct mock_nvme_ctrl {
    uint32_t lba_size;
    uint32_t csts;
    uint32_t cc;
    uint32_t aqa;
    uint32_t intms;
    uint64_t asq_pa;
    uint64_t acq_pa;
    uint64_t iosq_pa;
    uint64_t iocq_pa;
    uint16_t asq_head;
    uint16_t acq_tail;
    uint8_t acq_phase;
    uint16_t iosq_head;
    uint16_t iocq_tail;
    uint8_t iocq_phase;
    uint32_t flush_count;
    uint32_t max_observed_io_bytes;
    uint8_t mdts;
    bool cap_omit_nvm_css;
    bool inject_io_error;
    bool inject_cid_mismatch;
    bool inject_io_cfs;
    bool inject_io_hang;
    bool inject_fatal;
    uint64_t fake_clock_ms;
    uint64_t clock_step_ms;
    struct nvme_dma *dma;
    uint64_t page_pas[NVME_DMA_PAGE_COUNT];
    uint8_t disk[MOCK_NVME_DISK_BYTES];
};

static uint8_t *mock_nvme_pa_to_ptr(struct mock_nvme_ctrl *c, uint64_t pa)
{
    uint8_t *base = (uint8_t *)c->dma;

    for (size_t p = 0U; p < NVME_DMA_PAGE_COUNT; ++p) {
        if (pa >= c->page_pas[p] && pa < c->page_pas[p] + NVME_PAGE_SIZE) {
            return base + p * NVME_PAGE_SIZE + (size_t)(pa - c->page_pas[p]);
        }
    }
    return NULL;
}

static uint64_t mock_nvme_virt_to_phys(void *ctx, const void *ptr)
{
    const struct mock_nvme_ctrl *c = ctx;
    uintptr_t va = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)c->dma;

    if (va < base || va >= base + sizeof(*c->dma)) {
        return 0U;
    }
    {
        size_t delta = (size_t)(va - base);
        size_t page = delta / NVME_PAGE_SIZE;

        return c->page_pas[page] + (uint64_t)(delta % NVME_PAGE_SIZE);
    }
}

static void mock_nvme_push_cqe(
    struct mock_nvme_ctrl *c, bool is_admin, uint16_t cid, uint16_t status_code
)
{
    struct nvme_cqe *cq = (struct nvme_cqe *)mock_nvme_pa_to_ptr(
        c, is_admin ? c->acq_pa : c->iocq_pa
    );
    uint16_t *tail = is_admin ? &c->acq_tail : &c->iocq_tail;
    uint8_t *phase = is_admin ? &c->acq_phase : &c->iocq_phase;
    struct nvme_cqe *e = &cq[*tail];

    memset(e, 0, sizeof(*e));
    e->cid = cid;
    e->status = (uint16_t)((status_code << 1) | (*phase & 1U));
    *tail = (uint16_t)((*tail + 1U) % NVME_QUEUE_DEPTH);
    if (*tail == 0U) {
        *phase ^= 1U;
    }
}

static bool mock_nvme_xfer_prp(
    struct mock_nvme_ctrl *c, const struct nvme_sqe *sqe, bool is_write,
    uint64_t disk_off, uint32_t byte_len
)
{
    uint32_t pages = (byte_len + NVME_PAGE_SIZE - 1U) / NVME_PAGE_SIZE;
    const uint64_t *prp_list = NULL;
    uint32_t rem = byte_len;

    if (disk_off + byte_len > sizeof(c->disk)) {
        return false;
    }
    if (pages > 2U) {
        prp_list = (const uint64_t *)mock_nvme_pa_to_ptr(c, sqe->prp2);
        if (prp_list == NULL) {
            return false;
        }
    }
    for (uint32_t p = 0U; p < pages; ++p) {
        uint64_t pa = (p == 0U) ? sqe->prp1 : ((pages == 2U) ? sqe->prp2 : prp_list[p - 1U]);
        uint8_t *host = mock_nvme_pa_to_ptr(c, pa);
        uint32_t chunk = rem < NVME_PAGE_SIZE ? rem : NVME_PAGE_SIZE;

        if (host == NULL) {
            return false;
        }
        if (is_write) {
            memcpy(c->disk + disk_off + (size_t)p * NVME_PAGE_SIZE, host, chunk);
        } else {
            memcpy(host, c->disk + disk_off + (size_t)p * NVME_PAGE_SIZE, chunk);
        }
        rem -= chunk;
    }
    return true;
}

static void mock_nvme_process_admin(struct mock_nvme_ctrl *c, uint16_t new_tail)
{
    struct nvme_sqe *sq = (struct nvme_sqe *)mock_nvme_pa_to_ptr(c, c->asq_pa);

    while (c->asq_head != new_tail) {
        const struct nvme_sqe *sqe = &sq[c->asq_head];
        uint16_t st = 0U;

        c->asq_head = (uint16_t)((c->asq_head + 1U) % NVME_QUEUE_DEPTH);
        if (sqe->opcode == NVME_ADMIN_IDENTIFY) {
            uint8_t *dst = mock_nvme_pa_to_ptr(c, sqe->prp1);

            if (dst == NULL) {
                st = 2U;
            } else {
                memset(dst, 0, NVME_PAGE_SIZE);
                if (sqe->cdw10 == 1U) {
                    /* Identify Controller: MDTS at offset 77, NN = 1 at offset 516 */
                    dst[77] = c->mdts;
                    dst[516] = 1U;
                } else if (sqe->cdw10 == 0U && sqe->nsid == 1U) {
                    uint64_t nsze = sizeof(c->disk) / c->lba_size;
                    uint8_t lbads = c->lba_size == 4096U ? 12U : 9U;

                    for (size_t i = 0U; i < 8U; ++i) {
                        dst[i] = (uint8_t)(nsze >> (i * 8U));
                    }
                    dst[26] = 0U; /* FLBAS = LBAF 0 */
                    dst[128 + 2] = lbads;
                } else {
                    st = 2U;
                }
            }
        } else if (sqe->opcode == NVME_ADMIN_CREATE_IOCQ) {
            c->iocq_pa = sqe->prp1;
            c->iocq_tail = 0U;
            c->iocq_phase = 1U;
        } else if (sqe->opcode == NVME_ADMIN_CREATE_IOSQ) {
            c->iosq_pa = sqe->prp1;
            c->iosq_head = 0U;
        } else {
            st = 1U;
        }
        mock_nvme_push_cqe(c, true, sqe->cid, st);
    }
}

static void mock_nvme_process_io(struct mock_nvme_ctrl *c, uint16_t new_tail)
{
    struct nvme_sqe *sq = (struct nvme_sqe *)mock_nvme_pa_to_ptr(c, c->iosq_pa);

    while (c->iosq_head != new_tail) {
        const struct nvme_sqe *sqe = &sq[c->iosq_head];
        uint16_t st = 0U;

        c->iosq_head = (uint16_t)((c->iosq_head + 1U) % NVME_QUEUE_DEPTH);
        if (c->inject_io_cfs) {
            c->csts |= NVME_CSTS_CFS;
            continue;
        }
        if (c->inject_io_hang) {
            continue;
        }
        if (c->inject_io_error) {
            st = 0x80U;
        } else if (sqe->opcode == NVME_CMD_FLUSH) {
            ++c->flush_count;
        } else if (sqe->opcode == NVME_CMD_READ || sqe->opcode == NVME_CMD_WRITE) {
            uint64_t lba = (uint64_t)sqe->cdw10 | ((uint64_t)sqe->cdw11 << 32);
            uint32_t nlb = (sqe->cdw12 & 0xffffU) + 1U;
            uint32_t xfer_bytes = nlb * c->lba_size;

            if (xfer_bytes > c->max_observed_io_bytes) {
                c->max_observed_io_bytes = xfer_bytes;
            }
            if (!mock_nvme_xfer_prp(
                    c, sqe, sqe->opcode == NVME_CMD_WRITE,
                    lba * c->lba_size, xfer_bytes
                )) {
                st = 0x80U;
            }
        } else {
            st = 1U;
        }
        mock_nvme_push_cqe(
            c, false, c->inject_cid_mismatch ? (uint16_t)(sqe->cid ^ 0x55U) : sqe->cid, st
        );
    }
}

static uint32_t mock_nvme_r32(void *ctx, uintptr_t base, uint32_t off)
{
    const struct mock_nvme_ctrl *c = ctx;

    (void)base;
    switch (off) {
    case NVME_REG_CAP: return 0x0000007fU; /* MQES=127 (128 entries) */
    case NVME_REG_CAP + 4U: return c->cap_omit_nvm_css ? 0x00000000U : 0x00000020U; /* CSS.NVM=1, DSTRD=0, MPSMIN=0 */
    case NVME_REG_VS: return 0x00010400U;
    case NVME_REG_CC: return c->cc;
    case NVME_REG_CSTS: return c->inject_fatal ? NVME_CSTS_CFS : c->csts;
    case NVME_REG_AQA: return c->aqa;
    default: return 0U;
    }
}

static uint64_t mock_nvme_r64(void *ctx, uintptr_t base, uint32_t off)
{
    return (uint64_t)mock_nvme_r32(ctx, base, off)
        | ((uint64_t)mock_nvme_r32(ctx, base, off + 4U) << 32);
}

static void mock_nvme_w32(void *ctx, uintptr_t base, uint32_t off, uint32_t val)
{
    struct mock_nvme_ctrl *c = ctx;

    (void)base;
    switch (off) {
    case NVME_REG_INTMS: c->intms |= val; break;
    case NVME_REG_INTMC: c->intms &= ~val; break;
    case NVME_REG_AQA: c->aqa = val; break;
    case NVME_REG_CC:
        c->cc = val;
        if ((val & NVME_CC_EN) != 0U) {
            c->csts = NVME_CSTS_RDY;
            c->asq_head = 0U;
            c->acq_tail = 0U;
            c->acq_phase = 1U;
        } else {
            c->csts = 0U;
        }
        break;
    case NVME_REG_DBS:
        mock_nvme_process_admin(c, (uint16_t)val);
        break;
    case NVME_REG_DBS + 8U:
        mock_nvme_process_io(c, (uint16_t)val);
        break;
    default:
        break;
    }
}

static void mock_nvme_w64(void *ctx, uintptr_t base, uint32_t off, uint64_t val)
{
    struct mock_nvme_ctrl *c = ctx;

    (void)base;
    if (off == NVME_REG_ASQ) {
        c->asq_pa = val;
    } else if (off == NVME_REG_ACQ) {
        c->acq_pa = val;
    }
}

static void mock_nvme_fence(void *ctx)
{
    (void)ctx;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static uint64_t mock_nvme_now_ms(void *ctx)
{
    struct mock_nvme_ctrl *c = ctx;

    c->fake_clock_ms += c->clock_step_ms;
    return c->fake_clock_ms;
}

static bool run_nvme_suite(uint32_t lba_size)
{
    static struct mock_nvme_ctrl ctrl;
    static _Alignas(NVME_PAGE_SIZE) struct nvme_dma dma;
    struct nvme_device dev;
    struct nvme_mmio_ops ops = {
        .context = &ctrl,
        .read32 = mock_nvme_r32,
        .write32 = mock_nvme_w32,
        .read64 = mock_nvme_r64,
        .write64 = mock_nvme_w64,
        .fence = mock_nvme_fence,
        .virt_to_phys = mock_nvme_virt_to_phys,
    };
    uint8_t wr[NVME_BOUNCE_BYTES];
    uint8_t rd[NVME_BOUNCE_BYTES];

    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.lba_size = lba_size;
    ctrl.dma = &dma;
    /* Deliberately scatter physical DMA page addresses across non-contiguous frames! */
    for (size_t p = 0U; p < NVME_DMA_PAGE_COUNT; ++p) {
        ctrl.page_pas[p] = UINT64_C(0x88000000) + (uint64_t)((NVME_DMA_PAGE_COUNT - p) * 7U) * NVME_PAGE_SIZE;
    }
    CHECK(nvme_init(&dev, &dma, &ops, 0x40000000U, 0x4000U, 33U, false));
    CHECK(dev.initialized && dev.lba_size == lba_size);
    CHECK(dev.info.version == BLK_DEVICE_INFO_VERSION);
    CHECK(dev.info.capacity_sectors == MOCK_NVME_DISK_BYTES / BLK_SECTOR_SIZE);
    CHECK(dev.info.sector_size == BLK_SECTOR_SIZE
          && dev.info.max_transfer_sectors == BLK_MAX_TRANSFER_SECTORS);
    CHECK((dev.info.flags & BLK_INFO_FLAG_FLUSH) != 0U);

    /* 1-page (8 sectors = 4 KiB), 2-page (16 sectors = 8 KiB), and 4-page PRP list (32 sectors = 16 KiB) */
    const uint32_t counts[3] = {8U, 16U, 32U};
    for (size_t ci = 0U; ci < 3U; ++ci) {
        uint32_t sc = counts[ci];
        uint64_t lba = (uint64_t)(ci * 40U);

        for (size_t i = 0U; i < (size_t)sc * BLK_SECTOR_SIZE; ++i) {
            wr[i] = (uint8_t)((i * 13U + ci * 31U + lba_size) & 0xffU);
        }
        memset(rd, 0, sizeof(rd));
        CHECK(nvme_write(&dev, &ops, lba, sc, wr));
        CHECK(nvme_read(&dev, &ops, lba, sc, rd));
        CHECK(memcmp(wr, rd, (size_t)sc * BLK_SECTOR_SIZE) == 0);
    }

    /* Unaligned 32-sector span (tests 4 KiB native LBA multi-chunk RMW crossing 5 blocks!) */
    {
        uint8_t pre_head[7 * BLK_SECTOR_SIZE];
        uint8_t pre_tail[BLK_SECTOR_SIZE];
        uint8_t post_head[7 * BLK_SECTOR_SIZE];
        uint8_t post_tail[BLK_SECTOR_SIZE];

        CHECK(nvme_read(&dev, &ops, 0U, 7U, pre_head));
        CHECK(nvme_read(&dev, &ops, 39U, 1U, pre_tail));
        for (size_t i = 0U; i < NVME_BOUNCE_BYTES; ++i) {
            wr[i] = (uint8_t)((i * 7U + 0xa5U) & 0xffU);
        }
        memset(rd, 0, sizeof(rd));
        CHECK(nvme_write(&dev, &ops, 7U, 32U, wr));
        CHECK(nvme_read(&dev, &ops, 7U, 32U, rd));
        CHECK(memcmp(wr, rd, NVME_BOUNCE_BYTES) == 0);
        CHECK(nvme_read(&dev, &ops, 0U, 7U, post_head));
        CHECK(nvme_read(&dev, &ops, 39U, 1U, post_tail));
        CHECK(memcmp(pre_head, post_head, sizeof(pre_head)) == 0);
        CHECK(memcmp(pre_tail, post_tail, sizeof(pre_tail)) == 0);
    }

    /* Wrap the 64-entry I/O SQ/CQ ring completely (70 ops -> phase flips 1 -> 0 -> 1!) */
    for (uint32_t iter = 0U; iter < 70U; ++iter) {
        uint8_t sec[BLK_SECTOR_SIZE];
        uint8_t chk[BLK_SECTOR_SIZE];

        memset(sec, (int)(iter & 0xffU), sizeof(sec));
        CHECK(nvme_write(&dev, &ops, 200U + (iter % 16U), 1U, sec));
        CHECK(nvme_read(&dev, &ops, 200U + (iter % 16U), 1U, chk));
        CHECK(memcmp(sec, chk, sizeof(sec)) == 0);
    }

    CHECK(nvme_flush(&dev, &ops) && ctrl.flush_count == 1U);

    /* Negative bounds & recoverable non-OK CQE status */
    CHECK(!nvme_read(&dev, &ops, dev.info.capacity_sectors, 1U, rd));
    CHECK(!nvme_write(&dev, &ops, 0U, 0U, wr));
    ctrl.inject_io_error = true;
    CHECK(!nvme_read(&dev, &ops, 0U, 1U, rd));
    CHECK(dev.initialized);
    ctrl.inject_io_error = false;
    CHECK(nvme_read(&dev, &ops, 0U, 1U, rd));

    /* Mid-I/O CSTS.CFS fails closed promptly and halts controller (CC=0). */
    ctrl.inject_io_cfs = true;
    CHECK(!nvme_read(&dev, &ops, 0U, 1U, rd));
    CHECK(!dev.initialized && ctrl.cc == 0U);
    ctrl.inject_io_cfs = false;
    CHECK(!nvme_read(&dev, &ops, 0U, 1U, rd));

    /* Resetting a previously faulted controller (CSTS.CFS initially set) recovers cleanly,
     * and MDTS=1 (8 KiB max transfer) splits 32-sector (16 KiB) I/O into <= 8 KiB commands. */
    ctrl.csts = NVME_CSTS_RDY | NVME_CSTS_CFS;
    ctrl.mdts = 1U;
    ctrl.max_observed_io_bytes = 0U;
    CHECK(nvme_init(&dev, &dma, &ops, 0x40000000U, 0x4000U, 33U, false));
    CHECK(dev.max_io_bytes == 8192U);
    for (size_t i = 0U; i < NVME_BOUNCE_BYTES; ++i) {
        wr[i] = (uint8_t)((i * 19U + 0x3cU) & 0xffU);
    }
    memset(rd, 0, sizeof(rd));
    CHECK(nvme_write(&dev, &ops, 64U, 32U, wr));
    CHECK(nvme_read(&dev, &ops, 64U, 32U, rd));
    CHECK(memcmp(wr, rd, NVME_BOUNCE_BYTES) == 0);
    CHECK(ctrl.max_observed_io_bytes > 0U && ctrl.max_observed_io_bytes <= 8192U);

    /* Mismatched completion CID fails closed (CC=0, initialized=false). */
    ctrl.inject_cid_mismatch = true;
    CHECK(!nvme_read(&dev, &ops, 0U, 1U, rd));
    CHECK(!dev.initialized && ctrl.cc == 0U);
    ctrl.inject_cid_mismatch = false;

    /* Wall-clock timeout via ops->now_ms fails closed deterministically on hung I/O. */
    ops.now_ms = mock_nvme_now_ms;
    ctrl.fake_clock_ms = 100U;
    ctrl.clock_step_ms = 2500U;
    CHECK(nvme_init(&dev, &dma, &ops, 0x40000000U, 0x4000U, 33U, false));
    ctrl.inject_io_hang = true;
    CHECK(!nvme_read(&dev, &ops, 0U, 1U, rd));
    CHECK(!dev.initialized && ctrl.cc == 0U);
    ctrl.inject_io_hang = false;
    ops.now_ms = NULL;

    /* Missing CAP.CSS NVM command set bit rejects init cleanly. */
    ctrl.cap_omit_nvm_css = true;
    CHECK(!nvme_init(&dev, &dma, &ops, 0x40000000U, 0x4000U, 33U, false));
    ctrl.cap_omit_nvm_css = false;

    /* Sticky fatal controller status (CSTS.CFS) after CC.EN=1 aborts init cleanly. */
    ctrl.inject_fatal = true;
    CHECK(!nvme_init(&dev, &dma, &ops, 0x40000000U, 0x4000U, 33U, false));
    return true;
}

static bool test_pcie_msix_capability_and_table(void)
{
    struct mock_ecam ecam;
    struct pcie_ops ops = {
        .context = &ecam,
        .cfg_read32 = mock_cfg_read32,
        .cfg_write32 = mock_cfg_write32,
    };
    struct pcie_device_info dev;
    struct pcie_msix_cap cap;
    uint32_t bar0[0x4000U / 4U];

    memset(&ecam, 0, sizeof(ecam));
    memset(&dev, 0, sizeof(dev));
    memset(bar0, 0, sizeof(bar0));
    ecam.funcs[2][0].present = true;
    dev.bus = 0U;
    dev.dev = 2U;
    dev.func = 0U;
    dev.header_type = 0U;

    /* Populate capability chain: 0x40 (PM cap 0x01 -> next 0x60) -> 0x60 (MSI-X 0x11, 4 vectors, BAR0+0x2000). */
    ecam.funcs[2][0].cfg[0x04 / 4] = PCIE_STATUS_CAP_LIST | PCIE_CMD_MEM_SPACE | PCIE_CMD_BUS_MASTER;
    ecam.funcs[2][0].cfg[0x34 / 4] = 0x40U;
    ecam.funcs[2][0].cfg[0x40 / 4] = 0x00006001U;
    ecam.funcs[2][0].cfg[0x60 / 4] = ((uint32_t)(4U - 1U) << 16) | 0x00000011U;
    ecam.funcs[2][0].cfg[0x64 / 4] = 0x2000U | 0U; /* BIR 0, offset 0x2000 */
    ecam.funcs[2][0].cfg[0x68 / 4] = 0x3000U | 0U; /* PBA BIR 0, offset 0x3000 */

    CHECK(pcie_find_msix(&ops, &dev, &cap));
    CHECK(cap.present && cap.cap_offset == 0x60U && cap.table_size == 4U
          && cap.table_bir == 0U && cap.table_offset == 0x2000U
          && cap.pba_bir == 0U && cap.pba_offset == 0x3000U);

    CHECK(pcie_msix_program_entry(
        (uintptr_t)bar0, sizeof(bar0), &cap, 0U,
        UINT64_C(0x0000000128001000), 128U, false
    ));
    CHECK(bar0[0x2000U / 4U + 0U] == UINT32_C(0x28001000));
    CHECK(bar0[0x2000U / 4U + 1U] == UINT32_C(0x00000001));
    CHECK(bar0[0x2000U / 4U + 2U] == 128U);
    CHECK(bar0[0x2000U / 4U + 3U] == 0U);
    /* Out-of-bounds vector rejected cleanly. */
    CHECK(!pcie_msix_program_entry(
        (uintptr_t)bar0, sizeof(bar0), &cap, 4U,
        UINT64_C(0x28001000), 128U, false
    ));

    CHECK(pcie_msix_set_enable(&ops, &dev, &cap, true, false));
    CHECK((ecam.funcs[2][0].cfg[0x60 / 4] & ((uint32_t)PCIE_MSIX_CTRL_ENABLE << 16)) != 0U);
    CHECK((ecam.funcs[2][0].cfg[0x60 / 4] & ((uint32_t)PCIE_MSIX_CTRL_FMASK << 16)) == 0U);
    CHECK((ecam.funcs[2][0].cfg[0x04 / 4] & PCIE_CMD_INTX_DISABLE) != 0U);

    CHECK(pcie_msix_set_enable(&ops, &dev, &cap, false, true));
    CHECK((ecam.funcs[2][0].cfg[0x60 / 4] & ((uint32_t)PCIE_MSIX_CTRL_ENABLE << 16)) == 0U);
    CHECK((ecam.funcs[2][0].cfg[0x60 / 4] & ((uint32_t)PCIE_MSIX_CTRL_FMASK << 16)) != 0U);

    /* Unmapped/missing ECAM function (reads 0xffffffff) fails closed in pcie_msix_set_enable. */
    ecam.funcs[2][0].present = false;
    CHECK(!pcie_msix_set_enable(&ops, &dev, &cap, true, false));
    ecam.funcs[2][0].present = true;

    /* Cycle in capability list terminates safely without hanging. */
    ecam.funcs[2][0].cfg[0x40 / 4] = 0x00004001U;
    CHECK(!pcie_find_msix(&ops, &dev, &cap));
    return true;
}

int main(void)
{
    if (
        !test_pcie_enumeration_and_bar_assignment()
        || !test_pcie_msix_capability_and_table()
        || !run_nvme_suite(512U)
        || !run_nvme_suite(4096U)
    ) {
        return EXIT_FAILURE;
    }
    printf("pcie_nvme_test: PASS\n");
    return EXIT_SUCCESS;
}
