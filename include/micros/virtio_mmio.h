#ifndef VIRTIO_MMIO_H
#define VIRTIO_MMIO_H

#include <stddef.h>
#include <stdint.h>

enum {
    VIRTIO_MMIO_MAGIC = 0x74726976,
    VIRTIO_MMIO_VERSION_MODERN = 2,
    VIRTIO_DEVICE_ID_NET = 1,
    VIRTIO_DEVICE_ID_BLOCK = 2,
    VIRTIO_DEVICE_ID_RNG = 4,
    VIRTIO_DEVICE_ID_9P = 9,
    VIRTIO_DEVICE_ID_INPUT = 18,
};

enum {
    VIRTIO_MMIO_REG_MAGIC_VALUE = 0x000,
    VIRTIO_MMIO_REG_VERSION = 0x004,
    VIRTIO_MMIO_REG_DEVICE_ID = 0x008,
    VIRTIO_MMIO_REG_VENDOR_ID = 0x00c,
    VIRTIO_MMIO_REG_DEVICE_FEATURES = 0x010,
    VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL = 0x014,
    VIRTIO_MMIO_REG_DRIVER_FEATURES = 0x020,
    VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL = 0x024,
    VIRTIO_MMIO_REG_QUEUE_SEL = 0x030,
    VIRTIO_MMIO_REG_QUEUE_NUM_MAX = 0x034,
    VIRTIO_MMIO_REG_QUEUE_NUM = 0x038,
    VIRTIO_MMIO_REG_QUEUE_READY = 0x044,
    VIRTIO_MMIO_REG_QUEUE_NOTIFY = 0x050,
    VIRTIO_MMIO_REG_INTERRUPT_STATUS = 0x060,
    VIRTIO_MMIO_REG_INTERRUPT_ACK = 0x064,
    VIRTIO_MMIO_REG_STATUS = 0x070,
    VIRTIO_MMIO_REG_QUEUE_DESC_LOW = 0x080,
    VIRTIO_MMIO_REG_QUEUE_DESC_HIGH = 0x084,
    VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW = 0x090,
    VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH = 0x094,
    VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW = 0x0a0,
    VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH = 0x0a4,
    VIRTIO_MMIO_REG_CONFIG_GENERATION = 0x0fc,
    VIRTIO_MMIO_REG_CONFIG = 0x100,
};

#define VIRTIO_STATUS_ACKNOWLEDGE UINT32_C(0x01)
#define VIRTIO_STATUS_DRIVER UINT32_C(0x02)
#define VIRTIO_STATUS_DRIVER_OK UINT32_C(0x04)
#define VIRTIO_STATUS_FEATURES_OK UINT32_C(0x08)
#define VIRTIO_STATUS_FAILED UINT32_C(0x80)

#define VIRTIO_F_VERSION_1_HI UINT32_C(1u << 0)

#define VIRTQ_DESC_F_NEXT UINT16_C(1)
#define VIRTQ_DESC_F_WRITE UINT16_C(2)

struct virtq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct virtq_used_elem {
    uint32_t id;
    uint32_t len;
};

struct virtio_mmio_ops {
    void *context;
    uint8_t (*read8)(void *context, uintptr_t base, uint32_t offset);
    uint32_t (*read32)(void *context, uintptr_t base, uint32_t offset);
    void (*write32)(void *context, uintptr_t base, uint32_t offset, uint32_t value);
    void (*fence)(void *context);
    uint64_t (*virt_to_phys)(void *context, const void *ptr);
};

#endif
