#include "lib/fs/ext2_core.h"

/* Explicit freestanding zero/copy loops (zero implicit RV64 memory libcalls). */
static void e2c_zero(void *dst, size_t len)
{
    volatile uint8_t *b = (volatile uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
    }
}

static void e2c_copy(void *dst, const void *src, size_t len)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static uint16_t e2c_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t e2c_r32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t e2c_r64(const uint8_t *p)
{
    return (uint64_t)e2c_r32(p) | ((uint64_t)e2c_r32(p + 4U) << 32);
}

static void e2c_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void e2c_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static bool e2c_bget(const uint8_t *m, uint32_t bit)
{
    return (m[bit >> 3] & (uint8_t)(1U << (bit & 7U))) != 0U;
}

static void e2c_bset(uint8_t *m, uint32_t bit)
{
    m[bit >> 3] |= (uint8_t)(1U << (bit & 7U));
}

static void e2c_bclr(uint8_t *m, uint32_t bit)
{
    m[bit >> 3] &= (uint8_t)~(1U << (bit & 7U));
}

bool ext2_vol_is_fast_symlink(const struct ext2_inode *in)
{
    return (in->mode & UINT16_C(0xf000)) == UINT16_C(0xa000)
        && in->blocks_512 == 0U && in->size <= EXT2_FAST_SYMLINK_MAX;
}

bool ext2_vol_inode_valid(const struct ext2_vol *vol, const struct ext2_inode *in)
{
    uint16_t kind = (uint16_t)(in->mode & UINT16_C(0xf000));

    if (kind != UINT16_C(0x8000) && kind != UINT16_C(0x4000)
        && kind != UINT16_C(0xa000) && kind != UINT16_C(0x1000)
        && kind != UINT16_C(0xc000)) {
        return false;
    }
    if (ext2_vol_is_fast_symlink(in)) {
        return true;
    }
    for (size_t i = 0U; i < EXT2_N_BLOCKS; ++i) {
        if (in->block[i] != 0U && in->block[i] >= vol->sb.blocks_count) {
            return false;
        }
    }
    return true;
}

uint64_t ext2_vol_max_file_bytes(const struct ext2_vol *vol)
{
    uint64_t bs = (uint64_t)vol->sb.block_size;
    uint64_t ppb = bs / 4U;
    uint64_t blocks = (uint64_t)EXT2_NDIR_BLOCKS + ppb + ppb * ppb + ppb * ppb * ppb;

    return blocks > UINT64_MAX / bs ? UINT64_MAX : blocks * bs;
}

enum ext2_core_err ext2_vol_read_block(struct ext2_vol *vol, uint32_t e2_blk, uint8_t *dst)
{
    if (e2_blk >= vol->sb.blocks_count || vol->io.read_block == NULL) {
        return EXT2_CORE_IO;
    }
    return vol->io.read_block(vol->io.ctx, e2_blk, dst) ? EXT2_CORE_OK : EXT2_CORE_IO;
}

enum ext2_core_err ext2_vol_write_block(
    struct ext2_vol *vol, uint32_t e2_blk, const uint8_t *src, bool fua
)
{
    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (e2_blk >= vol->sb.blocks_count || vol->io.write_block == NULL) {
        return EXT2_CORE_IO;
    }
    if (!vol->io.write_block(vol->io.ctx, e2_blk, src, fua)) {
        return EXT2_CORE_IO;
    }
    vol->dirty = !fua;
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_flush_super(struct ext2_vol *vol, bool fua)
{
    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (vol->io.write_super == NULL) {
        return EXT2_CORE_IO;
    }
    ext2_patch_super(vol->raw_sb, &vol->sb);
    if (!vol->io.write_super(vol->io.ctx, vol->raw_sb, fua)) {
        return EXT2_CORE_IO;
    }
    vol->sb_dirty = false;
    if (fua) {
        vol->dirty = false;
    }
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_init(
    struct ext2_vol *vol, struct ext2_vol_io io,
    const uint8_t raw_sb[EXT2_SUPER_SIZE], uint64_t device_bytes, bool readonly
)
{
    struct ext2_super sb;

    if (vol == NULL || io.read_block == NULL || raw_sb == NULL) {
        return EXT2_CORE_IO;
    }
    if (!ext2_parse_super(raw_sb, device_bytes, &sb)
        || sb.group_count == 0U || sb.group_count > EXT2_MAX_GROUPS) {
        return EXT2_CORE_CORRUPT;
    }
    if (raw_sb != vol->raw_sb) {
        e2c_zero(vol, sizeof(*vol));
        e2c_copy(vol->raw_sb, raw_sb, EXT2_SUPER_SIZE);
    } else {
        vol->sb_dirty = false;
        vol->dirty = false;
        e2c_zero(vol->bgds, sizeof(vol->bgds));
        e2c_zero(vol->blk0, sizeof(vol->blk0));
        e2c_zero(vol->blk1, sizeof(vol->blk1));
        e2c_zero(vol->blk2, sizeof(vol->blk2));
        e2c_zero(vol->ind_free, sizeof(vol->ind_free));
    }
    vol->io = io;
    vol->readonly = readonly || sb.has_unknown_ro_compat;
    e2c_copy(&vol->sb, &sb, sizeof(sb));

    for (uint32_t g = 0U; g < vol->sb.group_count; ++g) {
        uint32_t per_blk = vol->sb.block_size / EXT2_BGD_SIZE;
        uint32_t b = vol->sb.bgdt_first_block + (g / per_blk);
        uint32_t off = (g % per_blk) * EXT2_BGD_SIZE;
        enum ext2_core_err r = ext2_vol_read_block(vol, b, vol->blk2);

        if (r != EXT2_CORE_OK) {
            return r;
        }
        ext2_decode_bgd(vol->blk2 + off, &vol->bgds[g]);
        if (!ext2_validate_bgd(&vol->sb, g, &vol->bgds[g])) {
            return EXT2_CORE_CORRUPT;
        }
    }
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_write_bgd(struct ext2_vol *vol, uint32_t group)
{
    uint32_t per_blk = vol->sb.block_size / EXT2_BGD_SIZE;
    uint32_t b = vol->sb.bgdt_first_block + (group / per_blk);
    uint32_t off = (group % per_blk) * EXT2_BGD_SIZE;
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (group >= vol->sb.group_count) {
        return EXT2_CORE_IO;
    }
    r = ext2_vol_read_block(vol, b, vol->blk2);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    ext2_encode_bgd(vol->blk2 + off, &vol->bgds[group]);
    return ext2_vol_write_block(vol, b, vol->blk2, false);
}

enum ext2_core_err ext2_vol_inode_allocated(struct ext2_vol *vol, uint32_t ino, bool *allocated_out)
{
    uint32_t group;
    uint32_t bit;
    enum ext2_core_err r;

    if (ino == 0U || ino > vol->sb.inodes_count) {
        *allocated_out = false;
        return EXT2_CORE_OK;
    }
    group = (ino - 1U) / vol->sb.inodes_per_group;
    bit = (ino - 1U) % vol->sb.inodes_per_group;
    r = ext2_vol_read_block(vol, vol->bgds[group].inode_bitmap, vol->blk2);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    *allocated_out = e2c_bget(vol->blk2, bit);
    return EXT2_CORE_OK;
}

static enum ext2_core_err e2c_inode_loc(
    const struct ext2_vol *vol, uint32_t ino, uint32_t *blk_out, uint32_t *off_out
)
{
    uint32_t group;
    uint32_t idx;
    uint32_t ipb;

    if (ino == 0U || ino > vol->sb.inodes_count) {
        return EXT2_CORE_NODE;
    }
    group = (ino - 1U) / vol->sb.inodes_per_group;
    idx = (ino - 1U) % vol->sb.inodes_per_group;
    ipb = vol->sb.block_size / vol->sb.inode_size;
    *blk_out = vol->bgds[group].inode_table + (idx / ipb);
    *off_out = (idx % ipb) * vol->sb.inode_size;
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_read_inode(struct ext2_vol *vol, uint32_t ino, struct ext2_inode *out)
{
    uint32_t blk = 0U;
    uint32_t off = 0U;
    enum ext2_core_err r = e2c_inode_loc(vol, ino, &blk, &off);

    if (r != EXT2_CORE_OK) {
        return r;
    }
    r = ext2_vol_read_block(vol, blk, vol->blk2);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    ext2_decode_inode(vol->blk2 + off, vol->sb.inode_size, out);
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_write_inode(
    struct ext2_vol *vol, uint32_t ino, const struct ext2_inode *in
)
{
    uint32_t blk = 0U;
    uint32_t off = 0U;
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    r = e2c_inode_loc(vol, ino, &blk, &off);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    r = ext2_vol_read_block(vol, blk, vol->blk2);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    ext2_encode_inode(vol->blk2 + off, vol->sb.inode_size, in);
    return ext2_vol_write_block(vol, blk, vol->blk2, false);
}

static bool e2c_find_free_bit(
    const uint8_t *bitmap, uint32_t start_bit, uint32_t limit_bits, uint32_t *bit_out
)
{
    uint32_t bit = start_bit;

    while (bit < limit_bits && (bit & 63U) != 0U) {
        if (!e2c_bget(bitmap, bit)) {
            *bit_out = bit;
            return true;
        }
        ++bit;
    }
    while (bit + 64U <= limit_bits) {
        uint64_t word = e2c_r64(bitmap + (bit >> 3));

        if (word != UINT64_MAX) {
            *bit_out = bit + (uint32_t)__builtin_ctzll(~word);
            return true;
        }
        bit += 64U;
    }
    while (bit < limit_bits) {
        if (!e2c_bget(bitmap, bit)) {
            *bit_out = bit;
            return true;
        }
        ++bit;
    }
    return false;
}

enum ext2_core_err ext2_vol_alloc_block(
    struct ext2_vol *vol, uint32_t pref_group, const uint8_t *init_data, uint32_t *blk_out
)
{
    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (vol->sb.free_blocks_count == 0U) {
        return EXT2_CORE_NOSPC;
    }
    for (uint32_t step = 0U; step < vol->sb.group_count; ++step) {
        uint32_t g = (pref_group + step) % vol->sb.group_count;
        uint32_t g_start;
        uint32_t g_len;
        uint32_t bit = 0U;
        enum ext2_core_err r;

        if (vol->bgds[g].free_blocks_count == 0U) {
            continue;
        }
        g_start = vol->sb.first_data_block + g * vol->sb.blocks_per_group;
        g_len = (g + 1U == vol->sb.group_count)
            ? (vol->sb.blocks_count - g_start) : vol->sb.blocks_per_group;
        r = ext2_vol_read_block(vol, vol->bgds[g].block_bitmap, vol->blk2);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (!e2c_find_free_bit(vol->blk2, 0U, g_len, &bit)) {
            continue;
        }
        {
            uint32_t phys = g_start + bit;

            e2c_bset(vol->blk2, bit);
            r = ext2_vol_write_block(vol, vol->bgds[g].block_bitmap, vol->blk2, false);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            --vol->bgds[g].free_blocks_count;
            r = ext2_vol_write_bgd(vol, g);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            --vol->sb.free_blocks_count;
            vol->sb_dirty = true;
            if (init_data != NULL) {
                r = ext2_vol_write_block(vol, phys, init_data, false);
            } else {
                e2c_zero(vol->blk2, vol->sb.block_size);
                r = ext2_vol_write_block(vol, phys, vol->blk2, false);
            }
            if (r != EXT2_CORE_OK) {
                return r;
            }
            *blk_out = phys;
            return EXT2_CORE_OK;
        }
    }
    return EXT2_CORE_NOSPC;
}

enum ext2_core_err ext2_vol_free_block(struct ext2_vol *vol, uint32_t phys)
{
    uint32_t rel;
    uint32_t g;
    uint32_t bit;
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (phys < vol->sb.first_data_block || phys >= vol->sb.blocks_count) {
        return EXT2_CORE_IO;
    }
    rel = phys - vol->sb.first_data_block;
    g = rel / vol->sb.blocks_per_group;
    bit = rel % vol->sb.blocks_per_group;
    r = ext2_vol_read_block(vol, vol->bgds[g].block_bitmap, vol->blk2);
    if (r != EXT2_CORE_OK || !e2c_bget(vol->blk2, bit)) {
        return r;
    }
    e2c_bclr(vol->blk2, bit);
    r = ext2_vol_write_block(vol, vol->bgds[g].block_bitmap, vol->blk2, false);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    ++vol->bgds[g].free_blocks_count;
    r = ext2_vol_write_bgd(vol, g);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    ++vol->sb.free_blocks_count;
    vol->sb_dirty = true;
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_alloc_inode(
    struct ext2_vol *vol, uint32_t pref_group, bool is_dir, uint32_t *ino_out
)
{
    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (vol->sb.free_inodes_count == 0U) {
        return EXT2_CORE_NOSPC;
    }
    for (uint32_t step = 0U; step < vol->sb.group_count; ++step) {
        uint32_t g = (pref_group + step) % vol->sb.group_count;
        uint32_t start_bit = (g == 0U && vol->sb.first_ino > 1U) ? (vol->sb.first_ino - 1U) : 0U;
        uint32_t bit = 0U;
        enum ext2_core_err r;

        if (vol->bgds[g].free_inodes_count == 0U) {
            continue;
        }
        r = ext2_vol_read_block(vol, vol->bgds[g].inode_bitmap, vol->blk2);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (!e2c_find_free_bit(vol->blk2, start_bit, vol->sb.inodes_per_group, &bit)) {
            continue;
        }
        {
            uint32_t ino = g * vol->sb.inodes_per_group + bit + 1U;

            if (ino > vol->sb.inodes_count) {
                continue;
            }
            e2c_bset(vol->blk2, bit);
            r = ext2_vol_write_block(vol, vol->bgds[g].inode_bitmap, vol->blk2, false);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            --vol->bgds[g].free_inodes_count;
            if (is_dir) {
                ++vol->bgds[g].used_dirs_count;
            }
            r = ext2_vol_write_bgd(vol, g);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            --vol->sb.free_inodes_count;
            vol->sb_dirty = true;
            *ino_out = ino;
            return EXT2_CORE_OK;
        }
    }
    return EXT2_CORE_NOSPC;
}

enum ext2_core_err ext2_vol_free_inode_bitmap(struct ext2_vol *vol, uint32_t ino, bool was_dir)
{
    uint32_t g;
    uint32_t bit;
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (ino < EXT2_GOOD_OLD_FIRST_INO || ino > vol->sb.inodes_count) {
        return EXT2_CORE_IO;
    }
    g = (ino - 1U) / vol->sb.inodes_per_group;
    bit = (ino - 1U) % vol->sb.inodes_per_group;
    r = ext2_vol_read_block(vol, vol->bgds[g].inode_bitmap, vol->blk2);
    if (r != EXT2_CORE_OK || !e2c_bget(vol->blk2, bit)) {
        return r;
    }
    e2c_bclr(vol->blk2, bit);
    r = ext2_vol_write_block(vol, vol->bgds[g].inode_bitmap, vol->blk2, false);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    ++vol->bgds[g].free_inodes_count;
    if (was_dir && vol->bgds[g].used_dirs_count > 0U) {
        --vol->bgds[g].used_dirs_count;
    }
    r = ext2_vol_write_bgd(vol, g);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    ++vol->sb.free_inodes_count;
    vol->sb_dirty = true;
    return EXT2_CORE_OK;
}

/* Unified direct + single/double/triple indirect bmap with full failure rollback. */
static enum ext2_core_err e2c_bmap_step(
    struct ext2_vol *vol, struct ext2_inode *in, uint32_t *ptr_slot,
    uint32_t pref_group, bool allocate, const uint8_t *init_data,
    bool *in_dirty, bool *alloc_out
)
{
    uint32_t sec_per_blk = vol->sb.block_size / EXT2_CORE_SECTOR_SIZE;
    uint32_t nb = 0U;
    enum ext2_core_err r;

    if (alloc_out != NULL) {
        *alloc_out = false;
    }
    if (*ptr_slot != 0U || !allocate) {
        return EXT2_CORE_OK;
    }
    r = ext2_vol_alloc_block(vol, pref_group, init_data, &nb);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    *ptr_slot = nb;
    in->blocks_512 += sec_per_blk;
    *in_dirty = true;
    if (alloc_out != NULL) {
        *alloc_out = true;
    }
    return EXT2_CORE_OK;
}

static enum ext2_core_err e2c_bmap_level(
    struct ext2_vol *vol, struct ext2_inode *in, uint32_t parent_blk, uint32_t entry_idx,
    uint32_t pref_group, bool allocate, const uint8_t *init_data,
    uint32_t *child_out, bool *in_dirty, bool *alloc_out
)
{
    uint32_t sec_per_blk = vol->sb.block_size / EXT2_CORE_SECTOR_SIZE;
    enum ext2_core_err r = ext2_vol_read_block(vol, parent_blk, vol->blk1);
    uint32_t child;

    if (alloc_out != NULL) {
        *alloc_out = false;
    }
    if (r != EXT2_CORE_OK) {
        return r;
    }
    child = e2c_r32(vol->blk1 + entry_idx * 4U);
    if (child == 0U && allocate) {
        r = ext2_vol_alloc_block(vol, pref_group, init_data, &child);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        r = ext2_vol_read_block(vol, parent_blk, vol->blk1);
        if (r != EXT2_CORE_OK) {
            (void)ext2_vol_free_block(vol, child);
            return r;
        }
        e2c_w32(vol->blk1 + entry_idx * 4U, child);
        r = ext2_vol_write_block(vol, parent_blk, vol->blk1, false);
        if (r != EXT2_CORE_OK) {
            (void)ext2_vol_free_block(vol, child);
            return r;
        }
        in->blocks_512 += sec_per_blk;
        *in_dirty = true;
        if (alloc_out != NULL) {
            *alloc_out = true;
        }
    }
    *child_out = child;
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_bmap_ex(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint32_t logical,
    bool allocate, const uint8_t *leaf_init_data,
    uint32_t *phys_out, bool *in_dirty, bool *leaf_alloc_out
)
{
    uint32_t ppb = vol->sb.block_size / 4U;
    uint32_t sec_per_blk = vol->sb.block_size / EXT2_CORE_SECTOR_SIZE;
    uint32_t pref_g = (ino > 0U && ino <= vol->sb.inodes_count)
        ? ((ino - 1U) / vol->sb.inodes_per_group) : 0U;
    uint64_t ppb2 = (uint64_t)ppb * (uint64_t)ppb;
    uint64_t ppb3 = ppb2 * (uint64_t)ppb;
    uint32_t root_slot;
    uint32_t idxs[3];
    uint32_t depth;
    uint32_t blks[3] = { 0U, 0U, 0U };
    bool is_new[3] = { false, false, false };
    bool prev_dirty = *in_dirty;
    enum ext2_core_err r;

    *phys_out = 0U;
    if (leaf_alloc_out != NULL) {
        *leaf_alloc_out = false;
    }
    if (logical < EXT2_NDIR_BLOCKS) {
        r = e2c_bmap_step(
            vol, in, &in->block[logical], pref_g, allocate, leaf_init_data,
            in_dirty, leaf_alloc_out
        );
        if (r == EXT2_CORE_OK) {
            *phys_out = in->block[logical];
        }
        return r;
    }
    logical -= EXT2_NDIR_BLOCKS;
    if (logical < ppb) {
        root_slot = EXT2_IND_BLOCK;
        depth = 1U;
        idxs[0] = logical;
    } else if ((uint64_t)(logical - ppb) < ppb2) {
        uint32_t rem = logical - ppb;

        root_slot = EXT2_DIND_BLOCK;
        depth = 2U;
        idxs[0] = rem / ppb;
        idxs[1] = rem % ppb;
    } else if ((uint64_t)(logical - ppb) - ppb2 < ppb3) {
        uint64_t rem = (uint64_t)(logical - ppb) - ppb2;
        uint32_t rem2 = (uint32_t)(rem % ppb2);

        root_slot = EXT2_TIND_BLOCK;
        depth = 3U;
        idxs[0] = (uint32_t)(rem / ppb2);
        idxs[1] = rem2 / ppb;
        idxs[2] = rem2 % ppb;
    } else {
        return EXT2_CORE_RANGE;
    }

    r = e2c_bmap_step(vol, in, &in->block[root_slot], pref_g, allocate, NULL, in_dirty, &is_new[0]);
    if (r != EXT2_CORE_OK || in->block[root_slot] == 0U) {
        return r;
    }
    blks[0] = in->block[root_slot];

    for (uint32_t lv = 0U; lv < depth; ++lv) {
        bool is_leaf = (lv + 1U == depth);
        uint32_t child = 0U;
        bool child_new = false;

        r = e2c_bmap_level(
            vol, in, blks[lv], idxs[lv], pref_g, allocate,
            is_leaf ? leaf_init_data : NULL,
            &child, in_dirty, is_leaf ? leaf_alloc_out : &child_new
        );
        if (r != EXT2_CORE_OK) {
            bool rolled = false;

            for (int k = (int)lv; k >= 0; --k) {
                if (!is_new[k]) {
                    continue;
                }
                rolled = true;
                if (k > 0 && !is_new[k - 1]) {
                    if (ext2_vol_read_block(vol, blks[k - 1], vol->blk1) == EXT2_CORE_OK) {
                        e2c_w32(vol->blk1 + idxs[k - 1] * 4U, 0U);
                        (void)ext2_vol_write_block(vol, blks[k - 1], vol->blk1, false);
                    }
                }
                (void)ext2_vol_free_block(vol, blks[k]);
                in->blocks_512 -= sec_per_blk;
                if (k == 0) {
                    in->block[root_slot] = 0U;
                }
            }
            if (rolled) {
                *in_dirty = prev_dirty;
            }
            return r;
        }
        if (is_leaf) {
            *phys_out = child;
            return EXT2_CORE_OK;
        }
        if (child == 0U) {
            return EXT2_CORE_OK;
        }
        blks[lv + 1U] = child;
        is_new[lv + 1U] = child_new;
    }
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_bmap(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint32_t logical,
    bool allocate, uint32_t *phys_out, bool *in_dirty
)
{
    return ext2_vol_bmap_ex(vol, ino, in, logical, allocate, NULL, phys_out, in_dirty, NULL);
}

enum ext2_core_err ext2_vol_read_data(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in,
    uint64_t offset, uint8_t *dst, size_t len, size_t *out_len
)
{
    uint32_t bs = vol->sb.block_size;
    size_t done = 0U;

    if (offset >= in->size || len == 0U) {
        *out_len = 0U;
        return EXT2_CORE_OK;
    }
    if (len > in->size - offset) {
        len = (size_t)(in->size - offset);
    }
    while (done < len) {
        uint64_t pos = offset + done;
        uint64_t lb64 = pos / bs;
        uint32_t lb;

        if (lb64 > UINT32_MAX) {
            return EXT2_CORE_RANGE;
        }
        lb = (uint32_t)lb64;
        uint32_t boff = (uint32_t)(pos % bs);
        size_t take = bs - boff;
        uint32_t pb = 0U;
        bool dummy = false;
        enum ext2_core_err r;

        if (take > len - done) {
            take = len - done;
        }
        r = ext2_vol_bmap(vol, ino, in, lb, false, &pb, &dummy);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (pb == 0U) {
            e2c_zero(dst + done, take);
        } else {
            r = ext2_vol_read_block(vol, pb, vol->blk0);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            e2c_copy(dst + done, vol->blk0 + boff, take);
        }
        done += take;
    }
    *out_len = done;
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_write_data(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in,
    uint64_t offset, const uint8_t *src, size_t len, bool *in_dirty, size_t *written_out
)
{
    uint32_t bs = vol->sb.block_size;
    size_t done = 0U;

    if (written_out != NULL) {
        *written_out = 0U;
    }
    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    while (done < len) {
        uint64_t pos = offset + done;
        uint64_t lb64 = pos / bs;
        uint32_t lb;

        if (lb64 > UINT32_MAX) {
            return EXT2_CORE_RANGE;
        }
        lb = (uint32_t)lb64;
        uint32_t boff = (uint32_t)(pos % bs);
        size_t take = bs - boff;
        uint32_t pb = 0U;
        bool leaf_new = false;
        enum ext2_core_err r;

        if (take > len - done) {
            take = len - done;
        }
        if (boff == 0U && take == bs) {
            r = ext2_vol_bmap_ex(vol, ino, in, lb, true, src + done, &pb, in_dirty, &leaf_new);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            if (!leaf_new) {
                r = ext2_vol_write_block(vol, pb, src + done, false);
                if (r != EXT2_CORE_OK) {
                    return r;
                }
            }
        } else {
            r = ext2_vol_bmap_ex(vol, ino, in, lb, true, NULL, &pb, in_dirty, &leaf_new);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            if (leaf_new) {
                e2c_zero(vol->blk0, bs);
            } else {
                r = ext2_vol_read_block(vol, pb, vol->blk0);
                if (r != EXT2_CORE_OK) {
                    return r;
                }
            }
            e2c_copy(vol->blk0 + boff, src + done, take);
            r = ext2_vol_write_block(vol, pb, vol->blk0, false);
            if (r != EXT2_CORE_OK) {
                return r;
            }
        }
        done += take;
        if (written_out != NULL) {
            *written_out = done;
        }
    }
    return EXT2_CORE_OK;
}

static enum ext2_core_err e2c_free_indirect_tree(
    struct ext2_vol *vol, struct ext2_inode *in,
    uint32_t blk, uint32_t depth, uint64_t first_keep, bool *empty_out
)
{
    uint32_t bs = vol->sb.block_size;
    uint32_t ppb = bs / 4U;
    uint32_t sec_per_blk = bs / EXT2_CORE_SECTOR_SIZE;
    bool all_zero = true;
    bool modified = false;
    enum ext2_core_err r;

    if (blk == 0U) {
        *empty_out = true;
        return EXT2_CORE_OK;
    }
    if (depth == 1U) {
        bool batch_valid = false;
        uint32_t batch_group = 0U;

        r = ext2_vol_read_block(vol, blk, vol->ind_free);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        for (uint32_t i = 0U; i < ppb; ++i) {
            uint32_t child = e2c_r32(vol->ind_free + i * 4U);

            if (child == 0U) {
                continue;
            }
            if (i < first_keep) {
                all_zero = false;
                continue;
            }
            if (child < vol->sb.first_data_block || child >= vol->sb.blocks_count) {
                r = EXT2_CORE_IO;
                break;
            }
            {
                uint32_t rel = child - vol->sb.first_data_block;
                uint32_t g = rel / vol->sb.blocks_per_group;
                uint32_t bit = rel % vol->sb.blocks_per_group;

                if (!batch_valid || g != batch_group) {
                    if (batch_valid) {
                        r = ext2_vol_write_block(vol, vol->bgds[batch_group].block_bitmap, vol->blk2, false);
                        if (r == EXT2_CORE_OK) {
                            r = ext2_vol_write_bgd(vol, batch_group);
                        }
                        if (r != EXT2_CORE_OK) {
                            batch_valid = false;
                            break;
                        }
                    }
                    r = ext2_vol_read_block(vol, vol->bgds[g].block_bitmap, vol->blk2);
                    if (r != EXT2_CORE_OK) {
                        batch_valid = false;
                        break;
                    }
                    batch_group = g;
                    batch_valid = true;
                }
                if (e2c_bget(vol->blk2, bit)) {
                    e2c_bclr(vol->blk2, bit);
                    ++vol->bgds[g].free_blocks_count;
                    ++vol->sb.free_blocks_count;
                    vol->sb_dirty = true;
                }
                if (in->blocks_512 >= sec_per_blk) {
                    in->blocks_512 -= sec_per_blk;
                }
                e2c_w32(vol->ind_free + i * 4U, 0U);
                modified = true;
            }
        }
        if (batch_valid) {
            enum ext2_core_err fr = ext2_vol_write_block(
                vol, vol->bgds[batch_group].block_bitmap, vol->blk2, false
            );

            if (fr == EXT2_CORE_OK) {
                fr = ext2_vol_write_bgd(vol, batch_group);
            }
            if (r == EXT2_CORE_OK) {
                r = fr;
            }
        }
        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (all_zero) {
            r = ext2_vol_free_block(vol, blk);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            if (in->blocks_512 >= sec_per_blk) {
                in->blocks_512 -= sec_per_blk;
            }
            *empty_out = true;
            return EXT2_CORE_OK;
        }
        if (modified) {
            r = ext2_vol_write_block(vol, blk, vol->ind_free, false);
            if (r != EXT2_CORE_OK) {
                return r;
            }
        }
        *empty_out = false;
        return EXT2_CORE_OK;
    }
    /* Depth 2 (dind) or 3 (tind): re-read parent per entry to keep stack flat. */
    {
        uint64_t span = (depth == 2U) ? (uint64_t)ppb : ((uint64_t)ppb * (uint64_t)ppb);

        for (uint32_t i = 0U; i < ppb; ++i) {
            uint32_t child;
            uint64_t child_start = (uint64_t)i * span;
            uint64_t child_end = child_start + span;
            uint64_t sub_keep;
            bool sub_empty = false;

            r = ext2_vol_read_block(vol, blk, vol->blk1);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            child = e2c_r32(vol->blk1 + i * 4U);
            if (child == 0U) {
                continue;
            }
            if (child_end <= first_keep) {
                all_zero = false;
                continue;
            }
            sub_keep = (first_keep > child_start) ? (first_keep - child_start) : 0U;
            r = e2c_free_indirect_tree(vol, in, child, depth - 1U, sub_keep, &sub_empty);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            if (sub_empty) {
                r = ext2_vol_read_block(vol, blk, vol->blk1);
                if (r != EXT2_CORE_OK) {
                    return r;
                }
                e2c_w32(vol->blk1 + i * 4U, 0U);
                r = ext2_vol_write_block(vol, blk, vol->blk1, false);
                if (r != EXT2_CORE_OK) {
                    return r;
                }
            } else {
                all_zero = false;
            }
        }
        if (all_zero) {
            r = ext2_vol_free_block(vol, blk);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            if (in->blocks_512 >= sec_per_blk) {
                in->blocks_512 -= sec_per_blk;
            }
            *empty_out = true;
            return EXT2_CORE_OK;
        }
        *empty_out = false;
        return EXT2_CORE_OK;
    }
}

enum ext2_core_err ext2_vol_truncate_blocks(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint64_t new_size
)
{
    uint32_t bs = vol->sb.block_size;
    uint32_t ppb = bs / 4U;
    uint32_t sec_per_blk = bs / EXT2_CORE_SECTOR_SIZE;
    uint64_t keep_blocks64;
    uint32_t keep_blocks;
    uint64_t ind_starts[3] = {
        EXT2_NDIR_BLOCKS,
        (uint64_t)EXT2_NDIR_BLOCKS + ppb,
        (uint64_t)EXT2_NDIR_BLOCKS + ppb + (uint64_t)ppb * ppb,
    };
    uint64_t ind_spans[3] = {
        ppb,
        (uint64_t)ppb * ppb,
        (uint64_t)ppb * ppb * ppb,
    };
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (new_size > UINT64_MAX - (bs - 1U)) {
        return EXT2_CORE_RANGE;
    }
    keep_blocks64 = (new_size + bs - 1U) / bs;
    if (keep_blocks64 > UINT32_MAX) {
        return EXT2_CORE_RANGE;
    }
    keep_blocks = (uint32_t)keep_blocks64;
    if (new_size < in->size && (new_size % bs) != 0U) {
        uint32_t pb = 0U;
        bool dummy = false;

        r = ext2_vol_bmap(vol, ino, in, (uint32_t)(new_size / bs), false, &pb, &dummy);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (pb != 0U) {
            uint32_t tail_off = (uint32_t)(new_size % bs);

            r = ext2_vol_read_block(vol, pb, vol->blk0);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            e2c_zero(vol->blk0 + tail_off, bs - tail_off);
            r = ext2_vol_write_block(vol, pb, vol->blk0, false);
            if (r != EXT2_CORE_OK) {
                return r;
            }
        }
    }
    for (uint32_t i = keep_blocks; i < EXT2_NDIR_BLOCKS; ++i) {
        if (in->block[i] != 0U) {
            r = ext2_vol_free_block(vol, in->block[i]);
            if (r != EXT2_CORE_OK) {
                return r;
            }
            in->block[i] = 0U;
            if (in->blocks_512 >= sec_per_blk) {
                in->blocks_512 -= sec_per_blk;
            }
        }
    }
    for (uint32_t lv = 0U; lv < 3U; ++lv) {
        uint32_t slot = EXT2_IND_BLOCK + lv;
        uint64_t sub;
        bool empty = false;

        if (in->block[slot] == 0U) {
            continue;
        }
        sub = (uint64_t)keep_blocks > ind_starts[lv]
            ? ((uint64_t)keep_blocks - ind_starts[lv]) : 0U;
        if (sub >= ind_spans[lv]) {
            continue;
        }
        r = e2c_free_indirect_tree(vol, in, in->block[slot], lv + 1U, sub, &empty);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (empty) {
            in->block[slot] = 0U;
        }
    }
    in->size = new_size;
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_reclaim_inode(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint32_t dtime_sec
)
{
    bool was_dir = (in->mode & UINT16_C(0xf000)) == UINT16_C(0x4000);
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    if (!ext2_vol_is_fast_symlink(in)) {
        r = ext2_vol_truncate_blocks(vol, ino, in, 0U);
        if (r != EXT2_CORE_OK) {
            return r;
        }
    } else {
        e2c_zero(in->block, sizeof(in->block));
        in->size = 0U;
    }
    in->links_count = 0U;
    in->dtime = dtime_sec;
    in->blocks_512 = 0U;
    in->mode = 0U;
    r = ext2_vol_write_inode(vol, ino, in);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    return ext2_vol_free_inode_bitmap(vol, ino, was_dir);
}

enum ext2_core_err ext2_vol_dir_find(
    struct ext2_vol *vol, uint32_t dir_ino, struct ext2_inode *dir_in,
    const char *name, size_t nlen, struct ext2_dir_loc *loc_out
)
{
    uint32_t bs = vol->sb.block_size;
    uint64_t capped = dir_in->size > EXT2_CORE_DIR_SIZE_MAX ? EXT2_CORE_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped / bs);

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum ext2_core_err r = ext2_vol_bmap(vol, dir_ino, dir_in, lb, false, &pb, &dirty);
        uint32_t off = 0U;
        uint32_t prev_off = 0U;
        bool has_prev = false;

        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = ext2_vol_read_block(vol, pb, vol->blk0);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        while (off + 8U <= bs) {
            uint32_t de_ino = e2c_r32(vol->blk0 + off);
            uint16_t rec_len = e2c_r16(vol->blk0 + off + 4U);
            uint8_t d_nlen = vol->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return EXT2_CORE_CORRUPT;
            }
            if (de_ino != 0U && d_nlen == nlen && 8U + (uint32_t)d_nlen <= rec_len) {
                bool match = true;

                for (size_t i = 0U; i < nlen; ++i) {
                    if (vol->blk0[off + 8U + i] != (uint8_t)name[i]) {
                        match = false;
                        break;
                    }
                }
                if (match) {
                    if (loc_out != NULL) {
                        loc_out->ino = de_ino;
                        loc_out->phys_blk = pb;
                        loc_out->off = off;
                        loc_out->prev_off = prev_off;
                        loc_out->has_prev = has_prev;
                    }
                    return EXT2_CORE_OK;
                }
            }
            prev_off = off;
            has_prev = true;
            off += rec_len;
        }
    }
    return EXT2_CORE_NOENT;
}

enum ext2_core_err ext2_vol_dir_is_empty(
    struct ext2_vol *vol, uint32_t dir_ino, struct ext2_inode *dir_in, bool *empty_out
)
{
    uint32_t bs = vol->sb.block_size;
    uint64_t capped = dir_in->size > EXT2_CORE_DIR_SIZE_MAX ? EXT2_CORE_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped / bs);

    *empty_out = true;
    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum ext2_core_err r = ext2_vol_bmap(vol, dir_ino, dir_in, lb, false, &pb, &dirty);
        uint32_t off = 0U;

        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = ext2_vol_read_block(vol, pb, vol->blk0);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        while (off + 8U <= bs) {
            uint32_t de_ino = e2c_r32(vol->blk0 + off);
            uint16_t rec_len = e2c_r16(vol->blk0 + off + 4U);
            uint8_t d_nlen = vol->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return EXT2_CORE_CORRUPT;
            }
            if (de_ino != 0U && 8U + (uint32_t)d_nlen <= rec_len) {
                const uint8_t *dn = vol->blk0 + off + 8U;
                bool is_dot = (d_nlen == 1U && dn[0] == (uint8_t)'.')
                    || (d_nlen == 2U && dn[0] == (uint8_t)'.' && dn[1] == (uint8_t)'.');

                if (!is_dot) {
                    *empty_out = false;
                    return EXT2_CORE_OK;
                }
            }
            off += rec_len;
        }
    }
    return EXT2_CORE_OK;
}

enum ext2_core_err ext2_vol_dir_add(
    struct ext2_vol *vol, uint32_t dir_ino, struct ext2_inode *dir_in,
    uint32_t child_ino, uint16_t child_mode, const char *name, size_t nlen
)
{
    uint32_t bs = vol->sb.block_size;
    uint64_t capped = dir_in->size > EXT2_CORE_DIR_SIZE_MAX ? EXT2_CORE_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped / bs);
    uint16_t need = ext2_dirent_min_rec_len((uint8_t)nlen);
    uint8_t ft = (vol->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
        ? ext2_mode_to_ft(child_mode) : EXT2_FT_UNKNOWN;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    dir_in->flags &= ~UINT32_C(0x1000); /* Clear EXT2_INDEX_FL on linear mutation. */

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum ext2_core_err r = ext2_vol_bmap(vol, dir_ino, dir_in, lb, false, &pb, &dirty);
        uint32_t off = 0U;

        if (r != EXT2_CORE_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = ext2_vol_read_block(vol, pb, vol->blk0);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        while (off + 8U <= bs) {
            uint32_t de_ino = e2c_r32(vol->blk0 + off);
            uint16_t rec_len = e2c_r16(vol->blk0 + off + 4U);
            uint8_t d_nlen = vol->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return EXT2_CORE_CORRUPT;
            }
            if (de_ino == 0U && rec_len >= need) {
                e2c_w32(vol->blk0 + off, child_ino);
                e2c_w16(vol->blk0 + off + 4U, rec_len);
                vol->blk0[off + 6U] = (uint8_t)nlen;
                vol->blk0[off + 7U] = ft;
                e2c_copy(vol->blk0 + off + 8U, name, nlen);
                return ext2_vol_write_block(vol, pb, vol->blk0, false);
            }
            if (de_ino != 0U) {
                uint16_t actual = ext2_dirent_min_rec_len(d_nlen);

                if (rec_len >= (uint32_t)actual + (uint32_t)need) {
                    uint32_t noff = off + actual;

                    e2c_w16(vol->blk0 + off + 4U, actual);
                    e2c_w32(vol->blk0 + noff, child_ino);
                    e2c_w16(vol->blk0 + noff + 4U, (uint16_t)(rec_len - actual));
                    vol->blk0[noff + 6U] = (uint8_t)nlen;
                    vol->blk0[noff + 7U] = ft;
                    e2c_copy(vol->blk0 + noff + 8U, name, nlen);
                    return ext2_vol_write_block(vol, pb, vol->blk0, false);
                }
            }
            off += rec_len;
        }
    }
    if (dir_in->size + bs > EXT2_CORE_DIR_SIZE_MAX) {
        return EXT2_CORE_NOSPC;
    }
    {
        uint32_t new_pb = 0U;
        bool idirty = false;
        enum ext2_core_err r = ext2_vol_bmap(vol, dir_ino, dir_in, nblks, true, &new_pb, &idirty);

        if (r != EXT2_CORE_OK) {
            return r;
        }
        e2c_zero(vol->blk0, bs);
        e2c_w32(vol->blk0 + 0U, child_ino);
        e2c_w16(vol->blk0 + 4U, (uint16_t)bs);
        vol->blk0[6U] = (uint8_t)nlen;
        vol->blk0[7U] = ft;
        e2c_copy(vol->blk0 + 8U, name, nlen);
        r = ext2_vol_write_block(vol, new_pb, vol->blk0, false);
        if (r != EXT2_CORE_OK) {
            return r;
        }
        dir_in->size += bs;
        return EXT2_CORE_OK;
    }
}

enum ext2_core_err ext2_vol_dir_remove_loc(struct ext2_vol *vol, const struct ext2_dir_loc *loc)
{
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    r = ext2_vol_read_block(vol, loc->phys_blk, vol->blk0);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    if (loc->has_prev) {
        uint16_t prev_rl = e2c_r16(vol->blk0 + loc->prev_off + 4U);
        uint16_t cur_rl = e2c_r16(vol->blk0 + loc->off + 4U);

        e2c_w16(vol->blk0 + loc->prev_off + 4U, (uint16_t)(prev_rl + cur_rl));
    } else {
        e2c_w32(vol->blk0 + loc->off, 0U);
    }
    return ext2_vol_write_block(vol, loc->phys_blk, vol->blk0, false);
}

enum ext2_core_err ext2_vol_dir_replace_loc(
    struct ext2_vol *vol, const struct ext2_dir_loc *loc, uint32_t new_ino, uint16_t new_mode
)
{
    uint8_t ft = (vol->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
        ? ext2_mode_to_ft(new_mode) : EXT2_FT_UNKNOWN;
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    r = ext2_vol_read_block(vol, loc->phys_blk, vol->blk0);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    e2c_w32(vol->blk0 + loc->off, new_ino);
    vol->blk0[loc->off + 7U] = ft;
    return ext2_vol_write_block(vol, loc->phys_blk, vol->blk0, false);
}

enum ext2_core_err ext2_vol_dir_update_dotdot(
    struct ext2_vol *vol, uint32_t dir_ino, struct ext2_inode *dir_in, uint32_t new_parent
)
{
    struct ext2_dir_loc loc;
    enum ext2_core_err r = ext2_vol_dir_find(vol, dir_ino, dir_in, "..", 2U, &loc);

    if (r != EXT2_CORE_OK) {
        return r == EXT2_CORE_NOENT ? EXT2_CORE_CORRUPT : r;
    }
    r = ext2_vol_read_block(vol, loc.phys_blk, vol->blk0);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    e2c_w32(vol->blk0 + loc.off, new_parent);
    return ext2_vol_write_block(vol, loc.phys_blk, vol->blk0, false);
}

enum ext2_core_err ext2_vol_init_dir(
    struct ext2_vol *vol, uint32_t ino, struct ext2_inode *in, uint32_t parent_ino
)
{
    uint32_t bs = vol->sb.block_size;
    uint32_t pb = 0U;
    bool idirty = false;
    uint8_t ft = (vol->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
        ? EXT2_FT_DIR : EXT2_FT_UNKNOWN;
    enum ext2_core_err r;

    if (vol->readonly) {
        return EXT2_CORE_ROFS;
    }
    r = ext2_vol_bmap(vol, ino, in, 0U, true, &pb, &idirty);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    e2c_zero(vol->blk0, bs);
    e2c_w32(vol->blk0 + 0U, ino);
    e2c_w16(vol->blk0 + 4U, 12U);
    vol->blk0[6U] = 1U;
    vol->blk0[7U] = ft;
    vol->blk0[8U] = (uint8_t)'.';
    e2c_w32(vol->blk0 + 12U, parent_ino);
    e2c_w16(vol->blk0 + 16U, (uint16_t)(bs - 12U));
    vol->blk0[18U] = 2U;
    vol->blk0[19U] = ft;
    vol->blk0[20U] = (uint8_t)'.';
    vol->blk0[21U] = (uint8_t)'.';
    r = ext2_vol_write_block(vol, pb, vol->blk0, false);
    if (r != EXT2_CORE_OK) {
        return r;
    }
    in->size = bs;
    return EXT2_CORE_OK;
}
