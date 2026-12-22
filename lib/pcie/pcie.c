#include "lib/pcie/pcie.h"

static void pcie_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void pcie_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static bool pcie_ops_valid(const struct pcie_ops *ops)
{
    return ops != NULL && ops->cfg_read32 != NULL && ops->cfg_write32 != NULL;
}

uint32_t pcie_swizzle_intx(const uint32_t intx_irqs[4], uint8_t dev, uint8_t irq_pin)
{
    if (intx_irqs == NULL || irq_pin < 1U || irq_pin > 4U) {
        return 0U;
    }
    return intx_irqs[((uint32_t)dev + (uint32_t)irq_pin - 1U) & 3U];
}

static bool pcie_probe_function(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    struct pcie_device_info *out,
    bool *multifunc_out
)
{
    uint32_t id = ops->cfg_read32(ops->context, bus, dev, func, PCIE_REG_VENDOR_DEVICE);
    uint16_t vendor = (uint16_t)(id & 0xffffU);
    uint16_t device = (uint16_t)((id >> 16) & 0xffffU);
    uint32_t class_rev;
    uint32_t hdr;
    uint32_t irq_reg;

    if (vendor == 0xffffU || vendor == 0x0000U) {
        return false;
    }
    class_rev = ops->cfg_read32(ops->context, bus, dev, func, PCIE_REG_CLASS_REV);
    hdr = ops->cfg_read32(ops->context, bus, dev, func, PCIE_REG_HEADER_TYPE);
    irq_reg = ops->cfg_read32(ops->context, bus, dev, func, PCIE_REG_IRQ_LINE_PIN);

    if (multifunc_out != NULL) {
        *multifunc_out = (((hdr >> 16) & 0x80U) != 0U);
    }
    pcie_zero(out, sizeof(*out));
    out->bus = bus;
    out->dev = dev;
    out->func = func;
    out->header_type = (uint8_t)((hdr >> 16) & 0x7fU);
    out->vendor_id = vendor;
    out->device_id = device;
    out->class_code = (uint8_t)((class_rev >> 24) & 0xffU);
    out->subclass = (uint8_t)((class_rev >> 16) & 0xffU);
    out->prog_if = (uint8_t)((class_rev >> 8) & 0xffU);
    out->irq_pin = (uint8_t)((irq_reg >> 8) & 0xffU);
    out->irq_source = pcie_swizzle_intx(bus_info->intx_irqs, dev, out->irq_pin);
    return true;
}

size_t pcie_enumerate_bus(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint8_t bus,
    struct pcie_device_info *devices_out,
    size_t capacity
)
{
    size_t count = 0U;

    if (!pcie_ops_valid(ops) || bus_info == NULL || devices_out == NULL || capacity == 0U) {
        return 0U;
    }
    for (uint8_t dev = 0U; dev < PCIE_MAX_DEVICES; ++dev) {
        struct pcie_device_info info;
        bool multifunc = false;

        if (!pcie_probe_function(ops, bus_info, bus, dev, 0U, &info, &multifunc)) {
            continue;
        }
        if (count < capacity) {
            pcie_copy(&devices_out[count++], &info, sizeof(info));
        }
        if (!multifunc) {
            continue;
        }
        for (uint8_t func = 1U; func < PCIE_MAX_FUNCTIONS; ++func) {
            if (!pcie_probe_function(ops, bus_info, bus, dev, func, &info, NULL)) {
                continue;
            }
            if (count < capacity) {
                pcie_copy(&devices_out[count++], &info, sizeof(info));
            }
        }
    }
    return count;
}

bool pcie_find_class(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint8_t class_code,
    uint8_t subclass,
    uint8_t prog_if,
    struct pcie_device_info *device_out
)
{
    if (!pcie_ops_valid(ops) || bus_info == NULL || device_out == NULL) {
        return false;
    }
    for (uint8_t dev = 0U; dev < PCIE_MAX_DEVICES; ++dev) {
        struct pcie_device_info info;
        bool multifunc = false;

        if (!pcie_probe_function(ops, bus_info, bus_info->bus_start, dev, 0U, &info, &multifunc)) {
            continue;
        }
        if (
            info.class_code == class_code
            && info.subclass == subclass
            && info.prog_if == prog_if
        ) {
            pcie_copy(device_out, &info, sizeof(info));
            return true;
        }
        if (!multifunc) {
            continue;
        }
        for (uint8_t func = 1U; func < PCIE_MAX_FUNCTIONS; ++func) {
            if (!pcie_probe_function(
                    ops, bus_info, bus_info->bus_start, dev, func, &info, NULL
                )) {
                continue;
            }
            if (
                info.class_code == class_code
                && info.subclass == subclass
                && info.prog_if == prog_if
            ) {
                pcie_copy(device_out, &info, sizeof(info));
                return true;
            }
        }
    }
    return false;
}

uint64_t pcie_bdf_mmio32_slot(
    const struct pcie_bus_info *bus_info,
    const struct pcie_device_info *dev
)
{
    uint64_t slot_index;
    uint64_t bus_rel;

    if (bus_info == NULL || dev == NULL || dev->bus < bus_info->bus_start) {
        return 0U;
    }
    bus_rel = (uint64_t)(dev->bus - bus_info->bus_start);
    slot_index = ((uint64_t)(dev->dev & 0x1fU) << 3) | (uint64_t)(dev->func & 0x7U);
    if (bus_info->mmio32_size >= UINT64_C(0x40000000)) {
        /*
         * 1 GiB+ aperture:
         *  - Bus 0: first 512 MiB -> 2 MiB/(dev,func) (16 MiB naturally aligned per dev).
         *  - Buses 1..3: next 384 MiB (128 MiB/bus) -> 512 KiB/(dev,func) (4 MiB/dev).
         */
        if (bus_rel == 0U) {
            return bus_info->mmio32_base + (slot_index << 21);
        }
        if (bus_rel < 4U) {
            return bus_info->mmio32_base + UINT64_C(0x20000000)
                + ((bus_rel - 1U) << 27) + (slot_index << 19);
        }
        return 0U;
    }
    if (bus_info->mmio32_size >= UINT64_C(0x10000000)) {
        /*
         * 256 MiB..1 GiB aperture:
         *  - Bus 0: first 128 MiB -> 512 KiB/(dev,func) (4 MiB/dev).
         *  - Buses 1..3: next 96 MiB (32 MiB/bus) -> 128 KiB/(dev,func) (1 MiB/dev).
         */
        if (bus_rel == 0U) {
            return bus_info->mmio32_base + (slot_index << 19);
        }
        if (bus_rel < 4U) {
            return bus_info->mmio32_base + UINT64_C(0x08000000)
                + ((bus_rel - 1U) << 25) + (slot_index << 17);
        }
        return 0U;
    }
    return bus_info->mmio32_base;
}

uint64_t pcie_bdf_mmio32_bar_slot(
    const struct pcie_bus_info *bus_info,
    const struct pcie_device_info *dev,
    uint8_t bar_index
)
{
    uint64_t bus_rel;
    uint64_t fn_idx;
    uint64_t sec_idx;

    if (bus_info == NULL || dev == NULL || bar_index > 5U || dev->bus < bus_info->bus_start) {
        return 0U;
    }
    if (bar_index == 0U) {
        return pcie_bdf_mmio32_slot(bus_info, dev);
    }
    bus_rel = (uint64_t)(dev->bus - bus_info->bus_start);
    if (bus_rel >= 4U) {
        return 0U;
    }
    fn_idx = (bus_rel << 8) | ((uint64_t)(dev->dev & 0x1fU) << 3) | (uint64_t)(dev->func & 0x7U);
    sec_idx = fn_idx * 5U + (uint64_t)(bar_index - 1U);
    if (bus_info->mmio32_size >= UINT64_C(0x40000000)) {
        /* Top 128 MiB [0x38000000, 0x40000000): 5120 * 16 KiB = 80 MiB, disjoint from BAR0. */
        return bus_info->mmio32_base + UINT64_C(0x38000000) + (sec_idx << 14);
    }
    if (bus_info->mmio32_size >= UINT64_C(0x10000000)) {
        /* Top 32 MiB [0x0e000000, 0x10000000): 5120 * 4 KiB = 20 MiB, disjoint from BAR0. */
        return bus_info->mmio32_base + UINT64_C(0x0e000000) + (sec_idx << 12);
    }
    return bus_info->mmio32_base;
}

static void pcie_restore_bar(
    const struct pcie_ops *ops,
    const struct pcie_device_info *dev,
    uint16_t bar_reg,
    bool is_64bit,
    uint32_t orig_lo,
    uint32_t orig_hi,
    uint32_t orig_cmd
)
{
    ops->cfg_write32(ops->context, dev->bus, dev->dev, dev->func, bar_reg, orig_lo);
    if (is_64bit) {
        ops->cfg_write32(
            ops->context, dev->bus, dev->dev, dev->func, (uint16_t)(bar_reg + 4U), orig_hi
        );
    }
    ops->cfg_write32(
        ops->context, dev->bus, dev->dev, dev->func, PCIE_REG_COMMAND_STATUS, orig_cmd
    );
}

static uint64_t pcie_bdf_mmio32_bar_limit(
    const struct pcie_bus_info *bus_info,
    const struct pcie_device_info *dev,
    uint8_t bar_index,
    bool is_multifunc
)
{
    uint64_t bus_rel;

    if (bus_info == NULL || dev == NULL || bar_index > 5U || dev->bus < bus_info->bus_start) {
        return 0U;
    }
    bus_rel = (uint64_t)(dev->bus - bus_info->bus_start);
    if (bus_info->mmio32_size >= UINT64_C(0x40000000)) {
        if (bus_rel >= 4U) {
            return 0U;
        }
        if (bar_index > 0U) {
            return UINT64_C(0x4000); /* 16 KiB secondary BAR slice */
        }
        if (bus_rel == 0U) {
            return (!is_multifunc && dev->func == 0U)
                ? UINT64_C(0x01000000) /* 16 MiB single-function Bus 0 device window */
                : UINT64_C(0x00200000); /* 2 MiB per-(dev,func) slice */
        }
        return UINT64_C(0x00080000); /* 512 KiB on Buses 1..3 */
    }
    if (bus_info->mmio32_size >= UINT64_C(0x10000000)) {
        if (bus_rel >= 4U) {
            return 0U;
        }
        if (bar_index > 0U) {
            return UINT64_C(0x1000); /* 4 KiB secondary BAR slice */
        }
        return bus_rel == 0U ? UINT64_C(0x00080000) : UINT64_C(0x00020000);
    }
    return UINT64_C(0x01000000);
}

static bool pcie_bar_is_upper_half_of_64bit(
    const struct pcie_ops *ops,
    const struct pcie_device_info *dev,
    uint8_t bar_index
)
{
    uint8_t k = 0U;

    while (k < bar_index) {
        uint32_t v = ops->cfg_read32(
            ops->context, dev->bus, dev->dev, dev->func,
            (uint16_t)(PCIE_REG_BAR0 + (uint16_t)k * 4U)
        );
        bool is_mem64 = ((v & 1U) == 0U) && (((v >> 1) & 3U) == 2U);

        if (is_mem64) {
            if (k + 1U == bar_index) {
                return true;
            }
            k = (uint8_t)(k + 2U);
        } else {
            k = (uint8_t)(k + 1U);
        }
    }
    return false;
}

bool pcie_assign_bar_and_enable(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint64_t *mmio32_cursor,
    struct pcie_device_info *dev,
    uint8_t bar_index,
    bool disable_intx
)
{
    uint16_t bar_reg;
    uint32_t hdr_reg;
    bool is_multifunc;
    uint64_t slot_limit;
    uint64_t slot_base;
    bool enforce_slot_bounds;
    uint32_t cmd_status;
    uint32_t orig_cmd;
    uint32_t orig_bar0;
    uint32_t orig_bar1 = 0U;
    uint32_t bar_type;
    bool is_64bit;
    uint32_t mask0;
    uint32_t mask1 = 0xffffffffU;
    uint64_t full_mask;
    uint64_t bar_size;
    uint64_t orig_base;
    uint64_t assigned = 0U;
    uint64_t aperture_end;
    uint64_t map_align;
    uint32_t new_cmd;

    if (
        !pcie_ops_valid(ops)
        || bus_info == NULL
        || dev == NULL
        || dev->header_type != 0x00U
        || bar_index > 5U
        || bus_info->mmio32_base == 0U
        || bus_info->mmio32_size == 0U
        || bus_info->mmio32_size > UINT64_MAX - bus_info->mmio32_base
    ) {
        return false;
    }
    if (pcie_bar_is_upper_half_of_64bit(ops, dev, bar_index)) {
        return false;
    }
    hdr_reg = ops->cfg_read32(ops->context, dev->bus, dev->dev, dev->func, PCIE_REG_HEADER_TYPE);
    is_multifunc = (hdr_reg & UINT32_C(0x00800000)) != 0U;
    slot_limit = pcie_bdf_mmio32_bar_limit(bus_info, dev, bar_index, is_multifunc);
    if (slot_limit == 0U) {
        return false;
    }
    slot_base = pcie_bdf_mmio32_bar_slot(bus_info, dev, bar_index);
    enforce_slot_bounds = (
        bus_info->mmio32_size >= UINT64_C(0x10000000)
        && slot_base != 0U
        && mmio32_cursor != NULL
        && *mmio32_cursor == slot_base
    );
    bar_reg = (uint16_t)(PCIE_REG_BAR0 + (uint16_t)bar_index * 4U);
    aperture_end = bus_info->mmio32_base + bus_info->mmio32_size;

    cmd_status = ops->cfg_read32(ops->context, dev->bus, dev->dev, dev->func, PCIE_REG_COMMAND_STATUS);
    orig_cmd = cmd_status & 0xffffU;
    orig_bar0 = ops->cfg_read32(ops->context, dev->bus, dev->dev, dev->func, bar_reg);
    /* Require Memory Space BAR (bit 0 == 0). */
    if ((orig_bar0 & 1U) != 0U) {
        return false;
    }
    bar_type = (orig_bar0 >> 1) & 3U;
    if (bar_type != 0U && bar_type != 2U) {
        return false;
    }
    is_64bit = (bar_type == 2U);
    if (is_64bit && bar_index >= 5U) {
        return false;
    }
    if (is_64bit) {
        orig_bar1 = ops->cfg_read32(
            ops->context, dev->bus, dev->dev, dev->func, (uint16_t)(bar_reg + 4U)
        );
    }

    /* Temporarily disable IO/MEM decoding and Bus Master DMA while probing BAR size. */
    ops->cfg_write32(
        ops->context, dev->bus, dev->dev, dev->func, PCIE_REG_COMMAND_STATUS,
        orig_cmd & ~(PCIE_CMD_IO_SPACE | PCIE_CMD_MEM_SPACE | PCIE_CMD_BUS_MASTER)
    );
    ops->cfg_write32(ops->context, dev->bus, dev->dev, dev->func, bar_reg, 0xffffffffU);
    if (is_64bit) {
        ops->cfg_write32(
            ops->context, dev->bus, dev->dev, dev->func, (uint16_t)(bar_reg + 4U), 0xffffffffU
        );
    }
    mask0 = ops->cfg_read32(ops->context, dev->bus, dev->dev, dev->func, bar_reg)
        & ~UINT32_C(0xf);
    if (is_64bit) {
        mask1 = ops->cfg_read32(
            ops->context, dev->bus, dev->dev, dev->func, (uint16_t)(bar_reg + 4U)
        );
    }

    full_mask = (uint64_t)mask0 | ((uint64_t)mask1 << 32);
    if (mask0 == 0U || full_mask == UINT64_MAX) {
        pcie_restore_bar(ops, dev, bar_reg, is_64bit, orig_bar0, orig_bar1, orig_cmd);
        return false;
    }
    bar_size = (~full_mask) + 1U;
    if (bar_size == 0U || (bar_size & (bar_size - 1U)) != 0U || bar_size > slot_limit) {
        pcie_restore_bar(ops, dev, bar_reg, is_64bit, orig_bar0, orig_bar1, orig_cmd);
        return false;
    }

    map_align = bar_size < PCIE_CONFIG_PAGE_SIZE ? PCIE_CONFIG_PAGE_SIZE : bar_size;
    if (map_align > slot_limit) {
        pcie_restore_bar(ops, dev, bar_reg, is_64bit, orig_bar0, orig_bar1, orig_cmd);
        return false;
    }
    orig_base = (uint64_t)(orig_bar0 & ~UINT32_C(0xf))
        | (is_64bit ? ((uint64_t)orig_bar1 << 32) : 0U);

    if (
        orig_base != 0U
        && orig_base >= bus_info->mmio32_base
        && orig_base < aperture_end
        && orig_base <= UINT64_C(0x100000000) - map_align
        && map_align <= aperture_end - orig_base
        && (orig_base & (map_align - 1U)) == 0U
    ) {
        /* Warm restart (e.g. RS driver reincarnation): preserve existing valid BAR address. */
        assigned = orig_base;
    } else {
        uint64_t cursor = (mmio32_cursor != NULL && *mmio32_cursor >= bus_info->mmio32_base)
            ? *mmio32_cursor
            : bus_info->mmio32_base;
        uint64_t rem = cursor & (map_align - 1U);

        if (cursor >= aperture_end) {
            pcie_restore_bar(ops, dev, bar_reg, is_64bit, orig_bar0, orig_bar1, orig_cmd);
            return false;
        }
        if (rem != 0U) {
            uint64_t add = map_align - rem;

            if (add > aperture_end - cursor) {
                pcie_restore_bar(ops, dev, bar_reg, is_64bit, orig_bar0, orig_bar1, orig_cmd);
                return false;
            }
            cursor += add;
        }
        if (
            map_align > aperture_end - cursor
            || cursor > UINT64_C(0x100000000) - map_align
            || (enforce_slot_bounds && (cursor < slot_base || cursor - slot_base > slot_limit - map_align))
        ) {
            pcie_restore_bar(ops, dev, bar_reg, is_64bit, orig_bar0, orig_bar1, orig_cmd);
            return false;
        }
        assigned = cursor;
        if (mmio32_cursor != NULL) {
            *mmio32_cursor = assigned + map_align;
        }
    }

    ops->cfg_write32(
        ops->context, dev->bus, dev->dev, dev->func, bar_reg, (uint32_t)assigned
    );
    if (is_64bit) {
        ops->cfg_write32(
            ops->context, dev->bus, dev->dev, dev->func, (uint16_t)(bar_reg + 4U),
            (uint32_t)(assigned >> 32)
        );
    }
    new_cmd = orig_cmd | PCIE_CMD_MEM_SPACE | PCIE_CMD_BUS_MASTER;
    if (disable_intx) {
        new_cmd |= PCIE_CMD_INTX_DISABLE;
    } else {
        new_cmd &= ~PCIE_CMD_INTX_DISABLE;
    }
    ops->cfg_write32(
        ops->context, dev->bus, dev->dev, dev->func, PCIE_REG_COMMAND_STATUS, new_cmd
    );

    dev->bar0_base = assigned;
    dev->bar0_size = map_align;
    dev->bar0_is_64bit = is_64bit;
    return true;
}

bool pcie_assign_bar0_and_enable(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint64_t *mmio32_cursor,
    struct pcie_device_info *dev,
    bool disable_intx
)
{
    return pcie_assign_bar_and_enable(ops, bus_info, mmio32_cursor, dev, 0U, disable_intx);
}

bool pcie_find_msix(
    const struct pcie_ops *ops,
    const struct pcie_device_info *dev,
    struct pcie_msix_cap *cap_out
)
{
    uint32_t cmd_status;
    uint32_t ptr;
    uint64_t visited[4] = {0U, 0U, 0U, 0U};

    if (!pcie_ops_valid(ops) || dev == NULL || cap_out == NULL) {
        return false;
    }
    pcie_zero(cap_out, sizeof(*cap_out));
    if (dev->header_type != 0x00U) {
        return false;
    }
    cmd_status = ops->cfg_read32(
        ops->context, dev->bus, dev->dev, dev->func, PCIE_REG_COMMAND_STATUS
    );
    if ((cmd_status & PCIE_STATUS_CAP_LIST) == 0U) {
        return false;
    }
    ptr = ops->cfg_read32(
        ops->context, dev->bus, dev->dev, dev->func, PCIE_REG_CAP_PTR
    ) & 0xfcU;

    for (unsigned step = 0U; step < 48U && ptr >= 0x40U && ptr <= 0xfcU; ++step) {
        uint32_t idx = ptr >> 2;
        uint32_t cap0;
        uint8_t cap_id;
        uint32_t next_ptr;

        if ((visited[idx >> 6] & (UINT64_C(1) << (idx & 63U))) != 0U) {
            break; /* cycle guard */
        }
        visited[idx >> 6] |= UINT64_C(1) << (idx & 63U);

        cap0 = ops->cfg_read32(ops->context, dev->bus, dev->dev, dev->func, (uint16_t)ptr);
        if (cap0 == UINT32_C(0xffffffff)) {
            break;
        }
        cap_id = (uint8_t)(cap0 & 0xffU);
        next_ptr = (cap0 >> 8) & 0xfcU;
        if (cap_id == PCIE_CAP_ID_MSIX) {
            uint16_t msg_ctrl;
            uint32_t table_reg;
            uint32_t pba_reg;
            uint8_t table_bir;
            uint8_t pba_bir;

            if (ptr > 0xf4U) {
                return false;
            }
            msg_ctrl = (uint16_t)((cap0 >> 16) & 0xffffU);
            table_reg = ops->cfg_read32(
                ops->context, dev->bus, dev->dev, dev->func, (uint16_t)(ptr + 4U)
            );
            pba_reg = ops->cfg_read32(
                ops->context, dev->bus, dev->dev, dev->func, (uint16_t)(ptr + 8U)
            );
            table_bir = (uint8_t)(table_reg & 0x7U);
            pba_bir = (uint8_t)(pba_reg & 0x7U);

            if (table_bir > 5U || pba_bir > 5U) {
                return false;
            }
            cap_out->present = true;
            cap_out->cap_offset = (uint8_t)ptr;
            cap_out->table_size = (uint16_t)((msg_ctrl & PCIE_MSIX_CTRL_TABLE_MASK) + 1U);
            cap_out->table_bir = table_bir;
            cap_out->table_offset = table_reg & ~UINT32_C(0x7);
            cap_out->pba_bir = pba_bir;
            cap_out->pba_offset = pba_reg & ~UINT32_C(0x7);
            return true;
        }
        ptr = next_ptr;
    }
    return false;
}

bool pcie_msix_program_entry(
    uintptr_t bar_va,
    size_t bar_size,
    const struct pcie_msix_cap *cap,
    uint16_t vector_index,
    uint64_t msi_address,
    uint32_t msi_data,
    bool masked
)
{
    size_t entry_off;
    volatile uint32_t *entry;

    if (
        bar_va == 0U
        || cap == NULL
        || !cap->present
        || vector_index >= cap->table_size
        || msi_address == 0U
        || (msi_address & 3U) != 0U
    ) {
        return false;
    }
    entry_off = (size_t)cap->table_offset + (size_t)vector_index * PCIE_MSIX_ENTRY_SIZE;
    if (entry_off >= bar_size || bar_size - entry_off < PCIE_MSIX_ENTRY_SIZE) {
        return false;
    }
    entry = (volatile uint32_t *)(bar_va + entry_off);
    entry[PCIE_MSIX_ENTRY_CTRL / 4U] = PCIE_MSIX_VEC_MASKED;
    entry[PCIE_MSIX_ENTRY_ADDR_LO / 4U] = (uint32_t)(msi_address & UINT64_C(0xffffffff));
    entry[PCIE_MSIX_ENTRY_ADDR_HI / 4U] = (uint32_t)(msi_address >> 32);
    entry[PCIE_MSIX_ENTRY_DATA / 4U] = msi_data;
    entry[PCIE_MSIX_ENTRY_CTRL / 4U] = masked ? PCIE_MSIX_VEC_MASKED : 0U;
    return true;
}

bool pcie_msix_set_enable(
    const struct pcie_ops *ops,
    const struct pcie_device_info *dev,
    const struct pcie_msix_cap *cap,
    bool enable,
    bool function_mask
)
{
    uint32_t cap0;
    uint16_t msg_ctrl;

    if (
        !pcie_ops_valid(ops)
        || dev == NULL
        || cap == NULL
        || !cap->present
        || cap->cap_offset < 0x40U
        || cap->cap_offset > 0xf4U
        || (cap->cap_offset & 3U) != 0U
    ) {
        return false;
    }
    cap0 = ops->cfg_read32(
        ops->context, dev->bus, dev->dev, dev->func, (uint16_t)cap->cap_offset
    );
    if (cap0 == UINT32_C(0xffffffff) || (cap0 & 0xffU) != PCIE_CAP_ID_MSIX) {
        return false;
    }
    if (enable) {
        uint32_t cmd_status = ops->cfg_read32(
            ops->context, dev->bus, dev->dev, dev->func, PCIE_REG_COMMAND_STATUS
        );

        if (cmd_status == UINT32_C(0xffffffff)) {
            return false;
        }
        ops->cfg_write32(
            ops->context, dev->bus, dev->dev, dev->func,
            PCIE_REG_COMMAND_STATUS, (cmd_status & 0xffffU) | PCIE_CMD_INTX_DISABLE
        );
    }
    msg_ctrl = (uint16_t)((cap0 >> 16) & 0xffffU);
    if (enable) {
        msg_ctrl |= PCIE_MSIX_CTRL_ENABLE;
    } else {
        msg_ctrl &= (uint16_t)~PCIE_MSIX_CTRL_ENABLE;
    }
    if (function_mask) {
        msg_ctrl |= PCIE_MSIX_CTRL_FMASK;
    } else {
        msg_ctrl &= (uint16_t)~PCIE_MSIX_CTRL_FMASK;
    }
    cap0 = (cap0 & 0xffffU) | ((uint32_t)msg_ctrl << 16);
    ops->cfg_write32(
        ops->context, dev->bus, dev->dev, dev->func, (uint16_t)cap->cap_offset, cap0
    );
    return true;
}
