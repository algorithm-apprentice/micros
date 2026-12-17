#include "micros/ext2.h"

static void e2_zero(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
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

static bool e2_is_power_of(uint32_t n, uint32_t base)
{
    if (n == 0U) {
        return false;
    }
    while (n > 1U) {
        if ((n % base) != 0U) {
            return false;
        }
        n /= base;
    }
    return true;
}

bool micros_ext2_group_has_super(uint32_t group, bool sparse_super)
{
    if (!sparse_super) {
        return true;
    }
    return group == 0U
        || group == 1U
        || e2_is_power_of(group, 3U)
        || e2_is_power_of(group, 5U)
        || e2_is_power_of(group, 7U);
}

bool micros_ext2_parse_super(
    const uint8_t raw[MICROS_EXT2_SUPER_SIZE],
    uint64_t device_bytes,
    struct micros_ext2_super *out
)
{
    if (raw == NULL || out == NULL) {
        return false;
    }
    e2_zero(out, sizeof(*out));
    if (e2_r16(raw + 56U) != MICROS_EXT2_MAGIC) {
        return false;
    }
    uint32_t log_bs = e2_r32(raw + 24U);
    if (log_bs > 2U) {
        return false;
    }
    uint32_t bs = UINT32_C(1024) << log_bs;
    uint32_t first_data = e2_r32(raw + 20U);
    uint32_t expected_first = (bs == 1024U) ? 1U : 0U;
    uint32_t inodes_cnt = e2_r32(raw + 0U);
    uint32_t blocks_cnt = e2_r32(raw + 4U);
    uint32_t r_blocks = e2_r32(raw + 8U);
    uint32_t free_blks = e2_r32(raw + 12U);
    uint32_t free_inos = e2_r32(raw + 16U);
    uint32_t bpg = e2_r32(raw + 32U);
    uint32_t ipg = e2_r32(raw + 40U);
    uint32_t rev = e2_r32(raw + 76U);

    if (
        first_data != expected_first
        || blocks_cnt <= first_data + 4U
        || (uint64_t)blocks_cnt * (uint64_t)bs > device_bytes
        || bpg == 0U || bpg > bs * 8U
        || ipg == 0U || ipg > bs * 8U
        || inodes_cnt < MICROS_EXT2_GOOD_OLD_FIRST_INO
        || free_blks > blocks_cnt
        || free_inos > inodes_cnt
        || (rev != MICROS_EXT2_GOOD_OLD_REV && rev != MICROS_EXT2_DYNAMIC_REV)
    ) {
        return false;
    }

    uint32_t first_ino = MICROS_EXT2_GOOD_OLD_FIRST_INO;
    uint16_t inode_size = MICROS_EXT2_GOOD_OLD_INODE_SIZE;
    uint32_t f_compat = 0U;
    uint32_t f_incompat = 0U;
    uint32_t f_ro_compat = 0U;

    if (rev == MICROS_EXT2_DYNAMIC_REV) {
        first_ino = e2_r32(raw + 84U);
        inode_size = e2_r16(raw + 88U);
        f_compat = e2_r32(raw + 92U);
        f_incompat = e2_r32(raw + 96U);
        f_ro_compat = e2_r32(raw + 100U);

        if (
            first_ino < MICROS_EXT2_GOOD_OLD_FIRST_INO
            || first_ino > inodes_cnt
            || inode_size < MICROS_EXT2_GOOD_OLD_INODE_SIZE
            || inode_size > bs
            || (inode_size & (inode_size - 1U)) != 0U
        ) {
            return false;
        }
        if ((f_incompat & ~MICROS_EXT2_FEATURE_INCOMPAT_SUPPORTED) != 0U) {
            return false;
        }
    }

    uint64_t groups64 = ((uint64_t)(blocks_cnt - first_data) + (uint64_t)bpg - 1U) / (uint64_t)bpg;
    if (
        groups64 == 0U
        || groups64 > MICROS_EXT2_MAX_GROUPS
        || groups64 * (uint64_t)ipg != (uint64_t)inodes_cnt
    ) {
        return false;
    }
    uint32_t groups = (uint32_t)groups64;
    uint32_t ipb = bs / inode_size;
    if (ipb == 0U || (ipg % ipb) != 0U) {
        return false;
    }

    out->inodes_count = inodes_cnt;
    out->blocks_count = blocks_cnt;
    out->r_blocks_count = r_blocks;
    out->free_blocks_count = free_blks;
    out->free_inodes_count = free_inos;
    out->first_data_block = first_data;
    out->log_block_size = log_bs;
    out->block_size = bs;
    out->blocks_per_group = bpg;
    out->inodes_per_group = ipg;
    out->mtime = e2_r32(raw + 44U);
    out->wtime = e2_r32(raw + 48U);
    out->mnt_count = e2_r16(raw + 52U);
    out->max_mnt_count = e2_r16(raw + 54U);
    out->state = e2_r16(raw + 58U);
    out->errors = e2_r16(raw + 60U);
    out->rev_level = rev;
    out->first_ino = first_ino;
    out->inode_size = inode_size;
    out->feature_compat = f_compat;
    out->feature_incompat = f_incompat;
    out->feature_ro_compat = f_ro_compat;
    out->group_count = groups;
    out->bgdt_first_block = first_data + 1U;
    out->has_unknown_ro_compat =
        (f_ro_compat & ~MICROS_EXT2_FEATURE_RO_COMPAT_SUPPORTED) != 0U;
    return true;
}

void micros_ext2_patch_super(
    uint8_t raw[MICROS_EXT2_SUPER_SIZE],
    const struct micros_ext2_super *sb
)
{
    e2_w32(raw + 12U, sb->free_blocks_count);
    e2_w32(raw + 16U, sb->free_inodes_count);
    e2_w32(raw + 44U, sb->mtime);
    e2_w32(raw + 48U, sb->wtime);
    e2_w16(raw + 52U, sb->mnt_count);
    e2_w16(raw + 58U, sb->state);
}

void micros_ext2_decode_bgd(const uint8_t raw[MICROS_EXT2_BGD_SIZE], struct micros_ext2_bgd *out)
{
    out->block_bitmap = e2_r32(raw + 0U);
    out->inode_bitmap = e2_r32(raw + 4U);
    out->inode_table = e2_r32(raw + 8U);
    out->free_blocks_count = e2_r16(raw + 12U);
    out->free_inodes_count = e2_r16(raw + 14U);
    out->used_dirs_count = e2_r16(raw + 16U);
}

void micros_ext2_encode_bgd(uint8_t raw[MICROS_EXT2_BGD_SIZE], const struct micros_ext2_bgd *bgd)
{
    e2_w32(raw + 0U, bgd->block_bitmap);
    e2_w32(raw + 4U, bgd->inode_bitmap);
    e2_w32(raw + 8U, bgd->inode_table);
    e2_w16(raw + 12U, bgd->free_blocks_count);
    e2_w16(raw + 14U, bgd->free_inodes_count);
    e2_w16(raw + 16U, bgd->used_dirs_count);
}

bool micros_ext2_validate_bgd(
    const struct micros_ext2_super *sb,
    uint32_t group,
    const struct micros_ext2_bgd *bgd
)
{
    if (sb == NULL || bgd == NULL || group >= sb->group_count) {
        return false;
    }
    uint32_t itbl_blocks = (sb->inodes_per_group * (uint32_t)sb->inode_size) / sb->block_size;

    if (
        bgd->block_bitmap < sb->first_data_block
        || bgd->block_bitmap >= sb->blocks_count
        || bgd->inode_bitmap < sb->first_data_block
        || bgd->inode_bitmap >= sb->blocks_count
        || bgd->inode_table < sb->first_data_block
        || bgd->inode_table >= sb->blocks_count
        || itbl_blocks == 0U
        || itbl_blocks > sb->blocks_count - bgd->inode_table
        || bgd->free_blocks_count > sb->blocks_per_group
        || bgd->free_inodes_count > sb->inodes_per_group
    ) {
        return false;
    }
    return true;
}

void micros_ext2_decode_inode(
    const uint8_t *raw,
    uint16_t inode_size,
    struct micros_ext2_inode *out
)
{
    (void)inode_size;
    e2_zero(out, sizeof(*out));
    out->mode = e2_r16(raw + 0U);
    uint16_t uid_lo = e2_r16(raw + 2U);
    uint32_t size_lo = e2_r32(raw + 4U);
    out->atime = e2_r32(raw + 8U);
    out->ctime = e2_r32(raw + 12U);
    out->mtime = e2_r32(raw + 16U);
    out->dtime = e2_r32(raw + 20U);
    uint16_t gid_lo = e2_r16(raw + 24U);
    out->links_count = e2_r16(raw + 26U);
    out->blocks_512 = e2_r32(raw + 28U);
    out->flags = e2_r32(raw + 32U);
    for (size_t i = 0U; i < MICROS_EXT2_N_BLOCKS; ++i) {
        out->block[i] = e2_r32(raw + 40U + i * 4U);
    }
    out->generation = e2_r32(raw + 100U);
    uint32_t size_hi = e2_r32(raw + 108U);
    uint16_t uid_hi = e2_r16(raw + 120U);
    uint16_t gid_hi = e2_r16(raw + 122U);

    out->uid = (uint32_t)uid_lo | ((uint32_t)uid_hi << 16);
    out->gid = (uint32_t)gid_lo | ((uint32_t)gid_hi << 16);
    if ((out->mode & UINT16_C(0xf000)) == UINT16_C(0x8000)) {
        out->size = (uint64_t)size_lo | ((uint64_t)size_hi << 32);
    } else {
        out->size = (uint64_t)size_lo;
    }
}

void micros_ext2_encode_inode(
    uint8_t *raw,
    uint16_t inode_size,
    const struct micros_ext2_inode *in
)
{
    /* Preserve extended bytes [128..inode_size) on existing 256-byte Linux inodes. */
    uint16_t base_clear = inode_size < MICROS_EXT2_GOOD_OLD_INODE_SIZE
        ? inode_size
        : MICROS_EXT2_GOOD_OLD_INODE_SIZE;

    e2_zero(raw, base_clear);
    e2_w16(raw + 0U, in->mode);
    e2_w16(raw + 2U, (uint16_t)(in->uid & 0xffffU));
    e2_w32(raw + 4U, (uint32_t)(in->size & UINT64_C(0xffffffff)));
    e2_w32(raw + 8U, in->atime);
    e2_w32(raw + 12U, in->ctime);
    e2_w32(raw + 16U, in->mtime);
    e2_w32(raw + 20U, in->dtime);
    e2_w16(raw + 24U, (uint16_t)(in->gid & 0xffffU));
    e2_w16(raw + 26U, in->links_count);
    e2_w32(raw + 28U, in->blocks_512);
    e2_w32(raw + 32U, in->flags);
    for (size_t i = 0U; i < MICROS_EXT2_N_BLOCKS; ++i) {
        e2_w32(raw + 40U + i * 4U, in->block[i]);
    }
    e2_w32(raw + 100U, in->generation);
    if ((in->mode & UINT16_C(0xf000)) == UINT16_C(0x8000)) {
        e2_w32(raw + 108U, (uint32_t)(in->size >> 32));
    }
    e2_w16(raw + 120U, (uint16_t)(in->uid >> 16));
    e2_w16(raw + 122U, (uint16_t)(in->gid >> 16));
}

uint16_t micros_ext2_dirent_min_rec_len(uint8_t name_len)
{
    uint16_t raw = (uint16_t)(8U + (uint16_t)name_len);

    return (uint16_t)((raw + 3U) & ~UINT16_C(3));
}

uint8_t micros_ext2_mode_to_ft(uint16_t mode)
{
    switch (mode & UINT16_C(0xf000)) {
    case UINT16_C(0x8000): return MICROS_EXT2_FT_REG_FILE;
    case UINT16_C(0x4000): return MICROS_EXT2_FT_DIR;
    case UINT16_C(0xa000): return MICROS_EXT2_FT_SYMLINK;
    case UINT16_C(0x1000): return MICROS_EXT2_FT_FIFO;
    case UINT16_C(0xc000): return MICROS_EXT2_FT_SOCK;
    case UINT16_C(0x2000): return MICROS_EXT2_FT_CHRDEV;
    case UINT16_C(0x6000): return MICROS_EXT2_FT_BLKDEV;
    default: return MICROS_EXT2_FT_UNKNOWN;
    }
}

static void e2_bm_set(uint8_t *bm, uint32_t bit)
{
    bm[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
}

bool micros_ext2_format(
    uint64_t total_bytes,
    uint32_t block_size,
    const char *label,
    const uint8_t uuid[16],
    uint32_t now_epoch,
    micros_ext2_write_block_fn write_block,
    void *ctx,
    struct micros_ext2_super *sb_out
)
{
    static uint8_t blk_buf[MICROS_EXT2_MAX_BLOCK_SIZE];
    static uint8_t sb_raw[MICROS_EXT2_SUPER_SIZE];
    static uint8_t bgdt_buf[MICROS_EXT2_MAX_GROUPS * MICROS_EXT2_BGD_SIZE];
    struct micros_ext2_bgd bgds[MICROS_EXT2_MAX_GROUPS];

    if (write_block == NULL || total_bytes < MICROS_EXT2_MIN_BYTES) {
        return false;
    }
    if (block_size == 0U) {
        block_size = total_bytes <= UINT64_C(4194304) ? 1024U : 4096U;
    }
    uint32_t log_bs;
    if (block_size == 1024U) {
        log_bs = 0U;
    } else if (block_size == 2048U) {
        log_bs = 1U;
    } else if (block_size == 4096U) {
        log_bs = 2U;
    } else {
        return false;
    }

    uint64_t total_blocks64 = total_bytes / (uint64_t)block_size;
    if (total_blocks64 > UINT32_MAX || total_blocks64 < 64U) {
        return false;
    }
    uint32_t first_data = (block_size == 1024U) ? 1U : 0U;
    uint32_t blocks_cnt = (uint32_t)total_blocks64;
    uint32_t max_bpg = block_size * 8U;
    uint32_t bpg = max_bpg;
    uint64_t groups64 = ((uint64_t)(blocks_cnt - first_data) + (uint64_t)bpg - 1U) / (uint64_t)bpg;
    if (groups64 == 0U || groups64 > MICROS_EXT2_MAX_GROUPS) {
        return false;
    }
    uint32_t groups = (uint32_t)groups64;

    uint32_t g0_blocks = (blocks_cnt - first_data) < bpg ? (blocks_cnt - first_data) : bpg;
    uint32_t ipb = block_size / MICROS_EXT2_GOOD_OLD_INODE_SIZE;
    uint32_t target_ipg = (g0_blocks * (block_size / 1024U)) / 4U;
    if (target_ipg < 64U) {
        target_ipg = 64U;
    }
    if (target_ipg > max_bpg) {
        target_ipg = max_bpg;
    }
    /* Round up to multiple of ipb and 8 */
    uint32_t align_i = ipb > 8U ? ipb : 8U;
    uint32_t ipg = ((target_ipg + align_i - 1U) / align_i) * align_i;
    uint32_t itbl_blocks = ipg / ipb;
    uint32_t bgdt_blocks = (groups * MICROS_EXT2_BGD_SIZE + block_size - 1U) / block_size;

    /* Shrink ipg if metadata would consume > 25% of group 0 */
    while (itbl_blocks > 2U && (1U + bgdt_blocks + 2U + itbl_blocks + 8U) > (g0_blocks / 2U)) {
        ipg = (ipg / 2U / align_i) * align_i;
        if (ipg < align_i || ipg < 16U) {
            ipg = align_i < 16U ? 16U : align_i;
            itbl_blocks = ipg / ipb;
            break;
        }
        itbl_blocks = ipg / ipb;
    }

    /* Drop a tiny tail group if it cannot hold its own metadata */
    if (groups > 1U) {
        uint32_t last_g = groups - 1U;
        uint32_t last_start = first_data + last_g * bpg;
        uint32_t last_len = blocks_cnt - last_start;
        uint32_t last_meta = (micros_ext2_group_has_super(last_g, true) ? (1U + bgdt_blocks) : 0U)
            + 2U + itbl_blocks;
        if (last_len <= last_meta + 4U) {
            blocks_cnt = last_start;
            --groups;
            bgdt_blocks = (groups * MICROS_EXT2_BGD_SIZE + block_size - 1U) / block_size;
        }
    }

    uint32_t total_free_blocks = 0U;
    uint32_t total_free_inodes = 0U;
    uint32_t root_data_block = 0U;

    e2_zero(bgds, sizeof(bgds));
    e2_zero(bgdt_buf, sizeof(bgdt_buf));

    for (uint32_t g = 0U; g < groups; ++g) {
        uint32_t g_start = first_data + g * bpg;
        uint32_t g_len = (g + 1U == groups) ? (blocks_cnt - g_start) : bpg;
        bool has_sb = micros_ext2_group_has_super(g, true);
        uint32_t cursor = g_start + (has_sb ? (1U + bgdt_blocks) : 0U);
        uint32_t bbm = cursor++;
        uint32_t ibm = cursor++;
        uint32_t itbl = cursor;
        cursor += itbl_blocks;

        uint32_t used_in_grp = cursor - g_start;
        if (g == 0U) {
            root_data_block = cursor++;
            ++used_in_grp;
        }
        if (used_in_grp >= g_len) {
            return false;
        }

        bgds[g].block_bitmap = bbm;
        bgds[g].inode_bitmap = ibm;
        bgds[g].inode_table = itbl;
        bgds[g].free_blocks_count = (uint16_t)(g_len - used_in_grp);
        bgds[g].free_inodes_count = (uint16_t)(g == 0U ? (ipg - 10U) : ipg);
        bgds[g].used_dirs_count = (uint16_t)(g == 0U ? 1U : 0U);
        total_free_blocks += bgds[g].free_blocks_count;
        total_free_inodes += bgds[g].free_inodes_count;
        micros_ext2_encode_bgd(bgdt_buf + (size_t)g * MICROS_EXT2_BGD_SIZE, &bgds[g]);
    }

    /* Build canonical 1024-byte superblock */
    e2_zero(sb_raw, sizeof(sb_raw));
    e2_w32(sb_raw + 0U, groups * ipg);
    e2_w32(sb_raw + 4U, blocks_cnt);
    e2_w32(sb_raw + 8U, 0U);
    e2_w32(sb_raw + 12U, total_free_blocks);
    e2_w32(sb_raw + 16U, total_free_inodes);
    e2_w32(sb_raw + 20U, first_data);
    e2_w32(sb_raw + 24U, log_bs);
    e2_w32(sb_raw + 28U, log_bs);
    e2_w32(sb_raw + 32U, bpg);
    e2_w32(sb_raw + 36U, bpg);
    e2_w32(sb_raw + 40U, ipg);
    e2_w32(sb_raw + 44U, 0U);
    e2_w32(sb_raw + 48U, now_epoch);
    e2_w16(sb_raw + 52U, 0U);
    e2_w16(sb_raw + 54U, UINT16_C(0xffff));
    e2_w16(sb_raw + 56U, MICROS_EXT2_MAGIC);
    e2_w16(sb_raw + 58U, MICROS_EXT2_VALID_FS);
    e2_w16(sb_raw + 60U, MICROS_EXT2_ERRORS_CONTINUE);
    e2_w16(sb_raw + 62U, 0U);
    e2_w32(sb_raw + 64U, now_epoch);
    e2_w32(sb_raw + 68U, 0U);
    e2_w32(sb_raw + 72U, 0U); /* Linux */
    e2_w32(sb_raw + 76U, MICROS_EXT2_DYNAMIC_REV);
    e2_w16(sb_raw + 80U, 0U);
    e2_w16(sb_raw + 82U, 0U);
    e2_w32(sb_raw + 84U, MICROS_EXT2_GOOD_OLD_FIRST_INO);
    e2_w16(sb_raw + 88U, MICROS_EXT2_GOOD_OLD_INODE_SIZE);
    e2_w16(sb_raw + 90U, 0U);
    e2_w32(sb_raw + 92U, 0U);
    e2_w32(sb_raw + 96U, MICROS_EXT2_FEATURE_INCOMPAT_FILETYPE);
    e2_w32(sb_raw + 100U, MICROS_EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER);
    if (uuid != NULL) {
        for (size_t i = 0U; i < 16U; ++i) {
            sb_raw[104U + i] = uuid[i];
        }
    } else {
        static const uint8_t k_def_uuid[16] = {
            0x4d, 0x49, 0x43, 0x52, 0x4f, 0x53, 0x45, 0x32,
            0x80, 0x01, 0x20, 0x26, 0x15, 0x03, 0x02, 0x62
        };
        for (size_t i = 0U; i < 16U; ++i) {
            sb_raw[104U + i] = k_def_uuid[i];
        }
    }
    if (label != NULL) {
        for (size_t i = 0U; i < 16U && label[i] != '\0'; ++i) {
            sb_raw[120U + i] = (uint8_t)label[i];
        }
    }

    if (sb_out != NULL) {
        if (!micros_ext2_parse_super(sb_raw, total_bytes, sb_out)) {
            return false;
        }
    }

    /* Zero boot block 0 when block_size == 1024 */
    if (block_size == 1024U) {
        e2_zero(blk_buf, block_size);
        if (!write_block(ctx, 0U, blk_buf, block_size)) {
            return false;
        }
    }

    /* Emit every block group's superblock (if sparse-super), BGDT, bitmaps, and inode table */
    for (uint32_t g = 0U; g < groups; ++g) {
        uint32_t g_start = first_data + g * bpg;
        uint32_t g_len = (g + 1U == groups) ? (blocks_cnt - g_start) : bpg;
        bool has_sb = micros_ext2_group_has_super(g, true);

        if (has_sb) {
            e2_zero(blk_buf, block_size);
            e2_w16(sb_raw + 90U, (uint16_t)g);
            size_t sb_off_in_blk = (g == 0U && block_size > 1024U) ? MICROS_EXT2_SUPER_OFFSET : 0U;
            for (size_t k = 0U; k < MICROS_EXT2_SUPER_SIZE; ++k) {
                blk_buf[sb_off_in_blk + k] = sb_raw[k];
            }
            if (!write_block(ctx, g_start, blk_buf, block_size)) {
                return false;
            }
            for (uint32_t b = 0U; b < bgdt_blocks; ++b) {
                e2_zero(blk_buf, block_size);
                size_t src_off = (size_t)b * block_size;
                size_t total_bgdt = (size_t)groups * MICROS_EXT2_BGD_SIZE;
                size_t copy_n = src_off < total_bgdt ? (total_bgdt - src_off) : 0U;
                if (copy_n > block_size) {
                    copy_n = block_size;
                }
                for (size_t k = 0U; k < copy_n; ++k) {
                    blk_buf[k] = bgdt_buf[src_off + k];
                }
                if (!write_block(ctx, g_start + 1U + b, blk_buf, block_size)) {
                    return false;
                }
            }
        }

        /* Block bitmap: mark used metadata (+ root dir in group 0) and trailing pad bits >= g_len */
        uint32_t used_in_grp = g_len - bgds[g].free_blocks_count;
        e2_zero(blk_buf, block_size);
        for (uint32_t bit = 0U; bit < used_in_grp; ++bit) {
            e2_bm_set(blk_buf, bit);
        }
        for (uint32_t bit = g_len; bit < block_size * 8U; ++bit) {
            e2_bm_set(blk_buf, bit);
        }
        if (!write_block(ctx, bgds[g].block_bitmap, blk_buf, block_size)) {
            return false;
        }

        /* Inode bitmap: mark inodes 1..10 in group 0 and trailing pad bits >= ipg */
        e2_zero(blk_buf, block_size);
        if (g == 0U) {
            for (uint32_t bit = 0U; bit < 10U; ++bit) {
                e2_bm_set(blk_buf, bit);
            }
        }
        for (uint32_t bit = ipg; bit < block_size * 8U; ++bit) {
            e2_bm_set(blk_buf, bit);
        }
        if (!write_block(ctx, bgds[g].inode_bitmap, blk_buf, block_size)) {
            return false;
        }

        /* Inode table: zero all blocks; write root inode 2 in block 0 of group 0 */
        for (uint32_t tb = 0U; tb < itbl_blocks; ++tb) {
            e2_zero(blk_buf, block_size);
            if (g == 0U && tb == 0U) {
                struct micros_ext2_inode root;

                e2_zero(&root, sizeof(root));
                root.mode = UINT16_C(0x41ed); /* S_IFDIR | 0755 */
                root.size = block_size;
                root.atime = now_epoch;
                root.ctime = now_epoch;
                root.mtime = now_epoch;
                root.links_count = 2U;
                root.blocks_512 = block_size / 512U;
                root.block[0] = root_data_block;
                micros_ext2_encode_inode(
                    blk_buf + MICROS_EXT2_GOOD_OLD_INODE_SIZE, /* inode 2 -> index 1 */
                    MICROS_EXT2_GOOD_OLD_INODE_SIZE,
                    &root
                );
            }
            if (!write_block(ctx, bgds[g].inode_table + tb, blk_buf, block_size)) {
                return false;
            }
        }
    }

    /* Root directory data block: "." and ".." */
    e2_zero(blk_buf, block_size);
    /* "." */
    e2_w32(blk_buf + 0U, MICROS_EXT2_ROOT_INO);
    e2_w16(blk_buf + 4U, 12U);
    blk_buf[6U] = 1U;
    blk_buf[7U] = MICROS_EXT2_FT_DIR;
    blk_buf[8U] = (uint8_t)'.';
    /* ".." */
    e2_w32(blk_buf + 12U, MICROS_EXT2_ROOT_INO);
    e2_w16(blk_buf + 16U, (uint16_t)(block_size - 12U));
    blk_buf[18U] = 2U;
    blk_buf[19U] = MICROS_EXT2_FT_DIR;
    blk_buf[20U] = (uint8_t)'.';
    blk_buf[21U] = (uint8_t)'.';
    return write_block(ctx, root_data_block, blk_buf, block_size);
}
