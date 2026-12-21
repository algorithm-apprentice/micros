#ifndef MICROS_SERVERS_MFS_MFS_CORE_H
#define MICROS_SERVERS_MFS_MFS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/ext2.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/mfs.h"

enum {
    EXT2_ROOT_OPEN_CAP = 1024,
};

struct ext2_root_open {
    uint32_t ino;
    uint32_t refs;
    uint32_t gen;
};

struct ext2_root_state {
    struct ext2_super sb;
    uint8_t raw_sb[EXT2_SUPER_SIZE];
    struct ext2_bgd bgds[EXT2_MAX_GROUPS];
    struct ext2_root_open open_table[EXT2_ROOT_OPEN_CAP];
    uint32_t open_count;
    uint32_t gen_counter;
    uint64_t mount_gen;
    bool sb_dirty;
    bool dirty;
    uint8_t blk0[EXT2_MAX_BLOCK_SIZE];
    uint8_t blk1[EXT2_MAX_BLOCK_SIZE];
    uint8_t blk2[EXT2_MAX_BLOCK_SIZE];
    uint8_t ind_free[EXT2_MAX_BLOCK_SIZE];
    char name_buf0[MFS_EXT2_NAME_MAX + 1];
    char name_buf1[MFS_EXT2_NAME_MAX + 1];
};

struct mfs_lock {
    uint32_t ino;
    uint32_t owner_id;
    uint8_t type;
    uint64_t start;
    uint64_t end; /* Exclusive, or through EOF if unbounded. */
    bool unbounded;
};

union mfs_block {
    uint8_t bytes[MFS_BLOCK_SIZE];
    struct mfs_disk_inode inodes[MFS_BLOCK_SIZE / sizeof(struct mfs_disk_inode)];
    struct mfs_dirent dirents[MFS_DIRENTS_PER_BLOCK];
    uint32_t indirect[MFS_INDIRECT_ENTRIES];
};

struct mfs_edit {
    uint32_t target;
    union mfs_block image;
};

#define MFS_CACHE_INDEX_NONE (-1)

struct mfs_cache_slot {
    bool valid;
    int16_t lru_prev;
    int16_t lru_next;
    uint32_t block;
    union mfs_block data;
};

/* Recovery volume walk stored in state BSS to keep the 4 KiB service stack bounded. */
struct mfs_volume_walk {
    uint32_t links[MFS_INODE_CAPACITY];
    uint16_t parent[MFS_INODE_CAPACITY];
    uint16_t queue[MFS_INODE_CAPACITY];
    size_t count;
};

struct mfs_state {
    bool initialized;
    bool mounted;
    bool failed;
    bool is_ext2;
    endpoint_t client;
    uint32_t device_blocks;
    uint32_t swap_pinned_ino;
    uint64_t cache_hits;
    uint64_t cache_misses;
    int16_t cache_lru_head;
    int16_t cache_lru_tail;
    uint16_t cache_used_count;
    int16_t cache_hash[MFS_DATA_CACHE_HASH_SLOTS];
    struct mfs_cache_slot data_cache[MFS_DATA_CACHE_SLOTS];
    size_t lock_count;
    struct mfs_lock locks[MFS_LOCK_CAPACITY];
    struct mfs_lock lock_plan[MFS_LOCK_CAPACITY];
    union mfs_block scratch;
    union mfs_block indirect_scratch;
    union mfs_block dindirect_scratch;
    uint8_t bounce[MFS_TRANSFER_MAX];
    union {
        struct {
            struct mfs_superblock sb;
            union mfs_block metadata[MFS_FIRST_DATA_BLOCK - 1];
            struct mfs_edit edits[MFS_JOURNAL_SLOTS];
            size_t edit_count;
            uint32_t pending_atime;
            uint32_t open_refs[MFS_INODE_CAPACITY];
            uint32_t inode_alloc_hint;
            uint32_t block_alloc_hint;
            struct mfs_volume_walk recover_walk;
            uint8_t recover_zmap[MFS_BLOCK_SIZE];
            char recover_names[MFS_DIRECTORY_SLOTS_MAX][MFS_NAME_MAX];
        };
        struct ext2_root_state ext2;
    };
};

struct mfs_backend {
    void *context;
    bool (*copy_from_caller)(
        void *context,
        endpoint_t caller,
        grant_t grant,
        uint8_t *dst,
        size_t length
    );
    bool (*copy_to_caller)(
        void *context,
        endpoint_t caller,
        grant_t grant,
        const uint8_t *src,
        size_t length
    );
    bool (*read_block)(
        void *context,
        uint32_t block_index,
        uint8_t out[MFS_BLOCK_SIZE]
    );
    bool (*write_block)(
        void *context,
        uint32_t block_index,
        const uint8_t in[MFS_BLOCK_SIZE],
        bool fua
    );
    bool (*flush)(void *context);
};

bool mfs_state_initialize(
    struct mfs_state *state,
    uint32_t device_blocks,
    endpoint_t client
);

void mfs_invalidate_cache(struct mfs_state *state);

void mfs_handle_request(
    struct mfs_state *state,
    const struct mfs_backend *backend,
    const struct ipc_message *request,
    struct ipc_message *response
);

#endif
