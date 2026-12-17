#ifndef MICROS_EXT2_H
#define MICROS_EXT2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_EXT2_SUPER_OFFSET = 1024,
    MICROS_EXT2_SUPER_SIZE = 1024,
    MICROS_EXT2_MAGIC = 0xef53,
    MICROS_EXT2_ROOT_INO = 2,
    MICROS_EXT2_GOOD_OLD_FIRST_INO = 11,
    MICROS_EXT2_GOOD_OLD_INODE_SIZE = 128,
    MICROS_EXT2_BGD_SIZE = 32,
    MICROS_EXT2_MAX_BLOCK_SIZE = 4096,
    MICROS_EXT2_MAX_GROUPS = 64,
    MICROS_EXT2_NDIR_BLOCKS = 12,
    MICROS_EXT2_IND_BLOCK = 12,
    MICROS_EXT2_DIND_BLOCK = 13,
    MICROS_EXT2_TIND_BLOCK = 14,
    MICROS_EXT2_N_BLOCKS = 15,
    MICROS_EXT2_FAST_SYMLINK_MAX = 60,
    MICROS_EXT2_MIN_BYTES = 262144, /* 256 KiB */
};

#define MICROS_EXT2_VALID_FS UINT16_C(1)
#define MICROS_EXT2_ERROR_FS UINT16_C(2)
#define MICROS_EXT2_ERRORS_CONTINUE UINT16_C(1)

#define MICROS_EXT2_GOOD_OLD_REV UINT32_C(0)
#define MICROS_EXT2_DYNAMIC_REV UINT32_C(1)

#define MICROS_EXT2_FEATURE_INCOMPAT_FILETYPE UINT32_C(0x0002)
#define MICROS_EXT2_FEATURE_INCOMPAT_SUPPORTED (MICROS_EXT2_FEATURE_INCOMPAT_FILETYPE)

#define MICROS_EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER UINT32_C(0x0001)
#define MICROS_EXT2_FEATURE_RO_COMPAT_LARGE_FILE UINT32_C(0x0002)
#define MICROS_EXT2_FEATURE_RO_COMPAT_BTREE_DIR UINT32_C(0x0004)
#define MICROS_EXT2_FEATURE_RO_COMPAT_SUPPORTED ( \
    MICROS_EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER \
    | MICROS_EXT2_FEATURE_RO_COMPAT_LARGE_FILE \
    | MICROS_EXT2_FEATURE_RO_COMPAT_BTREE_DIR \
)

/* On-disk ext2 directory entry file types */
#define MICROS_EXT2_FT_UNKNOWN UINT8_C(0)
#define MICROS_EXT2_FT_REG_FILE UINT8_C(1)
#define MICROS_EXT2_FT_DIR UINT8_C(2)
#define MICROS_EXT2_FT_CHRDEV UINT8_C(3)
#define MICROS_EXT2_FT_BLKDEV UINT8_C(4)
#define MICROS_EXT2_FT_FIFO UINT8_C(5)
#define MICROS_EXT2_FT_SOCK UINT8_C(6)
#define MICROS_EXT2_FT_SYMLINK UINT8_C(7)

struct micros_ext2_super {
    uint32_t inodes_count;
    uint32_t blocks_count;
    uint32_t r_blocks_count;
    uint32_t free_blocks_count;
    uint32_t free_inodes_count;
    uint32_t first_data_block;
    uint32_t log_block_size;
    uint32_t block_size;
    uint32_t blocks_per_group;
    uint32_t inodes_per_group;
    uint32_t mtime;
    uint32_t wtime;
    uint16_t mnt_count;
    uint16_t max_mnt_count;
    uint16_t state;
    uint16_t errors;
    uint32_t rev_level;
    uint32_t first_ino;
    uint16_t inode_size;
    uint32_t feature_compat;
    uint32_t feature_incompat;
    uint32_t feature_ro_compat;
    uint32_t group_count;
    uint32_t bgdt_first_block;
    bool has_unknown_ro_compat;
};

struct micros_ext2_bgd {
    uint32_t block_bitmap;
    uint32_t inode_bitmap;
    uint32_t inode_table;
    uint16_t free_blocks_count;
    uint16_t free_inodes_count;
    uint16_t used_dirs_count;
};

struct micros_ext2_inode {
    uint16_t mode;
    uint32_t uid;
    uint32_t gid;
    uint64_t size;
    uint32_t atime;
    uint32_t ctime;
    uint32_t mtime;
    uint32_t dtime;
    uint16_t links_count;
    uint32_t blocks_512;
    uint32_t flags;
    uint32_t block[MICROS_EXT2_N_BLOCKS];
    uint32_t generation;
};

typedef bool (*micros_ext2_write_block_fn)(
    void *ctx,
    uint32_t block_index,
    const uint8_t *block_data,
    uint32_t block_size
);

bool micros_ext2_group_has_super(uint32_t group, bool sparse_super);

bool micros_ext2_parse_super(
    const uint8_t raw[MICROS_EXT2_SUPER_SIZE],
    uint64_t device_bytes,
    struct micros_ext2_super *out
);

/* Updates mutable superblock fields (free counts, mtime/wtime, mnt_count, state)
 * in-place inside a raw 1024-byte superblock image without disturbing unknown fields. */
void micros_ext2_patch_super(
    uint8_t raw[MICROS_EXT2_SUPER_SIZE],
    const struct micros_ext2_super *sb
);

void micros_ext2_decode_bgd(const uint8_t raw[MICROS_EXT2_BGD_SIZE], struct micros_ext2_bgd *out);
void micros_ext2_encode_bgd(uint8_t raw[MICROS_EXT2_BGD_SIZE], const struct micros_ext2_bgd *bgd);

bool micros_ext2_validate_bgd(
    const struct micros_ext2_super *sb,
    uint32_t group,
    const struct micros_ext2_bgd *bgd
);

void micros_ext2_decode_inode(
    const uint8_t *raw,
    uint16_t inode_size,
    struct micros_ext2_inode *out
);

void micros_ext2_encode_inode(
    uint8_t *raw,
    uint16_t inode_size,
    const struct micros_ext2_inode *in
);

uint16_t micros_ext2_dirent_min_rec_len(uint8_t name_len);
uint8_t micros_ext2_mode_to_ft(uint16_t mode);

/* Formats a Linux-compatible Rev 1 (EXT2_DYNAMIC_REV + INCOMPAT_FILETYPE +
 * RO_COMPAT_SPARSE_SUPER) ext2 filesystem passing e2fsck -fn with zero errors.
 * block_size == 0 selects 1024 (<= 4 MiB) or 4096 (> 4 MiB). */
bool micros_ext2_format(
    uint64_t total_bytes,
    uint32_t block_size,
    const char *label,
    const uint8_t uuid[16],
    uint32_t now_epoch,
    micros_ext2_write_block_fn write_block,
    void *ctx,
    struct micros_ext2_super *sb_out
);

#endif
