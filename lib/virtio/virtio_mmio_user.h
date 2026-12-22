#ifndef VIRTIO_MMIO_USER_H
#define VIRTIO_MMIO_USER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/virtio_mmio.h"

enum {
    VIRTIO_DMA_REGION_MAX_PAGES = 16,
    VIRTIO_DMA_PAGE_SIZE = 4096,
};

struct virtio_dma_region {
    uintptr_t va_base;
    size_t page_count;
    uint64_t pas[VIRTIO_DMA_REGION_MAX_PAGES];
};

static inline uint8_t virtio_user_mmio_read8(
    void *context,
    uintptr_t base,
    uint32_t offset
)
{
    (void)context;
    return *(const volatile uint8_t *)(base + (uintptr_t)offset);
}

static inline uint16_t virtio_user_mmio_read16(
    void *context,
    uintptr_t base,
    uint32_t offset
)
{
    (void)context;
    return *(const volatile uint16_t *)(base + (uintptr_t)offset);
}

static inline void virtio_user_mmio_write16(
    void *context,
    uintptr_t base,
    uint32_t offset,
    uint16_t value
)
{
    (void)context;
    *(volatile uint16_t *)(base + (uintptr_t)offset) = value;
}

static inline uint32_t virtio_user_mmio_read32(
    void *context,
    uintptr_t base,
    uint32_t offset
)
{
    (void)context;
    return *(const volatile uint32_t *)(base + (uintptr_t)offset);
}

static inline void virtio_user_mmio_write32(
    void *context,
    uintptr_t base,
    uint32_t offset,
    uint32_t value
)
{
    (void)context;
    *(volatile uint32_t *)(base + (uintptr_t)offset) = value;
}

static inline void virtio_user_fence(void *context)
{
    (void)context;
#if defined(__riscv)
    __asm__ volatile("fence iorw, iorw" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline void *virtio_align_page(void *raw_storage)
{
    uintptr_t addr = ((uintptr_t)raw_storage + (VIRTIO_DMA_PAGE_SIZE - 1U))
        & ~(uintptr_t)(VIRTIO_DMA_PAGE_SIZE - 1U);

    return (void *)addr;
}

static inline uint64_t virtio_dma_region_translate(
    const struct virtio_dma_region *region,
    const void *ptr
)
{
    uintptr_t va = (uintptr_t)ptr;
    uintptr_t delta;
    size_t page_idx;

    if (
        region == NULL
        || region->page_count == 0U
        || region->page_count > VIRTIO_DMA_REGION_MAX_PAGES
        || va < region->va_base
    ) {
        return 0U;
    }
    delta = va - region->va_base;
    page_idx = (size_t)(delta / VIRTIO_DMA_PAGE_SIZE);
    if (page_idx >= region->page_count || region->pas[page_idx] == 0U) {
        return 0U;
    }
    return region->pas[page_idx] + (uint64_t)(delta & (VIRTIO_DMA_PAGE_SIZE - 1U));
}

static inline uint64_t virtio_user_virt_to_phys(
    void *context,
    const void *ptr
)
{
    return virtio_dma_region_translate(
        (const struct virtio_dma_region *)context,
        ptr
    );
}

static inline struct virtio_mmio_ops virtio_user_make_ops(
    struct virtio_dma_region *region
)
{
    return (struct virtio_mmio_ops){
        .context = region,
        .read8 = virtio_user_mmio_read8,
        .read32 = virtio_user_mmio_read32,
        .write32 = virtio_user_mmio_write32,
        .fence = virtio_user_fence,
        .virt_to_phys = virtio_user_virt_to_phys,
    };
}

#endif
