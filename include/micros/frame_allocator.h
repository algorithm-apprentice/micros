#ifndef FRAME_ALLOCATOR_H
#define FRAME_ALLOCATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    FRAME_SIZE = 4096,
    FRAME_ALLOCATOR_MAX_MEMORY_RANGES = 16,
    FRAME_ALLOCATOR_MAX_RESERVED_RANGES = 80,
    FRAME_ALLOCATOR_MAX_MANAGED_RANGES = 96,
    FRAME_ALLOCATOR_MAX_MANAGED_FRAMES = 262144,
    FRAME_ALLOCATOR_BITMAP_WORDS =
        FRAME_ALLOCATOR_MAX_MANAGED_FRAMES / 64,
};

struct micros_physical_range {
    uint64_t base;
    uint64_t size;
};

struct micros_managed_frame_range {
    uint64_t base;
    uint64_t frame_count;
    uint64_t bitmap_offset;
};

struct micros_frame_allocator {
    bool initialized;
    size_t memory_range_count;
    size_t reserved_range_count;
    size_t managed_range_count;
    uint64_t managed_frame_count;
    uint64_t free_frame_count;
    struct micros_physical_range
        memory_ranges[FRAME_ALLOCATOR_MAX_MEMORY_RANGES];
    struct micros_physical_range
        reserved_ranges[FRAME_ALLOCATOR_MAX_RESERVED_RANGES];
    struct micros_managed_frame_range
        managed_ranges[FRAME_ALLOCATOR_MAX_MANAGED_RANGES];
    /* Every bitmap bit below this lower search bound is allocated. */
    uint64_t allocation_cursor;
    uint64_t allocated_bitmap[FRAME_ALLOCATOR_BITMAP_WORDS];
};

enum frame_allocator_error {
    FRAME_ALLOCATOR_OK = 0,
    FRAME_ALLOCATOR_ERROR_ARGUMENT,
    FRAME_ALLOCATOR_ERROR_RANGE,
    FRAME_ALLOCATOR_ERROR_CAPACITY,
    FRAME_ALLOCATOR_ERROR_NO_MEMORY,
    FRAME_ALLOCATOR_ERROR_EXHAUSTED,
    FRAME_ALLOCATOR_ERROR_UNALIGNED,
    FRAME_ALLOCATOR_ERROR_UNMANAGED,
    FRAME_ALLOCATOR_ERROR_NOT_ALLOCATED,
    FRAME_ALLOCATOR_ERROR_INVARIANT,
};

struct micros_memory_window_summary {
    uint64_t fdt_ram_bytes;
    uint64_t managed_ram_bytes;
    uint64_t clamped_ram_bytes;
};

enum frame_allocator_error frame_allocator_window_ranges(
    const struct micros_physical_range *memory_ranges,
    size_t memory_range_count,
    const struct micros_physical_range *reserved_ranges,
    size_t reserved_range_count,
    uint64_t max_physical_end,
    uint64_t max_managed_frames,
    struct micros_physical_range *windowed_ranges,
    size_t *windowed_count,
    struct micros_memory_window_summary *summary_out
);

enum frame_allocator_error frame_allocator_initialize(
    struct micros_frame_allocator *allocator,
    const struct micros_physical_range *memory_ranges,
    size_t memory_range_count,
    const struct micros_physical_range *reserved_ranges,
    size_t reserved_range_count
);

enum frame_allocator_error frame_allocator_allocate(
    struct micros_frame_allocator *allocator,
    uint64_t *physical_address
);

enum frame_allocator_error frame_allocator_release(
    struct micros_frame_allocator *allocator,
    uint64_t physical_address
);

#endif
