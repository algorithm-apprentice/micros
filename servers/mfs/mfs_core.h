#ifndef MICROS_SERVERS_MFS_MFS_CORE_H
#define MICROS_SERVERS_MFS_MFS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/mfs.h"

struct micros_mfs_lock {
    uint32_t ino;
    uint32_t owner_id;
    uint8_t type;
    uint64_t start;
    uint64_t end; /* Exclusive, or through EOF if unbounded. */
    bool unbounded;
};

union micros_mfs_block {
    uint8_t bytes[MICROS_MFS_BLOCK_SIZE];
    struct micros_mfs_disk_inode inodes[MICROS_MFS_BLOCK_SIZE / sizeof(struct micros_mfs_disk_inode)];
    struct micros_mfs_dirent dirents[MICROS_MFS_DIRENTS_PER_BLOCK];
    uint32_t indirect[MICROS_MFS_INDIRECT_ENTRIES];
};

struct micros_mfs_edit {
    uint32_t target;
    union micros_mfs_block image;
};

struct micros_mfs_cache_slot {
    bool valid;
    uint32_t block;
    uint64_t stamp;
    union micros_mfs_block data;
};

/* Recovery volume walk stored in state BSS to keep the 4 KiB service stack bounded. */
struct micros_mfs_volume_walk {
    uint32_t links[MICROS_MFS_INODE_CAPACITY];
    uint16_t parent[MICROS_MFS_INODE_CAPACITY];
    uint16_t queue[MICROS_MFS_INODE_CAPACITY];
    size_t count;
};

struct micros_mfs_state {
    bool initialized;
    bool mounted;
    bool failed;
    micros_endpoint_t client;
    uint32_t device_blocks;
    struct micros_mfs_superblock sb;
    union micros_mfs_block metadata[MICROS_MFS_FIRST_DATA_BLOCK - 1];
    struct micros_mfs_edit edits[MICROS_MFS_JOURNAL_SLOTS];
    size_t edit_count;
    uint32_t pending_atime;
    uint32_t swap_pinned_ino;
    uint32_t open_refs[MICROS_MFS_INODE_CAPACITY];
    uint32_t inode_alloc_hint;
    uint32_t block_alloc_hint;
    uint64_t cache_clock;
    uint64_t cache_hits;
    uint64_t cache_misses;
    struct micros_mfs_cache_slot data_cache[MICROS_MFS_DATA_CACHE_SLOTS];
    size_t lock_count;
    struct micros_mfs_lock locks[MICROS_MFS_LOCK_CAPACITY];
    struct micros_mfs_lock lock_plan[MICROS_MFS_LOCK_CAPACITY];
    union micros_mfs_block scratch;
    union micros_mfs_block indirect_scratch;
    union micros_mfs_block dindirect_scratch;
    struct micros_mfs_volume_walk recover_walk;
    uint8_t recover_zmap[MICROS_MFS_BLOCK_SIZE];
    char recover_names[MICROS_MFS_DIRECTORY_SLOTS_MAX][MICROS_MFS_NAME_MAX];
    uint8_t bounce[MICROS_MFS_TRANSFER_MAX];
};

struct micros_mfs_backend {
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
    bool (*read_block)(
        void *context,
        uint32_t block_index,
        uint8_t out[MICROS_MFS_BLOCK_SIZE]
    );
    bool (*write_block)(
        void *context,
        uint32_t block_index,
        const uint8_t in[MICROS_MFS_BLOCK_SIZE],
        bool fua
    );
    bool (*flush)(void *context);
};

bool micros_mfs_state_initialize(
    struct micros_mfs_state *state,
    uint32_t device_blocks,
    micros_endpoint_t client
);

void micros_mfs_invalidate_cache(struct micros_mfs_state *state);

void micros_mfs_handle_request(
    struct micros_mfs_state *state,
    const struct micros_mfs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
);

#endif
