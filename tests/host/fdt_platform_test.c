#include "fdt_test_internal.h"
#include "micros/platform_info.h"

struct dtb_builder {
    uint8_t struct_buf[8192];
    size_t struct_len;
    uint8_t str_buf[1024];
    size_t str_len;
};

static void b_init(struct dtb_builder *b)
{
    memset(b, 0, sizeof(*b));
}

static void b_u32(struct dtb_builder *b, uint32_t v)
{
    fdt_test_write_be32(b->struct_buf, b->struct_len, v);
    b->struct_len += 4;
}

static void b_align4(struct dtb_builder *b)
{
    while ((b->struct_len & 3U) != 0U) {
        b->struct_buf[b->struct_len++] = 0;
    }
}

static uint32_t b_str(struct dtb_builder *b, const char *s)
{
    size_t off = 0;

    while (off < b->str_len) {
        const char *cur = (const char *)(b->str_buf + off);
        size_t len = strlen(cur);

        if (strcmp(cur, s) == 0) {
            return (uint32_t)off;
        }
        off += len + 1;
    }
    off = b->str_len;
    {
        size_t len = strlen(s) + 1;

        memcpy(b->str_buf + b->str_len, s, len);
        b->str_len += len;
    }
    return (uint32_t)off;
}

static void b_begin(struct dtb_builder *b, const char *name)
{
    size_t len = strlen(name) + 1;

    b_u32(b, FDT_BEGIN_NODE);
    memcpy(b->struct_buf + b->struct_len, name, len);
    b->struct_len += len;
    b_align4(b);
}

static void b_end(struct dtb_builder *b)
{
    b_u32(b, FDT_END_NODE);
}

static void b_prop_raw(
    struct dtb_builder *b,
    const char *name,
    const void *data,
    size_t len
)
{
    uint32_t noff = b_str(b, name);

    b_u32(b, FDT_PROP);
    b_u32(b, (uint32_t)len);
    b_u32(b, noff);
    if (len > 0) {
        memcpy(b->struct_buf + b->struct_len, data, len);
        b->struct_len += len;
    }
    b_align4(b);
}

static void b_prop_str(struct dtb_builder *b, const char *name, const char *val)
{
    b_prop_raw(b, name, val, strlen(val) + 1);
}

static void b_prop_u32(struct dtb_builder *b, const char *name, uint32_t val)
{
    uint8_t buf[4];

    fdt_test_write_be32(buf, 0, val);
    b_prop_raw(b, name, buf, 4);
}

static void b_prop_cells(
    struct dtb_builder *b,
    const char *name,
    const uint32_t *cells,
    size_t count
)
{
    uint8_t buf[512];

    for (size_t i = 0; i < count; ++i) {
        fdt_test_write_be32(buf, i * 4U, cells[i]);
    }
    b_prop_raw(b, name, buf, count * 4U);
}

static void b_prop_reg64(
    struct dtb_builder *b,
    uint64_t base,
    uint64_t size
)
{
    uint8_t buf[16];

    fdt_test_write_be64(buf, 0, base);
    fdt_test_write_be64(buf, 8, size);
    b_prop_raw(b, "reg", buf, 16);
}

static size_t b_finish(struct dtb_builder *b, uint8_t *out, size_t out_cap)
{
    size_t rsv_off = 48;
    size_t struct_off = 64;
    size_t str_off;
    size_t total;

    b_u32(b, FDT_END);
    str_off = struct_off + b->struct_len;
    total = str_off + b->str_len;
    if (total > out_cap) {
        return 0;
    }
    memset(out, 0, total);
    fdt_test_write_be32(out, 0, UINT32_C(0xd00dfeed));
    fdt_test_write_be32(out, 4, (uint32_t)total);
    fdt_test_write_be32(out, 8, (uint32_t)struct_off);
    fdt_test_write_be32(out, 12, (uint32_t)str_off);
    fdt_test_write_be32(out, 16, (uint32_t)rsv_off);
    fdt_test_write_be32(out, 20, 17);
    fdt_test_write_be32(out, 24, 16);
    fdt_test_write_be32(out, 28, 0);
    fdt_test_write_be32(out, 32, (uint32_t)b->str_len);
    fdt_test_write_be32(out, 36, (uint32_t)b->struct_len);
    memcpy(out + struct_off, b->struct_buf, b->struct_len);
    memcpy(out + str_off, b->str_buf, b->str_len);
    return total;
}

static void add_cpu(
    struct dtb_builder *b,
    const char *name,
    uint32_t hart_id,
    const char *mmu_type,
    uint32_t intc_phandle
)
{
    b_begin(b, name);
    b_prop_str(b, "device_type", "cpu");
    b_prop_u32(b, "reg", hart_id);
    b_prop_str(b, "status", "okay");
    if (mmu_type != NULL) {
        b_prop_str(b, "mmu-type", mmu_type);
    }
    b_begin(b, "interrupt-controller");
    b_prop_str(b, "compatible", "riscv,cpu-intc");
    b_prop_u32(b, "phandle", intc_phandle);
    b_end(b);
    b_end(b);
}

bool test_platform_parses_qemu_virt_topology(void)
{
    static _Alignas(8) uint8_t blob[TEST_BLOB_CAPACITY];
    struct dtb_builder b;
    struct fdt_memory_map mmap;
    struct fdt_platform_info plat;
    const struct platform_info *info;
    size_t sz;
    static const uint32_t plic_irq_ext[16] = {
        8, 11, 8, 9,
        6, 11, 6, 9,
        4, 11, 4, 9,
        2, 11, 2, 9,
    };
    static const char plic_compat[] = "sifive,plic-1.0.0\0riscv,plic0";

    b_init(&b);
    b_begin(&b, "");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_str(&b, "model", "riscv-virtio,qemu");
    b_prop_str(&b, "compatible", "riscv-virtio");

    b_begin(&b, "memory@80000000");
    b_prop_str(&b, "device_type", "memory");
    b_prop_reg64(&b, UINT64_C(0x80000000), UINT64_C(0x8000000));
    b_end(&b);

    b_begin(&b, "cpus");
    b_prop_u32(&b, "#address-cells", 1);
    b_prop_u32(&b, "#size-cells", 0);
    b_prop_u32(&b, "timebase-frequency", 10000000U);
    add_cpu(&b, "cpu@0", 0, "riscv,sv57", 8);
    add_cpu(&b, "cpu@1", 1, "riscv,sv57", 6);
    add_cpu(&b, "cpu@2", 2, "riscv,sv57", 4);
    add_cpu(&b, "cpu@3", 3, "riscv,sv57", 2);
    b_end(&b);

    b_begin(&b, "chosen");
    b_prop_str(&b, "stdout-path", "/soc/serial@10000000");
    b_end(&b);

    b_begin(&b, "soc");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_str(&b, "compatible", "simple-bus");
    b_prop_raw(&b, "ranges", NULL, 0);

    /* Real QEMU virt PCIe ECAM host bridge (non-identity child serial must still be ignored). */
    {
        static const uint32_t pci_ranges[21] = {
            0x01000000U, 0U, 0U, 0U, 0x03000000U, 0U, 0x00010000U,
            0x02000000U, 0U, 0x40000000U, 0U, 0x40000000U, 0U, 0x40000000U,
            0x03000000U, 4U, 0U, 4U, 0U, 4U, 0U,
        };
        static const uint32_t pci_imap_mask[4] = {0x1800U, 0U, 0U, 0x7U};
        static const uint32_t pci_imap[24] = {
            0x0000U, 0U, 0U, 1U, 9U, 32U,
            0x0000U, 0U, 0U, 2U, 9U, 33U,
            0x0000U, 0U, 0U, 3U, 9U, 34U,
            0x0000U, 0U, 0U, 4U, 9U, 35U,
        };
        static const uint32_t pci_bus_range[2] = {0U, 0xffU};

        b_begin(&b, "pci@30000000");
        b_prop_cells(&b, "interrupt-map-mask", pci_imap_mask, 4);
        b_prop_cells(&b, "interrupt-map", pci_imap, 24);
        b_prop_cells(&b, "ranges", pci_ranges, 21);
        b_prop_reg64(&b, UINT64_C(0x30000000), UINT64_C(0x10000000));
        b_prop_cells(&b, "bus-range", pci_bus_range, 2);
        b_prop_str(&b, "compatible", "pci-host-ecam-generic");
        b_prop_u32(&b, "#address-cells", 3);
        b_prop_u32(&b, "#size-cells", 2);
        b_begin(&b, "serial@99990000");
        b_prop_str(&b, "compatible", "ns16550a");
        b_prop_reg64(&b, UINT64_C(0x99990000), UINT64_C(0x100));
        b_prop_u32(&b, "interrupts", 99);
        b_end(&b);
        b_end(&b);
    }

    b_begin(&b, "rtc@101000");
    b_prop_str(&b, "compatible", "google,goldfish-rtc");
    b_prop_reg64(&b, UINT64_C(0x101000), UINT64_C(0x1000));
    b_prop_u32(&b, "interrupts", 11);
    b_end(&b);

    b_begin(&b, "serial@10000000");
    b_prop_u32(&b, "interrupts", 10);
    b_prop_reg64(&b, UINT64_C(0x10000000), UINT64_C(0x100));
    b_prop_str(&b, "compatible", "ns16550a");
    b_end(&b);

    /* Reverse order just like real QEMU virt DTB. */
    for (int slot = 8; slot >= 1; --slot) {
        char nm[32];

        snprintf(nm, sizeof(nm), "virtio_mmio@%x", 0x10000000U + (uint32_t)slot * 0x1000U);
        b_begin(&b, nm);
        b_prop_u32(&b, "interrupts", (uint32_t)slot);
        b_prop_reg64(&b, UINT64_C(0x10000000) + (uint64_t)slot * 0x1000U, 0x1000U);
        b_prop_str(&b, "compatible", "virtio,mmio");
        b_end(&b);
    }

    b_begin(&b, "plic@c000000");
    b_prop_u32(&b, "riscv,ndev", 95);
    b_prop_reg64(&b, UINT64_C(0x0c000000), UINT64_C(0x600000));
    b_prop_cells(&b, "interrupts-extended", plic_irq_ext, 16);
    b_prop_raw(&b, "compatible", plic_compat, sizeof(plic_compat));
    b_prop_u32(&b, "#address-cells", 0);
    b_prop_u32(&b, "#interrupt-cells", 1);
    b_end(&b);

    b_end(&b); /* soc */
    b_end(&b); /* / */

    sz = b_finish(&b, blob, sizeof(blob));
    EXPECT_TRUE(sz > 0);
    EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob, sz, &mmap, &plat));
    EXPECT_TRUE(plat.has_uart && plat.has_plic && plat.rtc.present);
    EXPECT_TRUE(strcmp(plat.model, "riscv-virtio,qemu") == 0);
    EXPECT_TRUE(plat.timebase_hz == 10000000U);
    EXPECT_TRUE(plat.uart.kind == UART_KIND_NS16550A);
    EXPECT_TRUE(plat.uart.base == UINT64_C(0x10000000));
    EXPECT_TRUE(plat.uart.irq_source == 10U);
    EXPECT_TRUE(plat.virtio_slot_count == 8U);
    for (size_t i = 0; i < 8U; ++i) {
        EXPECT_TRUE(plat.virtio_slots[i].base == UINT64_C(0x10001000) + i * 0x1000U);
        EXPECT_TRUE(plat.virtio_slots[i].irq_source == (uint32_t)(i + 1U));
    }
    EXPECT_TRUE(plat.plic.hart_s_contexts[0] == 1);
    EXPECT_TRUE(plat.plic.hart_s_contexts[1] == 3);
    EXPECT_TRUE(plat.plic.hart_s_contexts[2] == 5);
    EXPECT_TRUE(plat.plic.hart_s_contexts[3] == 7);

    EXPECT_TRUE(plat.pcie.present);
    EXPECT_TRUE(plat.pcie.ecam_base == UINT64_C(0x30000000));
    EXPECT_TRUE(plat.pcie.ecam_size == UINT64_C(0x10000000));
    EXPECT_TRUE(plat.pcie.mmio32_base == UINT64_C(0x40000000));
    EXPECT_TRUE(plat.pcie.mmio32_size == UINT64_C(0x40000000));
    EXPECT_TRUE(plat.pcie.bus_start == 0U && plat.pcie.bus_end == 0xffU);
    EXPECT_TRUE(plat.pcie.intx_irqs[0] == 32U && plat.pcie.intx_irqs[1] == 33U);
    EXPECT_TRUE(plat.pcie.intx_irqs[2] == 34U && plat.pcie.intx_irqs[3] == 35U);

    /* Apply for boot hart 2 -> context 5! */
    EXPECT_TRUE(platform_info_apply_fdt(&plat, 2U));
    info = platform_info();
    EXPECT_TRUE(info->from_fdt);
    EXPECT_TRUE(info->plic.supervisor_context == 5U);
    EXPECT_TRUE(info->plic.enable_word_base == UINT64_C(0x0c002280));
    EXPECT_TRUE(info->plic.enable_page_base == UINT64_C(0x0c002000));
    EXPECT_TRUE(info->plic.context_page_base == UINT64_C(0x0c205000));
    EXPECT_TRUE(info->plic.source_count == 95U);
    EXPECT_TRUE(info->plic.target_hart_id == 2U);
    EXPECT_TRUE(info->device_irq_mask == (UINT64_C(0x000001fe) | (UINT64_C(0xf) << 32)));
    EXPECT_TRUE(platform_pcie_info()->present);
    EXPECT_TRUE(info->sv39_cpu_count == 4U);

    platform_info_reset_defaults();
    return true;
}

bool test_platform_parses_sifive_u_topology(void)
{
    static _Alignas(8) uint8_t blob[TEST_BLOB_CAPACITY];
    struct dtb_builder b;
    struct fdt_memory_map mmap;
    struct fdt_platform_info plat;
    const struct platform_info *info;
    size_t sz;
    /* E51 cpu@0 has M-ext only (ctx 0); U54 cpu@1..3 have M+S (S at ctx 2, 4, 6). */
    static const uint32_t plic_irq_ext[14] = {
        6, 11,
        5, 11, 5, 9,
        4, 11, 4, 9,
        3, 11, 3, 9,
    };
    static const char plic_compat[] = "sifive,plic-1.0.0\0riscv,plic0";

    b_init(&b);
    b_begin(&b, "");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_str(&b, "model", "SiFive HiFive Unleashed A00");
    b_prop_str(&b, "compatible", "sifive,hifive-unleashed-a00");

    /* Place /chosen and /aliases with alias:baud syntax. */
    b_begin(&b, "chosen");
    b_prop_str(&b, "stdout-path", "serial0:115200n8");
    b_end(&b);

    b_begin(&b, "aliases");
    b_prop_str(&b, "serial0", "/soc/serial@10010000");
    b_end(&b);

    b_begin(&b, "cpus");
    b_prop_u32(&b, "#address-cells", 1);
    b_prop_u32(&b, "#size-cells", 0);
    b_prop_u32(&b, "timebase-frequency", 1000000U);
    add_cpu(&b, "cpu@0", 0, NULL, 6);
    add_cpu(&b, "cpu@1", 1, "riscv,sv48", 5);
    add_cpu(&b, "cpu@2", 2, "riscv,sv48", 4);
    add_cpu(&b, "cpu@3", 3, "riscv,sv48", 3);
    b_end(&b);

    b_begin(&b, "memory@80000000");
    b_prop_str(&b, "device_type", "memory");
    b_prop_reg64(&b, UINT64_C(0x80000000), UINT64_C(0x8000000));
    b_end(&b);

    b_begin(&b, "soc");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_str(&b, "compatible", "simple-bus");
    b_prop_raw(&b, "ranges", NULL, 0);

    /* Put serial@10011000 FIRST to prove stdout-path alias selects serial@10010000! */
    b_begin(&b, "serial@10011000");
    b_prop_u32(&b, "interrupts", 5);
    b_prop_reg64(&b, UINT64_C(0x10011000), UINT64_C(0x1000));
    b_prop_str(&b, "compatible", "sifive,uart0");
    b_end(&b);

    b_begin(&b, "serial@10010000");
    b_prop_u32(&b, "interrupts", 4);
    b_prop_reg64(&b, UINT64_C(0x10010000), UINT64_C(0x1000));
    b_prop_str(&b, "compatible", "sifive,uart0");
    b_end(&b);

    /* NOR flash spi@10040000 (IRQ 51) must NOT be selected as SD/MMC SPI;
     * SD/MMC spi@10050000 (IRQ 6, child mmc-spi-slot CS 0) MUST be selected! */
    b_begin(&b, "spi@10040000");
    b_prop_str(&b, "compatible", "sifive,spi0");
    b_prop_reg64(&b, UINT64_C(0x10040000), UINT64_C(0x1000));
    b_prop_u32(&b, "interrupts", 51);
    b_prop_u32(&b, "#address-cells", 1);
    b_prop_u32(&b, "#size-cells", 0);
    b_begin(&b, "flash@0");
    b_prop_str(&b, "compatible", "jedec,spi-nor");
    b_prop_u32(&b, "reg", 0);
    b_end(&b);
    b_end(&b);

    b_begin(&b, "spi@10050000");
    b_prop_str(&b, "compatible", "sifive,spi0");
    b_prop_reg64(&b, UINT64_C(0x10050000), UINT64_C(0x1000));
    b_prop_u32(&b, "interrupts", 6);
    b_prop_u32(&b, "#address-cells", 1);
    b_prop_u32(&b, "#size-cells", 0);
    b_begin(&b, "mmc@0");
    b_prop_str(&b, "compatible", "mmc-spi-slot");
    b_prop_u32(&b, "reg", 0);
    b_end(&b);
    b_end(&b);

    /* Cadence GEM ethernet@10090000 (two reg tuples, IRQ 53, local-mac-address before compatible). */
    {
        static const uint8_t gem_mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
        static const uint32_t gem_reg[8] = {
            0U, 0x10090000U, 0U, 0x2000U,
            0U, 0x100a0000U, 0U, 0x1000U,
        };

        b_begin(&b, "ethernet@10090000");
        b_prop_u32(&b, "#size-cells", 0);
        b_prop_u32(&b, "#address-cells", 1);
        b_prop_raw(&b, "local-mac-address", gem_mac, 6);
        b_prop_u32(&b, "interrupts", 53);
        b_prop_cells(&b, "reg", gem_reg, 8);
        b_prop_str(&b, "compatible", "sifive,fu540-c000-gem");
        b_begin(&b, "ethernet-phy@0");
        b_prop_u32(&b, "reg", 0);
        b_end(&b);
        b_end(&b);
    }

    b_begin(&b, "interrupt-controller@c000000");
    b_prop_u32(&b, "riscv,ndev", 53);
    b_prop_reg64(&b, UINT64_C(0x0c000000), UINT64_C(0x4000000));
    b_prop_cells(&b, "interrupts-extended", plic_irq_ext, 14);
    b_prop_raw(&b, "compatible", plic_compat, sizeof(plic_compat));
    b_prop_u32(&b, "#interrupt-cells", 1);
    b_end(&b);

    b_end(&b); /* soc */
    b_end(&b); /* / */

    sz = b_finish(&b, blob, sizeof(blob));
    EXPECT_TRUE(sz > 0);
    EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob, sz, &mmap, &plat));
    EXPECT_TRUE(plat.has_uart && plat.has_plic);
    EXPECT_TRUE(plat.uart.kind == UART_KIND_SIFIVE);
    EXPECT_TRUE(plat.uart.base == UINT64_C(0x10010000));
    EXPECT_TRUE(plat.uart.irq_source == 4U);
    EXPECT_TRUE(plat.uart.reg_io_width == 4U);
    EXPECT_TRUE(plat.virtio_slot_count == 0U);
    EXPECT_TRUE(plat.plic.hart_s_contexts[0] == -1);
    EXPECT_TRUE(plat.plic.hart_s_contexts[1] == 2);
    EXPECT_TRUE(plat.plic.hart_s_contexts[2] == 4);
    EXPECT_TRUE(plat.plic.hart_s_contexts[3] == 6);

    /* Booting on E51 hart 0 (no S-mode context) must be rejected explicitly. */
    EXPECT_TRUE(!platform_info_apply_fdt(&plat, 0U));

    /* Booting on U54 hart 1 succeeds with context 2, 1 MHz timebase, and 3 Sv39 harts. */
    EXPECT_TRUE(platform_info_apply_fdt(&plat, 1U));
    info = platform_info();
    EXPECT_TRUE(info->uart.page_base == UINT64_C(0x10010000));
    EXPECT_TRUE(info->uart.irq_source == 4U);
    EXPECT_TRUE(info->uart.kind == UART_KIND_SIFIVE);
    EXPECT_TRUE(info->plic.supervisor_context == 2U);
    EXPECT_TRUE(info->plic.enable_word_base == UINT64_C(0x0c002100));
    EXPECT_TRUE(info->plic.context_page_base == UINT64_C(0x0c202000));
    EXPECT_TRUE(info->plic.source_count == 53U);
    EXPECT_TRUE(info->plic.target_hart_id == 1U);
    EXPECT_TRUE(info->virtio_slot_count == 0U);
    EXPECT_TRUE(info->spi.present);
    EXPECT_TRUE(info->spi.base == UINT64_C(0x10050000));
    EXPECT_TRUE(info->spi.size == UINT64_C(0x1000));
    EXPECT_TRUE(info->spi.irq_source == 6U && info->spi.chip_select == 0U);
    EXPECT_TRUE(info->gem.present);
    EXPECT_TRUE(info->gem.base == UINT64_C(0x10090000));
    EXPECT_TRUE(info->gem.size == UINT64_C(0x2000));
    EXPECT_TRUE(info->gem.irq_source == 53U && info->gem.has_mac);
    EXPECT_TRUE(info->gem.mac[0] == 0x52U && info->gem.mac[5] == 0x56U);
    EXPECT_TRUE(info->device_irq_mask == ((UINT64_C(1) << 6) | (UINT64_C(1) << 53)));
    EXPECT_TRUE(info->sv39_cpu_count == 3U);
    EXPECT_TRUE(info->sv39_hart_ids[0] == 1U);
    EXPECT_TRUE(info->sv39_hart_ids[1] == 2U);
    EXPECT_TRUE(info->sv39_hart_ids[2] == 3U);
    EXPECT_TRUE(platform_plic_hart_count() == 3U);
    EXPECT_TRUE(platform_plic_hart_context(0U)->hart_id == 1U);
    EXPECT_TRUE(platform_plic_hart_context(0U)->supervisor_context == 2U);
    EXPECT_TRUE(platform_plic_hart_context(1U)->hart_id == 2U);
    EXPECT_TRUE(platform_plic_hart_context(1U)->supervisor_context == 4U);
    EXPECT_TRUE(platform_plic_hart_context(1U)->context_page_base == UINT64_C(0x0c204000));
    EXPECT_TRUE(platform_plic_hart_context(2U)->hart_id == 3U);
    EXPECT_TRUE(platform_plic_hart_context(2U)->supervisor_context == 6U);
    EXPECT_TRUE(platform_plic_hart_context(2U)->context_page_base == UINT64_C(0x0c206000));
    EXPECT_TRUE(platform_plic_hart_index_for_hart_id(1U) == 0U);
    EXPECT_TRUE(platform_plic_hart_index_for_hart_id(3U) == 2U);
    EXPECT_TRUE(platform_plic_hart_index_for_hart_id(0U) == SIZE_MAX);
    EXPECT_TRUE(platform_ticks_to_ns(1000U) == UINT64_C(1000000));
    EXPECT_TRUE(platform_ns_to_ticks_ceil(1001U) == 2U);
    EXPECT_TRUE(platform_ns_to_ticks_ceil(1000U) == 1U);

    platform_info_reset_defaults();
    return true;
}

bool test_platform_parses_dw_apb_uart_and_console_config_pack(void)
{
    static _Alignas(8) uint8_t blob[TEST_BLOB_CAPACITY];
    struct dtb_builder b;
    struct fdt_memory_map mmap;
    struct fdt_platform_info plat;
    struct platform_console_config cfg;
    uint64_t w1 = 0;
    uint64_t w2 = 0;
    size_t sz;
    static const uint32_t plic_irq_ext[4] = {10, 11, 10, 9};

    b_init(&b);
    b_begin(&b, "");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_str(&b, "model", "StarFive VisionFive 2");

    b_begin(&b, "memory@40000000");
    b_prop_str(&b, "device_type", "memory");
    b_prop_reg64(&b, UINT64_C(0x40000000), UINT64_C(0x40000000));
    b_end(&b);

    b_begin(&b, "cpus");
    b_prop_u32(&b, "#address-cells", 1);
    b_prop_u32(&b, "timebase-frequency", 4000000U);
    add_cpu(&b, "cpu@1", 1, "riscv,sv39", 10);
    b_end(&b);

    b_begin(&b, "soc");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_raw(&b, "ranges", NULL, 0);

    /* Disabled parent bus must propagate disabled status to child devices. */
    b_begin(&b, "disabled-bus");
    b_prop_str(&b, "status", "disabled");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_raw(&b, "ranges", NULL, 0);
    b_begin(&b, "serial@12340000");
    b_prop_str(&b, "compatible", "ns16550a");
    b_prop_reg64(&b, UINT64_C(0x12340000), UINT64_C(0x100));
    b_prop_u32(&b, "interrupts", 15);
    b_end(&b);
    b_end(&b);

    /* Real JH7110 64 KiB UART reg aperture with reg-shift=2, reg-io-width=4, IRQ 32. */
    b_begin(&b, "serial@10000000");
    b_prop_str(&b, "compatible", "snps,dw-apb-uart");
    b_prop_reg64(&b, UINT64_C(0x10000000), UINT64_C(0x10000));
    b_prop_u32(&b, "interrupts", 32);
    b_prop_u32(&b, "reg-shift", 2);
    b_prop_u32(&b, "reg-io-width", 4);
    b_end(&b);

    b_begin(&b, "plic@c000000");
    b_prop_str(&b, "compatible", "sifive,plic-1.0.0");
    b_prop_reg64(&b, UINT64_C(0x0c000000), UINT64_C(0x4000000));
    b_prop_u32(&b, "riscv,ndev", 136);
    b_prop_cells(&b, "interrupts-extended", plic_irq_ext, 4);
    b_end(&b);

    b_end(&b); /* soc */

    /* Place /chosen and >12 /aliases AFTER /soc to prove order independence & alias capacity. */
    b_begin(&b, "chosen");
    b_prop_str(&b, "stdout-path", "serial0:115200n8");
    b_end(&b);

    b_begin(&b, "aliases");
    for (int i = 0; i < 12; ++i) {
        char an[16];

        snprintf(an, sizeof(an), "i2c%d", i);
        b_prop_str(&b, an, "/soc/i2c@0");
    }
    b_prop_str(&b, "serial0", "/soc/serial@10000000");
    b_end(&b);

    b_end(&b);

    sz = b_finish(&b, blob, sizeof(blob));
    EXPECT_TRUE(sz > 0);
    EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob, sz, &mmap, &plat));
    EXPECT_TRUE(platform_info_apply_fdt(&plat, 1U));
    EXPECT_TRUE(platform_uart_kind() == UART_KIND_DW_APB);
    EXPECT_TRUE(platform_uart_reg_shift() == 2U);
    EXPECT_TRUE(platform_uart_reg_io_width() == 4U);
    EXPECT_TRUE(platform_uart_irq_source() == 32U);
    EXPECT_TRUE(platform_plic_source_count() == 136U);
    EXPECT_TRUE(platform_ticks_to_ns(4U) == 1000U);
    EXPECT_TRUE(platform_ns_to_ticks_ceil(251U) == 2U);
    EXPECT_TRUE(platform_ticks_to_ns(UINT64_MAX) == UINT64_MAX);
    EXPECT_TRUE(platform_ns_to_ticks_ceil(UINT64_MAX) == (UINT64_MAX / 250U) + 1U);

    /* Pack/unpack console descriptor round-trip and negative validation. */
    platform_pack_console_config(&platform_info()->uart, &w1, &w2);
    EXPECT_TRUE(platform_unpack_console_config(w1, w2, &cfg));
    EXPECT_TRUE(cfg.physical_base == UINT64_C(0x10000000));
    EXPECT_TRUE(cfg.mapped_length == 4096U);
    EXPECT_TRUE(cfg.irq_source == 32U);
    EXPECT_TRUE(cfg.uart_kind == UART_KIND_DW_APB);
    EXPECT_TRUE(cfg.reg_shift == 2U);
    EXPECT_TRUE(cfg.reg_io_width == 4U);
    EXPECT_TRUE(cfg.page_offset == 0U);

    /* Zeroed legacy words unpack to v0.1 defaults. */
    EXPECT_TRUE(platform_unpack_console_config(0U, 0U, &cfg));
    EXPECT_TRUE(cfg.physical_base == UINT64_C(0x10000000));
    EXPECT_TRUE(cfg.irq_source == 10U);
    EXPECT_TRUE(cfg.uart_kind == UART_KIND_NS16550A);

    /* Negative console config unpack checks: unaligned base, bogus kind, out-of-page offset. */
    EXPECT_TRUE(!platform_unpack_console_config(w1 + 1U, w2, &cfg));
    EXPECT_TRUE(!platform_unpack_console_config(w1, w2 | (UINT64_C(0x7f) << 16), &cfg));
    {
        uint64_t bad_w1 = 0;
        uint64_t bad_w2 = 0;

        console_config_pack(
            UINT64_C(0x10000000), 4096U, 32U, UART_KIND_DW_APB, 2U, 4U, 0xff0U,
            &bad_w1, &bad_w2
        );
        EXPECT_TRUE(!platform_unpack_console_config(bad_w1, bad_w2, &cfg));
    }

    /* Negative apply_fdt checks: cpu_count OOB, zero page_base, UART overrun, MMIO overlap, ndev. */
    {
        struct fdt_platform_info bad = plat;

        bad.cpu_count = FDT_MAX_CPUS + 1U;
        EXPECT_TRUE(!platform_info_apply_fdt(&bad, 1U));

        bad = plat;
        bad.uart.base = 0x100U; /* page_base == 0 */
        EXPECT_TRUE(!platform_info_apply_fdt(&bad, 1U));

        bad = plat;
        bad.uart.base = UINT64_C(0x10000ff8);
        bad.uart.size = 0x100U;
        EXPECT_TRUE(!platform_info_apply_fdt(&bad, 1U));

        bad = plat;
        bad.uart.base = UINT64_C(0x0c000000); /* overlaps PLIC */
        EXPECT_TRUE(!platform_info_apply_fdt(&bad, 1U));

        bad = plat;
        bad.virtio_slot_count = 2U;
        bad.virtio_slots[0] = (struct fdt_virtio_slot){UINT64_C(0x10010000), 0x1000U, 1U, 0U};
        bad.virtio_slots[1] = (struct fdt_virtio_slot){UINT64_C(0x10010000), 0x1000U, 2U, 0U};
        EXPECT_TRUE(!platform_info_apply_fdt(&bad, 1U));

        bad = plat;
        bad.plic.ndev = 31U; /* < uart.irq_source (32) */
        EXPECT_TRUE(!platform_info_apply_fdt(&bad, 1U));

        bad = plat;
        bad.timebase_hz = 100U; /* below 1 kHz */
        EXPECT_TRUE(!platform_info_apply_fdt(&bad, 1U));
    }

    /* ADR-0263 physical SoC scaling: 18-CPU FDT (clamped to 16), 6 UARTs selecting serial5,
     * and PLIC riscv,ndev = 300 clamped to 255 with high UART IRQ 186 (enable word 5). */
    {
        struct dtb_builder b2;
        uint8_t blob2[8192];
        struct fdt_memory_map m2;
        struct fdt_platform_info p2;
        uint32_t ie2[18 * 4];
        size_t sz2;

        b_init(&b2);
        b_begin(&b2, "");
        b_prop_u32(&b2, "#address-cells", 2);
        b_prop_u32(&b2, "#size-cells", 2);
        b_prop_str(&b2, "model", "Physical 16-Core High-IRQ SoC");
        b_prop_str(&b2, "compatible", "micros,physical-soc");

        b_begin(&b2, "memory@80000000");
        b_prop_str(&b2, "device_type", "memory");
        b_prop_reg64(&b2, UINT64_C(0x80000000), UINT64_C(0x100000000));
        b_end(&b2);

        b_begin(&b2, "cpus");
        b_prop_u32(&b2, "#address-cells", 1);
        b_prop_u32(&b2, "timebase-frequency", 1000000U);
        for (uint32_t c = 0; c < 18U; ++c) {
            char cname[16];
            snprintf(cname, sizeof(cname), "cpu@%u", c);
            b_begin(&b2, cname);
            b_prop_str(&b2, "device_type", "cpu");
            b_prop_u32(&b2, "reg", c);
            b_prop_str(&b2, "mmu-type", "riscv,sv39");
            b_begin(&b2, "interrupt-controller");
            b_prop_str(&b2, "compatible", "riscv,cpu-intc");
            b_prop_u32(&b2, "phandle", 100U + c);
            b_end(&b2);
            b_end(&b2);
            ie2[c * 4U + 0U] = 100U + c;
            ie2[c * 4U + 1U] = 11U;
            ie2[c * 4U + 2U] = 100U + c;
            ie2[c * 4U + 3U] = 9U;
        }
        b_end(&b2);

        b_begin(&b2, "soc");
        b_prop_u32(&b2, "#address-cells", 2);
        b_prop_u32(&b2, "#size-cells", 2);
        b_prop_raw(&b2, "ranges", NULL, 0);

        b_begin(&b2, "plic@c000000");
        b_prop_str(&b2, "compatible", "sifive,plic-1.0.0");
        b_prop_reg64(&b2, UINT64_C(0x0c000000), UINT64_C(0x04000000));
        b_prop_u32(&b2, "riscv,ndev", 300U);
        b_prop_cells(&b2, "interrupts-extended", ie2, 18U * 4U);
        b_end(&b2);

        for (uint32_t u = 0; u < 6U; ++u) {
            char uname[32];
            uint64_t ubase = UINT64_C(0x10000000) + (uint64_t)u * UINT64_C(0x10000);
            snprintf(uname, sizeof(uname), "serial@%llx", (unsigned long long)ubase);
            b_begin(&b2, uname);
            b_prop_str(&b2, "compatible", "ns16550a");
            b_prop_reg64(&b2, ubase, UINT64_C(0x1000));
            b_prop_u32(&b2, "reg-shift", 2U);
            b_prop_u32(&b2, "reg-io-width", 4U);
            b_prop_u32(&b2, "interrupts", 181U + u);
            b_end(&b2);
        }
        b_end(&b2);

        b_begin(&b2, "chosen");
        b_prop_str(&b2, "stdout-path", "serial5:115200n8");
        b_end(&b2);
        b_begin(&b2, "aliases");
        b_prop_str(&b2, "serial5", "/soc/serial@10050000");
        b_end(&b2);
        b_end(&b2);

        sz2 = b_finish(&b2, blob2, sizeof(blob2));
        EXPECT_TRUE(sz2 > 0);
        EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob2, sz2, &m2, &p2));
        EXPECT_TRUE(p2.cpu_count == FDT_MAX_CPUS && p2.cpu_count == 16U);
        EXPECT_TRUE(platform_info_apply_fdt(&p2, 15U));
        EXPECT_TRUE(platform_uart_physical_base() == UINT64_C(0x10050000));
        EXPECT_TRUE(platform_uart_irq_source() == 186U);
        EXPECT_TRUE(platform_plic_source_count() == 255U);
        EXPECT_TRUE(platform_info()->plic.supervisor_context == 31U);
        EXPECT_TRUE(platform_plic_hart_count() == 16U);
        EXPECT_TRUE(platform_plic_hart_context(0U)->hart_id == 15U);
        EXPECT_TRUE(platform_plic_hart_context(0U)->supervisor_context == 31U);
        EXPECT_TRUE(platform_plic_hart_index_for_hart_id(15U) == 0U);
        EXPECT_TRUE(platform_plic_hart_index_for_hart_id(0U) == 1U);
        EXPECT_TRUE(platform_plic_hart_context(1U)->supervisor_context == 1U);

        /* Duplicate S-mode PLIC context across two harts must be rejected. */
        {
            struct fdt_platform_info dup = p2;

            dup.plic.hart_s_contexts[0] = dup.plic.hart_s_contexts[1];
            EXPECT_TRUE(!platform_info_apply_fdt(&dup, 15U));
        }
        /* Duplicate boot_hart_id must be rejected even if its s_ctx is distinct or -1. */
        {
            struct fdt_platform_info dup_boot = p2;

            dup_boot.cpu_hart_ids[0] = 15U;
            dup_boot.plic.hart_s_contexts[0] = -1;
            EXPECT_TRUE(!platform_info_apply_fdt(&dup_boot, 15U));
        }
        /* Out-of-spec context ID whose enable offset aliases PLIC_CONTEXT_OFFSET must be rejected. */
        {
            struct fdt_platform_info huge_ctx = p2;

            huge_ctx.plic.size = UINT64_C(0x05000000);
            huge_ctx.plic.hart_s_contexts[0] = 16320;
            EXPECT_TRUE(!platform_info_apply_fdt(&huge_ctx, 15U));
        }
        /* Context >= 32 spans a distinct second enable page cleanly. */
        {
            struct fdt_platform_info two_en = p2;

            two_en.plic.hart_s_contexts[0] = 33;
            EXPECT_TRUE(platform_info_apply_fdt(&two_en, 15U));
            EXPECT_TRUE(platform_plic_hart_context(0U)->enable_page_base
                        == UINT64_C(0x0c002000));
            EXPECT_TRUE(platform_plic_hart_context(1U)->enable_page_base
                        == UINT64_C(0x0c003000));
        }
    }

    platform_info_reset_defaults();
    EXPECT_TRUE(platform_plic_hart_count() == 1U);
    EXPECT_TRUE(platform_plic_hart_context(0U)->hart_id == 0U);
    return true;
}

bool test_platform_bus_hardening_and_edge_cases(void)
{
    static _Alignas(8) uint8_t blob[TEST_BLOB_CAPACITY];
    struct dtb_builder b;
    struct fdt_memory_map mmap;
    struct fdt_platform_info plat;
    size_t sz;
    static const uint32_t plic_irq_ext[4] = {8, 11, 8, 9};

    /* 1. PCIe host bridge under a #size-cells=<1> parent bus (node has #size-cells=<2>)
     *    with a child root-port node carrying its own ranges/bus-range/interrupt-map,
     *    plus out-of-range (257) and UART-conflicting (10) IRQs sanitized to 0! */
    {
        static const uint32_t pci_ranges[7] = {
            0x02000000U, 0U, 0x40000000U, 0U, 0x40000000U, 0U, 0x10000000U,
        };
        static const uint32_t child_ranges[7] = {
            0x02000000U, 0U, 0x50000000U, 0U, 0x50000000U, 0U, 0x01000000U,
        };
        static const uint32_t pci_imap_mask[4] = {0x1800U, 0U, 0U, 0x7U};
        static const uint32_t pci_imap[24] = {
            0x0000U, 0U, 0U, 1U, 9U, 32U,
            0x0000U, 0U, 0U, 2U, 9U, 257U, /* out of range -> sanitized to 0 */
            0x0000U, 0U, 0U, 3U, 9U, 10U,  /* UART conflict -> sanitized to 0 */
            0x0000U, 0U, 0U, 4U, 9U, 35U,
        };
        static const uint32_t child_imap[24] = {
            0x0000U, 0U, 0U, 1U, 9U, 40U,
            0x0000U, 0U, 0U, 2U, 9U, 41U,
            0x0000U, 0U, 0U, 3U, 9U, 42U,
            0x0000U, 0U, 0U, 4U, 9U, 43U,
        };
        static const uint32_t pci_bus_range[2] = {0U, 0x1fU};
        static const uint32_t child_bus_range[2] = {1U, 2U};
        static const uint32_t pci_reg3[3] = {0U, 0x30000000U, 0x10000000U};
        static const uint32_t uart_reg3[3] = {0U, 0x10000000U, 0x1000U};
        static const uint32_t plic_reg3[3] = {0U, 0x0c000000U, 0x00600000U};

        b_init(&b);
        b_begin(&b, "");
        b_prop_u32(&b, "#address-cells", 2);
        b_prop_u32(&b, "#size-cells", 2);
        b_begin(&b, "memory@80000000");
        b_prop_str(&b, "device_type", "memory");
        b_prop_reg64(&b, UINT64_C(0x80000000), UINT64_C(0x10000000));
        b_end(&b);
        b_begin(&b, "cpus");
        b_prop_u32(&b, "#address-cells", 1);
        b_prop_u32(&b, "timebase-frequency", 10000000U);
        add_cpu(&b, "cpu@0", 0, "riscv,sv39", 8);
        b_end(&b);
        b_begin(&b, "soc");
        b_prop_u32(&b, "#address-cells", 2);
        b_prop_u32(&b, "#size-cells", 1); /* parent #size-cells=1 != PCIe #size-cells=2! */
        b_prop_raw(&b, "ranges", NULL, 0);

        b_begin(&b, "pci@30000000");
        b_prop_u32(&b, "#address-cells", 3);
        b_prop_u32(&b, "#size-cells", 2);
        b_prop_cells(&b, "interrupt-map-mask", pci_imap_mask, 4);
        b_prop_cells(&b, "interrupt-map", pci_imap, 24);
        b_prop_cells(&b, "ranges", pci_ranges, 7);
        b_prop_cells(&b, "reg", pci_reg3, 3);
        b_prop_cells(&b, "bus-range", pci_bus_range, 2);
        b_prop_str(&b, "compatible", "pci-host-ecam-generic");
        /* Child root-port node must NOT clobber parent's ranges/bus-range/interrupt-map! */
        b_begin(&b, "pcie@0,0");
        b_prop_cells(&b, "ranges", child_ranges, 7);
        b_prop_cells(&b, "bus-range", child_bus_range, 2);
        b_prop_cells(&b, "interrupt-map", child_imap, 24);
        b_end(&b);
        b_end(&b);

        b_begin(&b, "serial@10000000");
        b_prop_str(&b, "compatible", "ns16550a");
        b_prop_cells(&b, "reg", uart_reg3, 3);
        b_prop_u32(&b, "interrupts", 10);
        b_end(&b);

        b_begin(&b, "plic@c000000");
        b_prop_str(&b, "compatible", "sifive,plic-1.0.0");
        b_prop_cells(&b, "reg", plic_reg3, 3);
        b_prop_u32(&b, "riscv,ndev", 95);
        b_prop_cells(&b, "interrupts-extended", plic_irq_ext, 4);
        b_end(&b);

        b_end(&b); /* soc */
        b_end(&b); /* / */

        sz = b_finish(&b, blob, sizeof(blob));
        EXPECT_TRUE(sz > 0);
        EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob, sz, &mmap, &plat));
        EXPECT_TRUE(plat.pcie.present);
        EXPECT_TRUE(plat.pcie.mmio32_base == UINT64_C(0x40000000));
        EXPECT_TRUE(plat.pcie.mmio32_size == UINT64_C(0x10000000));
        EXPECT_TRUE(plat.pcie.bus_start == 0U && plat.pcie.bus_end == 0x1fU);

        EXPECT_TRUE(platform_info_apply_fdt(&plat, 0U));
        EXPECT_TRUE(platform_pcie_info()->present);
        EXPECT_TRUE(platform_pcie_info()->intx_irqs[0] == 32U);
        EXPECT_TRUE(platform_pcie_info()->intx_irqs[1] == 0U); /* 257 sanitized! */
        EXPECT_TRUE(platform_pcie_info()->intx_irqs[2] == 0U); /* UART 10 sanitized! */
        EXPECT_TRUE(platform_pcie_info()->intx_irqs[3] == 35U);
        EXPECT_TRUE(platform_device_irq_mask() == ((UINT64_C(1) << 32) | (UINT64_C(1) << 35)));

        /* Runtime exclusion against kernel/RAM drops overlapping PCIe bus and clears its IRQs. */
        platform_info_exclude_bus_range(UINT64_C(0x40000000), UINT64_C(0x1000));
        EXPECT_TRUE(!platform_pcie_info()->present);
        EXPECT_TRUE(platform_device_irq_mask() == 0U);
    }

    /* 2. PCIe/SPI/GEM overlapping FDT memory or reserved-memory MUST be dropped in fdt_parse_platform! */
    {
        static const uint32_t bad_pci_ranges[7] = {
            0x02000000U, 0U, 0x80000000U, 0U, 0x80000000U, 0U, 0x10000000U, /* overlaps RAM! */
        };

        b_init(&b);
        b_begin(&b, "");
        b_prop_u32(&b, "#address-cells", 2);
        b_prop_u32(&b, "#size-cells", 2);
        b_begin(&b, "memory@80000000");
        b_prop_str(&b, "device_type", "memory");
        b_prop_reg64(&b, UINT64_C(0x80000000), UINT64_C(0x10000000));
        b_end(&b);
        b_begin(&b, "reserved-memory");
        b_prop_u32(&b, "#address-cells", 2);
        b_prop_u32(&b, "#size-cells", 2);
        b_prop_raw(&b, "ranges", NULL, 0);
        b_begin(&b, "fw@10050000");
        b_prop_reg64(&b, UINT64_C(0x10050000), UINT64_C(0x1000));
        b_end(&b);
        b_end(&b);
        b_begin(&b, "cpus");
        b_prop_u32(&b, "#address-cells", 1);
        b_prop_u32(&b, "timebase-frequency", 10000000U);
        add_cpu(&b, "cpu@0", 0, "riscv,sv39", 8);
        b_end(&b);
        b_begin(&b, "soc");
        b_prop_u32(&b, "#address-cells", 2);
        b_prop_u32(&b, "#size-cells", 2);
        b_prop_raw(&b, "ranges", NULL, 0);

        b_begin(&b, "pci@30000000");
        b_prop_u32(&b, "#address-cells", 3);
        b_prop_u32(&b, "#size-cells", 2);
        b_prop_cells(&b, "ranges", bad_pci_ranges, 7);
        b_prop_reg64(&b, UINT64_C(0x30000000), UINT64_C(0x10000000));
        b_prop_str(&b, "compatible", "pci-host-ecam-generic");
        b_end(&b);

        /* SPI overlapping reserved-memory fw@10050000 must be dropped! */
        b_begin(&b, "spi@10050000");
        b_prop_str(&b, "compatible", "sifive,spi0");
        b_prop_reg64(&b, UINT64_C(0x10050000), UINT64_C(0x1000));
        b_prop_u32(&b, "interrupts", 6);
        b_prop_u32(&b, "#address-cells", 1);
        b_prop_u32(&b, "#size-cells", 0);
        b_begin(&b, "mmc@0");
        b_prop_str(&b, "compatible", "mmc-spi-slot");
        b_prop_u32(&b, "reg", 0);
        b_end(&b);
        b_end(&b);

        /* GEM overlapping RAM 0x80010000 must be dropped! */
        b_begin(&b, "ethernet@80010000");
        b_prop_str(&b, "compatible", "cdns,macb");
        b_prop_reg64(&b, UINT64_C(0x80010000), UINT64_C(0x2000));
        b_prop_u32(&b, "interrupts", 53);
        b_end(&b);

        b_begin(&b, "serial@10000000");
        b_prop_str(&b, "compatible", "ns16550a");
        b_prop_reg64(&b, UINT64_C(0x10000000), UINT64_C(0x1000));
        b_prop_u32(&b, "interrupts", 10);
        b_end(&b);

        b_begin(&b, "plic@c000000");
        b_prop_str(&b, "compatible", "sifive,plic-1.0.0");
        b_prop_reg64(&b, UINT64_C(0x0c000000), UINT64_C(0x00600000));
        b_prop_u32(&b, "riscv,ndev", 95);
        b_prop_cells(&b, "interrupts-extended", plic_irq_ext, 4);
        b_end(&b);

        b_end(&b); /* soc */
        b_end(&b); /* / */

        sz = b_finish(&b, blob, sizeof(blob));
        EXPECT_TRUE(sz > 0);
        EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob, sz, &mmap, &plat));
        EXPECT_TRUE(!plat.pcie.present);
        EXPECT_TRUE(!plat.spi.present);
        EXPECT_TRUE(!plat.gem.present);
    }

    platform_info_reset_defaults();
    return true;
}

bool test_platform_parses_sv48_and_zicbom(void)
{
    static struct dtb_builder b;
    static uint8_t blob[TEST_BLOB_CAPACITY];
    struct fdt_memory_map mmap;
    struct fdt_platform_info plat;
    static const uint32_t plic_irq_ext[8] = {10, 11, 10, 9, 20, 11, 20, 9};
    size_t sz;

    /* 1. Uniform 2-hart Sv48 + Zicbom (cbom_block_size = 64 via riscv,isa and isa-extensions). */
    b_init(&b);
    b_begin(&b, "");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_begin(&b, "memory@80000000");
    b_prop_str(&b, "device_type", "memory");
    b_prop_reg64(&b, UINT64_C(0x80000000), UINT64_C(0x10000000));
    b_end(&b);
    b_begin(&b, "cpus");
    b_prop_u32(&b, "#address-cells", 1);
    b_prop_u32(&b, "timebase-frequency", 10000000U);

    b_begin(&b, "cpu@0");
    b_prop_str(&b, "device_type", "cpu");
    b_prop_u32(&b, "reg", 0);
    b_prop_str(&b, "status", "okay");
    b_prop_str(&b, "mmu-type", "riscv,sv48");
    b_prop_str(&b, "riscv,isa", "rv64imafdch_zicbom_zicsr");
    b_prop_u32(&b, "riscv,cbom-block-size", 64U);
    b_begin(&b, "interrupt-controller");
    b_prop_str(&b, "compatible", "riscv,cpu-intc");
    b_prop_u32(&b, "phandle", 10);
    b_end(&b);
    b_end(&b);

    b_begin(&b, "cpu@1");
    b_prop_str(&b, "device_type", "cpu");
    b_prop_u32(&b, "reg", 1);
    b_prop_str(&b, "status", "okay");
    b_prop_str(&b, "mmu-type", "riscv,sv48");
    {
        static const uint8_t exts[] = "i\0m\0a\0c\0zicbom\0";
        b_prop_raw(&b, "riscv,isa-extensions", exts, sizeof(exts) - 1U);
    }
    b_prop_u32(&b, "riscv,cbom-block-size", 64U);
    b_begin(&b, "interrupt-controller");
    b_prop_str(&b, "compatible", "riscv,cpu-intc");
    b_prop_u32(&b, "phandle", 20);
    b_end(&b);
    b_end(&b);
    b_end(&b); /* cpus */

    b_begin(&b, "soc");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_raw(&b, "ranges", NULL, 0);
    b_begin(&b, "serial@10000000");
    b_prop_str(&b, "compatible", "ns16550a");
    b_prop_reg64(&b, UINT64_C(0x10000000), UINT64_C(0x100));
    b_prop_u32(&b, "interrupts", 10);
    b_end(&b);
    b_begin(&b, "plic@c000000");
    b_prop_str(&b, "compatible", "sifive,plic-1.0.0");
    b_prop_reg64(&b, UINT64_C(0x0c000000), UINT64_C(0x00600000));
    b_prop_u32(&b, "riscv,ndev", 95);
    b_prop_cells(&b, "interrupts-extended", plic_irq_ext, 8);
    b_end(&b);
    b_end(&b);
    b_end(&b);

    sz = b_finish(&b, blob, sizeof(blob));
    EXPECT_TRUE(sz > 0);
    EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob, sz, &mmap, &plat));
    EXPECT_TRUE(plat.cpu_has_sv48[0] && plat.cpu_has_sv48[1]);
    EXPECT_TRUE(plat.cpu_has_zicbom[0] && plat.cpu_has_zicbom[1]);
    EXPECT_TRUE(plat.cbom_block_size == 64U);
    EXPECT_TRUE(platform_info_apply_fdt(&plat, 0U));
    EXPECT_TRUE(platform_info()->has_sv48);
    EXPECT_TRUE(platform_info()->has_zicbom);
    EXPECT_TRUE(platform_info()->cbom_block_size == 64U);

    /* 2. Heterogeneous CBOM (cpu 1 missing zicbom or mismatched block size) fails closed to 0. */
    plat.cpu_cbom_block_size[1] = 128U;
    EXPECT_TRUE(platform_info_apply_fdt(&plat, 0U));
    EXPECT_TRUE(!platform_info()->has_zicbom);
    EXPECT_TRUE(platform_info()->cbom_block_size == 0U);

    plat.cpu_has_zicbom[1] = false;
    plat.cpu_cbom_block_size[1] = 0U;
    EXPECT_TRUE(platform_info_apply_fdt(&plat, 0U));
    EXPECT_TRUE(!platform_info()->has_zicbom);
    EXPECT_TRUE(platform_info()->cbom_block_size == 0U);

    /* 3. DTB with malformed riscv,cbom-block-size (non-power-of-two 48, out-of-range 8)
     * and heterogeneous Zicbom must fail closed in both fdt_platform_info and platform_info. */
    b_init(&b);
    b_begin(&b, "");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_begin(&b, "memory@80000000");
    b_prop_str(&b, "device_type", "memory");
    b_prop_reg64(&b, UINT64_C(0x80000000), UINT64_C(0x10000000));
    b_end(&b);
    b_begin(&b, "cpus");
    b_prop_u32(&b, "#address-cells", 1);
    b_prop_u32(&b, "timebase-frequency", 10000000U);

    b_begin(&b, "cpu@0");
    b_prop_str(&b, "device_type", "cpu");
    b_prop_u32(&b, "reg", 0);
    b_prop_str(&b, "status", "okay");
    b_prop_str(&b, "mmu-type", "riscv,sv48");
    b_prop_str(&b, "riscv,isa", "rv64imac_zicbom");
    b_prop_u32(&b, "riscv,cbom-block-size", 64U);
    b_begin(&b, "interrupt-controller");
    b_prop_str(&b, "compatible", "riscv,cpu-intc");
    b_prop_u32(&b, "phandle", 10);
    b_end(&b);
    b_end(&b);

    b_begin(&b, "cpu@1");
    b_prop_str(&b, "device_type", "cpu");
    b_prop_u32(&b, "reg", 1);
    b_prop_str(&b, "status", "okay");
    b_prop_str(&b, "mmu-type", "riscv,sv48");
    b_prop_str(&b, "riscv,isa", "rv64imac_zicbom");
    b_prop_u32(&b, "riscv,cbom-block-size", 48U); /* invalid non-power-of-two */
    b_begin(&b, "interrupt-controller");
    b_prop_str(&b, "compatible", "riscv,cpu-intc");
    b_prop_u32(&b, "phandle", 20);
    b_end(&b);
    b_end(&b);
    b_end(&b); /* cpus */

    b_begin(&b, "soc");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_raw(&b, "ranges", NULL, 0);
    b_begin(&b, "serial@10000000");
    b_prop_str(&b, "compatible", "ns16550a");
    b_prop_reg64(&b, UINT64_C(0x10000000), UINT64_C(0x100));
    b_prop_u32(&b, "interrupts", 10);
    b_end(&b);
    b_begin(&b, "plic@c000000");
    b_prop_str(&b, "compatible", "sifive,plic-1.0.0");
    b_prop_reg64(&b, UINT64_C(0x0c000000), UINT64_C(0x00600000));
    b_prop_u32(&b, "riscv,ndev", 95);
    b_prop_cells(&b, "interrupts-extended", plic_irq_ext, 8);
    b_end(&b);
    b_end(&b);
    b_end(&b);

    sz = b_finish(&b, blob, sizeof(blob));
    EXPECT_TRUE(sz > 0);
    EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob, sz, &mmap, &plat));
    EXPECT_TRUE(plat.cpu_has_zicbom[0] && plat.cpu_cbom_block_size[0] == 64U);
    EXPECT_TRUE(!plat.cpu_has_zicbom[1] && plat.cpu_cbom_block_size[1] == 0U);
    EXPECT_TRUE(!plat.has_zicbom && plat.cbom_block_size == 0U);
    EXPECT_TRUE(platform_info_apply_fdt(&plat, 0U));
    EXPECT_TRUE(!platform_info()->has_zicbom && platform_info()->cbom_block_size == 0U);

    platform_info_reset_defaults();
    return true;
}

bool test_platform_parses_aia_aplic_imsic_and_pcie_msi(void)
{
    static struct dtb_builder b;
    static uint8_t blob[TEST_BLOB_CAPACITY];
    struct fdt_memory_map mmap;
    struct fdt_platform_info plat;
    /* PCIe ranges (non-prefetchable MMIO32 at 0x40000000, size 0x40000000) */
    static const uint32_t pci_ranges[7] = {
        0x02000000U, 0x00000000U, 0x40000000U,
        0x00000000U, 0x40000000U,
        0x00000000U, 0x40000000U,
    };
    /* 28-byte (7-cell) interrupt-map entries targeting S-mode APLIC phandle 0x0c (#interrupt-cells=2) */
    static const uint32_t pci_imap_aplic[28] = {
        0x0000U, 0U, 0U, 1U, 0x0cU, 0x20U, 4U,
        0x0000U, 0U, 0U, 2U, 0x0cU, 0x21U, 4U,
        0x0000U, 0U, 0U, 3U, 0x0cU, 0x22U, 4U,
        0x0000U, 0U, 0U, 4U, 0x0cU, 0x23U, 4U,
    };
    static const uint32_t pci_imap_mask[4] = { 0x1800U, 0U, 0U, 7U };
    static const uint32_t uart_irq[2] = { 10U, 4U };
    static const uint32_t s_imsic_ext[4] = { 0x20U, 9U, 0x10U, 9U }; /* cpu@1 -> file 0, cpu@0 -> file 1 */
    static const uint32_t m_imsic_ext[4] = { 0x20U, 11U, 0x10U, 11U };
    size_t sz;

    b_init(&b);
    b_begin(&b, "");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_begin(&b, "memory@80000000");
    b_prop_str(&b, "device_type", "memory");
    b_prop_reg64(&b, UINT64_C(0x80000000), UINT64_C(0x10000000));
    b_end(&b);
    b_begin(&b, "cpus");
    b_prop_u32(&b, "#address-cells", 1);
    b_prop_u32(&b, "timebase-frequency", 10000000U);

    b_begin(&b, "cpu@0");
    b_prop_str(&b, "device_type", "cpu");
    b_prop_u32(&b, "reg", 0);
    b_prop_str(&b, "status", "okay");
    b_prop_str(&b, "mmu-type", "riscv,sv48");
    b_begin(&b, "interrupt-controller");
    b_prop_str(&b, "compatible", "riscv,cpu-intc");
    b_prop_u32(&b, "phandle", 0x10U);
    b_end(&b);
    b_end(&b);

    b_begin(&b, "cpu@1");
    b_prop_str(&b, "device_type", "cpu");
    b_prop_u32(&b, "reg", 1);
    b_prop_str(&b, "status", "okay");
    b_prop_str(&b, "mmu-type", "riscv,sv48");
    b_begin(&b, "interrupt-controller");
    b_prop_str(&b, "compatible", "riscv,cpu-intc");
    b_prop_u32(&b, "phandle", 0x20U);
    b_end(&b);
    b_end(&b);
    b_end(&b); /* cpus */

    b_begin(&b, "soc");
    b_prop_u32(&b, "#address-cells", 2);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_raw(&b, "ranges", NULL, 0);

    /* Place pci BEFORE aplic/imsics (matching real QEMU DTB ordering). */
    b_begin(&b, "pci@30000000");
    b_prop_str(&b, "compatible", "pci-host-ecam-generic");
    b_prop_u32(&b, "#address-cells", 3);
    b_prop_u32(&b, "#size-cells", 2);
    b_prop_reg64(&b, UINT64_C(0x30000000), UINT64_C(0x10000000));
    b_prop_cells(&b, "ranges", pci_ranges, 7);
    b_prop_cells(&b, "interrupt-map", pci_imap_aplic, 28);
    b_prop_cells(&b, "interrupt-map-mask", pci_imap_mask, 4);
    b_prop_u32(&b, "msi-parent", 0x0aU);
    b_end(&b);

    b_begin(&b, "serial@10000000");
    b_prop_str(&b, "compatible", "ns16550a");
    b_prop_reg64(&b, UINT64_C(0x10000000), UINT64_C(0x100));
    b_prop_cells(&b, "interrupts", uart_irq, 2);
    b_end(&b);

    /* M-mode APLIC + M-mode IMSIC must be ignored in favor of S-mode domains. */
    b_begin(&b, "aplic@c000000");
    b_prop_str(&b, "compatible", "riscv,aplic");
    b_prop_reg64(&b, UINT64_C(0x0c000000), UINT64_C(0x8000));
    b_prop_u32(&b, "phandle", 0x0bU);
    b_prop_u32(&b, "riscv,num-sources", 96U);
    b_prop_u32(&b, "msi-parent", 0x09U);
    b_prop_u32(&b, "#interrupt-cells", 2U);
    b_end(&b);

    b_begin(&b, "aplic@d000000");
    b_prop_str(&b, "compatible", "riscv,aplic");
    b_prop_reg64(&b, UINT64_C(0x0d000000), UINT64_C(0x8000));
    b_prop_u32(&b, "phandle", 0x0cU);
    b_prop_u32(&b, "riscv,num-sources", 96U);
    b_prop_u32(&b, "msi-parent", 0x0aU);
    b_prop_u32(&b, "#interrupt-cells", 2U);
    b_end(&b);

    b_begin(&b, "imsics@24000000");
    b_prop_str(&b, "compatible", "riscv,imsics");
    b_prop_reg64(&b, UINT64_C(0x24000000), UINT64_C(0x2000));
    b_prop_u32(&b, "phandle", 0x09U);
    b_prop_u32(&b, "riscv,num-ids", 255U);
    b_prop_cells(&b, "interrupts-extended", m_imsic_ext, 4);
    b_end(&b);

    b_begin(&b, "imsics@28000000");
    b_prop_str(&b, "compatible", "riscv,imsics");
    b_prop_reg64(&b, UINT64_C(0x28000000), UINT64_C(0x2000));
    b_prop_u32(&b, "phandle", 0x0aU);
    b_prop_u32(&b, "riscv,num-ids", 255U);
    b_prop_cells(&b, "interrupts-extended", s_imsic_ext, 4);
    b_end(&b);

    b_end(&b); /* soc */
    b_end(&b); /* root */

    sz = b_finish(&b, blob, sizeof(blob));
    EXPECT_TRUE(sz > 0);
    EXPECT_ERROR(FDT_OK, fdt_parse_platform(blob, sz, &mmap, &plat));
    EXPECT_TRUE(!plat.has_plic);
    EXPECT_TRUE(plat.has_aia);
    EXPECT_TRUE(plat.aia.aplic_base == UINT64_C(0x0d000000));
    EXPECT_TRUE(plat.aia.aplic_size == UINT64_C(0x8000));
    EXPECT_TRUE(plat.aia.aplic_num_sources == 96U);
    EXPECT_TRUE(plat.aia.imsic_base == UINT64_C(0x28000000));
    EXPECT_TRUE(plat.aia.imsic_size == UINT64_C(0x2000));
    EXPECT_TRUE(plat.aia.imsic_num_ids == 255U);
    /* Verify non-trivial phandle mapping: cpu@0 -> file 1, cpu@1 -> file 0. */
    EXPECT_TRUE(plat.aia.hart_imsic_file[0] == 1);
    EXPECT_TRUE(plat.aia.hart_imsic_file[1] == 0);
    /* Verify 28-byte APLIC interrupt-map and msi-parent match. */
    EXPECT_TRUE(plat.pcie.present && plat.pcie.has_msi);
    EXPECT_TRUE(plat.pcie.intx_irqs[0] == 32U && plat.pcie.intx_irqs[3] == 35U);
    EXPECT_TRUE(plat.uart.irq_source == 10U);

    EXPECT_TRUE(platform_info_apply_fdt(&plat, 0U));
    EXPECT_TRUE(platform_has_aia());
    EXPECT_TRUE(platform_aia_info()->hart_count == 2U);
    EXPECT_TRUE(platform_aia_info()->harts[0].hart_id == 0U);
    EXPECT_TRUE(platform_aia_info()->harts[0].imsic_file_index == 1U);
    EXPECT_TRUE(platform_aia_info()->harts[0].imsic_page_base == UINT64_C(0x28001000));
    EXPECT_TRUE(platform_aia_info()->harts[1].hart_id == 1U);
    EXPECT_TRUE(platform_aia_info()->harts[1].imsic_file_index == 0U);
    EXPECT_TRUE(platform_aia_info()->harts[1].imsic_page_base == UINT64_C(0x28000000));
    EXPECT_TRUE((platform_info()->device_irq_mask & (UINT64_C(1) << 32)) != 0U);

    /* APLIC with >= 128 sources clamps strictly below MSI-X pool (127); RTC overlapping IMSIC is dropped. */
    plat.aia.aplic_num_sources = 160U;
    plat.rtc.present = true;
    plat.rtc.base = UINT64_C(0x28000000);
    plat.rtc.size = UINT64_C(0x1000);
    EXPECT_TRUE(platform_info_apply_fdt(&plat, 0U));
    EXPECT_TRUE(platform_aia_info()->aplic_num_sources == 127U);
    EXPECT_TRUE(!platform_info()->rtc.present);

    /* IMSIC num_ids smaller than APLIC source_count is rejected cleanly. */
    plat.aia.aplic_num_sources = 96U;
    plat.aia.imsic_num_ids = 63U;
    EXPECT_TRUE(!platform_info_apply_fdt(&plat, 0U));

    platform_info_reset_defaults();
    return true;
}
