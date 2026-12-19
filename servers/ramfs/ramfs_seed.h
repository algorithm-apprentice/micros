#ifndef MICROS_SERVERS_RAMFS_SEED_H
#define MICROS_SERVERS_RAMFS_SEED_H

#include <stddef.h>
#include <stdint.h>

#include "micros/ramfs.h"

enum ramfs_seed_error {
    RAMFS_SEED_OK = 0,
    RAMFS_SEED_ERROR_ARGUMENT,
    RAMFS_SEED_ERROR_SIZE,
    RAMFS_SEED_ERROR_MAGIC,
    RAMFS_SEED_ERROR_VERSION,
    RAMFS_SEED_ERROR_LAYOUT,
    RAMFS_SEED_ERROR_RESERVED,
    RAMFS_SEED_ERROR_DIGEST,
    RAMFS_SEED_ERROR_PARENT,
    RAMFS_SEED_ERROR_NAME,
    RAMFS_SEED_ERROR_MODE,
    RAMFS_SEED_ERROR_DATA,
    RAMFS_SEED_ERROR_CAPACITY,
};

struct ramfs_seed_plan {
    uint16_t entry_count;
    uint16_t allocated_block_count;
    uint32_t data_size;
    uint32_t image_size;
    uint16_t first_block[RAMFS_NODE_CAPACITY];
    uint16_t block_count[RAMFS_NODE_CAPACITY];
};

uint64_t ramfs_seed_digest(
    const uint8_t *image,
    size_t image_size
);

enum ramfs_seed_error ramfs_seed_validate(
    const uint8_t *image,
    size_t image_size,
    struct ramfs_seed_plan *plan
);

#endif
