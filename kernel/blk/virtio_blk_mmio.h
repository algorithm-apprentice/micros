#ifndef MICROS_KERNEL_BLK_VIRTIO_BLK_MMIO_H
#define MICROS_KERNEL_BLK_VIRTIO_BLK_MMIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/blk.h"
#include "micros/fdt.h"

enum {
    MICROS_VIRTIO_MMIO_MAGIC = 0x74726976,
    MICROS_VIRTIO_MMIO_VERSION_MODERN = 2,
    MICROS_VIRTIO_DEVICE_ID_BLOCK = 2,
    MICROS_VIRTIO_BLK_QUEUE_SIZE = 8,
    MICROS_VIRTIO_BLK_POLL_LIMIT = 10000000,
    MICROS_VIRTIO_BLK_RESET_POLL_LIMIT = 100000,
    MICROS_VIRTIO_BLK_CONFIG_RETRIES = 16,
};

enum {
    MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE = 0x000,
    MICROS_VIRTIO_MMIO_REG_VERSION = 0x004,
    MICROS_VIRTIO_MMIO_REG_DEVICE_ID = 0x008,
    MICROS_VIRTIO_MMIO_REG_VENDOR_ID = 0x00c,
    MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES = 0x010,
    MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL = 0x014,
    MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES = 0x020,
    MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL = 0x024,
    MICROS_VIRTIO_MMIO_REG_QUEUE_SEL = 0x030,
    MICROS_VIRTIO_MMIO_REG_QUEUE_NUM_MAX = 0x034,
    MICROS_VIRTIO_MMIO_REG_QUEUE_NUM = 0x038,
    MICROS_VIRTIO_MMIO_REG_QUEUE_READY = 0x044,
    MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY = 0x050,
    MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS = 0x060,
    MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK = 0x064,
    MICROS_VIRTIO_MMIO_REG_STATUS = 0x070,
    MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_LOW = 0x080,
    MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_HIGH = 0x084,
    MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW = 0x090,
    MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH = 0x094,
    MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW = 0x0a0,
    MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH = 0x0a4,
    MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION = 0x0fc,
    MICROS_VIRTIO_MMIO_REG_CONFIG = 0x100,
};

#define MICROS_VIRTIO_STATUS_ACKNOWLEDGE UINT32_C(0x01)
#define MICROS_VIRTIO_STATUS_DRIVER UINT32_C(0x02)
#define MICROS_VIRTIO_STATUS_DRIVER_OK UINT32_C(0x04)
#define MICROS_VIRTIO_STATUS_FEATURES_OK UINT32_C(0x08)
#define MICROS_VIRTIO_STATUS_FAILED UINT32_C(0x80)

#define MICROS_VIRTIO_BLK_F_RO UINT32_C(1u << 5)
#define MICROS_VIRTIO_BLK_F_FLUSH UINT32_C(1u << 9)
#define MICROS_VIRTIO_F_VERSION_1_HI UINT32_C(1u << 0)

#define MICROS_VIRTQ_DESC_F_NEXT UINT16_C(1)
#define MICROS_VIRTQ_DESC_F_WRITE UINT16_C(2)

#define MICROS_VIRTIO_BLK_T_IN UINT32_C(0)
#define MICROS_VIRTIO_BLK_T_OUT UINT32_C(1)
#define MICROS_VIRTIO_BLK_T_FLUSH UINT32_C(4)

#define MICROS_VIRTIO_BLK_S_OK UINT8_C(0)
#define MICROS_VIRTIO_BLK_S_IOERR UINT8_C(1)
#define MICROS_VIRTIO_BLK_S_UNSUPP UINT8_C(2)

struct micros_virtq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct micros_virtq_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[MICROS_VIRTIO_BLK_QUEUE_SIZE];
    uint16_t used_event;
};

struct micros_virtq_used_elem {
    uint32_t id;
    uint32_t len;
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

struct micros_virtio_mmio_ops {
    void *context;
    uint32_t (*read32)(void *context, uintptr_t base, uint32_t offset);
    void (*write32)(void *context, uintptr_t base, uint32_t offset, uint32_t value);
    void (*fence)(void *context);
    uint64_t (*virt_to_phys)(void *context, const void *ptr);
};

struct micros_virtio_blk_dma {
    _Alignas(4096) uint8_t bounce[MICROS_BLK_MAX_TRANSFER_BYTES];
    _Alignas(16) struct micros_virtq_desc desc[MICROS_VIRTIO_BLK_QUEUE_SIZE];
    _Alignas(2) struct micros_virtq_avail avail;
    _Alignas(4) struct micros_virtq_used used;
    _Alignas(8) struct micros_virtio_blk_req_header header;
    volatile uint8_t status;
};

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
