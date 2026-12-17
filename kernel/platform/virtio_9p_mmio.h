#ifndef MICROS_KERNEL_PLATFORM_VIRTIO_9P_MMIO_H
#define MICROS_KERNEL_PLATFORM_VIRTIO_9P_MMIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/fdt.h"
#include "micros/platform_control.h"
#include "micros/virtio_mmio.h"

enum {
    MICROS_VIRTIO_9P_QUEUE_SIZE = 8,
    MICROS_VIRTIO_9P_POLL_LIMIT = 10000000,
    MICROS_VIRTIO_9P_RESET_POLL_LIMIT = 100000,
    MICROS_VIRTIO_9P_CONFIG_RETRIES = 16,
};

#define MICROS_VIRTIO_9P_F_MOUNT_TAG UINT32_C(1u << 0)

struct micros_virtio_9p_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[MICROS_VIRTIO_9P_QUEUE_SIZE];
    uint16_t used_event;
};

struct micros_virtio_9p_used {
    uint16_t flags;
    uint16_t idx;
    struct micros_virtq_used_elem ring[MICROS_VIRTIO_9P_QUEUE_SIZE];
    uint16_t avail_event;
};

struct micros_virtio_9p_queue_dma {
    _Alignas(16) struct micros_virtq_desc desc[MICROS_VIRTIO_9P_QUEUE_SIZE];
    _Alignas(2) struct micros_virtio_9p_avail avail;
    _Alignas(4) struct micros_virtio_9p_used used;
};

struct micros_virtio_9p_bounce {
    _Alignas(4096) uint8_t tx[MICROS_P9_MAX_MESSAGE_SIZE];
    _Alignas(4096) uint8_t rx[MICROS_P9_MAX_MESSAGE_SIZE];
};

struct micros_virtio_9p_device {
    bool initialized;
    uintptr_t mmio_base;
    uint16_t avail_idx;
    uint16_t last_used_idx;
    struct micros_p9_device_info info;
    struct micros_virtio_9p_queue_dma *queue_dma;
};

void micros_virtio_9p_reset(struct micros_virtio_9p_device *device);

bool micros_virtio_9p_init_slot(
    struct micros_virtio_9p_device *device,
    struct micros_virtio_9p_queue_dma *queue_dma,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t device_index,
    uint32_t slot_index,
    const struct micros_fdt_virtio_slot *slot
);

bool micros_virtio_9p_transact(
    struct micros_virtio_9p_device *device,
    struct micros_virtio_9p_bounce *bounce,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t tx_len,
    uint32_t rx_cap,
    uint32_t *rx_len_out
);

#endif
