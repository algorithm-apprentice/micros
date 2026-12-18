#ifndef MICROS_LIB_VIRTIO_VIRTIO_RNG_H
#define MICROS_LIB_VIRTIO_VIRTIO_RNG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/fdt.h"
#include "micros/platform_control.h"
#include "micros/virtio_mmio.h"

enum {
    MICROS_VIRTIO_RNG_QUEUE_SIZE = 4,
    MICROS_VIRTIO_RNG_POLL_LIMIT = 10000000,
    MICROS_VIRTIO_RNG_RESET_POLL_LIMIT = 100000,
    MICROS_VIRTIO_RNG_MAX_CHUNKS = 16,
};

struct micros_virtio_rng_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[MICROS_VIRTIO_RNG_QUEUE_SIZE];
    uint16_t used_event;
};

struct micros_virtio_rng_used {
    uint16_t flags;
    uint16_t idx;
    struct micros_virtq_used_elem ring[MICROS_VIRTIO_RNG_QUEUE_SIZE];
    uint16_t avail_event;
};

/*
 * Single 4 KiB DMA page containing both the entropy bounce buffer and the
 * VirtIO-RNG split virtqueue (ADR-0265). Callers must place the struct at a
 * 4 KiB-aligned virtual address.
 */
struct micros_virtio_rng_layout {
    _Alignas(64) uint8_t bounce[MICROS_PLATFORM_ENTROPY_MAX_BYTES];
    _Alignas(16) struct micros_virtq_desc desc[MICROS_VIRTIO_RNG_QUEUE_SIZE];
    _Alignas(2) struct micros_virtio_rng_avail avail;
    _Alignas(4) struct micros_virtio_rng_used used;
};

struct micros_virtio_rng_dma {
    _Alignas(64) uint8_t bounce[MICROS_PLATFORM_ENTROPY_MAX_BYTES];
    _Alignas(16) struct micros_virtq_desc desc[MICROS_VIRTIO_RNG_QUEUE_SIZE];
    _Alignas(2) struct micros_virtio_rng_avail avail;
    _Alignas(4) struct micros_virtio_rng_used used;
    uint8_t page0_pad[4096U - sizeof(struct micros_virtio_rng_layout)];
};

_Static_assert(
    sizeof(struct micros_virtio_rng_dma) == 4096U,
    "micros_virtio_rng_dma must occupy exactly 1 DMA page"
);

struct micros_virtio_rng_device {
    bool initialized;
    uint32_t slot_index;
    uint32_t irq_source;
    uintptr_t mmio_base;
    uint16_t avail_idx;
    uint16_t last_used_idx;
    uint64_t bytes_generated;
    struct micros_virtio_rng_dma *dma;
};

void micros_virtio_rng_reset(struct micros_virtio_rng_device *device);

void micros_virtio_rng_quiesce(
    struct micros_virtio_rng_device *device,
    const struct micros_virtio_mmio_ops *ops
);

bool micros_virtio_rng_init_mapped(
    struct micros_virtio_rng_device *device,
    struct micros_virtio_rng_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint32_t slot_index,
    uint32_t irq_source
);

bool micros_virtio_rng_init_slot(
    struct micros_virtio_rng_device *device,
    struct micros_virtio_rng_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    uint32_t slot_index,
    const struct micros_fdt_virtio_slot *slot
);

bool micros_virtio_rng_probe_slots(
    struct micros_virtio_rng_device *device,
    struct micros_virtio_rng_dma *dma,
    const struct micros_virtio_mmio_ops *ops,
    const struct micros_fdt_virtio_slot *slots,
    size_t slot_count
);

bool micros_virtio_rng_read_bytes(
    struct micros_virtio_rng_device *device,
    const struct micros_virtio_mmio_ops *ops,
    uint8_t *out,
    size_t length
);

#endif
