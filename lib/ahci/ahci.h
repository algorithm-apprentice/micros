#ifndef AHCI_AHCI_H
#define AHCI_AHCI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/blk.h"

/*
 * Pure user-space AHCI 1.3.1 (SATA) Host Bus Adapter driver (ADR-0271).
 * Freestanding C17 with zero implicit memory libcalls.
 */
enum {
    AHCI_PAGE_SIZE = 4096,
    AHCI_BOUNCE_PAGES = 4,
    AHCI_BOUNCE_BYTES = AHCI_BOUNCE_PAGES * AHCI_PAGE_SIZE,
    AHCI_MAX_TRANSFER_SECTORS = AHCI_BOUNCE_BYTES / BLK_SECTOR_SIZE,
    AHCI_DMA_PAGE_COUNT = 1 + AHCI_BOUNCE_PAGES, /* 1 cmd/fis/tbl page + 4 bounce pages */
    AHCI_MAX_PORTS = 32,
    AHCI_CMD_LIST_SLOTS = 32,
    AHCI_PRDT_ENTRIES = 8,

    /* Generic Host Control registers */
    AHCI_REG_CAP = 0x00,
    AHCI_REG_GHC = 0x04,
    AHCI_REG_IS = 0x08,
    AHCI_REG_PI = 0x0c,
    AHCI_REG_VS = 0x10,

    /* GHC bits */
    AHCI_GHC_HR = 1U << 0,
    AHCI_GHC_IE = 1U << 1,

    /* Per-port register base and offsets */
    AHCI_PORT_BASE = 0x100,
    AHCI_PORT_STRIDE = 0x80,
    AHCI_PORT_CLB = 0x00,
    AHCI_PORT_CLBU = 0x04,
    AHCI_PORT_FB = 0x08,
    AHCI_PORT_FBU = 0x0c,
    AHCI_PORT_IS = 0x10,
    AHCI_PORT_IE = 0x14,
    AHCI_PORT_CMD = 0x18,
    AHCI_PORT_TFD = 0x20,
    AHCI_PORT_SIG = 0x24,
    AHCI_PORT_SSTS = 0x28,
    AHCI_PORT_SERR = 0x30,
    AHCI_PORT_CI = 0x38,

    /* PxCMD bits */
    AHCI_PXCMD_ST = 1U << 0,
    AHCI_PXCMD_SUD = 1U << 1,
    AHCI_PXCMD_POD = 1U << 2,
    AHCI_PXCMD_FRE = 1U << 4,
    AHCI_PXCMD_FR = 1U << 14,
    AHCI_PXCMD_CR = 1U << 15,

    /* PxTFD bits */
    AHCI_PXTFD_ERR = 1U << 0,
    AHCI_PXTFD_DRQ = 1U << 3,
    AHCI_PXTFD_BSY = 1U << 7,

    /* PxIS error bits */
    AHCI_PXIS_IFS = 1U << 27,
    AHCI_PXIS_HBDS = 1U << 28,
    AHCI_PXIS_HBFS = 1U << 29,
    AHCI_PXIS_TFES = 1U << 30,
    AHCI_PXIS_FATAL_MASK = AHCI_PXIS_IFS | AHCI_PXIS_HBDS | AHCI_PXIS_HBFS | AHCI_PXIS_TFES,

    /* Device signatures */
    AHCI_SIG_ATA = 0x00000101U,

    /* FIS types and ATA commands */
    AHCI_FIS_TYPE_REG_H2D = 0x27U,
    ATA_CMD_READ_DMA_EXT = 0x25U,
    ATA_CMD_WRITE_DMA_EXT = 0x35U,
    ATA_CMD_FLUSH_CACHE_EXT = 0xeaU,
    ATA_CMD_IDENTIFY = 0xecU,
};

#define AHCI_CAP_S64A UINT32_C(0x80000000)
#define AHCI_GHC_AE UINT32_C(0x80000000)

struct ahci_cmd_header {
    uint16_t flags;   /* CFL[4:0], A[5], W[6], P[7], R[8], B[9], C[10] */
    uint16_t prdtl;   /* PRDT entry count */
    uint32_t prdbc;   /* bytes transferred */
    uint32_t ctba;    /* command table base PA low (128-byte aligned) */
    uint32_t ctbau;   /* command table base PA high */
    uint32_t reserved[4];
};

struct ahci_prdt_entry {
    uint32_t dba;     /* data base PA low (2-byte aligned) */
    uint32_t dbau;    /* data base PA high */
    uint32_t reserved;
    uint32_t dbc;     /* byte count - 1 in bits [21:0], bit 31 = I */
};

struct ahci_cmd_table {
    uint8_t cfis[64];
    uint8_t acmd[16];
    uint8_t reserved[48];
    struct ahci_prdt_entry prdt[AHCI_PRDT_ENTRIES];
};

struct ahci_dma {
    /* Page 0 (4096 B): 1024-B aligned CmdList, 256-B aligned FIS, 128-B aligned CmdTable */
    struct ahci_cmd_header cmd_list[AHCI_CMD_LIST_SLOTS]; /* offset 0x000 (1024 B) */
    uint8_t received_fis[256];                            /* offset 0x400 (256 B) */
    struct ahci_cmd_table cmd_table;                      /* offset 0x500 (256 B) */
    uint8_t pad_meta[AHCI_PAGE_SIZE - 1024 - 256 - sizeof(struct ahci_cmd_table)];
    /* Pages 1..4 (16 KiB): page-aligned DMA bounce buffer */
    uint8_t bounce[AHCI_BOUNCE_BYTES];
};

_Static_assert(sizeof(struct ahci_cmd_header) == 32U, "AHCI command header ABI");
_Static_assert(sizeof(struct ahci_prdt_entry) == 16U, "AHCI PRDT entry ABI");
_Static_assert(sizeof(struct ahci_cmd_table) == 256U, "AHCI command table ABI");
_Static_assert(
    sizeof(struct ahci_dma) == AHCI_DMA_PAGE_COUNT * AHCI_PAGE_SIZE,
    "AHCI DMA layout must match AHCI_DMA_PAGE_COUNT pages"
);

struct ahci_mmio_ops {
    void *context;
    uint32_t (*read32)(void *context, uintptr_t base, uint32_t offset);
    void (*write32)(void *context, uintptr_t base, uint32_t offset, uint32_t value);
    void (*fence)(void *context);
    uint64_t (*virt_to_phys)(void *context, const void *va);
    uint64_t (*now_ms)(void *context);
};

struct ahci_device {
    uintptr_t bar_base;
    uint32_t bar_size;
    uint32_t irq_source;
    uint32_t port_index;
    uint32_t cap;
    uint32_t version;
    bool initialized;
    struct ahci_dma *dma;
    struct blk_device_info info;
};

static inline uint32_t ahci_port_reg_offset(uint32_t port_index, uint32_t reg)
{
    return AHCI_PORT_BASE + port_index * AHCI_PORT_STRIDE + reg;
}

bool ahci_init(
    struct ahci_device *dev,
    struct ahci_dma *dma,
    const struct ahci_mmio_ops *ops,
    uintptr_t bar_base,
    uint32_t bar_size,
    uint32_t irq_source
);

bool ahci_read(
    struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *dst
);

bool ahci_write(
    struct ahci_device *dev,
    const struct ahci_mmio_ops *ops,
    uint64_t lba,
    uint32_t sector_count,
    const uint8_t *src
);

bool ahci_flush(struct ahci_device *dev, const struct ahci_mmio_ops *ops);

#endif
