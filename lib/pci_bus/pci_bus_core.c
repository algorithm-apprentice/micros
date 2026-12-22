#include "micros/pci_bus.h"

#include <string.h>

static bool pci_driver_name_valid(const char *name)
{
    size_t len = 0U;

    if (name == NULL || name[0] == '\0') {
        return false;
    }
    while (len < PCI_BUS_DRIVER_NAME_MAX && name[len] != '\0') {
        char c = name[len];
        bool ok = (c >= 'a' && c <= 'z')
            || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9')
            || c == '_' || c == '-' || c == '.';

        if (!ok) {
            return false;
        }
        ++len;
    }
    return len > 0U && len < PCI_BUS_DRIVER_NAME_MAX;
}

static struct pci_bus_device_slot *pci_find_slot_mut(
    struct pci_bus_state *st,
    uint8_t bus,
    uint8_t dev,
    uint8_t func
)
{
    for (size_t i = 0U; i < st->device_count; ++i) {
        if (
            st->devices[i].hw.bus == bus
            && st->devices[i].hw.dev == dev
            && st->devices[i].hw.func == func
        ) {
            return &st->devices[i];
        }
    }
    return NULL;
}

static const struct pci_bus_device_slot *pci_find_slot_const(
    const struct pci_bus_state *st,
    uint8_t bus,
    uint8_t dev,
    uint8_t func
)
{
    for (size_t i = 0U; i < st->device_count; ++i) {
        if (
            st->devices[i].hw.bus == bus
            && st->devices[i].hw.dev == dev
            && st->devices[i].hw.func == func
        ) {
            return &st->devices[i];
        }
    }
    return NULL;
}

void pci_bus_init(struct pci_bus_state *st, const struct pcie_bus_info *bus_info)
{
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
    if (bus_info != NULL) {
        st->bus_info = *bus_info;
        st->mmio32_cursor = bus_info->mmio32_base;
    }
}

size_t pci_bus_rescan(struct pci_bus_state *st, const struct pcie_ops *ops)
{
    struct pci_bus_lu_claim *saved;
    size_t saved_count = 0U;
    struct pcie_device_info *raw;
    size_t total = 0U;
    uint16_t bus_limit;

    if (st == NULL || ops == NULL || ops->cfg_read32 == NULL) {
        return 0U;
    }
    saved = st->rescan_saved;
    raw = st->rescan_raw;
    /* Preserve active claims and BAR assignments across rescan for surviving BDFs. */
    for (size_t i = 0U; i < st->device_count && saved_count < PCI_BUS_MAX_DEVICES; ++i) {
        if (st->devices[i].claimed || st->devices[i].bar0_assigned) {
            struct pci_bus_lu_claim *c = &saved[saved_count++];

            memset(c, 0, sizeof(*c));
            c->bus = st->devices[i].hw.bus;
            c->dev = st->devices[i].hw.dev;
            c->func = st->devices[i].hw.func;
            c->bar0_assigned = st->devices[i].bar0_assigned ? 1U : 0U;
            c->bar0_is_64bit = st->devices[i].hw.bar0_is_64bit ? 1U : 0U;
            c->owner_pid = st->devices[i].owner_pid;
            c->bar0_base = st->devices[i].hw.bar0_base;
            c->bar0_size = st->devices[i].hw.bar0_size;
            if (st->devices[i].claimed) {
                memcpy(c->driver_name, st->devices[i].driver_name, sizeof(c->driver_name));
            }
        }
    }

    st->device_count = 0U;
    memset(st->devices, 0, sizeof(st->devices));

    /* Scan bus_start (plus secondary buses if bridges are present; cap to 4 buses for bounded runtime). */
    bus_limit = (uint16_t)st->bus_info.bus_start + 3U;
    if (bus_limit > (uint16_t)st->bus_info.bus_end) {
        bus_limit = (uint16_t)st->bus_info.bus_end;
    }
    for (uint16_t b = st->bus_info.bus_start; b <= bus_limit && total < PCI_BUS_MAX_DEVICES; ++b) {
        size_t n = pcie_enumerate_bus(
            ops, &st->bus_info, (uint8_t)b, raw, PCI_BUS_MAX_DEVICES - total
        );

        for (size_t i = 0U; i < n && total < PCI_BUS_MAX_DEVICES; ++i) {
            struct pci_bus_device_slot *slot = &st->devices[total++];
            uint32_t class_rev = ops->cfg_read32(
                ops->context, raw[i].bus, raw[i].dev, raw[i].func, PCIE_REG_CLASS_REV
            );

            slot->hw = raw[i];
            slot->rev_id = (uint8_t)(class_rev & 0xffU);
            slot->claimed = false;
            slot->bar0_assigned = false;
            for (size_t k = 0U; k < saved_count; ++k) {
                if (
                    saved[k].bus == raw[i].bus
                    && saved[k].dev == raw[i].dev
                    && saved[k].func == raw[i].func
                ) {
                    if (saved[k].driver_name[0] != '\0') {
                        slot->claimed = true;
                        slot->owner_pid = saved[k].owner_pid;
                        memcpy(
                            slot->driver_name,
                            saved[k].driver_name,
                            sizeof(slot->driver_name)
                        );
                    }
                    if (saved[k].bar0_assigned != 0U) {
                        slot->bar0_assigned = true;
                        slot->hw.bar0_is_64bit = saved[k].bar0_is_64bit != 0U;
                        slot->hw.bar0_base = saved[k].bar0_base;
                        slot->hw.bar0_size = saved[k].bar0_size;
                    }
                    break;
                }
            }
        }
        /* Stop scanning higher buses if bus_start has no PCI-to-PCI bridge. */
        if (b == st->bus_info.bus_start) {
            bool has_bridge = false;

            for (size_t i = 0U; i < total; ++i) {
                if (st->devices[i].hw.class_code == 0x06U && st->devices[i].hw.subclass == 0x04U) {
                    has_bridge = true;
                    break;
                }
            }
            if (!has_bridge) {
                break;
            }
        }
    }
    st->device_count = total;
    ++st->scan_count;
    return total;
}

int32_t pci_bus_claim(
    struct pci_bus_state *st,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    const char *driver_name,
    uint64_t owner_pid,
    bool caller_is_root
)
{
    struct pci_bus_device_slot *slot;

    if (st == NULL || !pci_driver_name_valid(driver_name)) {
        return PCI_BUS_ERR_INVAL;
    }
    if (!caller_is_root) {
        return PCI_BUS_ERR_PERM;
    }
    slot = pci_find_slot_mut(st, bus, dev, func);
    if (slot == NULL) {
        return PCI_BUS_ERR_NOENT;
    }
    if (slot->claimed) {
        if (strcmp(slot->driver_name, driver_name) == 0 && slot->owner_pid == owner_pid) {
            return PCI_BUS_OK;
        }
        return PCI_BUS_ERR_BUSY;
    }
    slot->claimed = true;
    slot->owner_pid = owner_pid;
    memset(slot->driver_name, 0, sizeof(slot->driver_name));
    strncpy(slot->driver_name, driver_name, sizeof(slot->driver_name) - 1U);
    return PCI_BUS_OK;
}

int32_t pci_bus_release(
    struct pci_bus_state *st,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    bool caller_is_root
)
{
    struct pci_bus_device_slot *slot;

    if (st == NULL) {
        return PCI_BUS_ERR_INVAL;
    }
    if (!caller_is_root) {
        return PCI_BUS_ERR_PERM;
    }
    slot = pci_find_slot_mut(st, bus, dev, func);
    if (slot == NULL) {
        return PCI_BUS_ERR_NOENT;
    }
    if (!slot->claimed) {
        return PCI_BUS_ERR_INVAL;
    }
    slot->claimed = false;
    slot->owner_pid = 0U;
    memset(slot->driver_name, 0, sizeof(slot->driver_name));
    return PCI_BUS_OK;
}

int32_t pci_bus_enable_bar(
    struct pci_bus_state *st,
    const struct pcie_ops *ops,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    uint8_t bar_index,
    bool caller_is_root,
    uint64_t *bar_base_out,
    uint64_t *bar_size_out
)
{
    struct pci_bus_device_slot *slot;
    uint64_t base = 0U;
    uint64_t size = 0U;

    if (st == NULL || ops == NULL || bar_index > 5U) {
        return PCI_BUS_ERR_INVAL;
    }
    if (!caller_is_root) {
        return PCI_BUS_ERR_PERM;
    }
    slot = pci_find_slot_mut(st, bus, dev, func);
    if (slot == NULL) {
        return PCI_BUS_ERR_NOENT;
    }
    if (bar_index == 0U) {
        if (!slot->bar0_assigned) {
            uint64_t slot_cursor = pcie_bdf_mmio32_bar_slot(&st->bus_info, &slot->hw, 0U);
            uint64_t *cursor_ptr = (st->bus_info.mmio32_size >= UINT64_C(0x10000000)
                                    && slot_cursor != 0U)
                ? &slot_cursor
                : &st->mmio32_cursor;

            if (!pcie_assign_bar_and_enable(ops, &st->bus_info, cursor_ptr, &slot->hw, 0U, false)) {
                return PCI_BUS_ERR_NODEV;
            }
            if (cursor_ptr == &slot_cursor && slot_cursor > st->mmio32_cursor) {
                st->mmio32_cursor = slot_cursor;
            }
            slot->bar0_assigned = true;
        }
        base = slot->hw.bar0_base;
        size = slot->hw.bar0_size;
    } else {
        struct pcie_device_info tmp = slot->hw;
        uint64_t slot_cursor = pcie_bdf_mmio32_bar_slot(&st->bus_info, &tmp, bar_index);
        uint64_t *cursor_ptr = (st->bus_info.mmio32_size >= UINT64_C(0x10000000)
                                && slot_cursor != 0U)
            ? &slot_cursor
            : &st->mmio32_cursor;

        if (!pcie_assign_bar_and_enable(ops, &st->bus_info, cursor_ptr, &tmp, bar_index, false)) {
            return PCI_BUS_ERR_NODEV;
        }
        base = tmp.bar0_base;
        size = tmp.bar0_size;
    }
    if (bar_base_out != NULL) {
        *bar_base_out = base;
    }
    if (bar_size_out != NULL) {
        *bar_size_out = size;
    }
    return PCI_BUS_OK;
}

int32_t pci_bus_enable_bar0(
    struct pci_bus_state *st,
    const struct pcie_ops *ops,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    bool caller_is_root,
    uint64_t *bar0_base_out,
    uint64_t *bar0_size_out
)
{
    return pci_bus_enable_bar(
        st, ops, bus, dev, func, 0U, caller_is_root, bar0_base_out, bar0_size_out
    );
}

int32_t pci_bus_cfg_read32(
    const struct pci_bus_state *st,
    const struct pcie_ops *ops,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    uint32_t reg_offset,
    bool caller_is_root,
    uint32_t *val_out
)
{
    if (
        st == NULL
        || ops == NULL
        || ops->cfg_read32 == NULL
        || val_out == NULL
        || (reg_offset & 3U) != 0U
        || reg_offset >= 256U
    ) {
        return PCI_BUS_ERR_INVAL;
    }
    if (reg_offset >= 64U && !caller_is_root) {
        return PCI_BUS_ERR_PERM;
    }
    if (pci_find_slot_const(st, bus, dev, func) == NULL) {
        return PCI_BUS_ERR_NOENT;
    }
    *val_out = ops->cfg_read32(ops->context, bus, dev, func, (uint16_t)reg_offset);
    return PCI_BUS_OK;
}

size_t pci_bus_export_list(
    const struct pci_bus_state *st,
    struct pci_bus_dev_wire *out,
    size_t cap
)
{
    size_t n;

    if (st == NULL || out == NULL || cap == 0U) {
        return 0U;
    }
    n = st->device_count < cap ? st->device_count : cap;
    for (size_t i = 0U; i < n; ++i) {
        const struct pci_bus_device_slot *s = &st->devices[i];
        struct pci_bus_dev_wire *w = &out[i];

        memset(w, 0, sizeof(*w));
        w->bus = s->hw.bus;
        w->dev = s->hw.dev;
        w->func = s->hw.func;
        w->header_type = s->hw.header_type;
        w->vendor_id = s->hw.vendor_id;
        w->device_id = s->hw.device_id;
        w->class_code = s->hw.class_code;
        w->subclass = s->hw.subclass;
        w->prog_if = s->hw.prog_if;
        w->rev_id = s->rev_id;
        w->irq_pin = s->hw.irq_pin;
        w->bar0_is_64bit = s->hw.bar0_is_64bit ? 1U : 0U;
        w->claimed = s->claimed ? 1U : 0U;
        w->irq_source = s->hw.irq_source;
        w->bar0_base = s->hw.bar0_base;
        w->bar0_size = s->hw.bar0_size;
        w->owner_pid = s->owner_pid;
        memcpy(w->driver_name, s->driver_name, sizeof(w->driver_name));
    }
    return n;
}

void pci_bus_export_stats(
    const struct pci_bus_state *st,
    struct pci_bus_stats_wire *out
)
{
    uint32_t claimed = 0U;

    if (st == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    for (size_t i = 0U; i < st->device_count; ++i) {
        if (st->devices[i].claimed) {
            ++claimed;
        }
    }
    out->device_count = (uint32_t)st->device_count;
    out->claimed_count = claimed;
    out->scan_count = st->scan_count;
    out->req_count = st->req_count;
    out->lu_transfers = st->lu_transfers;
    out->lu_rollbacks = st->lu_rollbacks;
    out->mmio32_cursor = st->mmio32_cursor;
}

void pci_bus_save_lu_state(
    const struct pci_bus_state *st,
    struct pci_bus_lu_state *out
)
{
    if (st == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->magic = PCI_BUS_LU_MAGIC;
    out->version = PCI_BUS_LU_VERSION;
    out->mmio32_cursor = st->mmio32_cursor;
    out->scan_count = st->scan_count;
    out->req_count = st->req_count;
    out->lu_transfers = st->lu_transfers;
    out->lu_rollbacks = st->lu_rollbacks;
    for (size_t i = 0U; i < st->device_count && out->claim_count < PCI_BUS_MAX_DEVICES; ++i) {
        const struct pci_bus_device_slot *s = &st->devices[i];

        if (!s->claimed && !s->bar0_assigned) {
            continue;
        }
        {
            struct pci_bus_lu_claim *c = &out->claims[out->claim_count++];

            c->bus = s->hw.bus;
            c->dev = s->hw.dev;
            c->func = s->hw.func;
            c->bar0_assigned = s->bar0_assigned ? 1U : 0U;
            c->bar0_is_64bit = s->hw.bar0_is_64bit ? 1U : 0U;
            c->owner_pid = s->owner_pid;
            c->bar0_base = s->hw.bar0_base;
            c->bar0_size = s->hw.bar0_size;
            if (s->claimed) {
                memcpy(c->driver_name, s->driver_name, sizeof(c->driver_name));
            }
        }
    }
}

bool pci_bus_restore_lu_state(
    struct pci_bus_state *st,
    const struct pci_bus_lu_state *in
)
{
    if (
        st == NULL
        || in == NULL
        || in->magic != PCI_BUS_LU_MAGIC
        || in->version != PCI_BUS_LU_VERSION
        || in->claim_count > PCI_BUS_MAX_DEVICES
    ) {
        return false;
    }
    if (
        in->mmio32_cursor >= st->bus_info.mmio32_base
        && in->mmio32_cursor <= st->bus_info.mmio32_base + st->bus_info.mmio32_size
    ) {
        st->mmio32_cursor = in->mmio32_cursor;
    }
    st->scan_count = in->scan_count;
    st->req_count = in->req_count;
    st->lu_transfers = in->lu_transfers + 1U;
    st->lu_rollbacks = in->lu_rollbacks;
    for (uint32_t k = 0U; k < in->claim_count; ++k) {
        const struct pci_bus_lu_claim *c = &in->claims[k];
        struct pci_bus_device_slot *slot = pci_find_slot_mut(st, c->bus, c->dev, c->func);

        if (slot == NULL) {
            continue;
        }
        if (c->driver_name[0] != '\0') {
            char safe_name[PCI_BUS_DRIVER_NAME_MAX];

            memcpy(safe_name, c->driver_name, sizeof(safe_name));
            safe_name[sizeof(safe_name) - 1U] = '\0';
            if (pci_driver_name_valid(safe_name)) {
                slot->claimed = true;
                slot->owner_pid = c->owner_pid;
                memcpy(slot->driver_name, safe_name, sizeof(slot->driver_name));
            }
        }
        if (c->bar0_assigned != 0U) {
            slot->bar0_assigned = true;
            slot->hw.bar0_is_64bit = c->bar0_is_64bit != 0U;
            slot->hw.bar0_base = c->bar0_base;
            slot->hw.bar0_size = c->bar0_size;
        }
    }
    return true;
}

const char *pci_bus_class_name(uint8_t class_code, uint8_t subclass)
{
    if (class_code == 0x01U) {
        if (subclass == 0x06U) {
            return "SATA controller";
        }
        if (subclass == 0x08U) {
            return "Non-Volatile memory controller";
        }
        return "Mass storage controller";
    }
    if (class_code == 0x02U) {
        return subclass == 0x00U ? "Ethernet controller" : "Network controller";
    }
    if (class_code == 0x03U) {
        return "Display controller";
    }
    if (class_code == 0x06U) {
        if (subclass == 0x00U) {
            return "Host bridge";
        }
        if (subclass == 0x04U) {
            return "PCI bridge";
        }
        return "Bridge";
    }
    if (class_code == 0x0cU && subclass == 0x03U) {
        return "USB controller";
    }
    return "PCI device";
}

const char *pci_bus_vendor_name(uint16_t vendor_id)
{
    switch (vendor_id) {
    case 0x1b36U: return "Red Hat, Inc. (QEMU)";
    case 0x1af4U: return "Red Hat, Inc. (VirtIO)";
    case 0x8086U: return "Intel Corporation";
    case 0x1234U: return "QEMU";
    default: return "Unknown vendor";
    }
}

static int parse_hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

bool pci_bus_parse_bdf(const char *str, uint8_t *bus_out, uint8_t *dev_out, uint8_t *func_out)
{
    int b0, b1, d0, d1, f0;
    uint8_t dev;
    uint8_t func;

    if (str == NULL || bus_out == NULL || dev_out == NULL || func_out == NULL) {
        return false;
    }
    /* Accept exact "BB:DD.F" (7 chars) */
    if (strlen(str) != 7U || str[2] != ':' || str[5] != '.') {
        return false;
    }
    b0 = parse_hex_digit(str[0]);
    b1 = parse_hex_digit(str[1]);
    d0 = parse_hex_digit(str[3]);
    d1 = parse_hex_digit(str[4]);
    f0 = parse_hex_digit(str[6]);
    if (b0 < 0 || b1 < 0 || d0 < 0 || d1 < 0 || f0 < 0) {
        return false;
    }
    dev = (uint8_t)((d0 << 4) | d1);
    func = (uint8_t)f0;
    if (dev >= PCIE_MAX_DEVICES || func >= PCIE_MAX_FUNCTIONS) {
        return false;
    }
    *bus_out = (uint8_t)((b0 << 4) | b1);
    *dev_out = dev;
    *func_out = func;
    return true;
}
