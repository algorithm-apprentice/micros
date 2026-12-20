#ifndef MICROS_LIB_NVME_NVME_H
#define MICROS_LIB_NVME_NVME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/blk.h"

enum {
    NVME_PAGE_SIZE = 4096,
    NVME_QUEUE_DEPTH = 64,
    NVME_BOUNCE_PAGES = 4,
    NVME_BOUNCE_BYTES = NVME_BOUNCE_PAGES * NVME_PAGE_SIZE,
    NVME_MAX_TRANSFER_SECTORS = NVME_BOUNCE_BYTES / BLK_SECTOR_SIZE,
    NVME_DMA_PAGE_COUNT = 5 + NVME_BOUNCE_PAGES, /* ASQ, ACQ, IOSQ, IOCQ, PRP list, 4x bounce */

    /* NVMe Controller BAR0 Register Offsets */
    NVME_REG_CAP = 0x00,
    NVME_REG_VS = 0x08,
    NVME_REG_INTMS = 0x0c,
    NVME_REG_INTMC = 0x10,
    NVME_REG_CC = 0x14,
    NVME_REG_CSTS = 0x1c,
    NVME_REG_AQA = 0x24,
    NVME_REG_ASQ = 0x28,
    NVME_REG_ACQ = 0x30,
    NVME_REG_DBS = 0x1000,

    /* CC / CSTS bits */
    NVME_CC_EN = 1U << 0,
    NVME_CC_IOSQES_64B = 6U << 16,
    NVME_CC_IOCQES_16B = 4U << 20,
    NVME_CSTS_RDY = 1U << 0,
    NVME_CSTS_CFS = 1U << 1,

    /* Admin Opcodes */
    NVME_ADMIN_CREATE_IOSQ = 0x01,
    NVME_ADMIN_CREATE_IOCQ = 0x05,
    NVME_ADMIN_IDENTIFY = 0x06,

    /* NVM I/O Opcodes */
    NVME_CMD_FLUSH = 0x00,
    NVME_CMD_WRITE = 0x01,
    NVME_CMD_READ = 0x02,
};

struct nvme_sqe {
    uint8_t opcode;
    uint8_t flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t rsvd2;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
};

struct nvme_cqe {
    uint32_t dw0;
    uint32_t dw1;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;
};

_Static_assert(sizeof(struct nvme_sqe) == 64U, "NVMe SQE must be 64 bytes");
_Static_assert(sizeof(struct nvme_cqe) == 16U, "NVMe CQE must be 16 bytes");

/* 9 page-aligned 4 KiB DMA pages (36 KiB total). */
struct nvme_dma {
    struct nvme_sqe asq[NVME_QUEUE_DEPTH];
    struct nvme_cqe acq[NVME_QUEUE_DEPTH];
    uint8_t acq_pad[NVME_PAGE_SIZE - NVME_QUEUE_DEPTH * sizeof(struct nvme_cqe)];
    struct nvme_sqe iosq[NVME_QUEUE_DEPTH];
    struct nvme_cqe iocq[NVME_QUEUE_DEPTH];
    uint8_t iocq_pad[NVME_PAGE_SIZE - NVME_QUEUE_DEPTH * sizeof(struct nvme_cqe)];
    uint64_t prp_list[NVME_PAGE_SIZE / sizeof(uint64_t)];
    uint8_t bounce[NVME_BOUNCE_BYTES];
};

_Static_assert(
    sizeof(struct nvme_dma) == NVME_DMA_PAGE_COUNT * NVME_PAGE_SIZE,
    "NVMe DMA pool must be exactly 9 pages"
);

struct nvme_mmio_ops {
    void *context;
    uint32_t (*read32)(void *context, uintptr_t base, uint32_t offset);
    void (*write32)(void *context, uintptr_t base, uint32_t offset, uint32_t value);
    uint64_t (*read64)(void *context, uintptr_t base, uint32_t offset);
    void (*write64)(void *context, uintptr_t base, uint32_t offset, uint64_t value);
    void (*fence)(void *context);
    uint64_t (*virt_to_phys)(void *context, const void *ptr);
    uint64_t (*now_ms)(void *context);
};

struct nvme_device {
    bool initialized;
    uintptr_t mmio_base;
    uint32_t bar_length;
    uint32_t doorbell_stride_bytes;
    uint32_t max_queue_entries;
    uint32_t max_io_bytes;
    uint32_t nsid;
    uint32_t lba_size;
    uint64_t lba_count;
    uint16_t next_cid;
    uint16_t asq_tail;
    uint16_t acq_head;
    uint8_t acq_phase;
    uint16_t iosq_tail;
    uint16_t iocq_head;
    uint8_t iocq_phase;
    uint32_t irq_source;
    struct nvme_dma *dma;
    struct blk_device_info info;
};

bool nvme_init(
    struct nvme_device *dev,
    struct nvme_dma *dma,
    const struct nvme_mmio_ops *ops,
    uintptr_t mmio_base,
    uint32_t bar_length,
    uint32_t irq_source,
    bool use_irq
);

bool nvme_read(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops,
    uint64_t sector_lba,
    uint32_t sector_count,
    uint8_t *dst
);

bool nvme_write(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops,
    uint64_t sector_lba,
    uint32_t sector_count,
    const uint8_t *src
);

bool nvme_flush(
    struct nvme_device *dev,
    const struct nvme_mmio_ops *ops
);

#endif
