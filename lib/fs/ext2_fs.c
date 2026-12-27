#include "lib/fs/ext2_fs.h"

#include "micros/ramfs.h"
#include "micros/vfs.h"

static void e2_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void e2_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static uint16_t e2_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t e2_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static void e2_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void e2_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static bool e2_name_eq(const char *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0U; i < alen; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static bool e2_is_dir(const struct ext2_inode *in)
{
    return ((uint32_t)in->mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_DIRECTORY;
}

static bool e2_is_symlink(const struct ext2_inode *in)
{
    return ((uint32_t)in->mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_SYMLINK;
}

static bool e2_is_dot_or_dotdot(const char *s, size_t len)
{
    return (len == 1U && s[0] == '.')
        || (len == 2U && s[0] == '.' && s[1] == '.');
}

static bool e2_valid_ino(const struct ext2_fs_state *fs, uint64_t nid)
{
    return nid >= 1U && nid <= (uint64_t)fs->sb.inodes_count;
}

static uint64_t e2_max_file_bytes(const struct ext2_fs_state *fs)
{
    uint64_t bsz = (uint64_t)fs->sb.block_size;
    uint64_t ptrs = bsz / 4U;
    uint64_t max_blks = (uint64_t)EXT2_NDIR_BLOCKS + ptrs + ptrs * ptrs;

    if (max_blks > (UINT64_C(0x7fffffff) / bsz)) {
        return UINT64_C(0x7fffffff);
    }
    return max_blks * bsz;
}

static bool e2_perm_ok(uint32_t uid, uint32_t gid, const struct ext2_inode *in, uint32_t want)
{
    uint32_t bits;

    if (uid == 0U || want == 0U) {
        return true;
    }
    if (uid == in->uid) {
        bits = ((uint32_t)in->mode >> 6) & 7U;
    } else if (gid == in->gid) {
        bits = ((uint32_t)in->mode >> 3) & 7U;
    } else {
        bits = (uint32_t)in->mode & 7U;
    }
    return (bits & want) == want;
}

static bool e2_sticky_ok(uint32_t uid, const struct ext2_inode *dir, const struct ext2_inode *child)
{
    if (uid == 0U || ((uint32_t)dir->mode & UINT32_C(01000)) == 0U) {
        return true;
    }
    return uid == dir->uid || uid == child->uid;
}

static bool e2_rd_blk(const struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t bno, uint8_t *dst)
{
    uint64_t off;

    if (bno >= fs->sb.blocks_count) {
        return false;
    }
    off = (uint64_t)bno * (uint64_t)fs->sb.block_size;
    if (off + fs->sb.block_size > fs->image_bytes) {
        return false;
    }
    return io->read_bytes(io->ctx, off, dst, fs->sb.block_size);
}

static bool e2_wr_blk(const struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t bno, const uint8_t *src)
{
    uint64_t off;

    if (fs->readonly || bno >= fs->sb.blocks_count || io->write_bytes == NULL) {
        return false;
    }
    off = (uint64_t)bno * (uint64_t)fs->sb.block_size;
    if (off + fs->sb.block_size > fs->image_bytes) {
        return false;
    }
    return io->write_bytes(io->ctx, off, src, fs->sb.block_size);
}

static bool e2_flush_super(struct ext2_fs_state *fs, const struct ext2_fs_io *io)
{
    if (fs->readonly || io->write_bytes == NULL) {
        return false;
    }
    fs->sb.wtime = 1700000000U;
    ext2_patch_super(fs->sb_raw, &fs->sb);
    return io->write_bytes(io->ctx, EXT2_SUPER_OFFSET, fs->sb_raw, EXT2_SUPER_SIZE);
}

static bool e2_rd_bgd(const struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t grp, struct ext2_bgd *out)
{
    uint8_t raw[EXT2_BGD_SIZE];
    uint64_t off;

    if (grp >= fs->sb.group_count) {
        return false;
    }
    off = (uint64_t)fs->sb.bgdt_first_block * (uint64_t)fs->sb.block_size
        + (uint64_t)grp * EXT2_BGD_SIZE;
    if (!io->read_bytes(io->ctx, off, raw, EXT2_BGD_SIZE)) {
        return false;
    }
    ext2_decode_bgd(raw, out);
    return ext2_validate_bgd(&fs->sb, grp, out);
}

static bool e2_wr_bgd(const struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t grp, const struct ext2_bgd *bgd)
{
    uint8_t raw[EXT2_BGD_SIZE];
    uint64_t off;

    if (fs->readonly || grp >= fs->sb.group_count || io->write_bytes == NULL) {
        return false;
    }
    e2_zero(raw, sizeof(raw));
    ext2_encode_bgd(raw, bgd);
    off = (uint64_t)fs->sb.bgdt_first_block * (uint64_t)fs->sb.block_size
        + (uint64_t)grp * EXT2_BGD_SIZE;
    return io->write_bytes(io->ctx, off, raw, EXT2_BGD_SIZE);
}

static bool e2_rd_inode(const struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t ino, struct ext2_inode *out)
{
    uint32_t grp;
    uint32_t idx;
    struct ext2_bgd bgd;
    uint8_t raw[256];
    uint64_t off;

    if (ino < 1U || ino > fs->sb.inodes_count) {
        return false;
    }
    grp = (ino - 1U) / fs->sb.inodes_per_group;
    idx = (ino - 1U) % fs->sb.inodes_per_group;
    if (!e2_rd_bgd(fs, io, grp, &bgd)) {
        return false;
    }
    off = (uint64_t)bgd.inode_table * (uint64_t)fs->sb.block_size
        + (uint64_t)idx * (uint64_t)fs->sb.inode_size;
    if (fs->sb.inode_size > sizeof(raw) || !io->read_bytes(io->ctx, off, raw, fs->sb.inode_size)) {
        return false;
    }
    ext2_decode_inode(raw, fs->sb.inode_size, out);
    return true;
}

static bool e2_wr_inode(const struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t ino, const struct ext2_inode *in)
{
    uint32_t grp;
    uint32_t idx;
    struct ext2_bgd bgd;
    uint8_t raw[256];
    uint64_t off;

    if (fs->readonly || ino < 1U || ino > fs->sb.inodes_count || io->write_bytes == NULL) {
        return false;
    }
    grp = (ino - 1U) / fs->sb.inodes_per_group;
    idx = (ino - 1U) % fs->sb.inodes_per_group;
    if (!e2_rd_bgd(fs, io, grp, &bgd)) {
        return false;
    }
    off = (uint64_t)bgd.inode_table * (uint64_t)fs->sb.block_size
        + (uint64_t)idx * (uint64_t)fs->sb.inode_size;
    if (fs->sb.inode_size > sizeof(raw)) {
        return false;
    }
    if (fs->sb.inode_size > EXT2_GOOD_OLD_INODE_SIZE) {
        if (!io->read_bytes(io->ctx, off, raw, fs->sb.inode_size)) {
            e2_zero(raw, fs->sb.inode_size);
        }
        e2_zero(raw, EXT2_GOOD_OLD_INODE_SIZE);
    } else {
        e2_zero(raw, fs->sb.inode_size);
    }
    ext2_encode_inode(raw, fs->sb.inode_size, in);
    return io->write_bytes(io->ctx, off, raw, fs->sb.inode_size);
}

static uint32_t e2_alloc_block(struct ext2_fs_state *fs, const struct ext2_fs_io *io)
{
    if (fs->readonly || fs->sb.free_blocks_count == 0U) {
        return 0U;
    }
    for (uint32_t g = 0U; g < fs->sb.group_count; ++g) {
        struct ext2_bgd bgd;
        uint32_t g_start;
        uint32_t g_count;

        if (!e2_rd_bgd(fs, io, g, &bgd) || bgd.free_blocks_count == 0U) {
            continue;
        }
        if (!e2_rd_blk(fs, io, bgd.block_bitmap, fs->blk3)) {
            continue;
        }
        g_start = fs->sb.first_data_block + g * fs->sb.blocks_per_group;
        g_count = fs->sb.blocks_per_group;
        if (g_start + g_count > fs->sb.blocks_count) {
            g_count = fs->sb.blocks_count - g_start;
        }
        for (uint32_t bit = 0U; bit < g_count; ++bit) {
            uint8_t mask = (uint8_t)(1U << (bit & 7U));

            if ((fs->blk3[bit >> 3] & mask) == 0U) {
                uint32_t bno = g_start + bit;

                fs->blk3[bit >> 3] |= mask;
                if (!e2_wr_blk(fs, io, bgd.block_bitmap, fs->blk3)) {
                    return 0U;
                }
                --bgd.free_blocks_count;
                --fs->sb.free_blocks_count;
                if (!e2_wr_bgd(fs, io, g, &bgd) || !e2_flush_super(fs, io)) {
                    return 0U;
                }
                e2_zero(fs->blk3, fs->sb.block_size);
                if (!e2_wr_blk(fs, io, bno, fs->blk3)) {
                    return 0U;
                }
                return bno;
            }
        }
    }
    return 0U;
}

static void e2_free_block(struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t bno)
{
    uint32_t rel;
    uint32_t g;
    uint32_t bit;
    struct ext2_bgd bgd;
    uint8_t mask;

    if (fs->readonly || bno < fs->sb.first_data_block || bno >= fs->sb.blocks_count) {
        return;
    }
    rel = bno - fs->sb.first_data_block;
    g = rel / fs->sb.blocks_per_group;
    bit = rel % fs->sb.blocks_per_group;
    if (!e2_rd_bgd(fs, io, g, &bgd) || !e2_rd_blk(fs, io, bgd.block_bitmap, fs->blk3)) {
        return;
    }
    mask = (uint8_t)(1U << (bit & 7U));
    if ((fs->blk3[bit >> 3] & mask) == 0U) {
        return;
    }
    fs->blk3[bit >> 3] &= (uint8_t)~mask;
    if (!e2_wr_blk(fs, io, bgd.block_bitmap, fs->blk3)) {
        return;
    }
    ++bgd.free_blocks_count;
    ++fs->sb.free_blocks_count;
    (void)e2_wr_bgd(fs, io, g, &bgd);
    (void)e2_flush_super(fs, io);
}

static uint32_t e2_alloc_inode(struct ext2_fs_state *fs, const struct ext2_fs_io *io, bool is_dir)
{
    if (fs->readonly || fs->sb.free_inodes_count == 0U) {
        return 0U;
    }
    for (uint32_t g = 0U; g < fs->sb.group_count; ++g) {
        struct ext2_bgd bgd;

        if (!e2_rd_bgd(fs, io, g, &bgd) || bgd.free_inodes_count == 0U) {
            continue;
        }
        if (!e2_rd_blk(fs, io, bgd.inode_bitmap, fs->blk3)) {
            continue;
        }
        for (uint32_t bit = 0U; bit < fs->sb.inodes_per_group; ++bit) {
            uint32_t ino = g * fs->sb.inodes_per_group + bit + 1U;
            uint8_t mask = (uint8_t)(1U << (bit & 7U));

            if (ino < fs->sb.first_ino || ino > fs->sb.inodes_count) {
                continue;
            }
            if ((fs->blk3[bit >> 3] & mask) == 0U) {
                fs->blk3[bit >> 3] |= mask;
                if (!e2_wr_blk(fs, io, bgd.inode_bitmap, fs->blk3)) {
                    return 0U;
                }
                --bgd.free_inodes_count;
                if (is_dir) {
                    ++bgd.used_dirs_count;
                }
                --fs->sb.free_inodes_count;
                if (!e2_wr_bgd(fs, io, g, &bgd) || !e2_flush_super(fs, io)) {
                    return 0U;
                }
                return ino;
            }
        }
    }
    return 0U;
}

static void e2_free_inode(struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t ino, bool was_dir)
{
    uint32_t g;
    uint32_t bit;
    struct ext2_bgd bgd;
    uint8_t mask;

    if (fs->readonly || ino < fs->sb.first_ino || ino > fs->sb.inodes_count) {
        return;
    }
    g = (ino - 1U) / fs->sb.inodes_per_group;
    bit = (ino - 1U) % fs->sb.inodes_per_group;
    if (!e2_rd_bgd(fs, io, g, &bgd) || !e2_rd_blk(fs, io, bgd.inode_bitmap, fs->blk3)) {
        return;
    }
    mask = (uint8_t)(1U << (bit & 7U));
    if ((fs->blk3[bit >> 3] & mask) == 0U) {
        return;
    }
    fs->blk3[bit >> 3] &= (uint8_t)~mask;
    if (!e2_wr_blk(fs, io, bgd.inode_bitmap, fs->blk3)) {
        return;
    }
    ++bgd.free_inodes_count;
    if (was_dir && bgd.used_dirs_count > 0U) {
        --bgd.used_dirs_count;
    }
    ++fs->sb.free_inodes_count;
    (void)e2_wr_bgd(fs, io, g, &bgd);
    (void)e2_flush_super(fs, io);
}

static bool e2_get_block(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    struct ext2_inode *in,
    uint32_t lblk,
    bool allocate,
    uint32_t *pblk_out
)
{
    uint32_t ptrs = fs->sb.block_size / 4U;
    uint32_t sec_per_blk = fs->sb.block_size / 512U;

    if (lblk < EXT2_NDIR_BLOCKS) {
        if (in->block[lblk] == 0U && allocate) {
            uint32_t nb = e2_alloc_block(fs, io);

            if (nb == 0U) {
                return false;
            }
            in->block[lblk] = nb;
            in->blocks_512 += sec_per_blk;
        }
        *pblk_out = in->block[lblk];
        return true;
    }
    lblk -= EXT2_NDIR_BLOCKS;
    if (lblk < ptrs) {
        uint32_t cur;
        bool new_ind = false;

        if (in->block[EXT2_IND_BLOCK] == 0U) {
            if (!allocate) {
                *pblk_out = 0U;
                return true;
            }
            uint32_t nb = e2_alloc_block(fs, io);

            if (nb == 0U) {
                return false;
            }
            in->block[EXT2_IND_BLOCK] = nb;
            in->blocks_512 += sec_per_blk;
            new_ind = true;
        }
        if (!e2_rd_blk(fs, io, in->block[EXT2_IND_BLOCK], fs->blk2)) {
            if (new_ind) {
                e2_free_block(fs, io, in->block[EXT2_IND_BLOCK]);
                in->block[EXT2_IND_BLOCK] = 0U;
                in->blocks_512 -= sec_per_blk;
            }
            return false;
        }
        cur = e2_r32(fs->blk2 + lblk * 4U);
        if (cur == 0U && allocate) {
            cur = e2_alloc_block(fs, io);
            if (cur == 0U) {
                if (new_ind) {
                    e2_free_block(fs, io, in->block[EXT2_IND_BLOCK]);
                    in->block[EXT2_IND_BLOCK] = 0U;
                    in->blocks_512 -= sec_per_blk;
                }
                return false;
            }
            e2_w32(fs->blk2 + lblk * 4U, cur);
            if (!e2_wr_blk(fs, io, in->block[EXT2_IND_BLOCK], fs->blk2)) {
                e2_free_block(fs, io, cur);
                if (new_ind) {
                    e2_free_block(fs, io, in->block[EXT2_IND_BLOCK]);
                    in->block[EXT2_IND_BLOCK] = 0U;
                    in->blocks_512 -= sec_per_blk;
                }
                return false;
            }
            in->blocks_512 += sec_per_blk;
        }
        *pblk_out = cur;
        return true;
    }
    lblk -= ptrs;
    if (lblk < ptrs * ptrs) {
        uint32_t i1 = lblk / ptrs;
        uint32_t i2 = lblk % ptrs;
        uint32_t l1_blk;
        uint32_t cur;
        bool new_dind = false;
        bool new_l1 = false;

        if (in->block[EXT2_DIND_BLOCK] == 0U) {
            if (!allocate) {
                *pblk_out = 0U;
                return true;
            }
            uint32_t nb = e2_alloc_block(fs, io);

            if (nb == 0U) {
                return false;
            }
            in->block[EXT2_DIND_BLOCK] = nb;
            in->blocks_512 += sec_per_blk;
            new_dind = true;
        }
        if (!e2_rd_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk2)) {
            if (new_dind) {
                e2_free_block(fs, io, in->block[EXT2_DIND_BLOCK]);
                in->block[EXT2_DIND_BLOCK] = 0U;
                in->blocks_512 -= sec_per_blk;
            }
            return false;
        }
        l1_blk = e2_r32(fs->blk2 + i1 * 4U);
        if (l1_blk == 0U) {
            if (!allocate) {
                *pblk_out = 0U;
                return true;
            }
            l1_blk = e2_alloc_block(fs, io);
            if (l1_blk == 0U) {
                if (new_dind) {
                    e2_free_block(fs, io, in->block[EXT2_DIND_BLOCK]);
                    in->block[EXT2_DIND_BLOCK] = 0U;
                    in->blocks_512 -= sec_per_blk;
                }
                return false;
            }
            e2_w32(fs->blk2 + i1 * 4U, l1_blk);
            if (!e2_wr_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk2)) {
                e2_free_block(fs, io, l1_blk);
                if (new_dind) {
                    e2_free_block(fs, io, in->block[EXT2_DIND_BLOCK]);
                    in->block[EXT2_DIND_BLOCK] = 0U;
                    in->blocks_512 -= sec_per_blk;
                }
                return false;
            }
            in->blocks_512 += sec_per_blk;
            new_l1 = true;
        }
        if (!e2_rd_blk(fs, io, l1_blk, fs->blk2)) {
            if (new_l1) {
                if (e2_rd_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk1)) {
                    e2_w32(fs->blk1 + i1 * 4U, 0U);
                    (void)e2_wr_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk1);
                }
                e2_free_block(fs, io, l1_blk);
                in->blocks_512 -= sec_per_blk;
            }
            if (new_dind) {
                e2_free_block(fs, io, in->block[EXT2_DIND_BLOCK]);
                in->block[EXT2_DIND_BLOCK] = 0U;
                in->blocks_512 -= sec_per_blk;
            }
            return false;
        }
        cur = e2_r32(fs->blk2 + i2 * 4U);
        if (cur == 0U && allocate) {
            cur = e2_alloc_block(fs, io);
            if (cur == 0U) {
                if (new_l1) {
                    if (e2_rd_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk1)) {
                        e2_w32(fs->blk1 + i1 * 4U, 0U);
                        (void)e2_wr_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk1);
                    }
                    e2_free_block(fs, io, l1_blk);
                    in->blocks_512 -= sec_per_blk;
                }
                if (new_dind) {
                    e2_free_block(fs, io, in->block[EXT2_DIND_BLOCK]);
                    in->block[EXT2_DIND_BLOCK] = 0U;
                    in->blocks_512 -= sec_per_blk;
                }
                return false;
            }
            e2_w32(fs->blk2 + i2 * 4U, cur);
            if (!e2_wr_blk(fs, io, l1_blk, fs->blk2)) {
                e2_free_block(fs, io, cur);
                if (new_l1) {
                    if (e2_rd_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk1)) {
                        e2_w32(fs->blk1 + i1 * 4U, 0U);
                        (void)e2_wr_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk1);
                    }
                    e2_free_block(fs, io, l1_blk);
                    in->blocks_512 -= sec_per_blk;
                }
                if (new_dind) {
                    e2_free_block(fs, io, in->block[EXT2_DIND_BLOCK]);
                    in->block[EXT2_DIND_BLOCK] = 0U;
                    in->blocks_512 -= sec_per_blk;
                }
                return false;
            }
            in->blocks_512 += sec_per_blk;
        }
        *pblk_out = cur;
        return true;
    }
    return false;
}

static void e2_free_all_blocks(struct ext2_fs_state *fs, const struct ext2_fs_io *io, struct ext2_inode *in)
{
    uint32_t ptrs = fs->sb.block_size / 4U;

    if (e2_is_symlink(in) && in->blocks_512 == 0U) {
        e2_zero(in->block, sizeof(in->block));
        in->size = 0U;
        return;
    }
    for (uint32_t i = 0U; i < EXT2_NDIR_BLOCKS; ++i) {
        if (in->block[i] != 0U) {
            e2_free_block(fs, io, in->block[i]);
            in->block[i] = 0U;
        }
    }
    if (in->block[EXT2_IND_BLOCK] != 0U) {
        if (e2_rd_blk(fs, io, in->block[EXT2_IND_BLOCK], fs->blk1)) {
            for (uint32_t i = 0U; i < ptrs; ++i) {
                uint32_t b = e2_r32(fs->blk1 + i * 4U);

                if (b != 0U) {
                    e2_free_block(fs, io, b);
                }
            }
        }
        e2_free_block(fs, io, in->block[EXT2_IND_BLOCK]);
        in->block[EXT2_IND_BLOCK] = 0U;
    }
    if (in->block[EXT2_DIND_BLOCK] != 0U) {
        if (e2_rd_blk(fs, io, in->block[EXT2_DIND_BLOCK], fs->blk0)) {
            for (uint32_t i = 0U; i < ptrs; ++i) {
                uint32_t l1 = e2_r32(fs->blk0 + i * 4U);

                if (l1 != 0U) {
                    if (e2_rd_blk(fs, io, l1, fs->blk1)) {
                        for (uint32_t j = 0U; j < ptrs; ++j) {
                            uint32_t b = e2_r32(fs->blk1 + j * 4U);

                            if (b != 0U) {
                                e2_free_block(fs, io, b);
                            }
                        }
                    }
                    e2_free_block(fs, io, l1);
                }
            }
        }
        e2_free_block(fs, io, in->block[EXT2_DIND_BLOCK]);
        in->block[EXT2_DIND_BLOCK] = 0U;
    }
    in->blocks_512 = 0U;
    in->size = 0U;
}

static int32_t e2_truncate(struct ext2_fs_state *fs, const struct ext2_fs_io *io, uint32_t ino, uint64_t new_size)
{
    struct ext2_inode in;
    uint32_t bsz = fs->sb.block_size;

    if (fs->readonly) {
        return USERFS_ERR_ROFS;
    }
    if (!e2_rd_inode(fs, io, ino, &in)) {
        return USERFS_ERR_IO;
    }
    if (e2_is_dir(&in)) {
        return USERFS_ERR_ISDIR;
    }
    if (e2_is_symlink(&in)) {
        return USERFS_ERR_INVAL;
    }
    if (new_size > e2_max_file_bytes(fs)) {
        return USERFS_ERR_RANGE;
    }
    if (new_size == 0U) {
        e2_free_all_blocks(fs, io, &in);
    } else if (new_size < in.size) {
        uint32_t keep = (uint32_t)((new_size + bsz - 1U) / bsz);
        uint32_t sec_per_blk = bsz / 512U;
        uint32_t ptrs = bsz / 4U;

        for (uint32_t lb = keep; lb < EXT2_NDIR_BLOCKS; ++lb) {
            if (in.block[lb] != 0U) {
                e2_free_block(fs, io, in.block[lb]);
                in.block[lb] = 0U;
                if (in.blocks_512 >= sec_per_blk) {
                    in.blocks_512 -= sec_per_blk;
                }
            }
        }
        if (in.block[EXT2_IND_BLOCK] != 0U) {
            uint32_t ind_start = keep > EXT2_NDIR_BLOCKS ? (keep - EXT2_NDIR_BLOCKS) : 0U;

            if (ind_start < ptrs && e2_rd_blk(fs, io, in.block[EXT2_IND_BLOCK], fs->blk1)) {
                bool dirty = false;

                for (uint32_t i = ind_start; i < ptrs; ++i) {
                    uint32_t b = e2_r32(fs->blk1 + i * 4U);

                    if (b != 0U) {
                        e2_free_block(fs, io, b);
                        e2_w32(fs->blk1 + i * 4U, 0U);
                        dirty = true;
                        if (in.blocks_512 >= sec_per_blk) {
                            in.blocks_512 -= sec_per_blk;
                        }
                    }
                }
                if (ind_start > 0U && dirty) {
                    (void)e2_wr_blk(fs, io, in.block[EXT2_IND_BLOCK], fs->blk1);
                }
            }
            if (ind_start == 0U) {
                e2_free_block(fs, io, in.block[EXT2_IND_BLOCK]);
                in.block[EXT2_IND_BLOCK] = 0U;
                if (in.blocks_512 >= sec_per_blk) {
                    in.blocks_512 -= sec_per_blk;
                }
            }
        }
        if (in.block[EXT2_DIND_BLOCK] != 0U) {
            uint32_t dind_base = EXT2_NDIR_BLOCKS + ptrs;
            uint32_t dind_start = keep > dind_base ? (keep - dind_base) : 0U;

            if (e2_rd_blk(fs, io, in.block[EXT2_DIND_BLOCK], fs->blk0)) {
                bool dind_dirty = false;

                for (uint32_t i = 0U; i < ptrs; ++i) {
                    uint32_t l1 = e2_r32(fs->blk0 + i * 4U);
                    uint32_t l1_lo = i * ptrs;
                    uint32_t l1_hi = l1_lo + ptrs;

                    if (l1 == 0U || l1_hi <= dind_start) {
                        continue;
                    }
                    uint32_t j_start = dind_start > l1_lo ? (dind_start - l1_lo) : 0U;

                    if (e2_rd_blk(fs, io, l1, fs->blk1)) {
                        bool l1_dirty = false;

                        for (uint32_t j = j_start; j < ptrs; ++j) {
                            uint32_t b = e2_r32(fs->blk1 + j * 4U);

                            if (b != 0U) {
                                e2_free_block(fs, io, b);
                                e2_w32(fs->blk1 + j * 4U, 0U);
                                l1_dirty = true;
                                if (in.blocks_512 >= sec_per_blk) {
                                    in.blocks_512 -= sec_per_blk;
                                }
                            }
                        }
                        if (j_start > 0U && l1_dirty) {
                            (void)e2_wr_blk(fs, io, l1, fs->blk1);
                        }
                    }
                    if (j_start == 0U) {
                        e2_free_block(fs, io, l1);
                        e2_w32(fs->blk0 + i * 4U, 0U);
                        dind_dirty = true;
                        if (in.blocks_512 >= sec_per_blk) {
                            in.blocks_512 -= sec_per_blk;
                        }
                    }
                }
                if (dind_start > 0U && dind_dirty) {
                    (void)e2_wr_blk(fs, io, in.block[EXT2_DIND_BLOCK], fs->blk0);
                }
            }
            if (dind_start == 0U) {
                e2_free_block(fs, io, in.block[EXT2_DIND_BLOCK]);
                in.block[EXT2_DIND_BLOCK] = 0U;
                if (in.blocks_512 >= sec_per_blk) {
                    in.blocks_512 -= sec_per_blk;
                }
            }
        }
        if ((new_size % bsz) != 0U) {
            uint32_t tail_pb = 0U;

            if (e2_get_block(fs, io, &in, keep - 1U, false, &tail_pb) && tail_pb != 0U
                && e2_rd_blk(fs, io, tail_pb, fs->blk0)) {
                size_t toff = (size_t)(new_size % bsz);

                e2_zero(fs->blk0 + toff, bsz - toff);
                (void)e2_wr_blk(fs, io, tail_pb, fs->blk0);
            }
        }
        in.size = new_size;
    } else {
        in.size = new_size;
    }
    in.mtime = 1700000000U;
    in.ctime = 1700000000U;
    return e2_wr_inode(fs, io, ino, &in) ? USERFS_OK : USERFS_ERR_IO;
}

static int32_t e2_dir_lookup(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    struct ext2_inode *dir,
    const char *name,
    size_t name_len,
    uint32_t *child_ino_out
)
{
    uint32_t bsz = fs->sb.block_size;
    uint32_t nblks = (uint32_t)((dir->size + bsz - 1U) / bsz);

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        uint32_t off = 0U;

        if (!e2_get_block(fs, io, dir, lb, false, &pb)) {
            return USERFS_ERR_IO;
        }
        if (pb == 0U) {
            continue;
        }
        if (!e2_rd_blk(fs, io, pb, fs->blk0)) {
            return USERFS_ERR_IO;
        }
        while (off + 8U <= bsz) {
            uint32_t e_ino = e2_r32(fs->blk0 + off);
            uint16_t rec_len = e2_r16(fs->blk0 + off + 4U);
            uint8_t nlen = fs->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bsz) {
                return USERFS_ERR_IO;
            }
            if (e_ino != 0U && 8U + (uint32_t)nlen <= (uint32_t)rec_len
                && e2_name_eq((const char *)(fs->blk0 + off + 8U), nlen, name, name_len)) {
                *child_ino_out = e_ino;
                return USERFS_OK;
            }
            off += rec_len;
        }
    }
    return USERFS_ERR_NOENT;
}

static bool e2_dir_is_empty(struct ext2_fs_state *fs, const struct ext2_fs_io *io, struct ext2_inode *dir)
{
    uint32_t bsz = fs->sb.block_size;
    uint32_t nblks = (uint32_t)((dir->size + bsz - 1U) / bsz);

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        uint32_t off = 0U;

        if (!e2_get_block(fs, io, dir, lb, false, &pb) || pb == 0U) {
            continue;
        }
        if (!e2_rd_blk(fs, io, pb, fs->blk0)) {
            return false;
        }
        while (off + 8U <= bsz) {
            uint32_t e_ino = e2_r32(fs->blk0 + off);
            uint16_t rec_len = e2_r16(fs->blk0 + off + 4U);
            uint8_t nlen = fs->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bsz) {
                return false;
            }
            if (e_ino != 0U) {
                const char *nm = (const char *)(fs->blk0 + off + 8U);

                if (8U + (uint32_t)nlen > (uint32_t)rec_len) {
                    return false;
                }
                if (!(nlen == 1U && nm[0] == '.') && !(nlen == 2U && nm[0] == '.' && nm[1] == '.')) {
                    return false;
                }
            }
            off += rec_len;
        }
    }
    return true;
}

static int32_t e2_dir_add(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    uint32_t dir_ino,
    struct ext2_inode *dir,
    uint32_t child_ino,
    uint16_t child_mode,
    const char *name,
    size_t name_len
)
{
    uint32_t bsz = fs->sb.block_size;
    uint16_t need = ext2_dirent_min_rec_len((uint8_t)name_len);
    uint8_t ft = (fs->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
        ? ext2_mode_to_ft(child_mode) : EXT2_FT_UNKNOWN;
    uint32_t nblks = (uint32_t)((dir->size + bsz - 1U) / bsz);

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        uint32_t off = 0U;

        if (!e2_get_block(fs, io, dir, lb, false, &pb) || pb == 0U
            || !e2_rd_blk(fs, io, pb, fs->blk0)) {
            return USERFS_ERR_IO;
        }
        while (off + 8U <= bsz) {
            uint32_t e_ino = e2_r32(fs->blk0 + off);
            uint16_t rec_len = e2_r16(fs->blk0 + off + 4U);
            uint8_t nlen = fs->blk0[off + 6U];

            if (rec_len < 8U || off + rec_len > bsz) {
                return USERFS_ERR_IO;
            }
            if (e_ino == 0U && rec_len >= need) {
                e2_w32(fs->blk0 + off, child_ino);
                fs->blk0[off + 6U] = (uint8_t)name_len;
                fs->blk0[off + 7U] = ft;
                e2_copy(fs->blk0 + off + 8U, name, name_len);
                return e2_wr_blk(fs, io, pb, fs->blk0) ? USERFS_OK : USERFS_ERR_IO;
            }
            if (e_ino != 0U) {
                uint16_t actual = ext2_dirent_min_rec_len(nlen);

                if (rec_len >= actual + need) {
                    uint32_t noff = off + actual;
                    uint16_t nrec = (uint16_t)(rec_len - actual);

                    e2_w16(fs->blk0 + off + 4U, actual);
                    e2_w32(fs->blk0 + noff, child_ino);
                    e2_w16(fs->blk0 + noff + 4U, nrec);
                    fs->blk0[noff + 6U] = (uint8_t)name_len;
                    fs->blk0[noff + 7U] = ft;
                    e2_copy(fs->blk0 + noff + 8U, name, name_len);
                    return e2_wr_blk(fs, io, pb, fs->blk0) ? USERFS_OK : USERFS_ERR_IO;
                }
            }
            off += rec_len;
        }
    }
    /* Allocate a new directory block */
    {
        uint32_t pb = 0U;

        if (!e2_get_block(fs, io, dir, nblks, true, &pb) || pb == 0U) {
            return USERFS_ERR_NOSPC;
        }
        e2_zero(fs->blk0, bsz);
        e2_w32(fs->blk0, child_ino);
        e2_w16(fs->blk0 + 4U, (uint16_t)bsz);
        fs->blk0[6] = (uint8_t)name_len;
        fs->blk0[7] = ft;
        e2_copy(fs->blk0 + 8U, name, name_len);
        dir->size = (uint64_t)(nblks + 1U) * (uint64_t)bsz;
        if (!e2_wr_blk(fs, io, pb, fs->blk0) || !e2_wr_inode(fs, io, dir_ino, dir)) {
            return USERFS_ERR_IO;
        }
    }
    return USERFS_OK;
}

static int32_t e2_dir_remove(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    struct ext2_inode *dir,
    const char *name,
    size_t name_len,
    uint32_t *removed_ino_out
)
{
    uint32_t bsz = fs->sb.block_size;
    uint32_t nblks = (uint32_t)((dir->size + bsz - 1U) / bsz);

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        uint32_t off = 0U;
        uint32_t prev_off = UINT32_MAX;

        if (!e2_get_block(fs, io, dir, lb, false, &pb) || pb == 0U
            || !e2_rd_blk(fs, io, pb, fs->blk0)) {
            return USERFS_ERR_IO;
        }
        while (off + 8U <= bsz) {
            uint32_t e_ino = e2_r32(fs->blk0 + off);
            uint16_t rec_len = e2_r16(fs->blk0 + off + 4U);
            uint8_t nlen = fs->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bsz) {
                return USERFS_ERR_IO;
            }
            if (e_ino != 0U && 8U + (uint32_t)nlen <= (uint32_t)rec_len
                && e2_name_eq((const char *)(fs->blk0 + off + 8U), nlen, name, name_len)) {
                if (removed_ino_out != NULL) {
                    *removed_ino_out = e_ino;
                }
                if (prev_off != UINT32_MAX) {
                    uint16_t prev_rl = e2_r16(fs->blk0 + prev_off + 4U);

                    e2_w16(fs->blk0 + prev_off + 4U, (uint16_t)(prev_rl + rec_len));
                } else {
                    e2_w32(fs->blk0 + off, 0U);
                }
                return e2_wr_blk(fs, io, pb, fs->blk0) ? USERFS_OK : USERFS_ERR_IO;
            }
            prev_off = off;
            off += rec_len;
        }
    }
    return USERFS_ERR_NOENT;
}

static int32_t e2_dir_replace(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    struct ext2_inode *dir,
    const char *name,
    size_t name_len,
    uint32_t new_ino,
    uint16_t new_mode
)
{
    uint32_t bsz = fs->sb.block_size;
    uint32_t nblks = (uint32_t)((dir->size + bsz - 1U) / bsz);
    uint8_t ft = (fs->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
        ? ext2_mode_to_ft(new_mode) : EXT2_FT_UNKNOWN;

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        uint32_t off = 0U;

        if (!e2_get_block(fs, io, dir, lb, false, &pb) || pb == 0U
            || !e2_rd_blk(fs, io, pb, fs->blk0)) {
            return USERFS_ERR_IO;
        }
        while (off + 8U <= bsz) {
            uint32_t e_ino = e2_r32(fs->blk0 + off);
            uint16_t rec_len = e2_r16(fs->blk0 + off + 4U);
            uint8_t nlen = fs->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bsz) {
                return USERFS_ERR_IO;
            }
            if (e_ino != 0U && 8U + (uint32_t)nlen <= (uint32_t)rec_len
                && e2_name_eq((const char *)(fs->blk0 + off + 8U), nlen, name, name_len)) {
                e2_w32(fs->blk0 + off, new_ino);
                fs->blk0[off + 7U] = ft;
                return e2_wr_blk(fs, io, pb, fs->blk0) ? USERFS_OK : USERFS_ERR_IO;
            }
            off += rec_len;
        }
    }
    return USERFS_ERR_NOENT;
}

static bool e2_is_ancestor(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    uint32_t anc_ino,
    uint32_t start_ino
)
{
    uint32_t cur = start_ino;
    struct ext2_inode tin;

    for (uint32_t step = 0U; step < 256U; ++step) {
        uint32_t par = 0U;

        if (cur == anc_ino) {
            return true;
        }
        if (cur == EXT2_ROOT_INO) {
            return false;
        }
        if (!e2_rd_inode(fs, io, cur, &tin) || !e2_is_dir(&tin)
            || e2_dir_lookup(fs, io, &tin, "..", 2U, &par) != USERFS_OK
            || par == 0U || par == cur) {
            return true;
        }
        cur = par;
    }
    return true;
}

static int32_t e2_resolve_parent(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    uint32_t *parent_ino_out,
    const char **leaf_out,
    size_t *leaf_len_out
)
{
    uint32_t cur = EXT2_ROOT_INO;
    size_t i = 0U;
    size_t last_start = 0U;
    size_t last_len = 0U;
    bool has_leaf = false;

    if (path == NULL) {
        return USERFS_ERR_INVAL;
    }
    while (path[i] != '\0') {
        size_t start;
        size_t clen;

        while (path[i] == '/') {
            ++i;
        }
        if (path[i] == '\0') {
            break;
        }
        start = i;
        while (path[i] != '\0' && path[i] != '/') {
            ++i;
        }
        clen = i - start;
        if (has_leaf) {
            int32_t rc;
            uint32_t next_ino = 0U;

            if (!e2_rd_inode(fs, io, cur, &fs->ino0)) {
                return USERFS_ERR_IO;
            }
            if (!e2_is_dir(&fs->ino0)) {
                return USERFS_ERR_NOTDIR;
            }
            if (!e2_perm_ok(uid, gid, &fs->ino0, 1U)) {
                return USERFS_ERR_ACCESS;
            }
            rc = e2_dir_lookup(fs, io, &fs->ino0, path + last_start, last_len, &next_ino);
            if (rc != USERFS_OK) {
                return rc;
            }
            cur = next_ino;
        }
        last_start = start;
        last_len = clen;
        has_leaf = true;
    }
    if (!e2_rd_inode(fs, io, cur, &fs->ino0)) {
        return USERFS_ERR_IO;
    }
    if (!e2_is_dir(&fs->ino0)) {
        return USERFS_ERR_NOTDIR;
    }
    if (!has_leaf) {
        *parent_ino_out = EXT2_ROOT_INO;
        *leaf_out = "";
        *leaf_len_out = 0U;
        return USERFS_OK;
    }
    if (!e2_perm_ok(uid, gid, &fs->ino0, 1U)) {
        return USERFS_ERR_ACCESS;
    }
    if (last_len >= USERFS_DIRENT_NAME_MAX) {
        return USERFS_ERR_RANGE;
    }
    *parent_ino_out = cur;
    *leaf_out = path + last_start;
    *leaf_len_out = last_len;
    return USERFS_OK;
}

static int32_t e2_follow_inode(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    uint32_t start_dir,
    uint32_t ino,
    uint32_t uid,
    uint32_t gid,
    uint32_t *ino_out
)
{
    uint32_t cur_dir = start_dir;
    uint32_t cur = ino;

    for (unsigned depth = 0U; depth < 8U; ++depth) {
        char tgt[USERFS_PATH_MAX];
        uint32_t tlen = 0U;
        size_t i = 0U;

        if (!e2_rd_inode(fs, io, cur, &fs->ino0)) {
            return USERFS_ERR_IO;
        }
        if (!e2_is_symlink(&fs->ino0)) {
            *ino_out = cur;
            return USERFS_OK;
        }
        tlen = fs->ino0.size < (uint32_t)(sizeof(tgt) - 1U)
            ? fs->ino0.size : (uint32_t)(sizeof(tgt) - 1U);
        if (tlen == 0U) {
            return USERFS_ERR_NOENT;
        }
        if (fs->ino0.blocks_512 == 0U && tlen <= EXT2_FAST_SYMLINK_MAX) {
            e2_copy(tgt, fs->ino0.block, tlen);
        } else if (fs->ino0.block[0] != 0U && e2_rd_blk(fs, io, fs->ino0.block[0], fs->blk0)) {
            if (tlen > fs->sb.block_size) {
                tlen = fs->sb.block_size;
            }
            e2_copy(tgt, fs->blk0, tlen);
        } else {
            return USERFS_ERR_IO;
        }
        tgt[tlen] = '\0';
        if (tgt[0] == '/') {
            cur_dir = EXT2_ROOT_INO;
            i = 1U;
        }
        cur = cur_dir;
        while (tgt[i] != '\0') {
            size_t start;
            size_t clen;
            uint32_t next_ino = 0U;
            int32_t rc;

            while (tgt[i] == '/') ++i;
            if (tgt[i] == '\0') break;
            start = i;
            while (tgt[i] != '\0' && tgt[i] != '/') ++i;
            clen = i - start;
            if (!e2_rd_inode(fs, io, cur, &fs->ino1)) {
                return USERFS_ERR_IO;
            }
            if (!e2_is_dir(&fs->ino1)) {
                return USERFS_ERR_NOTDIR;
            }
            if (!e2_perm_ok(uid, gid, &fs->ino1, 1U)) {
                return USERFS_ERR_ACCESS;
            }
            cur_dir = cur;
            rc = e2_dir_lookup(fs, io, &fs->ino1, tgt + start, clen, &next_ino);
            if (rc != USERFS_OK) {
                return rc;
            }
            cur = next_ino;
        }
    }
    return USERFS_ERR_LOOP;
}

static int32_t e2_resolve_path(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    bool follow_final,
    uint32_t *ino_out
)
{
    uint32_t pino = EXT2_ROOT_INO;
    const char *leaf = NULL;
    size_t leaf_len = 0U;
    int32_t rc = e2_resolve_parent(fs, io, path, uid, gid, &pino, &leaf, &leaf_len);
    uint32_t ino = 0U;

    if (rc != USERFS_OK) {
        return rc;
    }
    if (leaf_len == 0U) {
        *ino_out = pino;
        return USERFS_OK;
    }
    if (!e2_rd_inode(fs, io, pino, &fs->ino0)) {
        return USERFS_ERR_IO;
    }
    rc = e2_dir_lookup(fs, io, &fs->ino0, leaf, leaf_len, &ino);
    if (rc != USERFS_OK) {
        return rc;
    }
    if (follow_final) {
        if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
            return USERFS_ERR_IO;
        }
        if (e2_is_symlink(&fs->ino0)) {
            rc = e2_follow_inode(fs, io, pino, ino, uid, gid, &ino);
            if (rc != USERFS_OK) {
                return rc;
            }
        }
    }
    *ino_out = ino;
    return USERFS_OK;
}

static void e2_fill_stat(uint32_t ino, const struct ext2_inode *in, struct userfs_resp *resp)
{
    resp->node_id = (uint64_t)ino;
    resp->size = in->size;
    resp->mode = (uint32_t)in->mode;
    resp->nlink = (uint32_t)in->links_count;
    resp->uid = in->uid;
    resp->gid = in->gid;
    resp->atime_sec = (int64_t)in->atime;
    resp->mtime_sec = (int64_t)in->mtime;
    resp->ctime_sec = (int64_t)in->ctime;
}

bool ext2_fs_mount(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    uint64_t image_bytes,
    bool readonly
)
{
    if (fs == NULL || io == NULL || io->read_bytes == NULL || image_bytes < EXT2_MIN_BYTES) {
        return false;
    }
    e2_zero(fs, sizeof(*fs));
    fs->image_bytes = image_bytes;
    fs->readonly = readonly;
    if (!io->read_bytes(io->ctx, EXT2_SUPER_OFFSET, fs->sb_raw, EXT2_SUPER_SIZE)) {
        return false;
    }
    if (!ext2_parse_super(fs->sb_raw, image_bytes, &fs->sb)) {
        return false;
    }
    if (fs->sb.has_unknown_ro_compat) {
        fs->readonly = true;
    }
    if (!e2_rd_inode(fs, io, EXT2_ROOT_INO, &fs->ino0) || !e2_is_dir(&fs->ino0)) {
        return false;
    }
    fs->had_error = (fs->sb.state & EXT2_ERROR_FS) != 0U;
    if (!fs->readonly && io->write_bytes != NULL) {
        fs->sb.state &= (uint16_t)~EXT2_VALID_FS;
        if (fs->sb.mnt_count < UINT16_MAX) {
            ++fs->sb.mnt_count;
        }
        fs->sb.mtime = 1700000000U;
        if (!e2_flush_super(fs, io)) {
            return false;
        }
    }
    fs->initialized = true;
    return true;
}

bool ext2_fs_set_readonly(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    bool readonly
)
{
    if (fs == NULL || !fs->initialized || io == NULL) {
        return false;
    }
    if (!readonly && (fs->sb.has_unknown_ro_compat || io->write_bytes == NULL)) {
        return false;
    }
    if (readonly && !fs->readonly) {
        if (!fs->had_error) {
            fs->sb.state |= EXT2_VALID_FS;
        } else {
            fs->sb.state = (uint16_t)((fs->sb.state & ~EXT2_VALID_FS) | EXT2_ERROR_FS);
        }
        if (!e2_flush_super(fs, io)) {
            return false;
        }
        if (io->sync_all != NULL && !io->sync_all(io->ctx)) {
            return false;
        }
        fs->readonly = true;
        return true;
    }
    if (!readonly && fs->readonly) {
        fs->readonly = false;
        fs->sb.state &= (uint16_t)~EXT2_VALID_FS;
        if (!e2_flush_super(fs, io)) {
            fs->readonly = true;
            return false;
        }
        return true;
    }
    return true;
}

bool ext2_fs_unmount(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io
)
{
    bool ok = true;

    if (fs == NULL || !fs->initialized) {
        return true;
    }
    if (!fs->readonly && io != NULL && io->write_bytes != NULL) {
        if (!fs->had_error) {
            fs->sb.state |= EXT2_VALID_FS;
        } else {
            fs->sb.state = (uint16_t)((fs->sb.state & ~EXT2_VALID_FS) | EXT2_ERROR_FS);
        }
        if (!e2_flush_super(fs, io)) {
            ok = false;
        }
        if (io->sync_all != NULL && !io->sync_all(io->ctx)) {
            ok = false;
        }
    }
    e2_zero(fs, sizeof(*fs));
    return ok;
}

void ext2_fs_handle_request(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
)
{
    uint32_t ino = 0U;
    uint32_t pino = 0U;
    const char *leaf = NULL;
    size_t leaf_len = 0U;
    int32_t rc;

    e2_zero(resp, sizeof(*resp));
    resp->magic = USERFS_PROTO_MAGIC;
    resp->version = USERFS_PROTO_VERSION;
    resp->req_id = req->req_id;
    resp->op = req->op;

    if (fs == NULL || !fs->initialized) {
        resp->status = USERFS_ERR_IO;
        return;
    }

    switch ((enum userfs_op)req->op) {
    case USERFS_OP_STAT:
        rc = e2_resolve_path(fs, io, req->path, req->uid, req->gid,
                             (req->flags & USERFS_FLAG_NOFOLLOW) == 0U, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_FSTAT:
        if (!e2_valid_ino(fs, req->node_id)
            || !e2_rd_inode(fs, io, (uint32_t)req->node_id, &fs->ino0)) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        e2_fill_stat((uint32_t)req->node_id, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_OPEN: {
        bool want_write = (req->open_flags & (USERFS_OPEN_WRITE | USERFS_OPEN_CREATE | USERFS_OPEN_TRUNC)) != 0U;
        bool want_creat = (req->open_flags & USERFS_OPEN_CREATE) != 0U;
        bool want_excl = (req->open_flags & USERFS_OPEN_EXCLUSIVE) != 0U;
        bool want_dir = (req->open_flags & USERFS_OPEN_DIRECTORY) != 0U;
        bool want_trunc = (req->open_flags & USERFS_OPEN_TRUNC) != 0U;
        bool created = false;

        if (want_write && fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U) {
            ino = pino;
        } else {
            if (!e2_rd_inode(fs, io, pino, &fs->ino1)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            rc = e2_dir_lookup(fs, io, &fs->ino1, leaf, leaf_len, &ino);
            if (rc == USERFS_OK) {
                if (want_creat && want_excl) {
                    resp->status = USERFS_ERR_EXIST;
                    return;
                }
            } else if (rc == USERFS_ERR_NOENT && want_creat) {
                if (e2_is_dot_or_dotdot(leaf, leaf_len)) {
                    resp->status = USERFS_ERR_EXIST;
                    return;
                }
                if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
                    resp->status = USERFS_ERR_ACCESS;
                    return;
                }
                ino = e2_alloc_inode(fs, io, false);
                if (ino == 0U) {
                    resp->status = USERFS_ERR_NOSPC;
                    return;
                }
                e2_zero(&fs->ino0, sizeof(fs->ino0));
                fs->ino0.mode = (uint16_t)(RAMFS_MODE_REGULAR | (req->mode & RAMFS_MODE_PERMISSIONS));
                fs->ino0.uid = req->uid;
                fs->ino0.gid = req->gid;
                fs->ino0.links_count = 1U;
                fs->ino0.atime = 1700000000U;
                fs->ino0.ctime = 1700000000U;
                fs->ino0.mtime = 1700000000U;
                fs->ino0.generation = 1U;
                if (!e2_wr_inode(fs, io, ino, &fs->ino0)
                    || e2_dir_add(fs, io, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len) != USERFS_OK) {
                    e2_free_inode(fs, io, ino, false);
                    resp->status = USERFS_ERR_NOSPC;
                    return;
                }
                created = true;
            } else {
                resp->status = rc;
                return;
            }
        }
        if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (e2_is_symlink(&fs->ino0)) {
            if ((req->flags & USERFS_FLAG_NOFOLLOW) != 0U) {
                resp->status = USERFS_ERR_LOOP;
                return;
            }
            rc = e2_follow_inode(fs, io, pino, ino, req->uid, req->gid, &ino);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
            if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
        }
        if (want_dir && !e2_is_dir(&fs->ino0)) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        if (want_trunc && !e2_is_dir(&fs->ino0)) {
            if (!created && !e2_perm_ok(req->uid, req->gid, &fs->ino0, 2U)) {
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
            rc = e2_truncate(fs, io, ino, 0U);
            if (rc != USERFS_OK || !e2_rd_inode(fs, io, ino, &fs->ino0)) {
                resp->status = rc != USERFS_OK ? rc : USERFS_ERR_IO;
                return;
            }
        }
        e2_fill_stat(ino, &fs->ino0, resp);
        if (created) {
            resp->flags |= USERFS_FLAG_CREATED;
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_READ: {
        uint32_t bsz = fs->sb.block_size;
        uint32_t done = 0U;
        uint32_t rlen = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        uint64_t max_sz = e2_max_file_bytes(fs);

        if (!e2_valid_ino(fs, req->node_id)
            || !e2_rd_inode(fs, io, (uint32_t)req->node_id, &fs->ino0)) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (e2_is_dir(&fs->ino0)) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (req->offset >= fs->ino0.size || req->offset >= max_sz || rlen == 0U) {
            resp->status = USERFS_OK;
            resp->length = 0U;
            return;
        }
        if ((uint64_t)rlen > fs->ino0.size - req->offset) {
            rlen = (uint32_t)(fs->ino0.size - req->offset);
        }
        if ((uint64_t)rlen > max_sz - req->offset) {
            rlen = (uint32_t)(max_sz - req->offset);
        }
        while (done < rlen) {
            uint64_t pos = req->offset + done;
            uint32_t lb = (uint32_t)(pos / bsz);
            uint32_t boff = (uint32_t)(pos % bsz);
            uint32_t chunk = bsz - boff;
            uint32_t pb = 0U;

            if (chunk > rlen - done) {
                chunk = rlen - done;
            }
            if (!e2_get_block(fs, io, &fs->ino0, lb, false, &pb)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            if (pb == 0U) {
                e2_zero(resp->data + done, chunk);
            } else {
                if (!e2_rd_blk(fs, io, pb, fs->blk0)) {
                    resp->status = USERFS_ERR_IO;
                    return;
                }
                e2_copy(resp->data + done, fs->blk0 + boff, chunk);
            }
            done += chunk;
        }
        resp->length = done;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_WRITE: {
        uint32_t bsz = fs->sb.block_size;
        uint32_t done = 0U;
        uint32_t wlen = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        uint64_t max_sz = e2_max_file_bytes(fs);
        int32_t werr = USERFS_OK;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (!e2_valid_ino(fs, req->node_id)
            || !e2_rd_inode(fs, io, (uint32_t)req->node_id, &fs->ino0)) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (e2_is_dir(&fs->ino0)) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (wlen == 0U) {
            resp->length = 0U;
            resp->size = fs->ino0.size;
            resp->status = USERFS_OK;
            return;
        }
        if (req->offset >= max_sz || (uint64_t)wlen > max_sz - req->offset) {
            resp->status = USERFS_ERR_RANGE;
            return;
        }
        while (done < wlen) {
            uint64_t pos = req->offset + done;
            uint32_t lb = (uint32_t)(pos / bsz);
            uint32_t boff = (uint32_t)(pos % bsz);
            uint32_t chunk = bsz - boff;
            uint32_t pb = 0U;

            if (chunk > wlen - done) {
                chunk = wlen - done;
            }
            if (!e2_get_block(fs, io, &fs->ino0, lb, true, &pb) || pb == 0U) {
                werr = USERFS_ERR_NOSPC;
                break;
            }
            if (boff != 0U || chunk < bsz) {
                if (!e2_rd_blk(fs, io, pb, fs->blk0)) {
                    werr = USERFS_ERR_IO;
                    break;
                }
            }
            e2_copy(fs->blk0 + boff, req->data + done, chunk);
            if (!e2_wr_blk(fs, io, pb, fs->blk0)) {
                werr = USERFS_ERR_IO;
                break;
            }
            done += chunk;
        }
        if (done == 0U && werr != USERFS_OK) {
            /* Flush any allocated block metadata if a partial failure occurred after block alloc. */
            (void)e2_wr_inode(fs, io, (uint32_t)req->node_id, &fs->ino0);
            resp->status = werr;
            return;
        }
        if (req->offset + done > fs->ino0.size) {
            fs->ino0.size = req->offset + done;
        }
        fs->ino0.mtime = 1700000000U;
        fs->ino0.ctime = 1700000000U;
        if (!e2_wr_inode(fs, io, (uint32_t)req->node_id, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        resp->length = done;
        resp->size = fs->ino0.size;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_GETDENTS: {
        uint32_t bsz = fs->sb.block_size;
        uint32_t cursor;
        uint32_t max_b = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        uint32_t out_off = 0U;

        if (!e2_valid_ino(fs, req->node_id)
            || !e2_rd_inode(fs, io, (uint32_t)req->node_id, &fs->ino0)) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (!e2_is_dir(&fs->ino0)) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        if (req->offset >= fs->ino0.size || req->offset > (uint64_t)UINT32_MAX) {
            resp->length = 0U;
            resp->next_cursor = (uint32_t)(fs->ino0.size <= UINT32_MAX ? fs->ino0.size : UINT32_MAX);
            resp->status = USERFS_OK;
            return;
        }
        cursor = (uint32_t)req->offset;
        while ((uint64_t)cursor < fs->ino0.size && out_off + sizeof(struct userfs_dirent) <= max_b) {
            uint32_t lb = cursor / bsz;
            uint32_t off = cursor % bsz;
            uint32_t pb = 0U;

            if (!e2_get_block(fs, io, &fs->ino0, lb, false, &pb)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            if (pb == 0U) {
                cursor = (lb + 1U) * bsz;
                continue;
            }
            if (!e2_rd_blk(fs, io, pb, fs->blk0)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            while (off + 8U <= bsz && out_off + sizeof(struct userfs_dirent) <= max_b) {
                uint32_t e_ino = e2_r32(fs->blk0 + off);
                uint16_t rec_len = e2_r16(fs->blk0 + off + 4U);
                uint8_t nlen = fs->blk0[off + 6U];

                if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bsz) {
                    resp->status = USERFS_ERR_IO;
                    return;
                }
                if (e_ino != 0U && nlen > 0U && (size_t)nlen < USERFS_DIRENT_NAME_MAX
                    && 8U + (uint32_t)nlen <= (uint32_t)rec_len) {
                    struct userfs_dirent de;

                    e2_zero(&de, sizeof(de));
                    de.node_id = (uint64_t)e_ino;
                    de.mode = RAMFS_MODE_REGULAR | UINT32_C(0644);
                    if (e2_rd_inode(fs, io, e_ino, &fs->ino1)) {
                        de.mode = (uint32_t)fs->ino1.mode;
                    }
                    de.name_len = nlen;
                    de.next_cursor = lb * bsz + off + rec_len;
                    e2_copy(de.name, fs->blk0 + off + 8U, nlen);
                    e2_copy(resp->data + out_off, &de, sizeof(de));
                    out_off += (uint32_t)sizeof(de);
                }
                off += rec_len;
            }
            cursor = lb * bsz + off;
        }
        resp->length = out_off;
        resp->next_cursor = cursor;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_MKDIR: {
        uint32_t bsz = fs->sb.block_size;
        uint32_t pb;
        uint8_t ft_dir = (fs->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
            ? EXT2_FT_DIR : EXT2_FT_UNKNOWN;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, io, pino, &fs->ino1)) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        if (e2_dir_lookup(fs, io, &fs->ino1, leaf, leaf_len, &ino) == USERFS_OK) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (fs->ino1.links_count == UINT16_MAX) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        ino = e2_alloc_inode(fs, io, true);
        if (ino == 0U) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        pb = e2_alloc_block(fs, io);
        if (pb == 0U) {
            e2_free_inode(fs, io, ino, true);
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        e2_zero(fs->blk0, bsz);
        /* "." entry */
        e2_w32(fs->blk0, ino);
        e2_w16(fs->blk0 + 4U, 12U);
        fs->blk0[6] = 1U;
        fs->blk0[7] = ft_dir;
        fs->blk0[8] = '.';
        /* ".." entry */
        e2_w32(fs->blk0 + 12U, pino);
        e2_w16(fs->blk0 + 16U, (uint16_t)(bsz - 12U));
        fs->blk0[18] = 2U;
        fs->blk0[19] = ft_dir;
        fs->blk0[20] = '.';
        fs->blk0[21] = '.';
        if (!e2_wr_blk(fs, io, pb, fs->blk0)) {
            e2_free_block(fs, io, pb);
            e2_free_inode(fs, io, ino, true);
            resp->status = USERFS_ERR_IO;
            return;
        }
        e2_zero(&fs->ino0, sizeof(fs->ino0));
        fs->ino0.mode = (uint16_t)(RAMFS_MODE_DIRECTORY | (req->mode & RAMFS_MODE_PERMISSIONS));
        fs->ino0.uid = req->uid;
        fs->ino0.gid = req->gid;
        fs->ino0.size = bsz;
        fs->ino0.links_count = 2U;
        fs->ino0.blocks_512 = bsz / 512U;
        fs->ino0.block[0] = pb;
        fs->ino0.atime = 1700000000U;
        fs->ino0.ctime = 1700000000U;
        fs->ino0.mtime = 1700000000U;
        fs->ino0.generation = 1U;
        if (!e2_wr_inode(fs, io, ino, &fs->ino0)
            || e2_dir_add(fs, io, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len) != USERFS_OK) {
            e2_free_block(fs, io, pb);
            e2_free_inode(fs, io, ino, true);
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        ++fs->ino1.links_count;
        (void)e2_wr_inode(fs, io, pino, &fs->ino1);
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_UNLINK:
        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, io, pino, &fs->ino1)) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        rc = e2_dir_lookup(fs, io, &fs->ino1, leaf, leaf_len, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (e2_is_dir(&fs->ino0)) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (!e2_sticky_ok(req->uid, &fs->ino1, &fs->ino0)) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        rc = e2_dir_remove(fs, io, &fs->ino1, leaf, leaf_len, NULL);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (fs->ino0.links_count > 0U) {
            --fs->ino0.links_count;
        }
        if (fs->ino0.links_count == 0U) {
            e2_free_all_blocks(fs, io, &fs->ino0);
            fs->ino0.dtime = 1700000000U;
            (void)e2_wr_inode(fs, io, ino, &fs->ino0);
            e2_free_inode(fs, io, ino, false);
        } else {
            (void)e2_wr_inode(fs, io, ino, &fs->ino0);
        }
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_RMDIR:
        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, io, pino, &fs->ino1)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        rc = e2_dir_lookup(fs, io, &fs->ino1, leaf, leaf_len, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (!e2_is_dir(&fs->ino0)) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        if (!e2_sticky_ok(req->uid, &fs->ino1, &fs->ino0)) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        if (!e2_dir_is_empty(fs, io, &fs->ino0)) {
            resp->status = USERFS_ERR_NOTEMPTY;
            return;
        }
        rc = e2_dir_remove(fs, io, &fs->ino1, leaf, leaf_len, NULL);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        e2_free_all_blocks(fs, io, &fs->ino0);
        fs->ino0.links_count = 0U;
        fs->ino0.dtime = 1700000000U;
        (void)e2_wr_inode(fs, io, ino, &fs->ino0);
        e2_free_inode(fs, io, ino, true);
        if (fs->ino1.links_count > 2U) {
            --fs->ino1.links_count;
            (void)e2_wr_inode(fs, io, pino, &fs->ino1);
        }
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_RENAME: {
        uint32_t opino = 0U, npino = 0U, src_ino = 0U, dst_ino = 0U;
        const char *oleaf = NULL, *nleaf = NULL;
        size_t olen = 0U, nlen = 0U;
        bool has_dst = false;
        struct ext2_inode din;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path, req->uid, req->gid, &opino, &oleaf, &olen);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path2, req->uid, req->gid, &npino, &nleaf, &nlen);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (olen == 0U || nlen == 0U
            || e2_is_dot_or_dotdot(oleaf, olen) || e2_is_dot_or_dotdot(nleaf, nlen)
            || !e2_rd_inode(fs, io, opino, &fs->ino1)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        if (!e2_rd_inode(fs, io, npino, &fs->ino2)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)
            || !e2_perm_ok(req->uid, req->gid, &fs->ino2, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        rc = e2_dir_lookup(fs, io, &fs->ino1, oleaf, olen, &src_ino);
        if (rc != USERFS_OK || !e2_rd_inode(fs, io, src_ino, &fs->ino0)) {
            resp->status = rc != USERFS_OK ? rc : USERFS_ERR_IO;
            return;
        }
        if (!e2_sticky_ok(req->uid, &fs->ino1, &fs->ino0)) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        if (e2_is_dir(&fs->ino0) && e2_is_ancestor(fs, io, src_ino, npino)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        e2_zero(&din, sizeof(din));
        if (e2_dir_lookup(fs, io, &fs->ino2, nleaf, nlen, &dst_ino) == USERFS_OK) {
            if (dst_ino == src_ino) {
                resp->status = USERFS_OK;
                return;
            }
            if (!e2_rd_inode(fs, io, dst_ino, &din)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            if (!e2_sticky_ok(req->uid, &fs->ino2, &din)) {
                resp->status = USERFS_ERR_PERM;
                return;
            }
            if (e2_is_dir(&din)) {
                if (!e2_is_dir(&fs->ino0)) {
                    resp->status = USERFS_ERR_ISDIR;
                    return;
                }
                if (!e2_dir_is_empty(fs, io, &din)) {
                    resp->status = USERFS_ERR_NOTEMPTY;
                    return;
                }
            } else if (e2_is_dir(&fs->ino0)) {
                resp->status = USERFS_ERR_NOTDIR;
                return;
            }
            has_dst = true;
        }
        if (e2_is_dir(&fs->ino0) && opino != npino && !has_dst
            && fs->ino2.links_count == UINT16_MAX) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        if (has_dst) {
            rc = e2_dir_replace(fs, io, &fs->ino2, nleaf, nlen, src_ino, fs->ino0.mode);
        } else {
            rc = e2_dir_add(fs, io, npino, &fs->ino2, src_ino, fs->ino0.mode, nleaf, nlen);
        }
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (opino == npino) {
            e2_copy(&fs->ino1, &fs->ino2, sizeof(fs->ino1));
        }
        (void)e2_dir_remove(fs, io, &fs->ino1, oleaf, olen, NULL);
        if (has_dst) {
            if (e2_is_dir(&din)) {
                e2_free_all_blocks(fs, io, &din);
                din.links_count = 0U;
                din.dtime = 1700000000U;
                (void)e2_wr_inode(fs, io, dst_ino, &din);
                e2_free_inode(fs, io, dst_ino, true);
                if (fs->ino2.links_count > 2U) {
                    --fs->ino2.links_count;
                }
            } else {
                if (din.links_count > 0U) {
                    --din.links_count;
                }
                if (din.links_count == 0U) {
                    e2_free_all_blocks(fs, io, &din);
                    din.dtime = 1700000000U;
                    (void)e2_wr_inode(fs, io, dst_ino, &din);
                    e2_free_inode(fs, io, dst_ino, false);
                } else {
                    (void)e2_wr_inode(fs, io, dst_ino, &din);
                }
            }
        }
        if (e2_is_dir(&fs->ino0) && opino != npino) {
            /* Update ".." in moved directory */
            if (fs->ino0.block[0] != 0U && e2_rd_blk(fs, io, fs->ino0.block[0], fs->blk0)) {
                uint16_t dot_rl = e2_r16(fs->blk0 + 4U);

                if (dot_rl + 8U <= fs->sb.block_size) {
                    e2_w32(fs->blk0 + dot_rl, npino);
                    (void)e2_wr_blk(fs, io, fs->ino0.block[0], fs->blk0);
                }
            }
            if (fs->ino1.links_count > 2U) {
                --fs->ino1.links_count;
            }
            ++fs->ino2.links_count;
            (void)e2_wr_inode(fs, io, opino, &fs->ino1);
            (void)e2_wr_inode(fs, io, npino, &fs->ino2);
        } else if (has_dst && e2_is_dir(&din)) {
            (void)e2_wr_inode(fs, io, npino, &fs->ino2);
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_SYMLINK: {
        size_t tlen = 0U;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        while (tlen < USERFS_PATH_MAX && req->path2[tlen] != '\0') {
            ++tlen;
        }
        if (tlen == 0U || tlen > fs->sb.block_size) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, io, pino, &fs->ino1)
            || e2_dir_lookup(fs, io, &fs->ino1, leaf, leaf_len, &ino) == USERFS_OK) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        ino = e2_alloc_inode(fs, io, false);
        if (ino == 0U) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        e2_zero(&fs->ino0, sizeof(fs->ino0));
        fs->ino0.mode = (uint16_t)(RAMFS_MODE_SYMLINK | UINT32_C(0777));
        fs->ino0.uid = req->uid;
        fs->ino0.gid = req->gid;
        fs->ino0.size = (uint64_t)tlen;
        fs->ino0.links_count = 1U;
        fs->ino0.atime = 1700000000U;
        fs->ino0.ctime = 1700000000U;
        fs->ino0.mtime = 1700000000U;
        fs->ino0.generation = 1U;
        if (tlen <= EXT2_FAST_SYMLINK_MAX) {
            e2_copy(fs->ino0.block, req->path2, tlen);
        } else {
            uint32_t pb = e2_alloc_block(fs, io);

            if (pb == 0U) {
                e2_free_inode(fs, io, ino, false);
                resp->status = USERFS_ERR_NOSPC;
                return;
            }
            e2_zero(fs->blk0, fs->sb.block_size);
            e2_copy(fs->blk0, req->path2, tlen);
            if (!e2_wr_blk(fs, io, pb, fs->blk0)) {
                e2_free_block(fs, io, pb);
                e2_free_inode(fs, io, ino, false);
                resp->status = USERFS_ERR_IO;
                return;
            }
            fs->ino0.block[0] = pb;
            fs->ino0.blocks_512 = fs->sb.block_size / 512U;
        }
        if (!e2_wr_inode(fs, io, ino, &fs->ino0)
            || e2_dir_add(fs, io, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len) != USERFS_OK) {
            e2_free_all_blocks(fs, io, &fs->ino0);
            e2_free_inode(fs, io, ino, false);
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_READLINK:
        rc = e2_resolve_path(fs, io, req->path, req->uid, req->gid, false, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (!e2_is_symlink(&fs->ino0)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        {
            uint32_t n = fs->ino0.size <= USERFS_DATA_MAX ? (uint32_t)fs->ino0.size : USERFS_DATA_MAX;

            if (fs->ino0.blocks_512 == 0U && n <= EXT2_FAST_SYMLINK_MAX) {
                e2_copy(resp->data, fs->ino0.block, n);
            } else if (fs->ino0.block[0] != 0U && e2_rd_blk(fs, io, fs->ino0.block[0], fs->blk0)) {
                if (n > fs->sb.block_size) {
                    n = fs->sb.block_size;
                }
                e2_copy(resp->data, fs->blk0, n);
            } else {
                resp->status = USERFS_ERR_IO;
                return;
            }
            resp->length = n;
            resp->status = USERFS_OK;
        }
        return;

    case USERFS_OP_LINK:
        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_path(fs, io, req->path, req->uid, req->gid, false, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path2, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (e2_is_dir(&fs->ino0)) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        if (fs->ino0.links_count == UINT16_MAX) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        {
            uint32_t existing = 0U;

            if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
                || !e2_rd_inode(fs, io, pino, &fs->ino1)
                || e2_dir_lookup(fs, io, &fs->ino1, leaf, leaf_len, &existing) == USERFS_OK) {
                resp->status = USERFS_ERR_EXIST;
                return;
            }
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        rc = e2_dir_add(fs, io, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        ++fs->ino0.links_count;
        (void)e2_wr_inode(fs, io, ino, &fs->ino0);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_TRUNCATE:
        if (req->node_id != 0U) {
            if (!e2_valid_ino(fs, req->node_id)) {
                resp->status = USERFS_ERR_NOENT;
                return;
            }
            ino = (uint32_t)req->node_id;
        } else {
            rc = e2_resolve_path(fs, io, req->path, req->uid, req->gid, true, &ino);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
            if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            if (!e2_perm_ok(req->uid, req->gid, &fs->ino0, 2U)) {
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
        }
        resp->status = e2_truncate(fs, io, ino, req->offset);
        if (resp->status == USERFS_OK) {
            resp->node_id = (uint64_t)ino;
            resp->size = req->offset;
        }
        return;

    case USERFS_OP_SETATTR:
        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (req->node_id != 0U) {
            if (!e2_valid_ino(fs, req->node_id)) {
                resp->status = USERFS_ERR_NOENT;
                return;
            }
            ino = (uint32_t)req->node_id;
        } else {
            uint32_t call_uid = (req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) != 0U
                ? 0U : req->uid;
            uint32_t call_gid = (req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) != 0U
                ? 0U : req->gid;

            rc = e2_resolve_path(fs, io, req->path, call_uid, call_gid,
                                 (req->flags & USERFS_FLAG_NOFOLLOW) == 0U, &ino);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
        }
        if (!e2_rd_inode(fs, io, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if ((req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) == 0U) {
            if ((req->flags & (USERFS_SETATTR_MODE | USERFS_SETATTR_ATIME | USERFS_SETATTR_MTIME)) != 0U
                && req->uid != 0U && req->uid != fs->ino0.uid) {
                resp->status = USERFS_ERR_PERM;
                return;
            }
        }
        if ((req->flags & USERFS_SETATTR_MODE) != 0U) {
            uint32_t perms = req->mode & RAMFS_MODE_PERMISSIONS;

            if (req->uid != 0U && req->gid != fs->ino0.gid) {
                perms &= ~UINT32_C(02000);
            }
            fs->ino0.mode = (uint16_t)(((uint32_t)fs->ino0.mode & RAMFS_MODE_TYPE_MASK) | perms);
        }
        if ((req->flags & USERFS_SETATTR_UID) != 0U) {
            fs->ino0.uid = req->uid;
        }
        if ((req->flags & USERFS_SETATTR_GID) != 0U) {
            fs->ino0.gid = req->gid;
        }
        if ((req->flags & USERFS_SETATTR_ATIME) != 0U) {
            fs->ino0.atime = (uint32_t)req->atime_sec;
        }
        if ((req->flags & USERFS_SETATTR_MTIME) != 0U) {
            fs->ino0.mtime = (uint32_t)req->mtime_sec;
        }
        fs->ino0.ctime = 1700000000U;
        if (!e2_wr_inode(fs, io, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_STATVFS:
        resp->f_bsize = fs->sb.block_size;
        resp->f_blocks = fs->sb.blocks_count;
        resp->f_bfree = fs->sb.free_blocks_count;
        resp->f_bavail = fs->sb.free_blocks_count > fs->sb.r_blocks_count
            ? fs->sb.free_blocks_count - fs->sb.r_blocks_count : 0U;
        resp->f_files = fs->sb.inodes_count;
        resp->f_ffree = fs->sb.free_inodes_count;
        resp->f_namemax = USERFS_DIRENT_NAME_MAX - 1U;
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_MKFIFO: {
        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, io, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, io, pino, &fs->ino1)) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        if (e2_dir_lookup(fs, io, &fs->ino1, leaf, leaf_len, &ino) == USERFS_OK) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        ino = e2_alloc_inode(fs, io, false);
        if (ino == 0U) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        e2_zero(&fs->ino0, sizeof(fs->ino0));
        fs->ino0.mode = (uint16_t)(VFS_MODE_FIFO | (req->mode & 0777U));
        fs->ino0.uid = req->uid;
        fs->ino0.gid = req->gid;
        fs->ino0.links_count = 1U;
        fs->ino0.atime = 1700000000U;
        fs->ino0.ctime = 1700000000U;
        fs->ino0.mtime = 1700000000U;
        fs->ino0.generation = 1U;
        if (!e2_wr_inode(fs, io, ino, &fs->ino0)) {
            e2_free_inode(fs, io, ino, false);
            resp->status = USERFS_ERR_IO;
            return;
        }
        rc = e2_dir_add(fs, io, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len);
        if (rc != USERFS_OK) {
            e2_free_inode(fs, io, ino, false);
            resp->status = rc;
            return;
        }
        fs->ino1.mtime = 1700000000U;
        fs->ino1.ctime = 1700000000U;
        (void)e2_wr_inode(fs, io, pino, &fs->ino1);
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_FSYNC:
        if (io->sync_all != NULL && !io->sync_all(io->ctx)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_NONE:
    case USERFS_DRV_OP_REGISTER:
    case USERFS_DRV_OP_DETACH_LU:
    default:
        resp->status = USERFS_ERR_INVAL;
        return;
    }
}
