#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Pure-POSIX on-disk MFS v2 constants (must match ADR-0236 / include/micros/mfs.h). */
enum {
    MFS_BLK_SIZE = 4096,
    MFS_INODE_CAP = 1024,
    MFS_ROOT_INO = 1,
    MFS_SB_BLK = 0,
    MFS_IMAP_BLK = 1,
    MFS_ZMAP_BLK = 2,
    MFS_ITAB_BLK = 3,
    MFS_ITAB_BLKS = 32,
    MFS_FIRST_DATA_BLK = 35,
    MFS_MIN_BLOCKS = 64,
    MFS_MAX_BLOCKS = 32768,
    MFS_JSLOTS = 12,
    MFS_JBLKS = 13,
    MFS_DIRECT_BLKS = 8,
    MFS_IND_ENTRIES = 1024,
    MFS_SINGLE_IND_END = MFS_DIRECT_BLKS + MFS_IND_ENTRIES,
    MFS_FILE_SIZE_MAX = MFS_MAX_BLOCKS * MFS_BLK_SIZE,
    MFS_DIRENTS_PER_BLK = 64,
    MFS_DIR_BLKS_MAX = 32,
    MFS_NAME_MAX = 56,
    MFS_SYMLINK_MAX = 256,
    MFS_STATE_CLEAN = 1,
    MFS_STATE_DIRTY = 2,
    MFS_DTYPE_UNKNOWN = 0,
    MFS_DTYPE_REG = 1,
    MFS_DTYPE_DIR = 2,
    MFS_DTYPE_SYMLINK = 3,
    MFS_DTYPE_FIFO = 4,
    MFS_DTYPE_SOCK = 5,
};

#define MFS_MAGIC_VAL UINT32_C(0x3153464d)
#define MFS_VERSION_VAL UINT32_C(2)
#define MFS_JMAGIC_VAL UINT32_C(0x314a464d)
#define MFS_FNV_OFFSET UINT64_C(14695981039346656037)
#define MFS_FNV_PRIME UINT64_C(1099511628211)

#define MFS_MODE_TYPE_MASK UINT32_C(0x0000f000)
#define MFS_MODE_FIFO UINT32_C(0x00001000)
#define MFS_MODE_DIR UINT32_C(0x00004000)
#define MFS_MODE_REG UINT32_C(0x00008000)
#define MFS_MODE_SYMLINK UINT32_C(0x0000a000)
#define MFS_MODE_SOCK UINT32_C(0x0000c000)
#define MFS_MODE_PERM_MASK UINT32_C(0x00000fff)

struct tu_mfs_sb {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint32_t total_blocks;
    uint32_t inode_count;
    uint32_t imap_block;
    uint32_t zmap_block;
    uint32_t inode_table_block;
    uint32_t first_data_block;
    uint32_t mount_state;
    uint64_t mount_generation;
    uint64_t commit_seq;
    uint8_t reserved[4032];
    uint64_t checksum;
};

struct tu_mfs_inode {
    uint32_t mode;
    uint32_t generation;
    uint32_t uid;
    uint32_t gid;
    uint32_t nlink;
    uint32_t flags;
    uint64_t size;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t direct[MFS_DIRECT_BLKS];
    uint32_t indirect;
    uint32_t dindirect;
    uint32_t reserved[8];
};

struct tu_mfs_dirent {
    uint32_t inode;
    uint16_t name_len;
    uint16_t file_type;
    char name[MFS_NAME_MAX];
};

struct tu_mfs_jrec {
    uint32_t target;
    uint32_t reserved;
    uint64_t checksum;
};

struct tu_mfs_jhdr {
    uint32_t magic;
    uint32_t count;
    struct tu_mfs_jrec records[MFS_JSLOTS];
    uint64_t checksum;
};

union tu_mfs_blk {
    uint8_t bytes[MFS_BLK_SIZE];
    struct tu_mfs_sb sb;
    struct tu_mfs_inode inodes[MFS_BLK_SIZE / sizeof(struct tu_mfs_inode)];
    struct tu_mfs_dirent dirents[MFS_DIRENTS_PER_BLK];
    uint32_t indirect[MFS_IND_ENTRIES];
};

_Static_assert(sizeof(struct tu_mfs_sb) == MFS_BLK_SIZE, "MFS superblock 4096 bytes");
_Static_assert(offsetof(struct tu_mfs_sb, checksum) == 4088, "MFS checksum offset");
_Static_assert(sizeof(struct tu_mfs_inode) == 128, "MFS inode 128 bytes");
_Static_assert(sizeof(struct tu_mfs_dirent) == 64, "MFS dirent 64 bytes");
_Static_assert(sizeof(struct tu_mfs_jhdr) == 208, "MFS journal header 208 bytes");
_Static_assert(sizeof(union tu_mfs_blk) == MFS_BLK_SIZE, "MFS union block 4096 bytes");

static uint64_t mfs_now_ts(void)
{
    time_t t = time(NULL);

    return t > 0 ? (uint64_t)t : 0U;
}

static uint64_t mfs_fnv1a(const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint64_t h = MFS_FNV_OFFSET;

    for (size_t i = 0U; i < len; ++i) {
        h = (h ^ p[i]) * MFS_FNV_PRIME;
    }
    return h;
}

static bool mfs_is_zero(const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;

    for (size_t i = 0U; i < len; ++i) {
        if (p[i] != 0U) return false;
    }
    return true;
}

static bool bm_get(const uint8_t *bm, uint32_t bit)
{
    return (bm[bit / 8U] & (uint8_t)(1U << (bit % 8U))) != 0U;
}

static void bm_set(uint8_t *bm, uint32_t bit)
{
    bm[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
}

static uint16_t mode_to_dtype(uint32_t mode)
{
    switch (mode & MFS_MODE_TYPE_MASK) {
    case MFS_MODE_REG: return MFS_DTYPE_REG;
    case MFS_MODE_DIR: return MFS_DTYPE_DIR;
    case MFS_MODE_SYMLINK: return MFS_DTYPE_SYMLINK;
    case MFS_MODE_FIFO: return MFS_DTYPE_FIFO;
    case MFS_MODE_SOCK: return MFS_DTYPE_SOCK;
    default: return MFS_DTYPE_UNKNOWN;
    }
}

static bool mfs_pread_exact(int fd, off_t base, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0U;

    while (off < len) {
        ssize_t n = pread(fd, p + off, len - off, base + (off_t)off);

        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += (size_t)n;
    }
    return true;
}

static bool mfs_pread_blk(int fd, uint32_t blk, void *buf)
{
    return mfs_pread_exact(fd, (off_t)((uint64_t)blk * (uint64_t)MFS_BLK_SIZE), buf, MFS_BLK_SIZE);
}

static bool mfs_pwrite_blk(int fd, uint32_t blk, const void *buf)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0U;
    off_t base = (off_t)((uint64_t)blk * (uint64_t)MFS_BLK_SIZE);

    while (off < (size_t)MFS_BLK_SIZE) {
        ssize_t n = pwrite(fd, p + off, (size_t)MFS_BLK_SIZE - off, base + (off_t)off);

        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += (size_t)n;
    }
    return true;
}

static bool parse_u32_blocks(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] < '0' || s[0] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0' || v < MFS_MIN_BLOCKS || v > MFS_MAX_BLOCKS) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

/* ==================== /bin/mkfs.mfs ==================== */

int tu_cmd_mkfs_mfs(int argc, char **argv)
{
    uint32_t total_blocks = 0U;
    bool force = false;
    bool quiet = false;
    bool opts_done = false;
    const char *path = NULL;

    for (int i = 1; i < argc; ++i) {
        if (!opts_done && strcmp(argv[i], "--") == 0) {
            opts_done = true;
        } else if (!opts_done && strcmp(argv[i], "-f") == 0) {
            force = true;
        } else if (!opts_done && strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (!opts_done && strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            if (!parse_u32_blocks(argv[++i], &total_blocks)) {
                (void)fprintf(stderr, "mkfs.mfs: -b must be between %d and %d\n",
                              MFS_MIN_BLOCKS, MFS_MAX_BLOCKS);
                return 1;
            }
        } else if ((opts_done || argv[i][0] != '-') && path == NULL) {
            path = argv[i];
        } else {
            (void)fprintf(stderr, "usage: mkfs.mfs [-b blocks] [-f] [-q] <image>\n");
            return 1;
        }
    }
    if (path == NULL) {
        (void)fprintf(stderr, "usage: mkfs.mfs [-b blocks] [-f] [-q] <image>\n");
        return 1;
    }

    int oflags = O_RDWR | (total_blocks != 0U ? O_CREAT : 0) | O_NOFOLLOW | O_CLOEXEC;
    int fd = open(path, oflags, 0644);

    if (fd < 0) {
        (void)fprintf(stderr, "mkfs.mfs: cannot open '%s': %s\n", path, strerror(errno));
        return 1;
    }
    struct stat st;

    if (fstat(fd, &st) != 0 || (!S_ISREG(st.st_mode) && !S_ISBLK(st.st_mode))) {
        (void)fprintf(stderr, "mkfs.mfs: '%s' is not a regular file or block device\n", path);
        (void)close(fd);
        return 1;
    }
    bool is_blk = S_ISBLK(st.st_mode);

    if (total_blocks == 0U) {
        if (st.st_size < (off_t)((uint64_t)MFS_MIN_BLOCKS * (uint64_t)MFS_BLK_SIZE)) {
            (void)fprintf(stderr, "mkfs.mfs: image too small; specify -b <blocks> (%d..%d)\n",
                          MFS_MIN_BLOCKS, MFS_MAX_BLOCKS);
            (void)close(fd);
            return 1;
        }
        uint64_t n = (uint64_t)st.st_size / (uint64_t)MFS_BLK_SIZE;

        if (n > (uint64_t)MFS_MAX_BLOCKS) n = (uint64_t)MFS_MAX_BLOCKS;
        total_blocks = (uint32_t)n;
    } else if (is_blk && (uint64_t)total_blocks * (uint64_t)MFS_BLK_SIZE > (uint64_t)st.st_size) {
        (void)fprintf(stderr, "mkfs.mfs: requested %u blocks exceeds device size\n", total_blocks);
        (void)close(fd);
        return 1;
    }

    union tu_mfs_blk *blk = (union tu_mfs_blk *)calloc(1U, sizeof(*blk));

    if (blk == NULL) {
        (void)close(fd);
        return 1;
    }
    if (!force && st.st_size > 0) {
        size_t probe_len = (uint64_t)st.st_size < (uint64_t)MFS_BLK_SIZE
            ? (size_t)st.st_size : (size_t)MFS_BLK_SIZE;

        if (!mfs_pread_exact(fd, 0, blk->bytes, probe_len)) {
            (void)fprintf(stderr, "mkfs.mfs: read superblock failed\n");
            free(blk);
            (void)close(fd);
            return 1;
        }
        if (!mfs_is_zero(blk->bytes, probe_len)) {
            (void)fprintf(stderr, "mkfs.mfs: '%s' already contains data (use -f to overwrite)\n", path);
            free(blk);
            (void)close(fd);
            return 1;
        }
    }

    /* 1. Invalidate any existing superblock durably before truncating or overwriting metadata. */
    memset(blk, 0, sizeof(*blk));
    if (force && st.st_size > 0) {
        if (!mfs_pwrite_blk(fd, MFS_SB_BLK, blk->bytes) || fsync(fd) != 0) {
            (void)fprintf(stderr, "mkfs.mfs: failed to clear existing superblock: %s\n", strerror(errno));
            free(blk);
            (void)close(fd);
            return 1;
        }
    }

    uint64_t img_bytes = (uint64_t)total_blocks * (uint64_t)MFS_BLK_SIZE;

    if (!is_blk && ftruncate(fd, (off_t)img_bytes) != 0) {
        (void)fprintf(stderr, "mkfs.mfs: ftruncate failed: %s\n", strerror(errno));
        free(blk);
        (void)close(fd);
        return 1;
    }

    uint32_t data_end = total_blocks - (uint32_t)MFS_JBLKS;
    uint64_t now_ts = mfs_now_ts();
    bool ok = true;

    /* Ensure block 0 is zeroed before metadata writes. */
    memset(blk, 0, sizeof(*blk));
    ok = ok && mfs_pwrite_blk(fd, MFS_SB_BLK, blk->bytes);

    /* 2. Zero inode table blocks 4..34 and journal header at data_end. */
    for (uint32_t b = MFS_ITAB_BLK + 1U; ok && b < MFS_FIRST_DATA_BLK; ++b) {
        ok = mfs_pwrite_blk(fd, b, blk->bytes);
    }
    ok = ok && mfs_pwrite_blk(fd, data_end, blk->bytes);

    /* 3. Write imap (block 1): bits 0 and 1 set. */
    memset(blk, 0, sizeof(*blk));
    bm_set(blk->bytes, 0U);
    bm_set(blk->bytes, MFS_ROOT_INO);
    ok = ok && mfs_pwrite_blk(fd, MFS_IMAP_BLK, blk->bytes);

    /* 4. Write zmap (block 2): 0..34, root data block 35, and journal data_end..total_blocks-1. */
    memset(blk, 0, sizeof(*blk));
    for (uint32_t b = 0U; b <= MFS_FIRST_DATA_BLK; ++b) bm_set(blk->bytes, b);
    for (uint32_t b = data_end; b < total_blocks; ++b) bm_set(blk->bytes, b);
    ok = ok && mfs_pwrite_blk(fd, MFS_ZMAP_BLK, blk->bytes);

    /* 5. Write inode table block 3 (root inode 1). */
    memset(blk, 0, sizeof(*blk));
    blk->inodes[MFS_ROOT_INO] = (struct tu_mfs_inode){
        .mode = MFS_MODE_DIR | 0755U,
        .generation = 1U,
        .uid = 0U,
        .gid = 0U,
        .nlink = 2U,
        .flags = 0U,
        .size = MFS_BLK_SIZE,
        .atime = now_ts,
        .mtime = now_ts,
        .ctime = now_ts,
        .direct = {MFS_FIRST_DATA_BLK, 0, 0, 0, 0, 0, 0, 0},
    };
    ok = ok && mfs_pwrite_blk(fd, MFS_ITAB_BLK, blk->bytes);

    /* 6. Write root directory data block 35: "." and "..". */
    memset(blk, 0, sizeof(*blk));
    blk->dirents[0].inode = MFS_ROOT_INO;
    blk->dirents[0].name_len = 1U;
    blk->dirents[0].file_type = MFS_DTYPE_DIR;
    blk->dirents[0].name[0] = '.';
    blk->dirents[1].inode = MFS_ROOT_INO;
    blk->dirents[1].name_len = 2U;
    blk->dirents[1].file_type = MFS_DTYPE_DIR;
    blk->dirents[1].name[0] = '.';
    blk->dirents[1].name[1] = '.';
    ok = ok && mfs_pwrite_blk(fd, MFS_FIRST_DATA_BLK, blk->bytes);
    ok = ok && (fsync(fd) == 0);

    /* 7. Commit checksummed superblock at block 0 last. */
    memset(blk, 0, sizeof(*blk));
    blk->sb.magic = MFS_MAGIC_VAL;
    blk->sb.version = MFS_VERSION_VAL;
    blk->sb.block_size = MFS_BLK_SIZE;
    blk->sb.total_blocks = total_blocks;
    blk->sb.inode_count = MFS_INODE_CAP;
    blk->sb.imap_block = MFS_IMAP_BLK;
    blk->sb.zmap_block = MFS_ZMAP_BLK;
    blk->sb.inode_table_block = MFS_ITAB_BLK;
    blk->sb.first_data_block = MFS_FIRST_DATA_BLK;
    blk->sb.mount_state = MFS_STATE_CLEAN;
    blk->sb.mount_generation = 0U;
    blk->sb.commit_seq = 1U;
    blk->sb.checksum = mfs_fnv1a(&blk->sb, offsetof(struct tu_mfs_sb, checksum));
    ok = ok && mfs_pwrite_blk(fd, MFS_SB_BLK, blk->bytes) && (fsync(fd) == 0);

    free(blk);
    if (close(fd) != 0) ok = false;
    if (!ok) {
        (void)fprintf(stderr, "mkfs.mfs: I/O error formatting '%s'\n", path);
        return 1;
    }
    if (!quiet) {
        (void)fprintf(
            stdout,
            "mkfs.mfs: formatted %s: %u blocks (%u KiB), %u inodes, %u data blocks\n",
            path, total_blocks, total_blocks * 4U, MFS_INODE_CAP, data_end - MFS_FIRST_DATA_BLK
        );
        (void)fflush(stdout);
    }
    return 0;
}

/* ==================== /bin/fsck.mfs ==================== */

struct fsck_ctx {
    int fd;
    bool repair;
    bool verbose;
    bool fatal;
    bool io_error;
    bool sb_dirty;
    bool imap_dirty;
    bool zmap_dirty;
    uint32_t total_blocks;
    uint32_t data_end;
    uint32_t errors;
    uint32_t fixed;
    struct tu_mfs_sb sb;
    uint8_t imap[MFS_BLK_SIZE];
    uint8_t zmap[MFS_BLK_SIZE];
    uint8_t exp_imap[MFS_BLK_SIZE];
    uint8_t exp_zmap[MFS_BLK_SIZE];
    uint8_t busy_zmap[MFS_BLK_SIZE];
    struct tu_mfs_inode inodes[MFS_INODE_CAP];
    uint8_t inode_blk_dirty[MFS_ITAB_BLKS];
    uint8_t preserved_orphan[MFS_INODE_CAP / 8U];
    uint32_t links[MFS_INODE_CAP];
    uint16_t parent[MFS_INODE_CAP];
    uint16_t queue[MFS_INODE_CAP];
    uint32_t q_head;
    uint32_t q_tail;
    uint16_t *block_owner;
    union tu_mfs_blk blk_a;
    union tu_mfs_blk blk_b;
    union tu_mfs_blk blk_c;
};

static bool fsck_data_blk_valid(const struct fsck_ctx *ctx, uint32_t blk)
{
    return blk >= MFS_FIRST_DATA_BLK && blk < ctx->data_end;
}

static void fsck_mark_inode_dirty(struct fsck_ctx *ctx, uint32_t ino)
{
    if (ino < MFS_INODE_CAP) {
        ctx->inode_blk_dirty[ino / 32U] = 1U;
    }
}

static bool fsck_free_inode_canonical(const struct tu_mfs_inode *in)
{
    return in->mode == 0U
        && mfs_is_zero(&in->uid, sizeof(*in) - offsetof(struct tu_mfs_inode, uid));
}

static bool fsck_name_valid(const char name[MFS_NAME_MAX], uint16_t len)
{
    if (len == 0U || len > MFS_NAME_MAX) return false;
    if ((len == 1U && name[0] == '.') || (len == 2U && name[0] == '.' && name[1] == '.')) {
        return false;
    }
    for (uint16_t i = 0U; i < len; ++i) {
        if (name[i] == '\0' || name[i] == '/') return false;
    }
    for (uint16_t i = len; i < MFS_NAME_MAX; ++i) {
        if (name[i] != '\0') return false;
    }
    return true;
}

static bool fsck_inode_basic_type_valid(const struct fsck_ctx *ctx, const struct tu_mfs_inode *in)
{
    if (in->mode == 0U) return false;
    if ((in->mode & ~(MFS_MODE_TYPE_MASK | MFS_MODE_PERM_MASK)) != 0U) return false;
    uint16_t dt = mode_to_dtype(in->mode);

    if (dt == MFS_DTYPE_UNKNOWN) return false;
    if (dt == MFS_DTYPE_DIR) {
        return in->size != 0U && (in->size % MFS_BLK_SIZE) == 0U
            && (in->size / MFS_BLK_SIZE) <= MFS_DIR_BLKS_MAX
            && fsck_data_blk_valid(ctx, in->direct[0]);
    }
    if (dt == MFS_DTYPE_SYMLINK) {
        return in->size != 0U && in->size <= MFS_SYMLINK_MAX
            && fsck_data_blk_valid(ctx, in->direct[0]);
    }
    return in->size <= MFS_FILE_SIZE_MAX;
}

static void fsck_note_err(struct fsck_ctx *ctx, const char *msg)
{
    ++ctx->errors;
    if (ctx->verbose) {
        (void)fprintf(stdout, "fsck.mfs: %s\n", msg);
    }
}

static bool fsck_mark_inode_tree_in_map(
    struct fsck_ctx *ctx, const struct tu_mfs_inode *in, uint8_t *dst_map
)
{
    for (size_t i = 0U; i < MFS_DIRECT_BLKS; ++i) {
        if (fsck_data_blk_valid(ctx, in->direct[i])) bm_set(dst_map, in->direct[i]);
    }
    if (fsck_data_blk_valid(ctx, in->indirect)) {
        bm_set(dst_map, in->indirect);
        if (!mfs_pread_blk(ctx->fd, in->indirect, ctx->blk_b.bytes)) {
            ctx->io_error = true;
            return false;
        }
        for (size_t i = 0U; i < MFS_IND_ENTRIES; ++i) {
            if (fsck_data_blk_valid(ctx, ctx->blk_b.indirect[i])) {
                bm_set(dst_map, ctx->blk_b.indirect[i]);
            }
        }
    }
    if (fsck_data_blk_valid(ctx, in->dindirect)) {
        bm_set(dst_map, in->dindirect);
        if (!mfs_pread_blk(ctx->fd, in->dindirect, ctx->blk_c.bytes)) {
            ctx->io_error = true;
            return false;
        }
        for (size_t i = 0U; i < MFS_IND_ENTRIES; ++i) {
            uint32_t l2_blk = ctx->blk_c.indirect[i];

            if (!fsck_data_blk_valid(ctx, l2_blk)) continue;
            bm_set(dst_map, l2_blk);
            if (!mfs_pread_blk(ctx->fd, l2_blk, ctx->blk_b.bytes)) {
                ctx->io_error = true;
                return false;
            }
            for (size_t j = 0U; j < MFS_IND_ENTRIES; ++j) {
                if (fsck_data_blk_valid(ctx, ctx->blk_b.indirect[j])) {
                    bm_set(dst_map, ctx->blk_b.indirect[j]);
                }
            }
        }
    }
    return true;
}

static bool fsck_collect_busy_blocks(struct fsck_ctx *ctx)
{
    memset(ctx->busy_zmap, 0, MFS_BLK_SIZE);
    for (uint32_t b = 0U; b < MFS_FIRST_DATA_BLK; ++b) bm_set(ctx->busy_zmap, b);
    for (uint32_t b = ctx->data_end; b < ctx->total_blocks; ++b) bm_set(ctx->busy_zmap, b);
    for (uint32_t b = MFS_FIRST_DATA_BLK; b < ctx->data_end; ++b) {
        if (bm_get(ctx->zmap, b)) bm_set(ctx->busy_zmap, b);
    }
    for (uint32_t ino = 1U; ino < MFS_INODE_CAP; ++ino) {
        const struct tu_mfs_inode *in = &ctx->inodes[ino];

        if (in->mode == 0U) continue;
        if (!fsck_mark_inode_tree_in_map(ctx, in, ctx->busy_zmap)) return false;
    }
    return true;
}

static uint32_t fsck_alloc_free_block(struct fsck_ctx *ctx)
{
    for (uint32_t b = MFS_FIRST_DATA_BLK; b < ctx->data_end; ++b) {
        if (!bm_get(ctx->busy_zmap, b) && !bm_get(ctx->exp_zmap, b)) {
            bm_set(ctx->busy_zmap, b);
            return b;
        }
    }
    return 0U;
}

/* Phase 1: Superblock & redo journal verification/replay + metadata load. */
static __attribute__((noinline)) bool fsck_phase1_sb_and_journal(struct fsck_ctx *ctx, uint64_t file_size)
{
    if (!mfs_pread_blk(ctx->fd, MFS_SB_BLK, &ctx->sb)) {
        ctx->io_error = true;
        return false;
    }
    const struct tu_mfs_sb *sb = &ctx->sb;

    if (sb->magic != MFS_MAGIC_VAL || sb->version != MFS_VERSION_VAL
        || sb->block_size != MFS_BLK_SIZE
        || sb->total_blocks < MFS_MIN_BLOCKS || sb->total_blocks > MFS_MAX_BLOCKS
        || (uint64_t)sb->total_blocks * (uint64_t)MFS_BLK_SIZE > file_size
        || sb->inode_count != MFS_INODE_CAP
        || sb->imap_block != MFS_IMAP_BLK || sb->zmap_block != MFS_ZMAP_BLK
        || sb->inode_table_block != MFS_ITAB_BLK || sb->first_data_block != MFS_FIRST_DATA_BLK) {
        fsck_note_err(ctx, "fatal: invalid MFS v2 superblock magic or geometry");
        ctx->fatal = true;
        return false;
    }

    ctx->total_blocks = sb->total_blocks;
    ctx->data_end = sb->total_blocks - (uint32_t)MFS_JBLKS;
    ctx->block_owner = (uint16_t *)calloc(ctx->total_blocks, sizeof(uint16_t));
    if (ctx->block_owner == NULL) {
        ctx->io_error = true;
        return false;
    }

    uint64_t exp_csum = mfs_fnv1a(sb, offsetof(struct tu_mfs_sb, checksum));

    if (sb->checksum != exp_csum) {
        fsck_note_err(ctx, "superblock checksum mismatch");
        if (ctx->repair) {
            ctx->sb_dirty = true;
            ++ctx->fixed;
        }
    }
    if (!mfs_is_zero(sb->reserved, sizeof(sb->reserved))) {
        fsck_note_err(ctx, "superblock reserved area non-zero");
        if (ctx->repair) {
            memset(ctx->sb.reserved, 0, sizeof(ctx->sb.reserved));
            ctx->sb_dirty = true;
            ++ctx->fixed;
        }
    }
    if (sb->commit_seq == 0U) {
        fsck_note_err(ctx, "superblock commit_seq is zero");
        if (ctx->repair) {
            ctx->sb.commit_seq = 1U;
            ctx->sb_dirty = true;
            ++ctx->fixed;
        }
    }
    if (sb->mount_state != MFS_STATE_CLEAN) {
        fsck_note_err(ctx, sb->mount_state == MFS_STATE_DIRTY
                      ? "volume was not cleanly unmounted (DIRTY)"
                      : "invalid superblock mount_state");
        if (ctx->repair) {
            ctx->sb.mount_state = MFS_STATE_CLEAN;
            ctx->sb_dirty = true;
            ++ctx->fixed;
        }
    }

    /* Inspect journal header block at data_end. */
    if (!mfs_pread_blk(ctx->fd, ctx->data_end, ctx->blk_a.bytes)) {
        ctx->io_error = true;
        return false;
    }
    if (!mfs_is_zero(ctx->blk_a.bytes, MFS_BLK_SIZE)) {
        struct tu_mfs_jhdr jh;

        memcpy(&jh, ctx->blk_a.bytes, sizeof(jh));
        bool j_valid = jh.magic == MFS_JMAGIC_VAL
            && jh.count >= 1U && jh.count <= MFS_JSLOTS
            && mfs_is_zero(jh.records + jh.count, (MFS_JSLOTS - jh.count) * sizeof(jh.records[0]))
            && mfs_is_zero(ctx->blk_a.bytes + sizeof(jh), MFS_BLK_SIZE - sizeof(jh))
            && jh.checksum == mfs_fnv1a(&jh, offsetof(struct tu_mfs_jhdr, checksum));

        for (uint32_t i = 0U; j_valid && i < jh.count; ++i) {
            uint32_t tgt = jh.records[i].target;

            if (jh.records[i].reserved != 0U || tgt == 0U || tgt >= ctx->data_end) {
                j_valid = false;
                break;
            }
            for (uint32_t k = 0U; k < i; ++k) {
                if (jh.records[k].target == tgt) { j_valid = false; break; }
            }
            if (!j_valid) break;
            if (!mfs_pread_blk(ctx->fd, ctx->data_end + 1U + i, ctx->blk_b.bytes)) {
                ctx->io_error = true;
                return false;
            }
            if (mfs_fnv1a(ctx->blk_b.bytes, MFS_BLK_SIZE) != jh.records[i].checksum) {
                j_valid = false;
            }
        }
        if (j_valid) {
            fsck_note_err(ctx, "unreplayed committed journal transaction");
            if (ctx->repair) {
                for (uint32_t i = 0U; i < jh.count; ++i) {
                    if (!mfs_pread_blk(ctx->fd, ctx->data_end + 1U + i, ctx->blk_b.bytes)
                        || !mfs_pwrite_blk(ctx->fd, jh.records[i].target, ctx->blk_b.bytes)) {
                        ctx->io_error = true;
                        return false;
                    }
                }
                if (fsync(ctx->fd) != 0) {
                    ctx->io_error = true;
                    return false;
                }
                memset(ctx->blk_b.bytes, 0, MFS_BLK_SIZE);
                if (!mfs_pwrite_blk(ctx->fd, ctx->data_end, ctx->blk_b.bytes) || fsync(ctx->fd) != 0) {
                    ctx->io_error = true;
                    return false;
                }
                ctx->sb_dirty = true;
                ++ctx->fixed;
            }
        } else {
            fsck_note_err(ctx, "torn or corrupt journal header");
            if (ctx->repair) {
                memset(ctx->blk_b.bytes, 0, MFS_BLK_SIZE);
                if (!mfs_pwrite_blk(ctx->fd, ctx->data_end, ctx->blk_b.bytes)) {
                    ctx->io_error = true;
                    return false;
                }
                ctx->sb_dirty = true;
                ++ctx->fixed;
            }
        }
    }

    /* Load imap, zmap, and all 32 inode-table blocks into memory. */
    if (!mfs_pread_blk(ctx->fd, MFS_IMAP_BLK, ctx->imap)
        || !mfs_pread_blk(ctx->fd, MFS_ZMAP_BLK, ctx->zmap)) {
        ctx->io_error = true;
        return false;
    }
    for (uint32_t b = 0U; b < MFS_ITAB_BLKS; ++b) {
        if (!mfs_pread_blk(ctx->fd, MFS_ITAB_BLK + b, &ctx->inodes[b * 32U])) {
            ctx->io_error = true;
            return false;
        }
    }
    return true;
}

static bool fsck_dir_block_phys(
    struct fsck_ctx *ctx,
    const struct tu_mfs_inode *dir_in,
    uint32_t logical,
    uint32_t *phys_out
)
{
    if (logical < MFS_DIRECT_BLKS) {
        *phys_out = dir_in->direct[logical];
        return fsck_data_blk_valid(ctx, *phys_out);
    }
    if (!fsck_data_blk_valid(ctx, dir_in->indirect)) return false;
    if (!mfs_pread_blk(ctx->fd, dir_in->indirect, ctx->blk_c.bytes)) {
        ctx->io_error = true;
        return false;
    }
    uint32_t idx = logical - MFS_DIRECT_BLKS;

    if (idx >= MFS_IND_ENTRIES) return false;
    *phys_out = ctx->blk_c.indirect[idx];
    return fsck_data_blk_valid(ctx, *phys_out);
}

static bool fsck_dir_set_block_phys(
    struct fsck_ctx *ctx,
    uint32_t dir_ino,
    uint32_t logical,
    uint32_t new_phys
)
{
    struct tu_mfs_inode *dir_in = &ctx->inodes[dir_ino];

    if (logical < MFS_DIRECT_BLKS) {
        dir_in->direct[logical] = new_phys;
        fsck_mark_inode_dirty(ctx, dir_ino);
        return true;
    }
    if (!fsck_data_blk_valid(ctx, dir_in->indirect)) return false;
    if (!mfs_pread_blk(ctx->fd, dir_in->indirect, ctx->blk_c.bytes)) {
        ctx->io_error = true;
        return false;
    }
    uint32_t idx = logical - MFS_DIRECT_BLKS;

    if (idx >= MFS_IND_ENTRIES) return false;
    ctx->blk_c.indirect[idx] = new_phys;
    if (!mfs_pwrite_blk(ctx->fd, dir_in->indirect, ctx->blk_c.bytes)) {
        ctx->io_error = true;
        return false;
    }
    return true;
}

/* Phase 2: Directory graph walk from root inode 1. */
static __attribute__((noinline)) bool fsck_phase2_walk_dirs(struct fsck_ctx *ctx)
{
    struct tu_mfs_inode *root = &ctx->inodes[MFS_ROOT_INO];

    if (mode_to_dtype(root->mode) != MFS_DTYPE_DIR || !fsck_inode_basic_type_valid(ctx, root)) {
        fsck_note_err(ctx, "fatal: root inode 1 is not a valid directory");
        ctx->fatal = true;
        return false;
    }
    if (!fsck_collect_busy_blocks(ctx)) return false;
    ctx->parent[MFS_ROOT_INO] = MFS_ROOT_INO;
    ctx->queue[ctx->q_tail++] = MFS_ROOT_INO;

    while (ctx->q_head < ctx->q_tail) {
        uint32_t dir = ctx->queue[ctx->q_head++];
        struct tu_mfs_inode *din = &ctx->inodes[dir];
        uint32_t extent = (uint32_t)(din->size / MFS_BLK_SIZE);

        if (extent > MFS_DIR_BLKS_MAX) extent = MFS_DIR_BLKS_MAX;
        char (*seen)[MFS_NAME_MAX] = (char (*)[MFS_NAME_MAX])calloc(
            (size_t)extent * MFS_DIRENTS_PER_BLK, MFS_NAME_MAX
        );
        if (seen == NULL) {
            ctx->io_error = true;
            return false;
        }
        size_t seen_cnt = 0U;

        for (uint32_t bi = 0U; bi < extent; ++bi) {
            /* Claim or clone directory indirect block before entering bi >= MFS_DIRECT_BLKS. */
            if (bi == MFS_DIRECT_BLKS) {
                if (!fsck_data_blk_valid(ctx, din->indirect)) {
                    fsck_note_err(ctx, "directory has invalid indirect block pointer");
                    if (ctx->repair) {
                        din->size = (uint64_t)bi * (uint64_t)MFS_BLK_SIZE;
                        fsck_mark_inode_dirty(ctx, dir);
                        ++ctx->fixed;
                    }
                    break;
                }
                if (ctx->block_owner[din->indirect] != 0U) {
                    fsck_note_err(ctx, "cross-linked directory indirect block");
                    if (ctx->repair) {
                        uint32_t clone = fsck_alloc_free_block(ctx);

                        if (clone == 0U) {
                            free(seen);
                            ctx->fatal = true;
                            return false;
                        }
                        if (!mfs_pread_blk(ctx->fd, din->indirect, ctx->blk_c.bytes)
                            || !mfs_pwrite_blk(ctx->fd, clone, ctx->blk_c.bytes)) {
                            free(seen);
                            ctx->io_error = true;
                            return false;
                        }
                        din->indirect = clone;
                        fsck_mark_inode_dirty(ctx, dir);
                        ++ctx->fixed;
                    }
                }
                if (ctx->block_owner[din->indirect] == 0U) {
                    ctx->block_owner[din->indirect] = (uint16_t)dir;
                }
            }

            uint32_t phys = 0U;

            if (!fsck_dir_block_phys(ctx, din, bi, &phys)) {
                if (ctx->io_error) {
                    free(seen);
                    return false;
                }
                fsck_note_err(ctx, "directory has invalid trailing block pointer");
                if (bi == 0U) {
                    free(seen);
                    ctx->fatal = true;
                    return false;
                }
                if (ctx->repair) {
                    din->size = (uint64_t)bi * (uint64_t)MFS_BLK_SIZE;
                    fsck_mark_inode_dirty(ctx, dir);
                    ++ctx->fixed;
                }
                break;
            }
            if (!mfs_pread_blk(ctx->fd, phys, ctx->blk_a.bytes)) {
                free(seen);
                ctx->io_error = true;
                return false;
            }
            /* Prevent a cross-linked directory block from clobbering an earlier directory. */
            if (ctx->block_owner[phys] != 0U) {
                fsck_note_err(ctx, "cross-linked directory data block");
                if (ctx->repair) {
                    uint32_t clone = fsck_alloc_free_block(ctx);

                    if (clone == 0U) {
                        free(seen);
                        ctx->fatal = true;
                        return false;
                    }
                    if (!mfs_pwrite_blk(ctx->fd, clone, ctx->blk_a.bytes)
                        || !fsck_dir_set_block_phys(ctx, dir, bi, clone)) {
                        free(seen);
                        ctx->io_error = true;
                        return false;
                    }
                    phys = clone;
                    ++ctx->fixed;
                }
            }
            if (ctx->block_owner[phys] == 0U) {
                ctx->block_owner[phys] = (uint16_t)dir;
            }

            bool blk_dirty = false;

            for (uint32_t s = 0U; s < MFS_DIRENTS_PER_BLK; ++s) {
                uint32_t pos = bi * MFS_DIRENTS_PER_BLK + s;
                struct tu_mfs_dirent *e = &ctx->blk_a.dirents[s];

                if (pos == 0U) {
                    bool dot_ok = e->inode == dir && e->name_len == 1U
                        && e->file_type == MFS_DTYPE_DIR && e->name[0] == '.'
                        && mfs_is_zero(e->name + 1, MFS_NAME_MAX - 1U);

                    if (!dot_ok) {
                        fsck_note_err(ctx, "corrupt '.' entry in directory");
                        if (ctx->repair) {
                            memset(e, 0, sizeof(*e));
                            e->inode = dir;
                            e->name_len = 1U;
                            e->file_type = MFS_DTYPE_DIR;
                            e->name[0] = '.';
                            blk_dirty = true;
                            ++ctx->fixed;
                        }
                    }
                    ++ctx->links[dir];
                    continue;
                }
                if (pos == 1U) {
                    uint32_t exp_par = ctx->parent[dir];
                    bool dd_ok = e->inode == exp_par && e->name_len == 2U
                        && e->file_type == MFS_DTYPE_DIR
                        && e->name[0] == '.' && e->name[1] == '.'
                        && mfs_is_zero(e->name + 2, MFS_NAME_MAX - 2U);

                    if (!dd_ok) {
                        fsck_note_err(ctx, "corrupt '..' entry in directory");
                        if (ctx->repair) {
                            memset(e, 0, sizeof(*e));
                            e->inode = exp_par;
                            e->name_len = 2U;
                            e->file_type = MFS_DTYPE_DIR;
                            e->name[0] = '.';
                            e->name[1] = '.';
                            blk_dirty = true;
                            ++ctx->fixed;
                        }
                    }
                    ++ctx->links[exp_par];
                    continue;
                }
                if (e->inode == 0U) {
                    if (!mfs_is_zero(e, sizeof(*e))) {
                        fsck_note_err(ctx, "non-zero unused dirent slot");
                        if (ctx->repair) {
                            memset(e, 0, sizeof(*e));
                            blk_dirty = true;
                            ++ctx->fixed;
                        }
                    }
                    continue;
                }

                bool bad_ent = false;

                if (e->inode >= MFS_INODE_CAP || !fsck_name_valid(e->name, e->name_len)) {
                    bad_ent = true;
                } else {
                    for (size_t k = 0U; k < seen_cnt; ++k) {
                        if (memcmp(seen[k], e->name, MFS_NAME_MAX) == 0) {
                            bad_ent = true;
                            break;
                        }
                    }
                }
                if (!bad_ent && !fsck_inode_basic_type_valid(ctx, &ctx->inodes[e->inode])) {
                    bad_ent = true;
                }
                if (!bad_ent) {
                    uint16_t tgt_dt = mode_to_dtype(ctx->inodes[e->inode].mode);

                    if (tgt_dt == MFS_DTYPE_DIR && ctx->parent[e->inode] != 0U) {
                        /* Directory cycle or second hardlink to directory. */
                        bad_ent = true;
                    }
                }
                if (bad_ent) {
                    fsck_note_err(ctx, "invalid, dangling, duplicate, or cyclic directory entry");
                    if (ctx->repair) {
                        memset(e, 0, sizeof(*e));
                        blk_dirty = true;
                        ++ctx->fixed;
                    }
                    continue;
                }

                uint16_t tgt_dt = mode_to_dtype(ctx->inodes[e->inode].mode);

                if (e->file_type != tgt_dt) {
                    fsck_note_err(ctx, "dirent file_type mismatch");
                    if (ctx->repair) {
                        e->file_type = tgt_dt;
                        blk_dirty = true;
                        ++ctx->fixed;
                    }
                }
                memcpy(seen[seen_cnt++], e->name, MFS_NAME_MAX);
                if (tgt_dt == MFS_DTYPE_DIR && ctx->q_tail < MFS_INODE_CAP) {
                    ctx->parent[e->inode] = (uint16_t)dir;
                    ctx->queue[ctx->q_tail++] = (uint16_t)e->inode;
                }
                ++ctx->links[e->inode];
            }
            if (blk_dirty) {
                if (!mfs_pwrite_blk(ctx->fd, phys, ctx->blk_a.bytes)) {
                    free(seen);
                    ctx->io_error = true;
                    return false;
                }
            }
        }
        free(seen);
    }
    return true;
}

static bool fsck_dir_has_name(struct fsck_ctx *ctx, uint32_t dir_ino, const char *name)
{
    size_t nlen = strlen(name);
    const struct tu_mfs_inode *din = &ctx->inodes[dir_ino];
    uint32_t extent = (uint32_t)(din->size / MFS_BLK_SIZE);

    for (uint32_t bi = 0U; bi < extent; ++bi) {
        uint32_t phys = 0U;

        if (!fsck_dir_block_phys(ctx, din, bi, &phys)) return false;
        if (!mfs_pread_blk(ctx->fd, phys, ctx->blk_a.bytes)) {
            ctx->io_error = true;
            return false;
        }
        for (uint32_t s = 0U; s < MFS_DIRENTS_PER_BLK; ++s) {
            const struct tu_mfs_dirent *e = &ctx->blk_a.dirents[s];

            if (e->inode != 0U && e->name_len == (uint16_t)nlen
                && memcmp(e->name, name, nlen) == 0) {
                return true;
            }
        }
    }
    return false;
}

static bool fsck_dir_append_entry(
    struct fsck_ctx *ctx,
    uint32_t dir_ino,
    const char *name,
    uint32_t target_ino,
    uint16_t dtype
)
{
    size_t nlen = strlen(name);
    struct tu_mfs_inode *din = &ctx->inodes[dir_ino];
    uint32_t extent = (uint32_t)(din->size / MFS_BLK_SIZE);

    if (nlen == 0U || nlen > MFS_NAME_MAX) return false;
    for (uint32_t bi = 0U; bi < extent; ++bi) {
        uint32_t phys = 0U;

        if (!fsck_dir_block_phys(ctx, din, bi, &phys)) return false;
        if (!mfs_pread_blk(ctx->fd, phys, ctx->blk_a.bytes)) {
            ctx->io_error = true;
            return false;
        }
        for (uint32_t s = 0U; s < MFS_DIRENTS_PER_BLK; ++s) {
            if (bi == 0U && s < 2U) continue;
            struct tu_mfs_dirent *e = &ctx->blk_a.dirents[s];

            if (e->inode == 0U) {
                memset(e, 0, sizeof(*e));
                e->inode = target_ino;
                e->name_len = (uint16_t)nlen;
                e->file_type = dtype;
                memcpy(e->name, name, nlen);
                if (!mfs_pwrite_blk(ctx->fd, phys, ctx->blk_a.bytes)) {
                    ctx->io_error = true;
                    return false;
                }
                return true;
            }
        }
    }
    /* Expand directory with one direct block if space remains. */
    if (extent < MFS_DIRECT_BLKS) {
        uint32_t nb = fsck_alloc_free_block(ctx);

        if (nb == 0U) return false;
        memset(ctx->blk_a.bytes, 0, MFS_BLK_SIZE);
        ctx->blk_a.dirents[0].inode = target_ino;
        ctx->blk_a.dirents[0].name_len = (uint16_t)nlen;
        ctx->blk_a.dirents[0].file_type = dtype;
        memcpy(ctx->blk_a.dirents[0].name, name, nlen);
        if (!mfs_pwrite_blk(ctx->fd, nb, ctx->blk_a.bytes)) {
            ctx->io_error = true;
            return false;
        }
        din->direct[extent] = nb;
        din->size += MFS_BLK_SIZE;
        fsck_mark_inode_dirty(ctx, dir_ino);
        return true;
    }
    return false;
}

static uint32_t fsck_ensure_lost_and_found(struct fsck_ctx *ctx)
{
    struct tu_mfs_inode *root = &ctx->inodes[MFS_ROOT_INO];
    uint32_t extent = (uint32_t)(root->size / MFS_BLK_SIZE);

    for (uint32_t bi = 0U; bi < extent; ++bi) {
        uint32_t phys = 0U;

        if (!fsck_dir_block_phys(ctx, root, bi, &phys)) break;
        if (!mfs_pread_blk(ctx->fd, phys, ctx->blk_a.bytes)) {
            ctx->io_error = true;
            return 0U;
        }
        for (uint32_t s = 0U; s < MFS_DIRENTS_PER_BLK; ++s) {
            const struct tu_mfs_dirent *e = &ctx->blk_a.dirents[s];

            if (e->inode >= 2U && e->inode < MFS_INODE_CAP
                && e->name_len == 10U && memcmp(e->name, "lost+found", 10U) == 0) {
                if (mode_to_dtype(ctx->inodes[e->inode].mode) == MFS_DTYPE_DIR) {
                    return e->inode;
                }
                /* /lost+found exists as a non-directory; do not create a duplicate name. */
                return 0U;
            }
        }
    }
    if (ctx->io_error) return 0U;
    /* Allocate new non-quarantined inode and data block for /lost+found. */
    uint32_t lf_ino = 0U;

    for (uint32_t i = 2U; i < MFS_INODE_CAP; ++i) {
        if (ctx->links[i] == 0U && !bm_get(ctx->imap, i)
            && ctx->inodes[i].generation != UINT32_MAX
            && fsck_free_inode_canonical(&ctx->inodes[i])) {
            lf_ino = i;
            break;
        }
    }
    if (lf_ino == 0U) return 0U;
    uint32_t lf_blk = fsck_alloc_free_block(ctx);

    if (lf_blk == 0U) return 0U;
    memset(ctx->blk_a.bytes, 0, MFS_BLK_SIZE);
    ctx->blk_a.dirents[0].inode = lf_ino;
    ctx->blk_a.dirents[0].name_len = 1U;
    ctx->blk_a.dirents[0].file_type = MFS_DTYPE_DIR;
    ctx->blk_a.dirents[0].name[0] = '.';
    ctx->blk_a.dirents[1].inode = MFS_ROOT_INO;
    ctx->blk_a.dirents[1].name_len = 2U;
    ctx->blk_a.dirents[1].file_type = MFS_DTYPE_DIR;
    ctx->blk_a.dirents[1].name[0] = '.';
    ctx->blk_a.dirents[1].name[1] = '.';
    if (!mfs_pwrite_blk(ctx->fd, lf_blk, ctx->blk_a.bytes)) {
        ctx->io_error = true;
        return 0U;
    }
    uint32_t saved_gen = ctx->inodes[lf_ino].generation;
    uint32_t next_gen = saved_gen + 1U;
    uint64_t now_ts = mfs_now_ts();

    ctx->inodes[lf_ino] = (struct tu_mfs_inode){
        .mode = MFS_MODE_DIR | 0700U,
        .generation = next_gen,
        .nlink = 2U,
        .size = MFS_BLK_SIZE,
        .atime = now_ts,
        .mtime = now_ts,
        .ctime = now_ts,
        .direct = {lf_blk, 0, 0, 0, 0, 0, 0, 0},
    };
    if (!fsck_dir_append_entry(ctx, MFS_ROOT_INO, "lost+found", lf_ino, MFS_DTYPE_DIR)) {
        memset(&ctx->inodes[lf_ino], 0, sizeof(ctx->inodes[lf_ino]));
        ctx->inodes[lf_ino].generation = saved_gen;
        return 0U;
    }
    fsck_mark_inode_dirty(ctx, lf_ino);
    ctx->parent[lf_ino] = MFS_ROOT_INO;
    ctx->links[lf_ino] = 2U;
    if (ctx->inodes[MFS_ROOT_INO].nlink == ctx->links[MFS_ROOT_INO]) {
        ++ctx->inodes[MFS_ROOT_INO].nlink;
        fsck_mark_inode_dirty(ctx, MFS_ROOT_INO);
    }
    ++ctx->links[MFS_ROOT_INO];
    return lf_ino;
}

/* Phase 3: Reconnect recoverable orphan regular files into /lost+found, reclaim dead orphans. */
static __attribute__((noinline)) bool fsck_phase3_orphans(struct fsck_ctx *ctx)
{
    if (!fsck_collect_busy_blocks(ctx)) return false;
    /* Inode 0 must be canonical free. */
    if (!fsck_free_inode_canonical(&ctx->inodes[0])) {
        fsck_note_err(ctx, "reserved inode 0 is non-zero");
        if (ctx->repair) {
            uint32_t gen = ctx->inodes[0].generation;

            memset(&ctx->inodes[0], 0, sizeof(ctx->inodes[0]));
            ctx->inodes[0].generation = gen;
            fsck_mark_inode_dirty(ctx, 0U);
            ++ctx->fixed;
        }
    }
    for (uint32_t ino = 2U; ino < MFS_INODE_CAP; ++ino) {
        if (ctx->links[ino] > 0U) continue;
        struct tu_mfs_inode *in = &ctx->inodes[ino];
        bool alloc = bm_get(ctx->imap, ino);

        if (!alloc && fsck_free_inode_canonical(in)) continue;
        bool recoverable_reg = alloc && mode_to_dtype(in->mode) == MFS_DTYPE_REG
            && (in->mode & ~(MFS_MODE_TYPE_MASK | MFS_MODE_PERM_MASK)) == 0U
            && in->nlink > 0U && in->generation != 0U && in->size <= MFS_FILE_SIZE_MAX;

        if (recoverable_reg) {
            fsck_note_err(ctx, "orphan allocated regular inode (reconnect to /lost+found)");
            if (ctx->repair) {
                bool reconnected = false;
                uint32_t lf = fsck_ensure_lost_and_found(ctx);

                if (ctx->io_error) return false;
                if (lf != 0U) {
                    char nm[32];

                    (void)snprintf(nm, sizeof(nm), "ino_%u", ino);
                    for (uint32_t suf = 1U; suf < 64U; ++suf) {
                        bool exists = fsck_dir_has_name(ctx, lf, nm);

                        if (ctx->io_error) return false;
                        if (!exists) break;
                        (void)snprintf(nm, sizeof(nm), "ino_%u_%u", ino, suf);
                    }
                    bool still_exists = fsck_dir_has_name(ctx, lf, nm);

                    if (ctx->io_error) return false;
                    if (!still_exists) {
                        bool appended = fsck_dir_append_entry(ctx, lf, nm, ino, MFS_DTYPE_REG);

                        if (ctx->io_error) return false;
                        if (appended) {
                            ctx->links[ino] = 1U;
                            ++ctx->fixed;
                            reconnected = true;
                        }
                    }
                }
                if (!reconnected) {
                    bm_set(ctx->preserved_orphan, ino);
                }
            }
        } else {
            fsck_note_err(ctx, "unreferenced/dead orphan inode");
            if (ctx->repair) {
                uint32_t gen = in->generation;

                memset(in, 0, sizeof(*in));
                in->generation = gen;
                fsck_mark_inode_dirty(ctx, ino);
                ++ctx->fixed;
            }
        }
    }
    return true;
}

static bool fsck_check_ptr_slot(
    struct fsck_ctx *ctx,
    uint32_t ino,
    uint32_t *ptr,
    size_t idx,
    size_t extent,
    bool sparse,
    bool *slot_dirty
)
{
    uint32_t phys = *ptr;

    if (phys == 0U) {
        if (idx < extent && !sparse) {
            fsck_note_err(ctx, "missing block in non-sparse inode");
        }
        return true;
    }
    if (idx >= extent || !fsck_data_blk_valid(ctx, phys)) {
        fsck_note_err(ctx, "out-of-range or past-extent block pointer");
        if (ctx->repair) {
            *ptr = 0U;
            *slot_dirty = true;
            ++ctx->fixed;
        }
        return true;
    }
    if (ctx->block_owner[phys] != 0U) {
        fsck_note_err(ctx, "cross-linked data block shared by multiple inodes");
        if (ctx->repair) {
            uint32_t clone = fsck_alloc_free_block(ctx);

            if (clone != 0U) {
                if (!mfs_pread_blk(ctx->fd, phys, ctx->blk_a.bytes)
                    || !mfs_pwrite_blk(ctx->fd, clone, ctx->blk_a.bytes)) {
                    ctx->io_error = true;
                    return false;
                }
                *ptr = clone;
                *slot_dirty = true;
                bm_set(ctx->exp_zmap, clone);
                ctx->block_owner[clone] = (uint16_t)ino;
                ++ctx->fixed;
            }
        }
        return true;
    }
    bm_set(ctx->exp_zmap, phys);
    ctx->block_owner[phys] = (uint16_t)ino;
    return true;
}

static bool fsck_check_one_inode_blocks(struct fsck_ctx *ctx, uint32_t ino)
{
    struct tu_mfs_inode *in = &ctx->inodes[ino];
    uint16_t dt = mode_to_dtype(in->mode);
    bool sparse = (dt == MFS_DTYPE_REG);
    bool in_dirty = false;

    bm_set(ctx->exp_imap, ino);
    if (in->generation == 0U) {
        fsck_note_err(ctx, "allocated inode has zero generation");
        if (ctx->repair) { in->generation = 1U; in_dirty = true; ++ctx->fixed; }
    }
    if (in->flags != 0U) {
        fsck_note_err(ctx, "allocated inode has non-zero flags");
        if (ctx->repair) { in->flags = 0U; in_dirty = true; ++ctx->fixed; }
    }
    if (!mfs_is_zero(in->reserved, sizeof(in->reserved))) {
        fsck_note_err(ctx, "allocated inode has non-zero reserved bytes");
        if (ctx->repair) { memset(in->reserved, 0, sizeof(in->reserved)); in_dirty = true; ++ctx->fixed; }
    }
    if ((dt == MFS_DTYPE_FIFO || dt == MFS_DTYPE_SOCK) && in->size != 0U) {
        fsck_note_err(ctx, "FIFO/socket inode has non-zero size");
        if (ctx->repair) { in->size = 0U; in_dirty = true; ++ctx->fixed; }
    }
    if (dt != MFS_DTYPE_REG && in->dindirect != 0U) {
        fsck_note_err(ctx, "non-regular inode has double-indirect pointer");
        if (ctx->repair) { in->dindirect = 0U; in_dirty = true; ++ctx->fixed; }
    }
    if (in->nlink != ctx->links[ino]) {
        fsck_note_err(ctx, "inode nlink mismatch");
        if (ctx->repair) { in->nlink = ctx->links[ino]; in_dirty = true; ++ctx->fixed; }
    }

    size_t extent = (size_t)((in->size + (uint64_t)MFS_BLK_SIZE - 1U) / (uint64_t)MFS_BLK_SIZE);

    for (size_t i = 0U; i < MFS_DIRECT_BLKS; ++i) {
        if (!fsck_check_ptr_slot(ctx, ino, &in->direct[i], i, extent, sparse, &in_dirty)) {
            return false;
        }
    }
    if (in->indirect != 0U) {
        size_t s_ext = extent > MFS_DIRECT_BLKS ? extent - MFS_DIRECT_BLKS : 0U;

        if (s_ext > MFS_IND_ENTRIES) s_ext = MFS_IND_ENTRIES;
        if (s_ext == 0U || !fsck_data_blk_valid(ctx, in->indirect)
            || ctx->block_owner[in->indirect] != 0U) {
            fsck_note_err(ctx, "invalid or cross-linked indirect block");
            if (ctx->repair) {
                if (s_ext > 0U && fsck_data_blk_valid(ctx, in->indirect)
                    && ctx->block_owner[in->indirect] != 0U) {
                    uint32_t clone = fsck_alloc_free_block(ctx);

                    if (clone != 0U) {
                        if (!mfs_pread_blk(ctx->fd, in->indirect, ctx->blk_a.bytes)
                            || !mfs_pwrite_blk(ctx->fd, clone, ctx->blk_a.bytes)) {
                            ctx->io_error = true;
                            return false;
                        }
                        in->indirect = clone;
                        in_dirty = true;
                        ++ctx->fixed;
                    }
                } else {
                    in->indirect = 0U;
                    in_dirty = true;
                    ++ctx->fixed;
                }
            }
        }
        if (in->indirect != 0U && s_ext > 0U && fsck_data_blk_valid(ctx, in->indirect)
            && ctx->block_owner[in->indirect] == 0U) {
            bm_set(ctx->exp_zmap, in->indirect);
            ctx->block_owner[in->indirect] = (uint16_t)ino;
            if (!mfs_pread_blk(ctx->fd, in->indirect, ctx->blk_b.bytes)) {
                ctx->io_error = true;
                return false;
            }
            bool ind_dirty = false;

            for (size_t i = 0U; i < MFS_IND_ENTRIES; ++i) {
                if (!fsck_check_ptr_slot(ctx, ino, &ctx->blk_b.indirect[i], i, s_ext, sparse, &ind_dirty)) {
                    return false;
                }
            }
            if (ind_dirty && !mfs_pwrite_blk(ctx->fd, in->indirect, ctx->blk_b.bytes)) {
                ctx->io_error = true;
                return false;
            }
        }
    } else if (extent > MFS_DIRECT_BLKS && !sparse) {
        fsck_note_err(ctx, "missing indirect block in non-sparse inode");
    }
    if (in->dindirect != 0U) {
        size_t d_ext = extent > MFS_SINGLE_IND_END ? extent - MFS_SINGLE_IND_END : 0U;

        if (d_ext == 0U || !fsck_data_blk_valid(ctx, in->dindirect)
            || ctx->block_owner[in->dindirect] != 0U) {
            fsck_note_err(ctx, "invalid or cross-linked double-indirect block");
            if (ctx->repair) { in->dindirect = 0U; in_dirty = true; ++ctx->fixed; }
        } else {
            bm_set(ctx->exp_zmap, in->dindirect);
            ctx->block_owner[in->dindirect] = (uint16_t)ino;
            if (!mfs_pread_blk(ctx->fd, in->dindirect, ctx->blk_c.bytes)) {
                ctx->io_error = true;
                return false;
            }
            bool l1_dirty = false;

            for (size_t i = 0U; i < MFS_IND_ENTRIES; ++i) {
                size_t base = i * MFS_IND_ENTRIES;
                size_t l2_ext = base < d_ext ? d_ext - base : 0U;

                if (l2_ext > MFS_IND_ENTRIES) l2_ext = MFS_IND_ENTRIES;
                uint32_t l2_blk = ctx->blk_c.indirect[i];

                if (l2_blk == 0U) continue;
                if (l2_ext == 0U || !fsck_data_blk_valid(ctx, l2_blk)
                    || ctx->block_owner[l2_blk] != 0U) {
                    fsck_note_err(ctx, "invalid or cross-linked L2 indirect block");
                    if (ctx->repair) { ctx->blk_c.indirect[i] = 0U; l1_dirty = true; ++ctx->fixed; }
                    continue;
                }
                bm_set(ctx->exp_zmap, l2_blk);
                ctx->block_owner[l2_blk] = (uint16_t)ino;
                if (!mfs_pread_blk(ctx->fd, l2_blk, ctx->blk_b.bytes)) {
                    ctx->io_error = true;
                    return false;
                }
                bool l2_dirty = false;

                for (size_t j = 0U; j < MFS_IND_ENTRIES; ++j) {
                    if (!fsck_check_ptr_slot(ctx, ino, &ctx->blk_b.indirect[j], j, l2_ext, sparse, &l2_dirty)) {
                        return false;
                    }
                }
                if (l2_dirty && !mfs_pwrite_blk(ctx->fd, l2_blk, ctx->blk_b.bytes)) {
                    ctx->io_error = true;
                    return false;
                }
            }
            if (l1_dirty && !mfs_pwrite_blk(ctx->fd, in->dindirect, ctx->blk_c.bytes)) {
                ctx->io_error = true;
                return false;
            }
        }
    }
    if (in_dirty) fsck_mark_inode_dirty(ctx, ino);
    return true;
}

/* Phase 4: Reachable inode shape, block-tree & cross-link repair, nlink & bitmap rebuild. */
static __attribute__((noinline)) bool fsck_phase4_blocks_and_maps(struct fsck_ctx *ctx)
{
    memset(ctx->exp_imap, 0, MFS_BLK_SIZE);
    bm_set(ctx->exp_imap, 0U);
    memset(ctx->exp_zmap, 0, MFS_BLK_SIZE);
    for (uint32_t b = 0U; b < MFS_FIRST_DATA_BLK; ++b) bm_set(ctx->exp_zmap, b);
    for (uint32_t b = ctx->data_end; b < ctx->total_blocks; ++b) bm_set(ctx->exp_zmap, b);
    memset(ctx->block_owner, 0, (size_t)ctx->total_blocks * sizeof(uint16_t));
    if (!fsck_collect_busy_blocks(ctx)) return false;

    /* Claim directories first so cross-linked files clone away from directory metadata. */
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t ino = 1U; ino < MFS_INODE_CAP; ++ino) {
            if (ctx->links[ino] == 0U) continue;
            bool is_dir = (mode_to_dtype(ctx->inodes[ino].mode) == MFS_DTYPE_DIR);

            if ((pass == 0 && !is_dir) || (pass == 1 && is_dir)) continue;
            if (!fsck_check_one_inode_blocks(ctx, ino)) return false;
        }
    }

    /* Preserve imap/zmap reservations for any recoverable orphan that could not be reconnected yet. */
    for (uint32_t ino = 2U; ino < MFS_INODE_CAP; ++ino) {
        if (!bm_get(ctx->preserved_orphan, ino)) continue;
        bm_set(ctx->exp_imap, ino);
        if (!fsck_mark_inode_tree_in_map(ctx, &ctx->inodes[ino], ctx->exp_zmap)) return false;
    }

    if (memcmp(ctx->imap, ctx->exp_imap, MFS_BLK_SIZE) != 0) {
        fsck_note_err(ctx, "inode bitmap (imap) mismatch");
        if (ctx->repair) {
            memcpy(ctx->imap, ctx->exp_imap, MFS_BLK_SIZE);
            ctx->imap_dirty = true;
            ++ctx->fixed;
        }
    }
    if (memcmp(ctx->zmap, ctx->exp_zmap, MFS_BLK_SIZE) != 0) {
        fsck_note_err(ctx, "zone bitmap (zmap) mismatch");
        if (ctx->repair) {
            memcpy(ctx->zmap, ctx->exp_zmap, MFS_BLK_SIZE);
            ctx->zmap_dirty = true;
            ++ctx->fixed;
        }
    }
    return true;
}

/* Phase 5: Flush all repaired metadata blocks and write superblock. */
static __attribute__((noinline)) bool fsck_phase5_commit(struct fsck_ctx *ctx)
{
    bool mark_dirty = ctx->errors > ctx->fixed && ctx->sb.mount_state != MFS_STATE_DIRTY;

    if (!ctx->repair || (ctx->fixed == 0U && !mark_dirty)) return true;
    for (uint32_t b = 0U; b < MFS_ITAB_BLKS; ++b) {
        if (ctx->inode_blk_dirty[b]) {
            if (!mfs_pwrite_blk(ctx->fd, MFS_ITAB_BLK + b, &ctx->inodes[b * 32U])) {
                ctx->io_error = true;
                return false;
            }
        }
    }
    if (ctx->imap_dirty && !mfs_pwrite_blk(ctx->fd, MFS_IMAP_BLK, ctx->imap)) {
        ctx->io_error = true;
        return false;
    }
    if (ctx->zmap_dirty && !mfs_pwrite_blk(ctx->fd, MFS_ZMAP_BLK, ctx->zmap)) {
        ctx->io_error = true;
        return false;
    }
    if (fsync(ctx->fd) != 0) {
        ctx->io_error = true;
        return false;
    }
    /* Only mark CLEAN when every detected error has been resolved. */
    ctx->sb.mount_state = (ctx->errors > ctx->fixed) ? MFS_STATE_DIRTY : MFS_STATE_CLEAN;
    if (ctx->sb.commit_seq == 0U) {
        ctx->sb.commit_seq = 1U;
    } else if (ctx->sb.commit_seq < UINT64_MAX) {
        ++ctx->sb.commit_seq;
    }
    memset(ctx->sb.reserved, 0, sizeof(ctx->sb.reserved));
    ctx->sb.checksum = mfs_fnv1a(&ctx->sb, offsetof(struct tu_mfs_sb, checksum));
    if (!mfs_pwrite_blk(ctx->fd, MFS_SB_BLK, &ctx->sb) || fsync(ctx->fd) != 0) {
        ctx->io_error = true;
        return false;
    }
    return true;
}

int tu_cmd_fsck_mfs(int argc, char **argv)
{
    bool opt_n = false;
    bool opt_y = false;
    bool verbose = false;
    bool quiet = false;
    bool opts_done = false;
    const char *path = NULL;

    for (int i = 1; i < argc; ++i) {
        if (!opts_done && strcmp(argv[i], "--") == 0) {
            opts_done = true;
        } else if (!opts_done && strcmp(argv[i], "-n") == 0) {
            opt_n = true;
        } else if (!opts_done && (strcmp(argv[i], "-y") == 0 || strcmp(argv[i], "-p") == 0)) {
            opt_y = true;
        } else if (!opts_done && strcmp(argv[i], "-v") == 0) {
            verbose = true;
        } else if (!opts_done && strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if ((opts_done || argv[i][0] != '-') && path == NULL) {
            path = argv[i];
        } else {
            (void)fprintf(stderr, "usage: fsck.mfs [-n | -y | -p] [-v] [-q] <image>\n");
            return 8;
        }
    }
    if (path == NULL || (opt_n && opt_y)) {
        (void)fprintf(stderr, "usage: fsck.mfs [-n | -y | -p] [-v] [-q] <image>\n");
        return 8;
    }

    bool repair = opt_y;
    int fd = open(path, (repair ? O_RDWR : O_RDONLY) | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) {
        (void)fprintf(stderr, "fsck.mfs: cannot open '%s': %s\n", path, strerror(errno));
        return 8;
    }
    struct stat st;

    if (fstat(fd, &st) != 0 || (!S_ISREG(st.st_mode) && !S_ISBLK(st.st_mode))
        || st.st_size < (off_t)MFS_BLK_SIZE) {
        (void)fprintf(stderr, "fsck.mfs: '%s' is not a valid MFS image\n", path);
        (void)close(fd);
        return 8;
    }

    struct fsck_ctx *ctx = (struct fsck_ctx *)calloc(1U, sizeof(*ctx));

    if (ctx == NULL) {
        (void)close(fd);
        return 8;
    }
    ctx->fd = fd;
    ctx->repair = repair;
    ctx->verbose = verbose;

    if (fsck_phase1_sb_and_journal(ctx, (uint64_t)st.st_size)
        && fsck_phase2_walk_dirs(ctx)
        && fsck_phase3_orphans(ctx)
        && fsck_phase4_blocks_and_maps(ctx)) {
        (void)fsck_phase5_commit(ctx);
    }

    uint32_t used_inodes = 0U;
    uint32_t used_blocks = 0U;

    if (!ctx->fatal && !ctx->io_error) {
        for (uint32_t i = 1U; i < MFS_INODE_CAP; ++i) {
            if (bm_get(ctx->exp_imap, i)) ++used_inodes;
        }
        for (uint32_t b = 0U; b < ctx->total_blocks; ++b) {
            if (bm_get(ctx->exp_zmap, b)) ++used_blocks;
        }
    }

    int rc = 0;

    if (ctx->io_error) {
        (void)fprintf(stderr, "fsck.mfs: I/O error checking '%s'\n", path);
        rc = 8;
    } else if (ctx->fatal || ctx->errors > ctx->fixed) {
        rc = 4;
    } else if (ctx->fixed > 0U) {
        rc = 1;
    } else {
        rc = 0;
    }

    if (!quiet && !ctx->io_error) {
        const char *status = (rc == 0) ? "clean" : ((rc == 1) ? "REPAIRED" : "ERRORS");

        (void)fprintf(
            stdout,
            "fsck.mfs: %s: %s (errors=%u fixed=%u inodes=%u/%u blocks=%u/%u)\n",
            path, status, ctx->errors, ctx->fixed,
            used_inodes, MFS_INODE_CAP, used_blocks, ctx->total_blocks
        );
        (void)fflush(stdout);
    }

    free(ctx->block_owner);
    free(ctx);
    if (close(fd) != 0 && rc < 8) rc = 8;
    return rc;
}
