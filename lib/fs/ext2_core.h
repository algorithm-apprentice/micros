#ifndef MICROS_LIB_FS_EXT2_CORE_H
#define MICROS_LIB_FS_EXT2_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/ext2.h"

/*
 * Single-source-of-truth freestanding Linux ext2 Rev 0/1 on-disk volume engine
 * (ADR-0280 Phase P5). Shared by the root filesystem server
 * (servers/mfs/ext2_root.c) and the user-space secondary filesystem server /
 * builtin VFS bridge (lib/fs/ext2_fs.c).
 */

enum {
    EXT2_CORE_SECTOR_SIZE = 512U,
    EXT2_CORE_DIR_SIZE_MAX = 256U * 4096U,
};

enum ext2_core_err {
    EXT2_CORE_OK = 0,
    EXT2_CORE_IO,
    EXT2_CORE_CORRUPT,
    EXT2_CORE_NOENT,
    EXT2_CORE_NOSPC,
    EXT2_CORE_RANGE,
    EXT2_CORE_ROFS,
    EXT2_CORE_NODE,
};

struct ext2_vol_io {
    void *ctx;
    bool (*read_block)(void *ctx, uint32_t e2_blk, uint8_t *dst);
    bool (*write_block)(void *ctx, uint32_t e2_blk, const uint8_t *src, bool fua);
    bool (*write_super)(void *ctx, const uint8_t raw_sb[EXT2_SUPER_SIZE], bool fua);
};

struct ext2_vol {
    struct ext2_vol_io io;
    bool readonly;
    bool sb_dirty;
    bool dirty;
    struct ext2_super sb;
    uint8_t raw_sb[EXT2_SUPER_SIZE];
    struct ext2_bgd bgds[EXT2_MAX_GROUPS];
    uint8_t blk0[EXT2_MAX_BLOCK_SIZE];
    uint8_t blk1[EXT2_MAX_BLOCK_SIZE];
    uint8_t blk2[EXT2_MAX_BLOCK_SIZE];
    uint8_t ind_free[EXT2_MAX_BLOCK_SIZE];
};

struct ext2_dir_loc {
    uint32_t ino;
    uint32_t phys_blk;
    uint32_t off;
    uint32_t prev_off;
    bool has_prev;
};

bool ext2_vol_is_fast_symlink(const struct ext2_inode *in);
bool ext2_vol_inode_valid(const struct ext2_vol *vol, const struct ext2_inode *in);
uint64_t ext2_vol_max_file_bytes(const struct ext2_vol *vol);

enum ext2_core_err ext2_vol_init(
    struct ext2_vol *vol, struct ext2_vol_io io,
    const uint8_t raw_sb[EXT2_SUPER_SIZE], uint64_t device_bytes, bool readonly
);
enum ext2_core_err ext2_vol_read_block(struct ext2_vol *vol, uint32_t e2_blk, uint8_t *dst);
enum ext2_core_err ext2_vol_write_block(
    struct ext2_vol *vol, uint32_t e2_blk, const uint8_t *src, bool fua
);
enum ext2_core_err ext2_vol_flush_super(struct ext2_vol *vol, bool fua);
enum ext2_core_err ext2_vol_write_bgd(struct ext2_vol *vol, uint32_t group);
enum ext2_core_err ext2_vol_inode_allocated(struct ext2_vol *vol, uint32_t ino, bool *allocated_out);
enum ext2_core_err ext2_vol_read_inode(struct ext2_vol *vol, uint32_t ino, struct ext2_inode *out);
enum ext2_core_err ext2_vol_write_inode(
    struct ext2_vol *vol, uint32_t ino, const struct ext2_inode *in
);

enum ext2_core_err ext2_vol_alloc_block(
    struct ext2_vol *vol, uint32_t pref_group, const uint8_t *init_data, uint32_t *blk_out
);
enum ext2_core_err ext2_vol_free_block(struct ext2_vol *vol, uint32_t phys);
enum ext2_core_err ext2_vol_alloc_inode(
    struct ext2_vol *vol, uint32_t pref_group, bool is_dir, uint32_t *ino_out
);
enum ext2_core_err ext2_vol_free_inode_bitmap(struct ext2_vol *vol, uint32_t ino, bool was_dir);

enum ext2_core_err ext2_vol_bmap_ex(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint32_t logical,
    bool allocate, const uint8_t *leaf_init_data,
    uint32_t *phys_out, bool *in_dirty, bool *leaf_alloc_out
);
enum ext2_core_err ext2_vol_bmap(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint32_t logical,
    bool allocate, uint32_t *phys_out, bool *in_dirty
);
enum ext2_core_err ext2_vol_read_data(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in,
    uint64_t offset, uint8_t *dst, size_t len, size_t *out_len
);
enum ext2_core_err ext2_vol_write_data(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in,
    uint64_t offset, const uint8_t *src, size_t len, bool *in_dirty, size_t *written_out
);
enum ext2_core_err ext2_vol_truncate_blocks(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint64_t new_size
);
enum ext2_core_err ext2_vol_reclaim_inode(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint32_t dtime_sec
);

enum ext2_core_err ext2_vol_dir_find(
    struct ext2_vol *vol, uint32_t dir_ino, struct ext2_inode *dir_in,
    const char *name, size_t nlen, struct ext2_dir_loc *loc_out
);
enum ext2_core_err ext2_vol_dir_is_empty(
    struct ext2_vol *vol, uint32_t dir_ino, struct ext2_inode *dir_in, bool *empty_out
);
enum ext2_core_err ext2_vol_dir_add(
    struct ext2_vol *vol, uint32_t dir_ino, struct ext2_inode *dir_in,
    uint32_t child_ino, uint16_t child_mode, const char *name, size_t nlen
);
enum ext2_core_err ext2_vol_dir_remove_loc(struct ext2_vol *vol, const struct ext2_dir_loc *loc);
enum ext2_core_err ext2_vol_dir_replace_loc(
    struct ext2_vol *vol, const struct ext2_dir_loc *loc, uint32_t new_ino, uint16_t new_mode
);
enum ext2_core_err ext2_vol_dir_update_dotdot(
    struct ext2_vol *vol, uint32_t dir_ino, struct ext2_inode *dir_in, uint32_t new_parent
);
enum ext2_core_err ext2_vol_init_dir(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint32_t parent_ino
);

#endif
