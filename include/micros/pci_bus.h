#ifndef MICROS_PCI_BUS_H
#define MICROS_PCI_BUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/pcie/pcie.h"

/*
 * Independent user-space PCI bus enumeration & delegation service protocol
 * and portable core state machine (ADR-0270).
 */
#define PCI_BUS_SOCKET_PATH "/var/run/pci.sock"
#define PCI_BUS_PROTO_MAGIC UINT32_C(0x50434942)
#define PCI_BUS_PROTO_VERSION UINT32_C(1)
#define PCI_BUS_LU_MAGIC UINT32_C(0x5043494c)
#define PCI_BUS_LU_VERSION UINT32_C(1)

enum {
    PCI_BUS_MAX_DEVICES = 32,
    PCI_BUS_DRIVER_NAME_MAX = 24,
};

enum pci_bus_op {
    PCI_BUS_OP_LIST = 1,
    PCI_BUS_OP_CLAIM = 2,
    PCI_BUS_OP_RELEASE = 3,
    PCI_BUS_OP_ENABLE_BAR0 = 4,
    PCI_BUS_OP_CFG_READ32 = 5,
    PCI_BUS_OP_RESCAN = 6,
    PCI_BUS_OP_STATS = 7,
};

enum pci_bus_status {
    PCI_BUS_OK = 0,
    PCI_BUS_ERR_INVAL = -22,
    PCI_BUS_ERR_PERM = -1,
    PCI_BUS_ERR_NOENT = -2,
    PCI_BUS_ERR_BUSY = -16,
    PCI_BUS_ERR_NODEV = -19,
    PCI_BUS_ERR_IO = -5,
};

struct pci_bus_req {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t flags;
    uint8_t bus;
    uint8_t dev;
    uint8_t func;
    uint8_t reserved0;
    uint32_t reg_offset;
    uint32_t value;
    char driver_name[PCI_BUS_DRIVER_NAME_MAX];
    uint32_t reserved1[2];
};

struct pci_bus_resp_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    int32_t status;
    uint32_t count;
    uint32_t value;
    uint64_t aux64;
};

struct pci_bus_dev_wire {
    uint8_t bus;
    uint8_t dev;
    uint8_t func;
    uint8_t header_type;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t prog_if;
    uint8_t rev_id;
    uint8_t irq_pin;
    uint8_t bar0_is_64bit;
    uint8_t claimed;
    uint8_t reserved0;
    uint32_t irq_source;
    uint32_t reserved1;
    uint64_t bar0_base;
    uint64_t bar0_size;
    uint64_t owner_pid;
    char driver_name[PCI_BUS_DRIVER_NAME_MAX];
};

struct pci_bus_stats_wire {
    uint32_t device_count;
    uint32_t claimed_count;
    uint32_t scan_count;
    uint32_t req_count;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
    uint64_t mmio32_cursor;
};

struct pci_bus_lu_claim {
    uint8_t bus;
    uint8_t dev;
    uint8_t func;
    uint8_t bar0_assigned;
    uint8_t bar0_is_64bit;
    uint8_t reserved[3];
    uint64_t owner_pid;
    uint64_t bar0_base;
    uint64_t bar0_size;
    char driver_name[PCI_BUS_DRIVER_NAME_MAX];
};

struct pci_bus_lu_state {
    uint32_t magic;
    uint32_t version;
    uint64_t mmio32_cursor;
    uint32_t scan_count;
    uint32_t req_count;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
    uint32_t claim_count;
    uint32_t reserved;
    struct pci_bus_lu_claim claims[PCI_BUS_MAX_DEVICES];
};

_Static_assert(sizeof(struct pci_bus_req) == 60U, "pci_bus_req wire ABI");
_Static_assert(sizeof(struct pci_bus_resp_hdr) == 32U, "pci_bus_resp_hdr wire ABI");
_Static_assert(sizeof(struct pci_bus_dev_wire) == 72U, "pci_bus_dev_wire wire ABI");
_Static_assert(sizeof(struct pci_bus_stats_wire) == 32U, "pci_bus_stats_wire wire ABI");
_Static_assert(sizeof(struct pci_bus_lu_state) <= 4096U, "pci_bus_lu_state must fit SEF 4 KiB grant");

struct pci_bus_device_slot {
    struct pcie_device_info hw;
    uint8_t rev_id;
    bool claimed;
    bool bar0_assigned;
    uint64_t owner_pid;
    char driver_name[PCI_BUS_DRIVER_NAME_MAX];
};

struct pci_bus_state {
    struct pcie_bus_info bus_info;
    uint64_t mmio32_cursor;
    size_t device_count;
    struct pci_bus_device_slot devices[PCI_BUS_MAX_DEVICES];
    struct pci_bus_lu_claim rescan_saved[PCI_BUS_MAX_DEVICES];
    struct pcie_device_info rescan_raw[PCI_BUS_MAX_DEVICES];
    uint32_t scan_count;
    uint32_t req_count;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
};

void pci_bus_init(struct pci_bus_state *st, const struct pcie_bus_info *bus_info);

size_t pci_bus_rescan(struct pci_bus_state *st, const struct pcie_ops *ops);

int32_t pci_bus_claim(
    struct pci_bus_state *st,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    const char *driver_name,
    uint64_t owner_pid,
    bool caller_is_root
);

int32_t pci_bus_release(
    struct pci_bus_state *st,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    bool caller_is_root
);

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
);

int32_t pci_bus_enable_bar0(
    struct pci_bus_state *st,
    const struct pcie_ops *ops,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    bool caller_is_root,
    uint64_t *bar0_base_out,
    uint64_t *bar0_size_out
);

int32_t pci_bus_cfg_read32(
    const struct pci_bus_state *st,
    const struct pcie_ops *ops,
    uint8_t bus,
    uint8_t dev,
    uint8_t func,
    uint32_t reg_offset,
    bool caller_is_root,
    uint32_t *val_out
);

size_t pci_bus_export_list(
    const struct pci_bus_state *st,
    struct pci_bus_dev_wire *out,
    size_t cap
);

void pci_bus_export_stats(
    const struct pci_bus_state *st,
    struct pci_bus_stats_wire *out
);

void pci_bus_save_lu_state(
    const struct pci_bus_state *st,
    struct pci_bus_lu_state *out
);

bool pci_bus_restore_lu_state(
    struct pci_bus_state *st,
    const struct pci_bus_lu_state *in
);

const char *pci_bus_class_name(uint8_t class_code, uint8_t subclass);
const char *pci_bus_vendor_name(uint16_t vendor_id);
bool pci_bus_parse_bdf(const char *str, uint8_t *bus_out, uint8_t *dev_out, uint8_t *func_out);

#endif
