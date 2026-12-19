#ifndef MICROS_LIB_VIRTIO_VIRTIO_BLK_H
#define MICROS_LIB_VIRTIO_VIRTIO_BLK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/blk.h"
#include "micros/fdt.h"
#include "micros/virtio_mmio.h"

enum {
    MICROS_VIRTIO_BLK_QUEUE_SIZE = 8,
#if defined(__riscv)
    MICROS_VIRTIO_BLK_POLL_LIMIT = 200000000,
#else
    MICROS_VIRTIO_BLK_POLL_LIMIT = 10000000,
#endif
    MICROS_VIRTIO_BLK_RESET_POLL_LIMIT = 100000,
    MICROS_VIRTIO_BLK_CONFIG_RETRIES = 16,
};

#define MICROS_VIRTIO_BLK_F_RO UINT32_C(1u << 5)
#define MICROS_VIRTIO_BLK_F_FLUSH UINT32_C(1u << 9)

#define MICROS_VIRTIO_BLK_T_IN UINT32_C(0)
#define MICROS_VIRTIO_BLK_T_OUT UINT32_C(1)
#define MICROS_VIRTIO_BLK_T_FLUSH UINT32_C(4)

#define MICROS_VIRTIO_BLK_S_OK UINT8_C(0)
#define MICROS_VIRTIO_BLK_S_IOERR UINT8_C(1)
#define MICROS_VIRTIO_BLK_S_UNSUPP UINT8_C(2)

struct micros_virtq_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[MICROS_VIRTIO_BLK_QUEUE_SIZE];
    uint16_t used_event;
};

struct micros_virtq_used {
    uint16_t flags;
    uint16_t idx;
    struct micros_virtq_used_elem ring[MICROS_VIRTIO_BLK_QUEUE_SIZE];
    uint16_t avail_event;
};

struct micros_virtio_blk_req_header {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
};

/*
 * Two independent 4 KiB DMA pages so user-space pinned pages never need
 * physical contiguity across page boundaries (ADR-0265). Callers must place
 * the struct at a 4 KiB-aligned virtual address (e.g. via micros_virtio_align_page):
 *   page 0: bounce[4096]
 *   page 1: desc + avail + used + req header + status byte
 */
struct micros_virtio_blk_queue_layout {
    _Alignas(16) struct micros_virtq_desc desc[MICROS_VIRTIO_BLK_QUEUE_SIZE];
    _Alignas(2) struct micros_virtq_avail avail;
    _Alignas(4) struct micros_virtq_used used;
    _Alignas(8) struct micros_virtio_blk_req_header header;
    volatile uint8_t status;
};

struct micros_virtio_blk_dma {
    _Alignas(16) uint8_t bounce[MICROS_BLK_MAX_TRANSFER_BYTES];
    _Alignas(16) struct micros_virtq_desc desc[MICROS_VIRTIO_BLK_QUEUE_SIZE];
    _Alignas(2) struct micros_virtq_avail avail;
    _Alignas(4) struct micros_virtq_used used;
    _Alignas(8) struct micros_virtio_blk_req_header header;
    volatile uint8_t status;
    uint8_t page1_pad[4096U - sizeof(struct micros_virtio_blk_queue_layout)];
};

_Static_assert(
    sizeof(struct micros_virtio_blk_dma) == 2U * 4096U,
    "micros_virtio_blk_dma must occupy exactly 2 DMA pages"
);
_Static_assert(
    offsetof(struct micros_virtio_blk_dma, desc) == 4096U,
    "micros_virtio_blk_dma virtqueue metadata must start on page 1"
);

enum micros_virtio_blk_async_status {
    MICROS_VIRTIO_BLK_ASYNC_OK = 0,
    MICROS_VIRTIO_BLK_ASYNC_PENDING = 1,
    MICROS_VIRTIO_BLK_ASYNC_ERROR = 2,
};

struct micros_virtio_blk_device {
    bool initialized;
    bool async_pending;
    uint32_t slot_index;
    uint32_t irq_source;
    uint32_t async_sector_count;
    uintptr_t mmio_base;
    struct micros_blk_device_info info;
    uint16_t avail_idx;
    uint16_t last_used_idx;
    struct micros_virtio_blk_dma *dma;
};

void micros_virtio_blk_reset(struct micros_virtio_blk_device *device);

bool micros_virtio_blk_init_mapped(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint32_t slot_index,
    uint32_t irq_source
);

bool micros_virtio_blk_init_slot(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t slot_index,
    const struct micros_fdt_virtio_slot *slot
);

bool micros_virtio_blk_probe_and_init(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mmio_base,
    size_t slot_stride,
    size_t slot_count
);

bool micros_virtio_blk_probe_and_init_slots(
    struct micros_virtio_blk_device *device,
    struct micros_virtio_blk_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_fdt_virtio_slot *slots,
    size_t slot_count
);

bool micros_virtio_blk_transfer(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops,
    enum micros_blk_transfer_direction direction,
    uint64_t lba,
    uint32_t sector_count
);

bool micros_virtio_blk_submit_read(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint64_t lba,
    uint32_t sector_count
);

enum micros_virtio_blk_async_status micros_virtio_blk_complete_read(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t *sector_count_out
);

bool micros_virtio_blk_flush(
    struct micros_virtio_blk_device *device,
    const struct micros_virtio_mmio_ops *ops
);

#endif
