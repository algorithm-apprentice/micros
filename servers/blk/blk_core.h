#ifndef MICROS_SERVERS_BLK_BLK_CORE_H
#define MICROS_SERVERS_BLK_BLK_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/blk.h"
#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"

struct micros_blk_cache_slot {
    bool valid;
    bool dirty;
    int16_t lru_prev;
    int16_t lru_next;
    uint64_t block_index;
    uint8_t data[MICROS_BLK_BLOCK_SIZE];
};

struct micros_blk_state {
    bool initialized;
    struct micros_blk_device_info device_info;
    struct micros_blk_cache_slot cache[MICROS_BLK_CACHE_BLOCK_CAPACITY];
    int16_t hash_table[MICROS_BLK_CACHE_HASH_CAPACITY];
    int16_t lru_head;
    int16_t lru_tail;
    uint16_t used_count;
    uint16_t dirty_count;
    uint64_t read_ops;
    uint64_t write_ops;
    uint64_t flush_ops;
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint8_t bounce[MICROS_BLK_MAX_TRANSFER_BYTES];
};

struct micros_blk_backend {
    void *context;
    bool (*copy_from_caller)(
        void *context,
        micros_endpoint_t caller,
        micros_grant_t grant,
        uint8_t *dst,
        size_t length
    );
    bool (*copy_to_caller)(
        void *context,
        micros_endpoint_t caller,
        micros_grant_t grant,
        const uint8_t *src,
        size_t length
    );
    bool (*hw_read)(
        void *context,
        uint64_t lba,
        uint32_t sector_count,
        uint8_t *dst
    );
    bool (*hw_write)(
        void *context,
        uint64_t lba,
        uint32_t sector_count,
        const uint8_t *src
    );
    bool (*hw_flush)(void *context);
};

bool micros_blk_state_initialize(
    struct micros_blk_state *state,
    const struct micros_blk_device_info *info
);

void micros_blk_handle_request(
    struct micros_blk_state *state,
    const struct micros_blk_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
);

#endif
