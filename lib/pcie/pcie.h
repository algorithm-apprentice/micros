#ifndef MICROS_LIB_PCIE_PCIE_H
#define MICROS_LIB_PCIE_PCIE_H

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
    PCIE_REG_IRQ_LINE_PIN = 0x3c,

    /* Command register bits */
    PCIE_CMD_IO_SPACE = 0x0001U,
    PCIE_CMD_MEM_SPACE = 0x0002U,
    PCIE_CMD_BUS_MASTER = 0x0004U,
    PCIE_CMD_INTX_DISABLE = 0x0400U,

    /* NVMe class/subclass/prog-if */
    PCIE_CLASS_MASS_STORAGE = 0x01U,
    PCIE_SUBCLASS_NVM = 0x08U,
    PCIE_PROGIF_NVME = 0x02U,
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

bool pcie_assign_bar0_and_enable(
    const struct pcie_ops *ops,
    const struct pcie_bus_info *bus_info,
    uint64_t *mmio32_cursor,
    struct pcie_device_info *dev,
    bool disable_intx
);

#endif
