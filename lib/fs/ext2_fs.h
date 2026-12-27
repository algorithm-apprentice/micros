#ifndef MICROS_LIB_FS_EXT2_FS_H
#define MICROS_LIB_FS_EXT2_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/ext2.h"
#include "micros/userfs.h"

/*
 * Independent freestanding pure user-space Linux ext2 Rev 0/1 read-write
 * filesystem engine (Milestone 24.3, ADR-0273) over generic byte I/O callbacks.
 * Uses stable on-disk ext2 inode numbers as node_ids so open file descriptors
 * survive SEF Live Update and RS crash recovery seamlessly.
 */

struct ext2_fs_io {
    void *ctx;
    bool (*read_bytes)(void *ctx, uint64_t offset, uint8_t *dst, size_t len);
    bool (*write_bytes)(void *ctx, uint64_t offset, const uint8_t *src, size_t len);
    bool (*sync_all)(void *ctx);
};

struct ext2_fs_state {
    bool initialized;
    bool readonly;
    bool had_error;
    uint64_t image_bytes;
    struct ext2_super sb;
    uint8_t sb_raw[EXT2_SUPER_SIZE];
    uint8_t blk0[EXT2_MAX_BLOCK_SIZE];
    uint8_t blk1[EXT2_MAX_BLOCK_SIZE];
    uint8_t blk2[EXT2_MAX_BLOCK_SIZE];
    uint8_t blk3[EXT2_MAX_BLOCK_SIZE];
    struct ext2_inode ino0;
    struct ext2_inode ino1;
    struct ext2_inode ino2;
};

bool ext2_fs_mount(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    uint64_t image_bytes,
    bool readonly
);

void ext2_fs_handle_request(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
);

bool ext2_fs_set_readonly(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    bool readonly
);

bool ext2_fs_unmount(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io
);

#endif
