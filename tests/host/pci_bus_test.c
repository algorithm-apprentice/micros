#include "micros/pci_bus.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "pci_bus_test FAIL at %s:%d: %s\n",                \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

struct mock_pci_dev {
    bool present;
    uint32_t cfg[64];
    uint32_t bar0_mask;
    uint32_t bar0_val;
    bool bar0_probing;
    uint32_t bar2_mask;
    uint32_t bar2_val;
    bool bar2_probing;
};

struct mock_pci_bus {
    struct mock_pci_dev devs[PCIE_MAX_DEVICES];
};

static uint32_t mock_cfg_read32(void *ctx, uint8_t bus, uint8_t dev, uint8_t func, uint16_t reg)
{
    struct mock_pci_bus *m = (struct mock_pci_bus *)ctx;

    if (bus != 0U || func != 0U || dev >= PCIE_MAX_DEVICES || !m->devs[dev].present) {
        return UINT32_C(0xffffffff);
    }
    if (reg == PCIE_REG_BAR0) {
        return m->devs[dev].bar0_probing ? m->devs[dev].bar0_mask : m->devs[dev].bar0_val;
    }
    if (reg == PCIE_REG_BAR0 + 8U) {
        return m->devs[dev].bar2_probing ? m->devs[dev].bar2_mask : m->devs[dev].bar2_val;
    }
    if (reg < 256U && (reg & 3U) == 0U) {
        return m->devs[dev].cfg[reg / 4U];
    }
    return UINT32_C(0xffffffff);
}

static void mock_cfg_write32(
    void *ctx, uint8_t bus, uint8_t dev, uint8_t func, uint16_t reg, uint32_t value
)
{
    struct mock_pci_bus *m = (struct mock_pci_bus *)ctx;

    if (bus != 0U || func != 0U || dev >= PCIE_MAX_DEVICES || !m->devs[dev].present) {
        return;
    }
    if (reg == PCIE_REG_BAR0) {
        if (value == UINT32_C(0xffffffff)) {
            m->devs[dev].bar0_probing = true;
        } else {
            m->devs[dev].bar0_probing = false;
            m->devs[dev].bar0_val =
                (value & (m->devs[dev].bar0_mask & ~UINT32_C(0xf)))
                | (m->devs[dev].bar0_mask & UINT32_C(0xf));
        }
        return;
    }
    if (reg == PCIE_REG_BAR0 + 8U) {
        if (value == UINT32_C(0xffffffff)) {
            m->devs[dev].bar2_probing = true;
        } else {
            m->devs[dev].bar2_probing = false;
            m->devs[dev].bar2_val =
                (value & (m->devs[dev].bar2_mask & ~UINT32_C(0xf)))
                | (m->devs[dev].bar2_mask & UINT32_C(0xf));
        }
        return;
    }
    if (reg < 256U && (reg & 3U) == 0U) {
        m->devs[dev].cfg[reg / 4U] = value;
    }
}

static bool test_pci_bus_enumeration_claims_and_lu(void)
{
    struct mock_pci_bus mock;
    struct pcie_ops ops = {
        .context = &mock,
        .cfg_read32 = mock_cfg_read32,
        .cfg_write32 = mock_cfg_write32,
    };
    struct pcie_bus_info binfo = {
        .ecam_base = UINT64_C(0x30000000),
        .ecam_size = UINT64_C(0x10000000),
        .mmio32_base = UINT64_C(0x40000000),
        .mmio32_size = UINT64_C(0x40000000),
        .bus_start = 0U,
        .bus_end = 0xffU,
        .intx_irqs = {32U, 33U, 34U, 35U},
    };
    struct pci_bus_state st;
    struct pci_bus_state st2;
    struct pci_bus_lu_state lu;
    struct pci_bus_dev_wire list[8];
    struct pci_bus_stats_wire stats;
    uint64_t bar0_base = 0U;
    uint64_t bar0_size = 0U;
    uint32_t cfg_val = 0U;
    uint8_t b, d, f;

    memset(&mock, 0, sizeof(mock));
    /* 00:00.0: QEMU PCIe Host Bridge (1b36:0008, class 06:00) */
    mock.devs[0].present = true;
    mock.devs[0].cfg[0] = (UINT32_C(0x0008) << 16) | UINT32_C(0x1b36);
    mock.devs[0].cfg[2] = (UINT32_C(0x06) << 24) | (UINT32_C(0x00) << 16) | 0x01U;
    mock.devs[0].cfg[3] = 0U;

    /* 00:01.0: Bochs Display (1234:1111, class 03:80, 16 MiB 32-bit BAR0 + 4 KiB BAR2) */
    mock.devs[1].present = true;
    mock.devs[1].cfg[0] = (UINT32_C(0x1111) << 16) | UINT32_C(0x1234);
    mock.devs[1].cfg[2] = (UINT32_C(0x03) << 24) | (UINT32_C(0x80) << 16) | 0x02U;
    mock.devs[1].cfg[3] = 0U;
    mock.devs[1].bar0_mask = UINT32_C(0xff000008); /* 16 MiB prefetchable */
    mock.devs[1].bar0_val = UINT32_C(0x00000008);
    mock.devs[1].bar2_mask = UINT32_C(0xfffff000); /* 4 KiB DISPI MMIO */

    /* 00:02.0: Intel e1000 Ethernet (8086:100e, class 02:00, 128 KiB 32-bit MMIO BAR0, INTA) */
    mock.devs[2].present = true;
    mock.devs[2].cfg[0] = (UINT32_C(0x100e) << 16) | UINT32_C(0x8086);
    mock.devs[2].cfg[2] = (UINT32_C(0x02) << 24) | (UINT32_C(0x00) << 16) | 0x03U;
    mock.devs[2].cfg[3] = 0U;
    mock.devs[2].cfg[0x3c / 4U] = (UINT32_C(1) << 8); /* INTA */
    mock.devs[2].bar0_mask = UINT32_C(0xfffe0000); /* 128 KiB */
    mock.devs[2].bar2_mask = UINT32_C(0xfffff000); /* 4 KiB secondary BAR2 */

    /* 00:03.0: NVMe (1b36:0010, class 01:08, 16 KiB 64-bit MMIO BAR0, INTB) */
    mock.devs[3].present = true;
    mock.devs[3].cfg[0] = (UINT32_C(0x0010) << 16) | UINT32_C(0x1b36);
    mock.devs[3].cfg[2] = (UINT32_C(0x01) << 24) | (UINT32_C(0x08) << 16) | (UINT32_C(0x02) << 8);
    mock.devs[3].cfg[3] = 0U;
    mock.devs[3].cfg[0x3c / 4U] = (UINT32_C(2) << 8); /* INTB */
    mock.devs[3].bar0_mask = UINT32_C(0xffffc004); /* 16 KiB 64-bit */
    mock.devs[3].bar0_val = UINT32_C(0x00000004);

    pci_bus_init(&st, &binfo);
    CHECK(pci_bus_rescan(&st, &ops) == 4U);
    CHECK(pci_bus_export_list(&st, list, 8U) == 4U);
    CHECK(list[0].vendor_id == 0x1b36U && list[0].device_id == 0x0008U && list[0].rev_id == 1U);
    CHECK(list[1].vendor_id == 0x1234U && list[1].device_id == 0x1111U);
    CHECK(list[2].vendor_id == 0x8086U && list[2].device_id == 0x100eU);
    CHECK(list[2].irq_source == 34U); /* swizzle(dev=2, INTA=1) -> idx=(2+0)%4=2 -> irq 34 */

    /* Non-root claim/enable/release must fail with PCI_BUS_ERR_PERM. */
    CHECK(pci_bus_claim(&st, 0U, 2U, 0U, "e1000d", 100U, false) == PCI_BUS_ERR_PERM);
    CHECK(pci_bus_enable_bar0(&st, &ops, 0U, 2U, 0U, false, &bar0_base, &bar0_size)
          == PCI_BUS_ERR_PERM);
    CHECK(pci_bus_cfg_read32(&st, &ops, 0U, 2U, 0U, 0x00U, false, &cfg_val) == PCI_BUS_OK);
    CHECK(cfg_val == mock.devs[2].cfg[0]);
    CHECK(pci_bus_cfg_read32(&st, &ops, 0U, 2U, 0U, 0x40U, false, &cfg_val) == PCI_BUS_ERR_PERM);
    CHECK(pci_bus_cfg_read32(&st, &ops, 0U, 2U, 0U, 0x40U, true, &cfg_val) == PCI_BUS_OK);
    CHECK(pci_bus_cfg_read32(&st, &ops, 0U, 2U, 0U, 0x02U, true, &cfg_val) == PCI_BUS_ERR_INVAL);

    /* Root exclusive claim + conflict + idempotent re-claim + BAR0 assignment. */
    CHECK(pci_bus_claim(&st, 0U, 2U, 0U, "e1000d", 100U, true) == PCI_BUS_OK);
    CHECK(pci_bus_claim(&st, 0U, 2U, 0U, "e1000d", 100U, true) == PCI_BUS_OK);
    CHECK(pci_bus_claim(&st, 0U, 2U, 0U, "other", 101U, true) == PCI_BUS_ERR_BUSY);
    CHECK(pci_bus_claim(&st, 0U, 2U, 0U, "bad/name", 100U, true) == PCI_BUS_ERR_INVAL);
    CHECK(pci_bus_claim(&st, 0U, 7U, 0U, "e1000d", 100U, true) == PCI_BUS_ERR_NOENT);

    /* 16 MiB linear framebuffer BAR0 + 4 KiB BAR2 on 00:01.0 (bochs-display) */
    {
        uint64_t fb_b0 = 0U;
        uint64_t fb_b0_sz = 0U;
        uint64_t fb_b2 = 0U;
        uint64_t fb_b2_sz = 0U;

        CHECK(pci_bus_enable_bar(&st, &ops, 0U, 1U, 0U, 0U, true, &fb_b0, &fb_b0_sz) == PCI_BUS_OK);
        CHECK(fb_b0 == UINT64_C(0x41000000) && fb_b0_sz == UINT64_C(0x01000000));
        CHECK(pci_bus_enable_bar(&st, &ops, 0U, 1U, 0U, 2U, true, &fb_b2, &fb_b2_sz) == PCI_BUS_OK);
        CHECK(fb_b2 >= UINT64_C(0x78000000) && fb_b2_sz == UINT64_C(0x1000));
    }

    CHECK(pci_bus_enable_bar0(&st, &ops, 0U, 2U, 0U, true, &bar0_base, &bar0_size) == PCI_BUS_OK);
    CHECK(bar0_base == UINT64_C(0x42000000) && bar0_size == UINT64_C(0x20000));
    CHECK(st.mmio32_cursor == UINT64_C(0x42020000));
    /* Enable BAR2 on 00:02.0 -> disjoint top-subaperture slice, does NOT overwrite BAR0 */
    {
        uint64_t b2_base = 0U;
        uint64_t b2_size = 0U;

        CHECK(pci_bus_enable_bar(&st, &ops, 0U, 2U, 0U, 2U, true, &b2_base, &b2_size) == PCI_BUS_OK);
        CHECK(b2_base >= UINT64_C(0x78000000) && b2_size == UINT64_C(0x1000));
        CHECK(pci_bus_enable_bar(&st, &ops, 0U, 2U, 0U, 6U, true, &b2_base, &b2_size)
              == PCI_BUS_ERR_INVAL);
    }
    CHECK(pci_bus_enable_bar0(&st, &ops, 0U, 3U, 0U, true, &bar0_base, &bar0_size) == PCI_BUS_OK);
    CHECK(bar0_base == UINT64_C(0x43000000) && bar0_size == UINT64_C(0x4000));
    /* Regression: enabling BAR1 on a 64-bit BAR0 device must be rejected and leave BAR0 high intact! */
    {
        uint64_t b1_base = 0U;
        uint64_t b1_size = 0U;

        mock.devs[3].cfg[5] = 0U;
        CHECK(pci_bus_enable_bar(&st, &ops, 0U, 3U, 0U, 1U, true, &b1_base, &b1_size)
              == PCI_BUS_ERR_NODEV);
        CHECK(mock.devs[3].cfg[5] == 0U);
    }
    /* Regression: oversized secondary BAR2 (32 KiB > 16 KiB slice) and multi-func 16 MiB BAR0 rejected! */
    {
        uint64_t bad_base = 0U;
        uint64_t bad_size = 0U;
        uint32_t saved_bar2_mask = mock.devs[2].bar2_mask;
        uint32_t saved_bar2_val = mock.devs[2].bar2_val;
        uint32_t saved_hdr1 = mock.devs[1].cfg[3];

        mock.devs[2].bar2_val = 0U;
        mock.devs[2].bar2_mask = UINT32_C(0xffff8000); /* 32 KiB > 16 KiB secondary slice */
        CHECK(pci_bus_enable_bar(&st, &ops, 0U, 2U, 0U, 2U, true, &bad_base, &bad_size)
              == PCI_BUS_ERR_NODEV);
        mock.devs[2].bar2_mask = saved_bar2_mask;
        mock.devs[2].bar2_val = saved_bar2_val;

        /* Multi-function device (header type bit 7 set) cannot take 16 MiB BAR0 (> 2 MiB slice). */
        mock.devs[1].cfg[3] = UINT32_C(0x00800000);
        mock.devs[1].bar0_val = UINT32_C(0x00000008);
        {
            struct pcie_device_info mf_dev = st.devices[1].hw;
            uint64_t mf_cur = pcie_bdf_mmio32_bar_slot(&binfo, &mf_dev, 0U);

            CHECK(!pcie_assign_bar_and_enable(&ops, &binfo, &mf_cur, &mf_dev, 0U, false));
        }
        mock.devs[1].cfg[3] = saved_hdr1;
        mock.devs[1].bar0_val = UINT32_C(0x41000008);
    }
    /* Verify 64-bit BAR0 attribute survives rescan and SEF Live Update */
    CHECK(pci_bus_rescan(&st, &ops) == 4U);
    CHECK(pci_bus_export_list(&st, list, 8U) == 4U && list[3].bar0_is_64bit == 1U);

    /* SEF Live Update state save & restore across a fresh pci_bus_state instance. */
    st.req_count = 17U;
    pci_bus_save_lu_state(&st, &lu);
    pci_bus_init(&st2, &binfo);
    CHECK(pci_bus_rescan(&st2, &ops) == 4U);
    CHECK(pci_bus_restore_lu_state(&st2, &lu));
    pci_bus_export_stats(&st2, &stats);
    CHECK(stats.device_count == 4U && stats.claimed_count == 1U);
    CHECK(stats.req_count == 17U && stats.lu_transfers == 1U);
    CHECK(stats.mmio32_cursor == UINT64_C(0x43004000));
    CHECK(pci_bus_export_list(&st2, list, 8U) == 4U);
    CHECK(list[2].claimed == 1U && strcmp(list[2].driver_name, "e1000d") == 0);
    CHECK(list[2].bar0_base == UINT64_C(0x42000000) && list[2].bar0_size == UINT64_C(0x20000));
    CHECK(list[3].bar0_is_64bit == 1U && list[3].bar0_base == UINT64_C(0x43000000));

    /* Release & verify unclaimed */
    CHECK(pci_bus_release(&st2, 0U, 2U, 0U, false) == PCI_BUS_ERR_PERM);
    CHECK(pci_bus_release(&st2, 0U, 2U, 0U, true) == PCI_BUS_OK);
    CHECK(pci_bus_release(&st2, 0U, 2U, 0U, true) == PCI_BUS_ERR_INVAL);

    /* BDF parser & name helpers */
    CHECK(pci_bus_parse_bdf("00:02.0", &b, &d, &f) && b == 0U && d == 2U && f == 0U);
    CHECK(!pci_bus_parse_bdf("00:20.0", &b, &d, &f)); /* dev 32 out of range */
    CHECK(!pci_bus_parse_bdf("00:02.8", &b, &d, &f)); /* func 8 out of range */
    CHECK(!pci_bus_parse_bdf("bad", &b, &d, &f));
    CHECK(strcmp(pci_bus_class_name(0x06U, 0x00U), "Host bridge") == 0);
    CHECK(strcmp(pci_bus_vendor_name(0x1b36U), "Red Hat, Inc. (QEMU)") == 0);

    /* Corrupt LU state rejected */
    lu.magic = 0U;
    CHECK(!pci_bus_restore_lu_state(&st2, &lu));
    return true;
}

int main(void)
{
    if (!test_pci_bus_enumeration_claims_and_lu()) {
        return 1;
    }
    printf("pci_bus_test: PASS\n");
    return 0;
}
