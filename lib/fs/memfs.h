#ifndef MICROS_LIB_FS_MEMFS_H
#define MICROS_LIB_FS_MEMFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/userfs.h"

/*
 * Freestanding pure user-space read-write in-memory POSIX filesystem engine
 * (Milestone 24.3, ADR-0273) with compact SEF Live Update serialization.
 */

enum {
    MEMFS_NODE_CAP = 64U,
    MEMFS_DIRENT_CAP = 128U,
    MEMFS_BLOCK_SIZE = 1024U,
    MEMFS_BLOCK_CAP = 128U,
    MEMFS_MAX_BLOCKS_PER_FILE = 16U,
    MEMFS_ROOT_NODE_ID = 1U,
    MEMFS_SER_MAGIC = 0x4d465331U, /* 'MFS1' */
};

struct memfs_node {
    bool used;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint32_t size;
    uint32_t parent_id; /* 1-based for directories */
    int64_t atime_sec;
    int64_t mtime_sec;
    int64_t ctime_sec;
    uint16_t blocks[MEMFS_MAX_BLOCKS_PER_FILE]; /* 1-based block index, 0=hole */
};

struct memfs_dirent {
    bool used;
    uint32_t parent_id; /* 1-based */
    uint32_t child_id;  /* 1-based */
    uint16_t name_len;
    char name[USERFS_DIRENT_NAME_MAX];
};

struct memfs_state {
    bool initialized;
    uint32_t used_nodes;
    uint32_t used_blocks;
    struct memfs_node nodes[MEMFS_NODE_CAP];
    struct memfs_dirent dirents[MEMFS_DIRENT_CAP];
    uint8_t block_used[MEMFS_BLOCK_CAP];
    uint8_t blocks[MEMFS_BLOCK_CAP][MEMFS_BLOCK_SIZE];
};

void memfs_init(struct memfs_state *fs);

void memfs_handle_request(
    struct memfs_state *fs,
    const struct userfs_req *req,
    struct userfs_resp *resp
);

/* Compact SEF Live Update serialization (fits live tree into <= PM_SERVICE_LU_STATE_MAX). */
bool memfs_serialize(
    const struct memfs_state *fs,
    uint8_t *buf,
    size_t buf_cap,
    size_t *out_len
);

bool memfs_deserialize(
    struct memfs_state *fs,
    const uint8_t *buf,
    size_t len
);

#endif
