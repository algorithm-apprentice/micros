#ifndef PCIE_PCIE_H
#define PCIE_PCIE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PCIE_MAX_DEVICES = 32,
    PCIE_MAX_FUNCTIONS = 8,
    PCIE_CONFIG_PAGE_SIZE = 4096,

    /* Standard PCI Configuration Space register offsets */
    PCIE_REG_VENDOR_DEVICE = 0x00,
    PCIE_REG_COMMAND_STATUS = 0x04,
    PCIE_REG_CLASS_REV = 0x08,
    PCIE_REG_HEADER_TYPE = 0x0c,
    PCIE_REG_BAR0 = 0x10,
    PCIE_REG_BAR1 = 0x14,
    PCIE_REG_BAR5 = 0x24,
    PCIE_REG_CAP_PTR = 0x34,
    PCIE_REG_IRQ_LINE_PIN = 0x3c,

    /* Status register bits (in upper 16 bits of PCIE_REG_COMMAND_STATUS) */
    PCIE_STATUS_CAP_LIST = 0x00100000U,

    /* Standard PCI Capability IDs */
    PCIE_CAP_ID_MSIX = 0x11U,

    /* MSI-X Message Control bits (upper 16 bits of cap dword 0) */
    PCIE_MSIX_CTRL_ENABLE = 0x8000U,
    PCIE_MSIX_CTRL_FMASK = 0x4000U,
    PCIE_MSIX_CTRL_TABLE_MASK = 0x07ffU,

    /* MSI-X Table Entry layout (16 bytes per vector) */
    PCIE_MSIX_ENTRY_SIZE = 16U,
    PCIE_MSIX_ENTRY_ADDR_LO = 0x00U,
    PCIE_MSIX_ENTRY_ADDR_HI = 0x04U,
    PCIE_MSIX_ENTRY_DATA = 0x08U,
    PCIE_MSIX_ENTRY_CTRL = 0x0cU,
    PCIE_MSIX_VEC_MASKED = 0x00000001U,

    /* Command register bits */
    PCIE_CMD_IO_SPACE = 0x0001U,
    PCIE_CMD_MEM_SPACE = 0x0002U,
    PCIE_CMD_BUS_MASTER = 0x0004U,
    PCIE_CMD_INTX_DISABLE = 0x0400U,

    /* Standard PCIe class/subclass/prog-if tuples */
    PCIE_CLASS_MASS_STORAGE = 0x01U,
    PCIE_SUBCLASS_SATA = 0x06U,
    PCIE_PROGIF_AHCI = 0x01U,
    PCIE_SUBCLASS_NVM = 0x08U,
    PCIE_PROGIF_NVME = 0x02U,

    PCIE_CLASS_NETWORK = 0x02U,
    PCIE_SUBCLASS_ETHERNET = 0x00U,
    PCIE_PROGIF_ETHERNET = 0x00U,

    PCIE_CLASS_SERIAL_BUS = 0x0cU,
    PCIE_SUBCLASS_USB = 0x03U,
    PCIE_PROGIF_XHCI = 0x30U,
};

struct pcie_ops {
    void *context;
    uint32_t (*cfg_read32)(
        void *context, uint8_t bus, uint8_t dev, uint8_t func, uint16_t reg
    );
    void (*cfg_write32)(
        void *context, uint8_t bus, uint8_t dev, uint8_t func, uint16_t reg, uint32_t value
    );
};

struct pcie_bus_info {
    uint64_t ecam_base;
    uint64_t ecam_size;
    uint64_t mmio32_base;
    uint64_t mmio32_size;
    uint8_t bus_start;
    uint8_t bus_end;
    uint32_t intx_irqs[4];
};

struct pcie_device_info {
    uint8_t bus;
    uint8_t dev;
    uint8_t func;
    uint8_t header_type;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t prog_if;
    uint8_t irq_pin;
    uint32_t irq_source;
    uint64_t bar0_base;
    uint64_t bar0_size;
    bool bar0_is_64bit;
};

uint32_t pcie_swizzle_intx(const uint32_t intx_irqs[4], uint8_t dev, uint8_t irq_pin);

size_t pcie_enumerate_bus(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint8_t bus,
    struct pcie_device_info *devices_out,
    size_t capacity
);

bool pcie_find_class(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint8_t class_code,
    uint8_t subclass,
    uint8_t prog_if,
    struct pcie_device_info *device_out
);

uint64_t pcie_bdf_mmio32_slot(
    const struct pcie_bus_info *bus_info,
    const struct pcie_device_info *dev
);

uint64_t pcie_bdf_mmio32_bar_slot(
    const struct pcie_bus_info *bus_info,
    const struct pcie_device_info *dev,
    uint8_t bar_index
);

bool pcie_assign_bar_and_enable(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint64_t *mmio32_cursor,
    struct pcie_device_info *dev,
    uint8_t bar_index,
    bool disable_intx
);

struct pcie_msix_cap {
    bool present;
    uint8_t cap_offset;
    uint8_t table_bir;
    uint8_t pba_bir;
    uint16_t table_size;
    uint16_t reserved;
    uint32_t table_offset;
    uint32_t pba_offset;
};

bool pcie_assign_bar0_and_enable(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint64_t *mmio32_cursor,
    struct pcie_device_info *dev,
    bool disable_intx
);

bool pcie_find_msix(
    const struct pcie_ops *ops,
    const struct pcie_device_info *dev,
    struct pcie_msix_cap *cap_out
);

bool pcie_msix_program_entry(
    uintptr_t bar_va,
    size_t bar_size,
    const struct pcie_msix_cap *cap,
    uint16_t vector_index,
    uint64_t msi_address,
    uint32_t msi_data,
    bool masked
);

bool pcie_msix_set_enable(
    const struct pcie_ops *ops,
    const struct pcie_device_info *dev,
    const struct pcie_msix_cap *cap,
    bool enable,
    bool function_mask
);

#endif
