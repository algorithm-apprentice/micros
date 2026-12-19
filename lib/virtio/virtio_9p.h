#ifndef MICROS_LIB_VIRTIO_VIRTIO_9P_H
#define MICROS_LIB_VIRTIO_VIRTIO_9P_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/fdt.h"
#include "micros/platform_control.h"
#include "micros/virtio_mmio.h"

enum {
    VIRTIO_9P_QUEUE_SIZE = 8,
    VIRTIO_9P_POLL_LIMIT = 10000000,
    VIRTIO_9P_RESET_POLL_LIMIT = 100000,
    VIRTIO_9P_CONFIG_RETRIES = 16,
    VIRTIO_9P_DMA_PAGE_SIZE = 4096,
};

#define VIRTIO_9P_F_MOUNT_TAG UINT32_C(1u << 0)

struct virtio_9p_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[VIRTIO_9P_QUEUE_SIZE];
    uint16_t used_event;
};

struct virtio_9p_used {
    uint16_t flags;
    uint16_t idx;
    struct micros_virtq_used_elem ring[VIRTIO_9P_QUEUE_SIZE];
    uint16_t avail_event;
};

struct virtio_9p_queue_dma {
    _Alignas(16) struct micros_virtq_desc desc[VIRTIO_9P_QUEUE_SIZE];
    _Alignas(2) struct virtio_9p_avail avail;
    _Alignas(4) struct virtio_9p_used used;
};

/*
 * Single 4 KiB DMA page holding all 4 VirtIO-9p split virtqueues so no queue
 * ever crosses a page boundary (ADR-0265). Callers must place at a 4 KiB-aligned VA.
 */
struct virtio_9p_queue_pool {
    struct virtio_9p_queue_dma queues[MICROS_PLATFORM_MAX_P9_DEVICES];
    uint8_t page_pad[
        4096U - (MICROS_PLATFORM_MAX_P9_DEVICES * sizeof(struct virtio_9p_queue_dma))
    ];
};

_Static_assert(
    sizeof(struct virtio_9p_queue_pool) == 4096U,
    "micros_virtio_9p_queue_pool must occupy exactly 1 DMA page"
);

/*
 * Six independent 4 KiB DMA pages (3 for TX, 3 for RX). micros_virtio_9p_transact
 * chains up to 3 TX + 3 RX descriptors (<= 6 <= QUEUE_SIZE=8) across 4 KiB page
 * boundaries using VIRTIO_DESC_F_NEXT so user-space pinned pages never require
 * physical contiguity (ADR-0265). Callers must place at a 4 KiB-aligned VA.
 */
struct virtio_9p_bounce {
    uint8_t tx[MICROS_P9_MAX_MESSAGE_SIZE];
    uint8_t tx_pad[3U * 4096U - MICROS_P9_MAX_MESSAGE_SIZE];
    uint8_t rx[MICROS_P9_MAX_MESSAGE_SIZE];
    uint8_t rx_pad[3U * 4096U - MICROS_P9_MAX_MESSAGE_SIZE];
};

_Static_assert(
    sizeof(struct virtio_9p_bounce) == 6U * 4096U,
    "micros_virtio_9p_bounce must occupy exactly 6 DMA pages"
);
_Static_assert(
    offsetof(struct virtio_9p_bounce, rx) == 3U * 4096U,
    "micros_virtio_9p_bounce rx must start on page 3"
);

struct virtio_9p_device {
    bool initialized;
    uintptr_t mmio_base;
    uint16_t avail_idx;
    uint16_t last_used_idx;
    struct micros_p9_device_info info;
    struct virtio_9p_queue_dma *queue_dma;
};

void virtio_9p_reset(struct virtio_9p_device *device);

bool virtio_9p_init_mapped(
    struct virtio_9p_device *device,
    struct virtio_9p_queue_dma *queue_dma,
    const struct virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint64_t physical_base,
    uint32_t device_index,
    uint32_t slot_index,
    uint32_t irq_source
);

bool virtio_9p_init_slot(
    struct virtio_9p_device *device,
    struct virtio_9p_queue_dma *queue_dma,
    const struct virtio_mmio_ops *ops,
    uint32_t device_index,
    uint32_t slot_index,
    const struct micros_fdt_virtio_slot *slot
);

bool virtio_9p_transact(
    struct virtio_9p_device *device,
    struct virtio_9p_bounce *bounce,
    const struct virtio_mmio_ops *ops,
    uint32_t tx_len,
    uint32_t rx_cap,
    uint32_t *rx_len_out
);

#endif
