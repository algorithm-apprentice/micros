#include "servers/vfs/vfs_internal.h"

/* Complete user-space Linux ext2 Rev 0/1 backend (ADR-0262).
 * Supports 1024/2048/4096-byte blocks, 128/256-byte inodes, multi-block-group
 * volumes, direct/single/double indirect trees with sparse holes (>64 MiB),
 * fast & slow symlinks, hardlinks, FIFOs/sockets, open-then-unlink reclamation,
 * and full e2fsck -fn consistency.
 * All scratch buffers live in static BSS to keep VFS's 4 KiB service stack small. */

enum {
    VFS_EXT2_FILE_SIZE_MAX = MICROS_MFS_FILE_SIZE_MAX,
    VFS_EXT2_DIR_SIZE_MAX = 256U * 4096U,
};

static uint8_t e2_blk0[MICROS_EXT2_MAX_BLOCK_SIZE];
static uint8_t e2_blk1[MICROS_EXT2_MAX_BLOCK_SIZE];
static uint8_t e2_blk2[MICROS_EXT2_MAX_BLOCK_SIZE];
static uint8_t e2_blk3[MICROS_EXT2_MAX_BLOCK_SIZE];
static uint8_t e2_ind_free_buf[MICROS_EXT2_MAX_BLOCK_SIZE];
static uint8_t e2_sb_buf[MICROS_EXT2_SUPER_SIZE];
static struct micros_ext2_inode e2_ino_main;
static struct micros_ext2_inode e2_ino_aux0;
static struct micros_ext2_inode e2_ino_aux1;
static struct micros_ext2_inode e2_ino_aux2;
static char e2_name_tmp[MICROS_RAMFS_NAME_MAX + 1U];

static uint16_t e2v_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t e2v_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static void e2v_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void e2v_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void e2v_w64(uint8_t *p, uint64_t v)
{
    e2v_w32(p, (uint32_t)v);
    e2v_w32(p + 4U, (uint32_t)(v >> 32));
}

static uint16_t e2v_gen16(const struct micros_ext2_inode *in)
{
    uint16_t g = (uint16_t)(in->generation & 0xffffU);

    return g != 0U ? g : 1U;
}

static uint64_t e2v_make_node(uint8_t mount_id, const struct micros_ext2_inode *in, uint32_t ino)
{
    return MICROS_VFS_TMPFS_NODE_TAG
        | ((uint64_t)(mount_id & 0xfU) << 48)
        | ((uint64_t)e2v_gen16(in) << 32)
        | (uint64_t)ino;
}

static uint32_t e2v_node_ino(uint64_t node)
{
    return (uint32_t)(node & UINT64_C(0xffffffff));
}

static uint16_t e2v_node_gen16(uint64_t node)
{
    return (uint16_t)((node >> 32) & UINT64_C(0xffff));
}

static uint32_t e2v_now_sec(const struct micros_vfs_state *state)
{
    int64_t sec = state->realtime_offset_ns / INT64_C(1000000000);

    if (sec <= 0) {
        return UINT32_C(1700000000);
    }
    return (uint32_t)sec;
}

static bool e2v_mode_supported(uint16_t mode)
{
    uint32_t m = (uint32_t)mode;

    if (vfs_mode_is_symlink(m)) {
        return (m & ~(MICROS_RAMFS_MODE_TYPE_MASK | MICROS_RAMFS_MODE_PERMISSIONS)) == 0U;
    }
    return vfs_mode_is_canonical(m);
}

static uint64_t e2v_effective_size(const struct micros_ext2_inode *in)
{
    uint32_t m = (uint32_t)in->mode;

    if (vfs_mode_is_directory(m) || vfs_mode_is_fifo(m) || vfs_mode_is_socket(m)) {
        return 0U;
    }
    if (in->size > VFS_EXT2_FILE_SIZE_MAX) {
        return VFS_EXT2_FILE_SIZE_MAX;
    }
    return in->size;
}

static void e2v_fail(struct micros_vfs_ramfs_response *resp, enum micros_vfs_result vr)
{
    vfs_zero_bytes(resp, sizeof(*resp));
    resp->failure = vr;
    switch (vr) {
    case MICROS_VFS_RESULT_NOT_FOUND:
        resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
        return;
    case MICROS_VFS_RESULT_EXISTS:
        resp->result = MICROS_RAMFS_RESULT_EXISTS;
        return;
    case MICROS_VFS_RESULT_NOT_DIRECTORY:
        resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return;
    case MICROS_VFS_RESULT_IS_DIRECTORY:
        resp->result = MICROS_RAMFS_RESULT_IS_DIRECTORY;
        return;
    case MICROS_VFS_RESULT_NOT_EMPTY:
        resp->result = MICROS_RAMFS_RESULT_NOT_EMPTY;
        return;
    case MICROS_VFS_RESULT_NO_SPACE:
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return;
    case MICROS_VFS_RESULT_RANGE:
        resp->result = MICROS_RAMFS_RESULT_RANGE;
        return;
    case MICROS_VFS_RESULT_MALFORMED:
        resp->result = MICROS_RAMFS_RESULT_MALFORMED;
        return;
    default:
        resp->result = MICROS_RAMFS_RESULT_STATE;
        return;
    }
}

static struct micros_vfs_ext2_vol *e2v_vol_for_node(struct micros_vfs_state *state, uint64_t node)
{
    if (state == NULL || !vfs_node_is_tmpfs(node)) {
        return NULL;
    }
    uint8_t mid = vfs_tmpfs_node_mount_id(node);

    if (mid == 0U || mid >= MICROS_VFS_MOUNT_CAPACITY
        || state->mounts[mid].kind != MICROS_VFS_MOUNT_KIND_EXT2) {
        return NULL;
    }
    uint8_t slot = state->mounts[mid].tmpfs_slot;

    if (slot >= MICROS_VFS_EXT2_CAPACITY || state->ext2_vols[slot].in_use == 0U) {
        return NULL;
    }
    return &state->ext2_vols[slot];
}

bool vfs_ext2_node_is_valid(const struct micros_vfs_state *state, uint64_t node)
{
    const struct micros_vfs_ext2_vol *vol =
        e2v_vol_for_node((struct micros_vfs_state *)state, node);

    if (vol == NULL) {
        return false;
    }
    uint32_t ino = e2v_node_ino(node);
    uint16_t gen = e2v_node_gen16(node);

    return ino >= MICROS_EXT2_ROOT_INO && ino <= vol->sb.inodes_count && gen != 0U;
}

static bool e2v_node_is_open(const struct micros_vfs_state *state, uint64_t node)
{
    for (size_t i = 0U; i < MICROS_VFS_VNODE_CAPACITY; ++i) {
        if (state->vnodes[i].state == MICROS_VFS_VNODE_ACTIVE
            && state->vnodes[i].node == node
            && state->vnodes[i].local_reference_count > 0U) {
            return true;
        }
    }
    return false;
}

/* ---------- Block, Superblock, BGD, & Inode I/O ---------- */

static enum micros_vfs_result e2v_read_blk(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ext2_vol *vol,
    uint32_t blk,
    uint8_t *out
)
{
    if (blk >= vol->sb.blocks_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t spb = vol->sb.block_size / MICROS_BLK_SECTOR_SIZE;

    return vfs_blk_read_sectors(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot,
        (uint64_t)blk * (uint64_t)spb, spb, out
    );
}

static enum micros_vfs_result e2v_write_blk(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ext2_vol *vol,
    uint32_t blk,
    const uint8_t *in
)
{
    if (vol->readonly != 0U) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    if (blk >= vol->sb.blocks_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t spb = vol->sb.block_size / MICROS_BLK_SECTOR_SIZE;

    return vfs_blk_write_sectors(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot,
        (uint64_t)blk * (uint64_t)spb, spb, in
    );
}

static enum micros_vfs_result e2v_flush_super(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ext2_vol *vol
)
{
    if (vol->readonly != 0U) {
        return MICROS_VFS_RESULT_OK;
    }
    /* Read raw 1024-byte superblock at LBA 2..3 (byte offset 1024), patch mutable fields, write back */
    enum micros_vfs_result r = vfs_blk_read_sectors(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot,
        2U, 2U, e2_sb_buf
    );
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    micros_ext2_patch_super(e2_sb_buf, &vol->sb);
    return vfs_blk_write_sectors(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot,
        2U, 2U, e2_sb_buf
    );
}

static enum micros_vfs_result e2v_read_bgd(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ext2_vol *vol,
    uint32_t group,
    struct micros_ext2_bgd *out
)
{
    if (group >= vol->sb.group_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t per_blk = vol->sb.block_size / MICROS_EXT2_BGD_SIZE;
    uint32_t b = vol->sb.bgdt_first_block + (group / per_blk);
    uint32_t off = (group % per_blk) * MICROS_EXT2_BGD_SIZE;
    enum micros_vfs_result r = e2v_read_blk(state, io, vol, b, e2_blk3);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    micros_ext2_decode_bgd(e2_blk3 + off, out);
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result e2v_write_bgd(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ext2_vol *vol,
    uint32_t group,
    const struct micros_ext2_bgd *bgd
)
{
    if (group >= vol->sb.group_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t per_blk = vol->sb.block_size / MICROS_EXT2_BGD_SIZE;
    uint32_t b = vol->sb.bgdt_first_block + (group / per_blk);
    uint32_t off = (group % per_blk) * MICROS_EXT2_BGD_SIZE;
    enum micros_vfs_result r = e2v_read_blk(state, io, vol, b, e2_blk3);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    micros_ext2_encode_bgd(e2_blk3 + off, bgd);
    return e2v_write_blk(state, io, vol, b, e2_blk3);
}

static enum micros_vfs_result e2v_read_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ext2_vol *vol,
    uint32_t ino,
    struct micros_ext2_inode *out
)
{
    if (ino == 0U || ino > vol->sb.inodes_count) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    uint32_t group = (ino - 1U) / vol->sb.inodes_per_group;
    uint32_t idx = (ino - 1U) % vol->sb.inodes_per_group;
    struct micros_ext2_bgd bgd;
    enum micros_vfs_result r = e2v_read_bgd(state, io, vol, group, &bgd);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    uint32_t ipb = vol->sb.block_size / vol->sb.inode_size;
    uint32_t blk = bgd.inode_table + (idx / ipb);
    uint32_t off = (idx % ipb) * vol->sb.inode_size;

    r = e2v_read_blk(state, io, vol, blk, e2_blk3);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    micros_ext2_decode_inode(e2_blk3 + off, vol->sb.inode_size, out);
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result e2v_write_inode_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ext2_vol *vol,
    uint32_t ino,
    const struct micros_ext2_inode *in,
    bool clear_extra
)
{
    if (ino == 0U || ino > vol->sb.inodes_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t group = (ino - 1U) / vol->sb.inodes_per_group;
    uint32_t idx = (ino - 1U) % vol->sb.inodes_per_group;
    struct micros_ext2_bgd bgd;
    enum micros_vfs_result r = e2v_read_bgd(state, io, vol, group, &bgd);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    uint32_t ipb = vol->sb.block_size / vol->sb.inode_size;
    uint32_t blk = bgd.inode_table + (idx / ipb);
    uint32_t off = (idx % ipb) * vol->sb.inode_size;

    r = e2v_read_blk(state, io, vol, blk, e2_blk3);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (clear_extra && vol->sb.inode_size > MICROS_EXT2_GOOD_OLD_INODE_SIZE) {
        vfs_zero_bytes(
            e2_blk3 + off + MICROS_EXT2_GOOD_OLD_INODE_SIZE,
            vol->sb.inode_size - MICROS_EXT2_GOOD_OLD_INODE_SIZE
        );
    }
    micros_ext2_encode_inode(e2_blk3 + off, vol->sb.inode_size, in);
    return e2v_write_blk(state, io, vol, blk, e2_blk3);
}

static enum micros_vfs_result e2v_write_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ext2_vol *vol,
    uint32_t ino,
    const struct micros_ext2_inode *in
)
{
    return e2v_write_inode_ex(state, io, vol, ino, in, false);
}

static enum micros_vfs_result e2v_resolve_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node,
    struct micros_vfs_ext2_vol **vol_out,
    uint32_t *ino_out,
    struct micros_ext2_inode *in_out
)
{
    struct micros_vfs_ext2_vol *vol = e2v_vol_for_node(state, node);

    if (vol == NULL) {
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
    uint32_t ino = e2v_node_ino(node);
    uint16_t gen = e2v_node_gen16(node);

    if (ino < MICROS_EXT2_ROOT_INO || ino > vol->sb.inodes_count) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    enum micros_vfs_result r = e2v_read_inode(state, io, vol, ino, in_out);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (in_out->mode == 0U || in_out->dtime != 0U || e2v_gen16(in_out) != gen) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    if (!e2v_mode_supported(in_out->mode)) {
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
    *vol_out = vol;
    *ino_out = ino;
    return MICROS_VFS_RESULT_OK;
}

/* ---------- Bitmap Allocation & Freeing ---------- */

static bool e2v_bm_get(const uint8_t *bm, uint32_t bit)
{
    return (bm[bit / 8U] & (uint8_t)(1U << (bit % 8U))) != 0U;
}

static void e2v_bm_set(uint8_t *bm, uint32_t bit)
{
    bm[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
}

static void e2v_bm_clr(uint8_t *bm, uint32_t bit)
{
    bm[bit / 8U] &= (uint8_t)~(1U << (bit % 8U));
}

static enum micros_vfs_result e2v_alloc_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    uint32_t pref_group,
    uint32_t *blk_out
)
{
    if (vol->readonly != 0U) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    if (vol->sb.free_blocks_count == 0U) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    for (uint32_t step = 0U; step < vol->sb.group_count; ++step) {
        uint32_t g = (pref_group + step) % vol->sb.group_count;
        struct micros_ext2_bgd bgd;
        enum micros_vfs_result r = e2v_read_bgd(state, io, vol, g, &bgd);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (bgd.free_blocks_count == 0U) {
            continue;
        }
        uint32_t g_start = vol->sb.first_data_block + g * vol->sb.blocks_per_group;
        uint32_t g_len = (g + 1U == vol->sb.group_count)
            ? (vol->sb.blocks_count - g_start)
            : vol->sb.blocks_per_group;

        r = e2v_read_blk(state, io, vol, bgd.block_bitmap, e2_blk2);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        for (uint32_t bit = 0U; bit < g_len; ++bit) {
            if (!e2v_bm_get(e2_blk2, bit)) {
                uint32_t phys = g_start + bit;

                e2v_bm_set(e2_blk2, bit);
                r = e2v_write_blk(state, io, vol, bgd.block_bitmap, e2_blk2);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
                --bgd.free_blocks_count;
                r = e2v_write_bgd(state, io, vol, g, &bgd);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
                --vol->sb.free_blocks_count;
                vol->sb.wtime = e2v_now_sec(state);

                vfs_zero_bytes(e2_blk2, vol->sb.block_size);
                r = e2v_write_blk(state, io, vol, phys, e2_blk2);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
                *blk_out = phys;
                return MICROS_VFS_RESULT_OK;
            }
        }
    }
    return MICROS_VFS_RESULT_NO_SPACE;
}

static enum micros_vfs_result e2v_free_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    uint32_t phys
)
{
    if (phys < vol->sb.first_data_block || phys >= vol->sb.blocks_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t rel = phys - vol->sb.first_data_block;
    uint32_t g = rel / vol->sb.blocks_per_group;
    uint32_t bit = rel % vol->sb.blocks_per_group;
    struct micros_ext2_bgd bgd;
    enum micros_vfs_result r = e2v_read_bgd(state, io, vol, g, &bgd);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    r = e2v_read_blk(state, io, vol, bgd.block_bitmap, e2_blk2);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (!e2v_bm_get(e2_blk2, bit)) {
        return MICROS_VFS_RESULT_OK;
    }
    e2v_bm_clr(e2_blk2, bit);
    r = e2v_write_blk(state, io, vol, bgd.block_bitmap, e2_blk2);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    ++bgd.free_blocks_count;
    r = e2v_write_bgd(state, io, vol, g, &bgd);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    ++vol->sb.free_blocks_count;
    vol->sb.wtime = e2v_now_sec(state);
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result e2v_alloc_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    bool is_dir,
    uint32_t *ino_out
)
{
    if (vol->readonly != 0U) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    if (vol->sb.free_inodes_count == 0U) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    for (uint32_t g = 0U; g < vol->sb.group_count; ++g) {
        struct micros_ext2_bgd bgd;
        enum micros_vfs_result r = e2v_read_bgd(state, io, vol, g, &bgd);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (bgd.free_inodes_count == 0U) {
            continue;
        }
        r = e2v_read_blk(state, io, vol, bgd.inode_bitmap, e2_blk2);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        uint32_t start_bit = (g == 0U && vol->sb.first_ino > 1U) ? (vol->sb.first_ino - 1U) : 0U;
        for (uint32_t bit = start_bit; bit < vol->sb.inodes_per_group; ++bit) {
            if (!e2v_bm_get(e2_blk2, bit)) {
                uint32_t ino = g * vol->sb.inodes_per_group + bit + 1U;

                e2v_bm_set(e2_blk2, bit);
                r = e2v_write_blk(state, io, vol, bgd.inode_bitmap, e2_blk2);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
                --bgd.free_inodes_count;
                if (is_dir) {
                    ++bgd.used_dirs_count;
                }
                r = e2v_write_bgd(state, io, vol, g, &bgd);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
                --vol->sb.free_inodes_count;
                vol->sb.wtime = e2v_now_sec(state);
                *ino_out = ino;
                return MICROS_VFS_RESULT_OK;
            }
        }
    }
    return MICROS_VFS_RESULT_NO_SPACE;
}

static enum micros_vfs_result e2v_free_inode_bitmap(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    uint32_t ino,
    bool was_dir
)
{
    if (ino < MICROS_EXT2_GOOD_OLD_FIRST_INO || ino > vol->sb.inodes_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t g = (ino - 1U) / vol->sb.inodes_per_group;
    uint32_t bit = (ino - 1U) % vol->sb.inodes_per_group;
    struct micros_ext2_bgd bgd;
    enum micros_vfs_result r = e2v_read_bgd(state, io, vol, g, &bgd);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    r = e2v_read_blk(state, io, vol, bgd.inode_bitmap, e2_blk2);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (e2v_bm_get(e2_blk2, bit)) {
        e2v_bm_clr(e2_blk2, bit);
        r = e2v_write_blk(state, io, vol, bgd.inode_bitmap, e2_blk2);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        ++bgd.free_inodes_count;
        if (was_dir && bgd.used_dirs_count > 0U) {
            --bgd.used_dirs_count;
        }
        r = e2v_write_bgd(state, io, vol, g, &bgd);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        ++vol->sb.free_inodes_count;
        vol->sb.wtime = e2v_now_sec(state);
    }
    return MICROS_VFS_RESULT_OK;
}

/* ---------- Direct / Single / Double Indirect Block Mapping ---------- */

static enum micros_vfs_result e2v_bmap(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    struct micros_ext2_inode *in,
    uint32_t lblock,
    bool alloc,
    uint32_t *phys_out,
    bool *inode_dirty
)
{
    uint32_t bs = vol->sb.block_size;
    uint32_t ppb = bs / 4U;
    uint32_t spb = bs / 512U;
    uint32_t pref_g = 0U;

    *phys_out = 0U;
    /* Direct blocks 0..11 */
    if (lblock < MICROS_EXT2_NDIR_BLOCKS) {
        uint32_t p = in->block[lblock];
        if (p == 0U && alloc) {
            enum micros_vfs_result r = e2v_alloc_block(state, io, vol, pref_g, &p);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            in->block[lblock] = p;
            in->blocks_512 += spb;
            *inode_dirty = true;
        }
        *phys_out = p;
        return MICROS_VFS_RESULT_OK;
    }
    lblock -= MICROS_EXT2_NDIR_BLOCKS;

    /* Single indirect (roll back newly allocated ind block on any downstream failure) */
    if (lblock < ppb) {
        uint32_t ind = in->block[MICROS_EXT2_IND_BLOCK];
        bool alloc_ind = false;
        uint32_t orig_blocks_512 = in->blocks_512;

        if (ind == 0U) {
            if (!alloc) {
                return MICROS_VFS_RESULT_OK;
            }
            enum micros_vfs_result r = e2v_alloc_block(state, io, vol, pref_g, &ind);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            alloc_ind = true;
        }
        enum micros_vfs_result r = e2v_read_blk(state, io, vol, ind, e2_blk1);
        if (r != MICROS_VFS_RESULT_OK) {
            if (alloc_ind) {
                (void)e2v_free_block(state, io, vol, ind);
            }
            return r;
        }
        uint32_t p = e2v_r32(e2_blk1 + lblock * 4U);
        if (p == 0U && alloc) {
            r = e2v_alloc_block(state, io, vol, pref_g, &p);
            if (r != MICROS_VFS_RESULT_OK) {
                if (alloc_ind) {
                    (void)e2v_free_block(state, io, vol, ind);
                }
                return r;
            }
            /* e2v_alloc_block uses e2_blk2, so e2_blk1 stays intact */
            e2v_w32(e2_blk1 + lblock * 4U, p);
            r = e2v_write_blk(state, io, vol, ind, e2_blk1);
            if (r != MICROS_VFS_RESULT_OK) {
                (void)e2v_free_block(state, io, vol, p);
                if (alloc_ind) {
                    (void)e2v_free_block(state, io, vol, ind);
                }
                return r;
            }
            if (alloc_ind) {
                in->block[MICROS_EXT2_IND_BLOCK] = ind;
                in->blocks_512 += spb;
            }
            in->blocks_512 += spb;
            *inode_dirty = true;
        } else if (alloc_ind) {
            /* Unreachable for freshly zeroed ind, but keep invariants closed */
            (void)e2v_free_block(state, io, vol, ind);
            in->blocks_512 = orig_blocks_512;
        }
        *phys_out = p;
        return MICROS_VFS_RESULT_OK;
    }
    lblock -= ppb;

    /* Double indirect (roll back newly allocated dind/ind blocks on any downstream failure) */
    uint64_t dind_span = (uint64_t)ppb * (uint64_t)ppb;
    if ((uint64_t)lblock < dind_span) {
        uint32_t i1 = lblock / ppb;
        uint32_t i2 = lblock % ppb;
        uint32_t dind = in->block[MICROS_EXT2_DIND_BLOCK];
        bool alloc_dind = false;
        bool alloc_ind = false;
        uint32_t ind = 0U;

        if (dind == 0U) {
            if (!alloc) {
                return MICROS_VFS_RESULT_OK;
            }
            enum micros_vfs_result r = e2v_alloc_block(state, io, vol, pref_g, &dind);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            alloc_dind = true;
        }
        enum micros_vfs_result r = e2v_read_blk(state, io, vol, dind, e2_blk1);
        if (r != MICROS_VFS_RESULT_OK) {
            if (alloc_dind) {
                (void)e2v_free_block(state, io, vol, dind);
            }
            return r;
        }
        ind = e2v_r32(e2_blk1 + i1 * 4U);
        if (ind == 0U) {
            if (!alloc) {
                return MICROS_VFS_RESULT_OK;
            }
            r = e2v_alloc_block(state, io, vol, pref_g, &ind);
            if (r != MICROS_VFS_RESULT_OK) {
                if (alloc_dind) {
                    (void)e2v_free_block(state, io, vol, dind);
                }
                return r;
            }
            alloc_ind = true;
        }
        r = e2v_read_blk(state, io, vol, ind, e2_blk1);
        if (r != MICROS_VFS_RESULT_OK) {
            if (alloc_ind) {
                (void)e2v_free_block(state, io, vol, ind);
            }
            if (alloc_dind) {
                (void)e2v_free_block(state, io, vol, dind);
            }
            return r;
        }
        uint32_t p = e2v_r32(e2_blk1 + i2 * 4U);
        if (p == 0U && alloc) {
            r = e2v_alloc_block(state, io, vol, pref_g, &p);
            if (r != MICROS_VFS_RESULT_OK) {
                if (alloc_ind) {
                    (void)e2v_free_block(state, io, vol, ind);
                }
                if (alloc_dind) {
                    (void)e2v_free_block(state, io, vol, dind);
                }
                return r;
            }
            e2v_w32(e2_blk1 + i2 * 4U, p);
            r = e2v_write_blk(state, io, vol, ind, e2_blk1);
            if (r != MICROS_VFS_RESULT_OK) {
                (void)e2v_free_block(state, io, vol, p);
                if (alloc_ind) {
                    (void)e2v_free_block(state, io, vol, ind);
                }
                if (alloc_dind) {
                    (void)e2v_free_block(state, io, vol, dind);
                }
                return r;
            }
            if (alloc_ind) {
                r = e2v_read_blk(state, io, vol, dind, e2_blk1);
                if (r == MICROS_VFS_RESULT_OK) {
                    e2v_w32(e2_blk1 + i1 * 4U, ind);
                    r = e2v_write_blk(state, io, vol, dind, e2_blk1);
                }
                if (r != MICROS_VFS_RESULT_OK) {
                    (void)e2v_free_block(state, io, vol, p);
                    (void)e2v_free_block(state, io, vol, ind);
                    if (alloc_dind) {
                        (void)e2v_free_block(state, io, vol, dind);
                    }
                    return r;
                }
                in->blocks_512 += spb;
            }
            if (alloc_dind) {
                in->block[MICROS_EXT2_DIND_BLOCK] = dind;
                in->blocks_512 += spb;
            }
            in->blocks_512 += spb;
            *inode_dirty = true;
        }
        *phys_out = p;
        return MICROS_VFS_RESULT_OK;
    }
    return MICROS_VFS_RESULT_NO_SPACE;
}

static bool e2v_ptrs_all_zero(const uint8_t *blk, uint32_t bs)
{
    for (uint32_t i = 0U; i < bs; ++i) {
        if (blk[i] != 0U) {
            return false;
        }
    }
    return true;
}

static enum micros_vfs_result e2v_free_indirect_from(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    struct micros_ext2_inode *in,
    uint32_t ind_blk,
    uint32_t start_idx,
    bool *emptied_out
)
{
    uint32_t bs = vol->sb.block_size;
    uint32_t ppb = bs / 4U;
    uint32_t spb = bs / 512U;
    uint8_t *local_ind = e2_ind_free_buf;
    enum micros_vfs_result r = e2v_read_blk(state, io, vol, ind_blk, local_ind);

    *emptied_out = false;
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    bool dirty = false;
    for (uint32_t i = start_idx; i < ppb; ++i) {
        uint32_t p = e2v_r32(local_ind + i * 4U);
        if (p != 0U) {
            (void)e2v_free_block(state, io, vol, p);
            e2v_w32(local_ind + i * 4U, 0U);
            if (in->blocks_512 >= spb) {
                in->blocks_512 -= spb;
            }
            dirty = true;
        }
    }
    if (e2v_ptrs_all_zero(local_ind, bs)) {
        (void)e2v_free_block(state, io, vol, ind_blk);
        if (in->blocks_512 >= spb) {
            in->blocks_512 -= spb;
        }
        *emptied_out = true;
        return MICROS_VFS_RESULT_OK;
    }
    if (dirty) {
        return e2v_write_blk(state, io, vol, ind_blk, local_ind);
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result e2v_free_blocks_from(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    struct micros_ext2_inode *in,
    uint32_t keep_blocks
)
{
    uint32_t bs = vol->sb.block_size;
    uint32_t ppb = bs / 4U;
    uint32_t spb = bs / 512U;

    /* Fast symlink inline data has blocks_512 == 0 -> do NOT treat block[] as block numbers! */
    if (vfs_mode_is_symlink(in->mode) && in->blocks_512 == 0U) {
        return MICROS_VFS_RESULT_OK;
    }

    for (uint32_t i = keep_blocks; i < MICROS_EXT2_NDIR_BLOCKS; ++i) {
        if (in->block[i] != 0U) {
            (void)e2v_free_block(state, io, vol, in->block[i]);
            in->block[i] = 0U;
            if (in->blocks_512 >= spb) {
                in->blocks_512 -= spb;
            }
        }
    }

    /* Single indirect */
    if (in->block[MICROS_EXT2_IND_BLOCK] != 0U && keep_blocks < MICROS_EXT2_NDIR_BLOCKS + ppb) {
        uint32_t start = keep_blocks > MICROS_EXT2_NDIR_BLOCKS
            ? (keep_blocks - MICROS_EXT2_NDIR_BLOCKS) : 0U;
        bool emptied = false;
        enum micros_vfs_result r = e2v_free_indirect_from(
            state, io, vol, in, in->block[MICROS_EXT2_IND_BLOCK], start, &emptied
        );
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (emptied) {
            in->block[MICROS_EXT2_IND_BLOCK] = 0U;
        }
    }

    /* Double indirect */
    uint32_t dbase = MICROS_EXT2_NDIR_BLOCKS + ppb;
    if (in->block[MICROS_EXT2_DIND_BLOCK] != 0U) {
        uint32_t dind = in->block[MICROS_EXT2_DIND_BLOCK];
        uint32_t d_off = keep_blocks > dbase ? (keep_blocks - dbase) : 0U;
        uint32_t start_i1 = d_off / ppb;
        uint32_t start_i2 = d_off % ppb;
        enum micros_vfs_result r = e2v_read_blk(state, io, vol, dind, e2_blk1);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        bool d_dirty = false;
        for (uint32_t i1 = start_i1; i1 < ppb; ++i1) {
            uint32_t ind = e2v_r32(e2_blk1 + i1 * 4U);
            if (ind != 0U) {
                uint32_t sub_start = (i1 == start_i1) ? start_i2 : 0U;
                bool emptied = false;
                /* Save/restore e2_blk1? e2v_free_indirect_from uses stack local_ind + e2_blk2/3, NOT e2_blk1! */
                r = e2v_free_indirect_from(state, io, vol, in, ind, sub_start, &emptied);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
                if (emptied) {
                    e2v_w32(e2_blk1 + i1 * 4U, 0U);
                    d_dirty = true;
                }
            }
        }
        if (e2v_ptrs_all_zero(e2_blk1, bs)) {
            (void)e2v_free_block(state, io, vol, dind);
            in->block[MICROS_EXT2_DIND_BLOCK] = 0U;
            if (in->blocks_512 >= spb) {
                in->blocks_512 -= spb;
            }
        } else if (d_dirty) {
            r = e2v_write_blk(state, io, vol, dind, e2_blk1);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
        }
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result e2v_reclaim_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    uint32_t ino,
    struct micros_ext2_inode *in
)
{
    bool was_dir = vfs_mode_is_directory(in->mode);

    (void)e2v_free_blocks_from(state, io, vol, in, 0U);
    in->size = 0U;
    in->blocks_512 = 0U;
    in->links_count = 0U;
    in->dtime = e2v_now_sec(state);
    vfs_zero_bytes(in->block, sizeof(in->block));
    (void)e2v_write_inode(state, io, vol, ino, in);
    return e2v_free_inode_bitmap(state, io, vol, ino, was_dir);
}

/* ---------- ext2_dir_entry_2 Directory Helpers ---------- */

struct e2v_dir_loc {
    bool found;
    uint32_t child_ino;
    uint32_t phys_blk;
    uint32_t off;
    uint32_t prev_off;
    bool has_prev;
};

static bool e2v_name_eq(const uint8_t *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0U; i < alen; ++i) {
        if (a[i] != (uint8_t)b[i]) {
            return false;
        }
    }
    return true;
}

static enum micros_vfs_result e2v_dir_find(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    struct micros_ext2_inode *dir_in,
    const char *name,
    size_t nlen,
    struct e2v_dir_loc *out
)
{
    uint32_t bs = vol->sb.block_size;
    uint64_t capped_sz = dir_in->size > VFS_EXT2_DIR_SIZE_MAX ? VFS_EXT2_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped_sz / bs);

    vfs_zero_bytes(out, sizeof(*out));
    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum micros_vfs_result r = e2v_bmap(state, io, vol, dir_in, lb, false, &pb, &dirty);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = e2v_read_blk(state, io, vol, pb, e2_blk0);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        uint32_t off = 0U;
        uint32_t prev_off = 0U;
        bool has_prev = false;

        while (off + 8U <= bs) {
            uint32_t de_ino = e2v_r32(e2_blk0 + off);
            uint16_t rec_len = e2v_r16(e2_blk0 + off + 4U);
            uint8_t d_nlen = e2_blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return MICROS_VFS_RESULT_IO;
            }
            if (de_ino != 0U && 8U + (uint32_t)d_nlen <= rec_len
                && e2v_name_eq(e2_blk0 + off + 8U, d_nlen, name, nlen)) {
                out->found = true;
                out->child_ino = de_ino;
                out->phys_blk = pb;
                out->off = off;
                out->prev_off = prev_off;
                out->has_prev = has_prev;
                return MICROS_VFS_RESULT_OK;
            }
            prev_off = off;
            has_prev = true;
            off += rec_len;
        }
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result e2v_dir_is_empty(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    struct micros_ext2_inode *dir_in,
    bool *empty_out
)
{
    uint32_t bs = vol->sb.block_size;
    uint64_t capped_sz = dir_in->size > VFS_EXT2_DIR_SIZE_MAX ? VFS_EXT2_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped_sz / bs);

    *empty_out = true;
    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum micros_vfs_result r = e2v_bmap(state, io, vol, dir_in, lb, false, &pb, &dirty);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = e2v_read_blk(state, io, vol, pb, e2_blk0);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        uint32_t off = 0U;
        while (off + 8U <= bs) {
            uint32_t de_ino = e2v_r32(e2_blk0 + off);
            uint16_t rec_len = e2v_r16(e2_blk0 + off + 4U);
            uint8_t d_nlen = e2_blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return MICROS_VFS_RESULT_IO;
            }
            if (de_ino != 0U && 8U + (uint32_t)d_nlen <= rec_len) {
                const uint8_t *dn = e2_blk0 + off + 8U;
                bool is_dot = (d_nlen == 1U && dn[0] == (uint8_t)'.')
                    || (d_nlen == 2U && dn[0] == (uint8_t)'.' && dn[1] == (uint8_t)'.');
                if (!is_dot) {
                    *empty_out = false;
                    return MICROS_VFS_RESULT_OK;
                }
            }
            off += rec_len;
        }
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result e2v_dir_add(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    uint32_t dir_ino,
    struct micros_ext2_inode *dir_in,
    uint32_t child_ino,
    uint16_t child_mode,
    const char *name,
    size_t nlen
)
{
    uint32_t bs = vol->sb.block_size;
    uint64_t capped_sz = dir_in->size > VFS_EXT2_DIR_SIZE_MAX ? VFS_EXT2_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped_sz / bs);
    uint16_t need = micros_ext2_dirent_min_rec_len((uint8_t)nlen);
    uint8_t ft = (vol->sb.feature_incompat & MICROS_EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
        ? micros_ext2_mode_to_ft(child_mode)
        : MICROS_EXT2_FT_UNKNOWN;

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum micros_vfs_result r = e2v_bmap(state, io, vol, dir_in, lb, false, &pb, &dirty);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = e2v_read_blk(state, io, vol, pb, e2_blk0);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        uint32_t off = 0U;
        while (off + 8U <= bs) {
            uint32_t de_ino = e2v_r32(e2_blk0 + off);
            uint16_t rec_len = e2v_r16(e2_blk0 + off + 4U);
            uint8_t d_nlen = e2_blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return MICROS_VFS_RESULT_IO;
            }
            if (de_ino == 0U && rec_len >= need) {
                e2v_w32(e2_blk0 + off, child_ino);
                e2v_w16(e2_blk0 + off + 4U, rec_len);
                e2_blk0[off + 6U] = (uint8_t)nlen;
                e2_blk0[off + 7U] = ft;
                vfs_copy_bytes(e2_blk0 + off + 8U, name, nlen);
                r = e2v_write_blk(state, io, vol, pb, e2_blk0);
                if (r == MICROS_VFS_RESULT_OK) {
                    uint32_t now = e2v_now_sec(state);
                    dir_in->mtime = now;
                    dir_in->ctime = now;
                    r = e2v_write_inode(state, io, vol, dir_ino, dir_in);
                }
                return r;
            }
            uint16_t actual = de_ino != 0U ? micros_ext2_dirent_min_rec_len(d_nlen) : 0U;
            if (de_ino != 0U && rec_len >= (uint32_t)actual + (uint32_t)need) {
                uint16_t rem = (uint16_t)(rec_len - actual);

                e2v_w16(e2_blk0 + off + 4U, actual);
                uint32_t noff = off + actual;
                e2v_w32(e2_blk0 + noff, child_ino);
                e2v_w16(e2_blk0 + noff + 4U, rem);
                e2_blk0[noff + 6U] = (uint8_t)nlen;
                e2_blk0[noff + 7U] = ft;
                vfs_copy_bytes(e2_blk0 + noff + 8U, name, nlen);
                r = e2v_write_blk(state, io, vol, pb, e2_blk0);
                if (r == MICROS_VFS_RESULT_OK) {
                    uint32_t now = e2v_now_sec(state);
                    dir_in->mtime = now;
                    dir_in->ctime = now;
                    r = e2v_write_inode(state, io, vol, dir_ino, dir_in);
                }
                return r;
            }
            off += rec_len;
        }
    }

    if (dir_in->size + bs > VFS_EXT2_DIR_SIZE_MAX) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    uint32_t new_pb = 0U;
    bool idirty = false;
    enum micros_vfs_result r = e2v_bmap(state, io, vol, dir_in, nblks, true, &new_pb, &idirty);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    vfs_zero_bytes(e2_blk0, bs);
    e2v_w32(e2_blk0 + 0U, child_ino);
    e2v_w16(e2_blk0 + 4U, (uint16_t)bs);
    e2_blk0[6U] = (uint8_t)nlen;
    e2_blk0[7U] = ft;
    vfs_copy_bytes(e2_blk0 + 8U, name, nlen);
    r = e2v_write_blk(state, io, vol, new_pb, e2_blk0);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    dir_in->size += bs;
    uint32_t now = e2v_now_sec(state);
    dir_in->mtime = now;
    dir_in->ctime = now;
    return e2v_write_inode(state, io, vol, dir_ino, dir_in);
}

static enum micros_vfs_result e2v_dir_remove_loc(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    uint32_t dir_ino,
    struct micros_ext2_inode *dir_in,
    const struct e2v_dir_loc *loc
)
{
    enum micros_vfs_result r = e2v_read_blk(state, io, vol, loc->phys_blk, e2_blk0);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (loc->has_prev) {
        uint16_t prev_rl = e2v_r16(e2_blk0 + loc->prev_off + 4U);
        uint16_t cur_rl = e2v_r16(e2_blk0 + loc->off + 4U);
        e2v_w16(e2_blk0 + loc->prev_off + 4U, (uint16_t)(prev_rl + cur_rl));
    } else {
        e2v_w32(e2_blk0 + loc->off, 0U);
    }
    r = e2v_write_blk(state, io, vol, loc->phys_blk, e2_blk0);
    if (r == MICROS_VFS_RESULT_OK) {
        uint32_t now = e2v_now_sec(state);
        dir_in->mtime = now;
        dir_in->ctime = now;
        r = e2v_write_inode(state, io, vol, dir_ino, dir_in);
    }
    return r;
}

static enum micros_vfs_result e2v_check_descendant(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_ext2_vol *vol,
    uint32_t candidate_ino,
    uint32_t ancestor_ino,
    bool *is_desc_out
)
{
    uint32_t cur = candidate_ino;

    *is_desc_out = false;
    for (uint32_t depth = 0U; depth < 64U; ++depth) {
        if (cur == ancestor_ino) {
            *is_desc_out = true;
            return MICROS_VFS_RESULT_OK;
        }
        if (cur == MICROS_EXT2_ROOT_INO) {
            return MICROS_VFS_RESULT_OK;
        }
        enum micros_vfs_result r = e2v_read_inode(state, io, vol, cur, &e2_ino_aux2);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        struct e2v_dir_loc dd;
        r = e2v_dir_find(state, io, vol, &e2_ino_aux2, "..", 2U, &dd);
        if (r != MICROS_VFS_RESULT_OK || !dd.found) {
            return r;
        }
        cur = dd.child_ino;
    }
    return MICROS_VFS_RESULT_IO;
}

/* ---------- Mount / Remount / Unmount / Fsync ---------- */

enum micros_vfs_result vfs_ext2_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t mount_id,
    enum micros_vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
)
{
    uint8_t vslot = MICROS_VFS_EXT2_CAPACITY;

    for (uint8_t i = 0U; i < MICROS_VFS_EXT2_CAPACITY; ++i) {
        if (state->ext2_vols[i].in_use == 0U) {
            vslot = i;
            break;
        }
    }
    if (vslot >= MICROS_VFS_EXT2_CAPACITY) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    uint64_t dev_bytes = vfs_blk_dev_size_bytes_ex(state, dev_kind, dev_slot);
    if (dev_bytes < MICROS_EXT2_MIN_BYTES) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    enum micros_vfs_result r = vfs_blk_read_sectors(
        state, io, dev_kind, dev_slot, 2U, 2U, e2_sb_buf
    );
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    struct micros_ext2_super sb;
    if (!micros_ext2_parse_super(e2_sb_buf, dev_bytes, &sb)) {
        /* Report explicit ENOTSUP for recognized ext2 volumes with unsupported incompat features. */
        if (e2v_r16(e2_sb_buf + 56U) == MICROS_EXT2_MAGIC
            && e2v_r32(e2_sb_buf + 76U) == MICROS_EXT2_DYNAMIC_REV
            && (e2v_r32(e2_sb_buf + 96U) & ~MICROS_EXT2_FEATURE_INCOMPAT_SUPPORTED) != 0U) {
            return MICROS_VFS_RESULT_NOT_SUPPORTED;
        }
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (sb.has_unknown_ro_compat && !readonly) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }

    struct micros_vfs_ext2_vol *vol = &state->ext2_vols[vslot];
    vfs_zero_bytes(vol, sizeof(*vol));
    vol->in_use = 1U;
    vol->readonly = readonly ? 1U : 0U;
    vol->mount_id = mount_id;
    vol->dev_kind = (uint8_t)dev_kind;
    vol->dev_slot = dev_slot;
    vol->generation_counter = 1U;
    vfs_copy_bytes(&vol->sb, &sb, sizeof(vol->sb));

    /* Validate all Block Group Descriptors and root inode BEFORE publishing mount */
    for (uint32_t g = 0U; g < sb.group_count; ++g) {
        struct micros_ext2_bgd bgd;

        r = e2v_read_bgd(state, io, vol, g, &bgd);
        if (r != MICROS_VFS_RESULT_OK || !micros_ext2_validate_bgd(&sb, g, &bgd)) {
            vfs_zero_bytes(vol, sizeof(*vol));
            return r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_MALFORMED;
        }
    }
    r = e2v_read_inode(state, io, vol, MICROS_EXT2_ROOT_INO, &e2_ino_main);
    if (r != MICROS_VFS_RESULT_OK || !vfs_mode_is_directory(e2_ino_main.mode)
        || e2_ino_main.links_count < 2U) {
        vfs_zero_bytes(vol, sizeof(*vol));
        return r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_MALFORMED;
    }
    if (!readonly) {
        uint32_t now = e2v_now_sec(state);
        vol->sb.mtime = now;
        vol->sb.wtime = now;
        ++vol->sb.mnt_count;
        vol->sb.state &= (uint16_t)~MICROS_EXT2_VALID_FS;
        r = e2v_flush_super(state, io, vol);
        if (r != MICROS_VFS_RESULT_OK) {
            vfs_zero_bytes(vol, sizeof(*vol));
            return r;
        }
    }

    vfs_blk_dev_set_mounted_ex(state, dev_kind, dev_slot, true);
    *vol_slot_out = vslot;
    *root_node_out = e2v_make_node(mount_id, &e2_ino_main, MICROS_EXT2_ROOT_INO);
    *root_mode_out = (uint32_t)e2_ino_main.mode;
    *root_owner_out = (uint64_t)e2_ino_main.uid | ((uint64_t)e2_ino_main.gid << 32);
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_ext2_set_readonly(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot,
    bool readonly
)
{
    if (vol_slot >= MICROS_VFS_EXT2_CAPACITY || state->ext2_vols[vol_slot].in_use == 0U) {
        return MICROS_VFS_RESULT_STATE;
    }
    struct micros_vfs_ext2_vol *vol = &state->ext2_vols[vol_slot];

    if ((vol->readonly != 0U) == readonly) {
        return MICROS_VFS_RESULT_OK;
    }
    if (readonly) {
        if ((vol->sb.state & MICROS_EXT2_ERROR_FS) == 0U) {
            vol->sb.state |= MICROS_EXT2_VALID_FS;
        }
        vol->sb.wtime = e2v_now_sec(state);
        enum micros_vfs_result r = e2v_flush_super(state, io, vol);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        r = vfs_blk_sync_dev_ex(
            state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
        );
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        vol->readonly = 1U;
        return MICROS_VFS_RESULT_OK;
    }
    if (vol->sb.has_unknown_ro_compat
        || vfs_blk_dev_is_readonly_ex(
            state, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
        )) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    vol->readonly = 0U;
    vol->sb.state &= (uint16_t)~MICROS_EXT2_VALID_FS;
    vol->sb.wtime = e2v_now_sec(state);
    enum micros_vfs_result r = e2v_flush_super(state, io, vol);
    if (r != MICROS_VFS_RESULT_OK) {
        vol->readonly = 1U;
        return r;
    }
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_ext2_unmount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot
)
{
    if (vol_slot >= MICROS_VFS_EXT2_CAPACITY || state->ext2_vols[vol_slot].in_use == 0U) {
        return MICROS_VFS_RESULT_STATE;
    }
    struct micros_vfs_ext2_vol *vol = &state->ext2_vols[vol_slot];

    if (vol->readonly == 0U) {
        if ((vol->sb.state & MICROS_EXT2_ERROR_FS) == 0U) {
            vol->sb.state |= MICROS_EXT2_VALID_FS;
        }
        vol->sb.wtime = e2v_now_sec(state);
        (void)e2v_flush_super(state, io, vol);
        (void)vfs_blk_sync_dev_ex(
            state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
        );
    }
    vfs_blk_dev_set_mounted_ex(
        state, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot, false
    );
    vfs_zero_bytes(vol, sizeof(*vol));
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_ext2_fsync(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node
)
{
    struct micros_vfs_ext2_vol *vol = e2v_vol_for_node(state, node);

    if (vol == NULL) {
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
    if (vol->readonly == 0U) {
        enum micros_vfs_result r = e2v_flush_super(state, io, vol);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
    }
    return vfs_blk_sync_dev_ex(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
    );
}

/* ---------- Main VFS Backend Call Dispatch ---------- */

enum micros_vfs_backend_status vfs_ext2_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    struct micros_vfs_ext2_vol *vol = NULL;
    uint32_t ino = 0U;
    enum micros_vfs_result r;

    vfs_zero_bytes(resp, sizeof(*resp));
    if (state == NULL || req == NULL || resp == NULL) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }

    switch (req->operation) {
    case MICROS_VFS_RAMFS_LOOKUP: {
        r = e2v_resolve_inode(state, io, req->start, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(e2_ino_main.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *path = (const char *)(req->path != NULL ? req->path : state->client_page);
        size_t plen = req->length;
        if (plen > 0U && path[plen - 1U] == '\0') {
            --plen;
        }
        while (plen > 0U && path[0] == '/') {
            ++path;
            --plen;
        }
        uint32_t cur_ino = ino;
        size_t pos = 0U;
        while (pos < plen) {
            while (pos < plen && path[pos] == '/') {
                ++pos;
            }
            if (pos >= plen) {
                break;
            }
            size_t cs = pos;
            while (pos < plen && path[pos] != '/') {
                ++pos;
            }
            size_t clen = pos - cs;
            if (!vfs_mode_is_directory(e2_ino_main.mode)) {
                e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
                return MICROS_VFS_BACKEND_OK;
            }
            struct e2v_dir_loc loc;
            r = e2v_dir_find(state, io, vol, &e2_ino_main, path + cs, clen, &loc);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!loc.found) {
                e2v_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
                return MICROS_VFS_BACKEND_OK;
            }
            cur_ino = loc.child_ino;
            r = e2v_read_inode(state, io, vol, cur_ino, &e2_ino_main);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (e2_ino_main.mode == 0U || e2_ino_main.dtime != 0U) {
                e2v_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!e2v_mode_supported(e2_ino_main.mode)) {
                e2v_fail(resp, MICROS_VFS_RESULT_NOT_SUPPORTED);
                return MICROS_VFS_BACKEND_OK;
            }
            if (vfs_mode_is_symlink(e2_ino_main.mode)
                && (e2_ino_main.size == 0U || e2_ino_main.size > MICROS_VFS_SYMLINK_MAX)) {
                e2v_fail(resp, MICROS_VFS_RESULT_RANGE);
                return MICROS_VFS_BACKEND_OK;
            }
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = e2v_make_node(vol->mount_id, &e2_ino_main, cur_ino);
        resp->mode = (uint32_t)e2_ino_main.mode;
        resp->file_size = e2v_effective_size(&e2_ino_main);
        resp->position = (uint64_t)e2_ino_main.uid | ((uint64_t)e2_ino_main.gid << 32);
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_CREATE:
    case MICROS_VFS_RAMFS_MKDIR:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK:
    case MICROS_VFS_RAMFS_SYMLINK: {
        bool is_create = req->operation == MICROS_VFS_RAMFS_CREATE;
        bool is_mkdir = req->operation == MICROS_VFS_RAMFS_MKDIR;
        bool is_fifo = req->operation == MICROS_VFS_RAMFS_MKFIFO;
        bool is_sock = req->operation == MICROS_VFS_RAMFS_MKSOCK;
        bool is_sym = req->operation == MICROS_VFS_RAMFS_SYMLINK;

        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(e2_ino_main.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (e2_ino_main.links_count == 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_mkdir && e2_ino_main.links_count == UINT16_MAX) {
            e2v_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
            return MICROS_VFS_BACKEND_OK;
        }
        const uint8_t *pbuf = req->path != NULL
            ? req->path
            : (is_sym ? state->backend_page : state->client_page);
        const char *name = (const char *)pbuf;
        size_t nlen = req->length;
        if (nlen > 0U && name[nlen - 1U] == '\0') {
            --nlen;
        }
        if (nlen == 0U || nlen > MICROS_RAMFS_NAME_MAX) {
            e2v_fail(resp, MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *sym_tgt = NULL;
        size_t sym_len = 0U;
        if (is_sym) {
            if (req->length < 2U || req->count == 0U || req->count > MICROS_VFS_SYMLINK_MAX) {
                e2v_fail(resp, MICROS_VFS_RESULT_RANGE);
                return MICROS_VFS_BACKEND_OK;
            }
            sym_tgt = (const char *)(pbuf + req->length);
            sym_len = req->count;
        }
        struct e2v_dir_loc dup;
        r = e2v_dir_find(state, io, vol, &e2_ino_main, name, nlen, &dup);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (dup.found) {
            e2v_fail(resp, MICROS_VFS_RESULT_EXISTS);
            return MICROS_VFS_BACKEND_OK;
        }

        uint32_t new_ino = 0U;
        r = e2v_alloc_inode(state, io, vol, is_mkdir, &new_ino);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }

        uint32_t now = e2v_now_sec(state);
        uint32_t type_bits = is_mkdir ? MICROS_RAMFS_MODE_DIRECTORY
            : is_sym ? MICROS_RAMFS_MODE_SYMLINK
            : is_fifo ? MICROS_RAMFS_MODE_FIFO
            : is_sock ? MICROS_RAMFS_MODE_SOCKET
            : MICROS_RAMFS_MODE_REGULAR;
        uint32_t perm_bits = is_sym ? UINT32_C(0777) : (req->mode & MICROS_RAMFS_MODE_PERMISSIONS);

        vfs_zero_bytes(&e2_ino_aux0, sizeof(e2_ino_aux0));
        ++vol->generation_counter;
        if ((vol->generation_counter & 0xffffU) == 0U) {
            ++vol->generation_counter;
        }
        e2_ino_aux0.mode = (uint16_t)(type_bits | perm_bits);
        e2_ino_aux0.uid = req->uid;
        e2_ino_aux0.gid = req->gid;
        e2_ino_aux0.atime = now;
        e2_ino_aux0.ctime = now;
        e2_ino_aux0.mtime = now;
        e2_ino_aux0.links_count = is_mkdir ? 2U : 1U;
        e2_ino_aux0.generation = vol->generation_counter;

        if (is_mkdir) {
            uint32_t dblk = 0U;
            r = e2v_alloc_block(state, io, vol, (new_ino - 1U) / vol->sb.inodes_per_group, &dblk);
            if (r != MICROS_VFS_RESULT_OK) {
                (void)e2v_free_inode_bitmap(state, io, vol, new_ino, true);
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            uint32_t bs = vol->sb.block_size;
            uint8_t dft = (vol->sb.feature_incompat & MICROS_EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
                ? MICROS_EXT2_FT_DIR : MICROS_EXT2_FT_UNKNOWN;

            vfs_zero_bytes(e2_blk0, bs);
            e2v_w32(e2_blk0 + 0U, new_ino);
            e2v_w16(e2_blk0 + 4U, 12U);
            e2_blk0[6U] = 1U;
            e2_blk0[7U] = dft;
            e2_blk0[8U] = (uint8_t)'.';
            e2v_w32(e2_blk0 + 12U, ino);
            e2v_w16(e2_blk0 + 16U, (uint16_t)(bs - 12U));
            e2_blk0[18U] = 2U;
            e2_blk0[19U] = dft;
            e2_blk0[20U] = (uint8_t)'.';
            e2_blk0[21U] = (uint8_t)'.';
            r = e2v_write_blk(state, io, vol, dblk, e2_blk0);
            if (r != MICROS_VFS_RESULT_OK) {
                (void)e2v_free_block(state, io, vol, dblk);
                (void)e2v_free_inode_bitmap(state, io, vol, new_ino, true);
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            e2_ino_aux0.size = bs;
            e2_ino_aux0.blocks_512 = bs / 512U;
            e2_ino_aux0.block[0] = dblk;
        } else if (is_sym) {
            e2_ino_aux0.size = sym_len;
            if (sym_len <= MICROS_EXT2_FAST_SYMLINK_MAX) {
                vfs_copy_bytes((uint8_t *)e2_ino_aux0.block, sym_tgt, sym_len);
                e2_ino_aux0.blocks_512 = 0U;
            } else {
                uint32_t sblk = 0U;
                r = e2v_alloc_block(state, io, vol, (new_ino - 1U) / vol->sb.inodes_per_group, &sblk);
                if (r != MICROS_VFS_RESULT_OK) {
                    (void)e2v_free_inode_bitmap(state, io, vol, new_ino, false);
                    e2v_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                vfs_zero_bytes(e2_blk0, vol->sb.block_size);
                vfs_copy_bytes(e2_blk0, sym_tgt, sym_len);
                r = e2v_write_blk(state, io, vol, sblk, e2_blk0);
                if (r != MICROS_VFS_RESULT_OK) {
                    (void)e2v_free_block(state, io, vol, sblk);
                    (void)e2v_free_inode_bitmap(state, io, vol, new_ino, false);
                    e2v_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                e2_ino_aux0.block[0] = sblk;
                e2_ino_aux0.blocks_512 = vol->sb.block_size / 512U;
            }
        }

        r = e2v_write_inode_ex(state, io, vol, new_ino, &e2_ino_aux0, true);
        if (r != MICROS_VFS_RESULT_OK) {
            (void)e2v_reclaim_inode(state, io, vol, new_ino, &e2_ino_aux0);
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        r = e2v_dir_add(state, io, vol, ino, &e2_ino_main, new_ino, e2_ino_aux0.mode, name, nlen);
        if (r != MICROS_VFS_RESULT_OK) {
            (void)e2v_reclaim_inode(state, io, vol, new_ino, &e2_ino_aux0);
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_mkdir) {
            ++e2_ino_main.links_count;
            (void)e2v_write_inode(state, io, vol, ino, &e2_ino_main);
        }
        (void)e2v_flush_super(state, io, vol);

        resp->result = MICROS_RAMFS_RESULT_OK;
        if (is_create) {
            resp->node = e2v_make_node(vol->mount_id, &e2_ino_aux0, new_ino);
            resp->mode = (uint32_t)e2_ino_aux0.mode;
            resp->file_size = 0U;
            resp->position = (uint64_t)e2_ino_aux0.uid | ((uint64_t)e2_ino_aux0.gid << 32);
        }
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_READLINK: {
        uint8_t *dst = req->direct_buf != NULL ? req->direct_buf : state->backend_page;

        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_symlink(e2_ino_main.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        if (e2_ino_main.size == 0U || e2_ino_main.size > MICROS_VFS_SYMLINK_MAX) {
            e2v_fail(resp, MICROS_VFS_RESULT_RANGE);
            return MICROS_VFS_BACKEND_OK;
        }
        size_t copy_len = e2_ino_main.size < req->count ? (size_t)e2_ino_main.size : (size_t)req->count;
        if (e2_ino_main.blocks_512 == 0U && e2_ino_main.size <= MICROS_EXT2_FAST_SYMLINK_MAX) {
            vfs_copy_bytes(dst, (const uint8_t *)e2_ino_main.block, copy_len);
        } else {
            uint32_t pb = 0U;
            bool dirty = false;
            r = e2v_bmap(state, io, vol, &e2_ino_main, 0U, false, &pb, &dirty);
            if (r != MICROS_VFS_RESULT_OK || pb == 0U) {
                e2v_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
            r = e2v_read_blk(state, io, vol, pb, e2_blk0);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            vfs_copy_bytes(dst, e2_blk0, copy_len);
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)copy_len;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_LINK: {
        struct micros_vfs_ext2_vol *vol2 = NULL;
        uint32_t target_ino = 0U;

        /* req->node = destination parent directory, req->start = existing target inode */
        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        r = e2v_resolve_inode(state, io, req->start, &vol2, &target_ino, &e2_ino_aux0);
        if (r != MICROS_VFS_RESULT_OK || vol != vol2) {
            e2v_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(e2_ino_main.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (e2_ino_main.links_count == 0U || e2_ino_aux0.links_count == 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(e2_ino_aux0.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *name = (const char *)(req->path != NULL ? req->path : state->client_page);
        size_t nlen = req->length;
        if (nlen > 0U && name[nlen - 1U] == '\0') {
            --nlen;
        }
        if (nlen == 0U || nlen > MICROS_RAMFS_NAME_MAX) {
            e2v_fail(resp, MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        struct e2v_dir_loc dup;
        r = e2v_dir_find(state, io, vol, &e2_ino_main, name, nlen, &dup);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (dup.found) {
            e2v_fail(resp, MICROS_VFS_RESULT_EXISTS);
            return MICROS_VFS_BACKEND_OK;
        }
        if (e2_ino_aux0.links_count == UINT16_MAX) {
            e2v_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
            return MICROS_VFS_BACKEND_OK;
        }
        r = e2v_dir_add(state, io, vol, ino, &e2_ino_main, target_ino, e2_ino_aux0.mode, name, nlen);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        ++e2_ino_aux0.links_count;
        e2_ino_aux0.ctime = e2v_now_sec(state);
        r = e2v_write_inode(state, io, vol, target_ino, &e2_ino_aux0);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        (void)e2v_flush_super(state, io, vol);
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_READ:
    case MICROS_VFS_RAMFS_WRITE: {
        bool is_write = req->operation == MICROS_VFS_RAMFS_WRITE;
        uint8_t *buf = req->direct_buf != NULL ? req->direct_buf : state->backend_page;

        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(e2_ino_main.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->count > MICROS_VFS_TRANSFER_MAX) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        uint32_t bs = vol->sb.block_size;

        if (is_write) {
            if (vol->readonly != 0U) {
                e2v_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
                return MICROS_VFS_BACKEND_OK;
            }
            if (req->file_offset > VFS_EXT2_FILE_SIZE_MAX
                || req->count > VFS_EXT2_FILE_SIZE_MAX - req->file_offset) {
                e2v_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
                return MICROS_VFS_BACKEND_OK;
            }
            size_t done = 0U;
            bool idirty = false;
            enum micros_vfs_result werr = MICROS_VFS_RESULT_OK;

            while (done < req->count) {
                uint64_t pos = req->file_offset + done;
                uint32_t lb = (uint32_t)(pos / bs);
                size_t boff = (size_t)(pos % bs);
                size_t chunk = bs - boff;
                if (chunk > req->count - done) {
                    chunk = req->count - done;
                }
                uint32_t pb = 0U;
                werr = e2v_bmap(state, io, vol, &e2_ino_main, lb, true, &pb, &idirty);
                if (werr != MICROS_VFS_RESULT_OK) {
                    break;
                }
                if (boff != 0U || chunk != bs) {
                    werr = e2v_read_blk(state, io, vol, pb, e2_blk0);
                    if (werr != MICROS_VFS_RESULT_OK) {
                        break;
                    }
                }
                vfs_copy_bytes(e2_blk0 + boff, buf + done, chunk);
                werr = e2v_write_blk(state, io, vol, pb, e2_blk0);
                if (werr != MICROS_VFS_RESULT_OK) {
                    break;
                }
                done += chunk;
            }
            if (werr != MICROS_VFS_RESULT_OK) {
                uint32_t keep = (uint32_t)((e2_ino_main.size + bs - 1U) / bs);
                (void)e2v_free_blocks_from(state, io, vol, &e2_ino_main, keep);
                if (idirty) {
                    (void)e2v_write_inode(state, io, vol, ino, &e2_ino_main);
                }
                e2v_fail(resp, werr);
                return MICROS_VFS_BACKEND_OK;
            }
            if (req->file_offset + done > e2_ino_main.size) {
                e2_ino_main.size = req->file_offset + done;
                idirty = true;
            }
            uint32_t now = e2v_now_sec(state);
            e2_ino_main.mtime = now;
            e2_ino_main.ctime = now;
            r = e2v_write_inode(state, io, vol, ino, &e2_ino_main);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            resp->result = MICROS_RAMFS_RESULT_OK;
            resp->count = (uint32_t)done;
            resp->file_size = e2_ino_main.size;
            resp->position = req->file_offset + done;
            return MICROS_VFS_BACKEND_OK;
        }

        /* READ (with sparse hole support) */
        uint64_t avail = req->file_offset < e2_ino_main.size ? (e2_ino_main.size - req->file_offset) : 0U;
        size_t want = avail < req->count ? (size_t)avail : (size_t)req->count;
        size_t done = 0U;

        while (done < want) {
            uint64_t pos = req->file_offset + done;
            uint32_t lb = (uint32_t)(pos / bs);
            size_t boff = (size_t)(pos % bs);
            size_t chunk = bs - boff;
            if (chunk > want - done) {
                chunk = want - done;
            }
            uint32_t pb = 0U;
            bool idirty = false;
            r = e2v_bmap(state, io, vol, &e2_ino_main, lb, false, &pb, &idirty);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (pb == 0U) {
                vfs_zero_bytes(buf + done, chunk);
            } else {
                r = e2v_read_blk(state, io, vol, pb, e2_blk0);
                if (r != MICROS_VFS_RESULT_OK) {
                    e2v_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                vfs_copy_bytes(buf + done, e2_blk0 + boff, chunk);
            }
            done += chunk;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)done;
        resp->file_size = e2_ino_main.size;
        resp->position = req->file_offset + done;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_GETDENTS: {
        uint8_t *out = req->direct_buf != NULL ? req->direct_buf : state->backend_page;
        size_t rec_size = MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
        uint64_t dir_end = vfs_node_directory_end(state, req->node);

        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(e2_ino_main.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t bs = vol->sb.block_size;
        uint64_t dir_lim = e2_ino_main.size > VFS_EXT2_DIR_SIZE_MAX
            ? VFS_EXT2_DIR_SIZE_MAX
            : e2_ino_main.size;
        uint64_t byte_cursor = req->cursor;
        size_t written = 0U;

        while (byte_cursor < dir_lim && written + rec_size <= req->count) {
            uint32_t lb = (uint32_t)(byte_cursor / bs);
            uint32_t off = (uint32_t)(byte_cursor % bs);
            uint32_t pb = 0U;
            bool idirty = false;

            r = e2v_bmap(state, io, vol, &e2_ino_main, lb, false, &pb, &idirty);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (pb == 0U) {
                byte_cursor = ((uint64_t)lb + 1U) * bs;
                continue;
            }
            r = e2v_read_blk(state, io, vol, pb, e2_blk0);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            while (off + 8U <= bs && written + rec_size <= req->count) {
                uint32_t de_ino = e2v_r32(e2_blk0 + off);
                uint16_t rec_len = e2v_r16(e2_blk0 + off + 4U);
                uint8_t d_nlen = e2_blk0[off + 6U];

                if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                    e2v_fail(resp, MICROS_VFS_RESULT_IO);
                    return MICROS_VFS_BACKEND_OK;
                }
                off += rec_len;
                byte_cursor = (uint64_t)lb * bs + off;
                if (de_ino == 0U || d_nlen == 0U || d_nlen > MICROS_RAMFS_NAME_MAX
                    || 8U + (uint32_t)d_nlen > rec_len) {
                    continue;
                }
                vfs_copy_bytes(e2_name_tmp, e2_blk0 + (off - rec_len) + 8U, d_nlen);
                r = e2v_read_inode(state, io, vol, de_ino, &e2_ino_aux0);
                if (r != MICROS_VFS_RESULT_OK) {
                    e2v_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (!e2v_mode_supported(e2_ino_aux0.mode)) {
                    continue;
                }
                uint8_t *rec = out + written;
                vfs_zero_bytes(rec, rec_size);
                e2v_w64(rec + 0U, e2v_make_node(vol->mount_id, &e2_ino_aux0, de_ino));
                e2v_w32(rec + 8U, (uint32_t)e2_ino_aux0.mode);
                e2v_w32(rec + 12U, d_nlen);
                vfs_copy_bytes(rec + 16U, e2_name_tmp, d_nlen);
                written += rec_size;
            }
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)written;
        resp->position = byte_cursor >= dir_lim ? dir_end : byte_cursor;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_PUTNODE: {
        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r == MICROS_VFS_RESULT_OK && vol->readonly == 0U
            && e2_ino_main.links_count == 0U && !e2v_node_is_open(state, req->node)) {
            (void)e2v_reclaim_inode(state, io, vol, ino, &e2_ino_main);
            (void)e2v_flush_super(state, io, vol);
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR: {
        bool is_rmdir = req->operation == MICROS_VFS_RAMFS_RMDIR;

        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(e2_ino_main.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *name = (const char *)(req->path != NULL ? req->path : state->client_page);
        size_t nlen = req->length;
        if (nlen > 0U && name[nlen - 1U] == '\0') {
            --nlen;
        }
        struct e2v_dir_loc loc;
        r = e2v_dir_find(state, io, vol, &e2_ino_main, name, nlen, &loc);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!loc.found) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        r = e2v_read_inode(state, io, vol, loc.child_ino, &e2_ino_aux0);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        bool child_is_dir = vfs_mode_is_directory(e2_ino_aux0.mode);
        if (is_rmdir && !child_is_dir) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!is_rmdir && child_is_dir) {
            e2v_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_rmdir) {
            bool empty = false;
            r = e2v_dir_is_empty(state, io, vol, &e2_ino_aux0, &empty);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!empty) {
                e2v_fail(resp, MICROS_VFS_RESULT_NOT_EMPTY);
                return MICROS_VFS_BACKEND_OK;
            }
        }
        r = e2v_dir_remove_loc(state, io, vol, ino, &e2_ino_main, &loc);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_rmdir) {
            if (e2_ino_main.links_count > 2U) {
                --e2_ino_main.links_count;
                (void)e2v_write_inode(state, io, vol, ino, &e2_ino_main);
            }
            e2_ino_aux0.links_count = 0U;
        } else if (e2_ino_aux0.links_count > 0U) {
            --e2_ino_aux0.links_count;
        }
        uint64_t child_node = e2v_make_node(vol->mount_id, &e2_ino_aux0, loc.child_ino);
        if (e2_ino_aux0.links_count == 0U && !e2v_node_is_open(state, child_node)) {
            (void)e2v_reclaim_inode(state, io, vol, loc.child_ino, &e2_ino_aux0);
        } else {
            e2_ino_aux0.ctime = e2v_now_sec(state);
            (void)e2v_write_inode(state, io, vol, loc.child_ino, &e2_ino_aux0);
        }
        (void)e2v_flush_super(state, io, vol);
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_RENAME: {
        struct micros_vfs_ext2_vol *vol2 = NULL;
        uint32_t new_pino = 0U;

        r = e2v_resolve_inode(state, io, req->start, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        r = e2v_resolve_inode(state, io, req->root, &vol2, &new_pino, &e2_ino_aux0);
        if (r != MICROS_VFS_RESULT_OK || vol != vol2) {
            e2v_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(e2_ino_main.mode) || !vfs_mode_is_directory(e2_ino_aux0.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (e2_ino_main.links_count == 0U || e2_ino_aux0.links_count == 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        const uint8_t *rbuf = req->path != NULL ? req->path : state->client_page;
        if (req->length < 2U || req->count < 2U) {
            e2v_fail(resp, MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *old_name = (const char *)rbuf;
        size_t old_len = (size_t)(req->length - 1U);
        const char *new_name = (const char *)(rbuf + req->length);
        size_t new_len = (size_t)(req->count - 1U);
        if (new_len == 0U || new_len > MICROS_RAMFS_NAME_MAX) {
            e2v_fail(resp, MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        struct e2v_dir_loc src_loc;
        r = e2v_dir_find(state, io, vol, &e2_ino_main, old_name, old_len, &src_loc);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!src_loc.found) {
            e2v_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        r = e2v_read_inode(state, io, vol, src_loc.child_ino, &e2_ino_aux1);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        bool src_is_dir = vfs_mode_is_directory(e2_ino_aux1.mode);
        if (src_is_dir && new_pino != ino) {
            bool is_desc = false;
            r = e2v_check_descendant(state, io, vol, new_pino, src_loc.child_ino, &is_desc);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (is_desc) {
                e2v_fail(resp, MICROS_VFS_RESULT_MALFORMED);
                return MICROS_VFS_BACKEND_OK;
            }
        }
        struct micros_ext2_inode *new_p = (new_pino == ino) ? &e2_ino_main : &e2_ino_aux0;
        struct e2v_dir_loc dst_loc;
        r = e2v_dir_find(state, io, vol, new_p, new_name, new_len, &dst_loc);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (dst_loc.found && dst_loc.child_ino == src_loc.child_ino) {
            resp->result = MICROS_RAMFS_RESULT_OK;
            return MICROS_VFS_BACKEND_OK;
        }
        bool replaced_dir = false;
        if (dst_loc.found) {
            r = e2v_read_inode(state, io, vol, dst_loc.child_ino, &e2_ino_aux2);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            bool dst_is_dir = vfs_mode_is_directory(e2_ino_aux2.mode);
            if (src_is_dir && !dst_is_dir) {
                e2v_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!src_is_dir && dst_is_dir) {
                e2v_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
                return MICROS_VFS_BACKEND_OK;
            }
            if (dst_is_dir) {
                bool empty = false;
                r = e2v_dir_is_empty(state, io, vol, &e2_ino_aux2, &empty);
                if (r != MICROS_VFS_RESULT_OK) {
                    e2v_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (!empty) {
                    e2v_fail(resp, MICROS_VFS_RESULT_NOT_EMPTY);
                    return MICROS_VFS_BACKEND_OK;
                }
                replaced_dir = true;
                e2_ino_aux2.links_count = 0U;
            } else if (e2_ino_aux2.links_count > 0U) {
                --e2_ino_aux2.links_count;
            }
            /* Repoint destination dirent directly to src_loc.child_ino */
            r = e2v_read_blk(state, io, vol, dst_loc.phys_blk, e2_blk0);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            e2v_w32(e2_blk0 + dst_loc.off, src_loc.child_ino);
            if ((vol->sb.feature_incompat & MICROS_EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U) {
                e2_blk0[dst_loc.off + 7U] = micros_ext2_mode_to_ft(e2_ino_aux1.mode);
            }
            r = e2v_write_blk(state, io, vol, dst_loc.phys_blk, e2_blk0);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            uint64_t dst_node = e2v_make_node(vol->mount_id, &e2_ino_aux2, dst_loc.child_ino);
            if (e2_ino_aux2.links_count == 0U && !e2v_node_is_open(state, dst_node)) {
                (void)e2v_reclaim_inode(state, io, vol, dst_loc.child_ino, &e2_ino_aux2);
            } else {
                (void)e2v_write_inode(state, io, vol, dst_loc.child_ino, &e2_ino_aux2);
            }
        } else {
            if (src_is_dir && new_pino != ino && new_p->links_count == UINT16_MAX) {
                e2v_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
                return MICROS_VFS_BACKEND_OK;
            }
            r = e2v_dir_add(
                state, io, vol, new_pino, new_p, src_loc.child_ino,
                e2_ino_aux1.mode, new_name, new_len
            );
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (src_is_dir && new_pino != ino) {
                ++new_p->links_count;
                (void)e2v_write_inode(state, io, vol, new_pino, new_p);
            }
        }

        /* Re-find src_loc if same directory was modified, then remove old entry */
        r = e2v_dir_find(state, io, vol, &e2_ino_main, old_name, old_len, &src_loc);
        if (r == MICROS_VFS_RESULT_OK && src_loc.found) {
            r = e2v_dir_remove_loc(state, io, vol, ino, &e2_ino_main, &src_loc);
        }
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (src_is_dir) {
            if ((new_pino != ino || replaced_dir) && e2_ino_main.links_count > 2U) {
                --e2_ino_main.links_count;
                (void)e2v_write_inode(state, io, vol, ino, &e2_ino_main);
            }
            if (new_pino != ino) {
                struct e2v_dir_loc dd;
                if (e2v_dir_find(state, io, vol, &e2_ino_aux1, "..", 2U, &dd)
                        == MICROS_VFS_RESULT_OK && dd.found
                    && e2v_read_blk(state, io, vol, dd.phys_blk, e2_blk0) == MICROS_VFS_RESULT_OK) {
                    e2v_w32(e2_blk0 + dd.off, new_pino);
                    (void)e2v_write_blk(state, io, vol, dd.phys_blk, e2_blk0);
                }
            }
        }
        (void)e2v_flush_super(state, io, vol);
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_TRUNCATE: {
        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(e2_ino_main.mode)) {
            e2v_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        uint64_t new_size = req->file_offset;
        if (new_size > VFS_EXT2_FILE_SIZE_MAX) {
            e2v_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t bs = vol->sb.block_size;
        if (new_size < e2_ino_main.size) {
            uint32_t keep = (uint32_t)((new_size + bs - 1U) / bs);
            r = e2v_free_blocks_from(state, io, vol, &e2_ino_main, keep);
            if (r != MICROS_VFS_RESULT_OK) {
                e2v_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (keep > 0U && (new_size % bs) != 0U) {
                uint32_t pb = 0U;
                bool idirty = false;
                if (e2v_bmap(state, io, vol, &e2_ino_main, keep - 1U, false, &pb, &idirty)
                        == MICROS_VFS_RESULT_OK && pb != 0U
                    && e2v_read_blk(state, io, vol, pb, e2_blk0) == MICROS_VFS_RESULT_OK) {
                    size_t toff = (size_t)(new_size % bs);
                    vfs_zero_bytes(e2_blk0 + toff, bs - toff);
                    (void)e2v_write_blk(state, io, vol, pb, e2_blk0);
                }
            }
        }
        e2_ino_main.size = new_size;
        uint32_t now = e2v_now_sec(state);
        e2_ino_main.mtime = now;
        e2_ino_main.ctime = now;
        r = e2v_write_inode(state, io, vol, ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        (void)e2v_flush_super(state, io, vol);
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->file_size = e2_ino_main.size;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_SETATTR: {
        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            e2v_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0U) {
            e2_ino_main.mode = (uint16_t)(
                (e2_ino_main.mode & UINT16_C(0xf000))
                | (uint16_t)(req->mode & MICROS_RAMFS_MODE_PERMISSIONS)
            );
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_UID) != 0U) {
            e2_ino_main.uid = req->uid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_GID) != 0U) {
            e2_ino_main.gid = req->gid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_ATIME) != 0U) {
            e2_ino_main.atime = (uint32_t)(req->atime_ns / UINT64_C(1000000000));
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MTIME) != 0U) {
            e2_ino_main.mtime = (uint32_t)(req->mtime_ns / UINT64_C(1000000000));
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_CTIME) != 0U) {
            e2_ino_main.ctime = (uint32_t)(req->ctime_ns / UINT64_C(1000000000));
        }
        r = e2v_write_inode(state, io, vol, ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
        } else {
            resp->result = MICROS_RAMFS_RESULT_OK;
        }
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_FSYNC: {
        r = vfs_ext2_fsync(state, io, req->node);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
        } else {
            resp->result = MICROS_RAMFS_RESULT_OK;
        }
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_STAT_META: {
        r = e2v_resolve_inode(state, io, req->node, &vol, &ino, &e2_ino_main);
        if (r != MICROS_VFS_RESULT_OK) {
            e2v_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = (uint64_t)e2_ino_main.atime * UINT64_C(1000000000);
        resp->file_size = (uint64_t)e2_ino_main.mtime * UINT64_C(1000000000);
        resp->position = (uint64_t)e2_ino_main.ctime * UINT64_C(1000000000);
        resp->count = e2_ino_main.links_count;
        resp->mode = (uint32_t)e2_ino_main.mode;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_STATVFS: {
        vol = e2v_vol_for_node(state, req->node);
        if (vol == NULL) {
            e2v_fail(resp, MICROS_VFS_RESULT_NO_DEVICE);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t blocks = vol->sb.blocks_count;
        uint32_t bfree = vol->sb.free_blocks_count <= blocks ? vol->sb.free_blocks_count : blocks;
        uint32_t bavail = bfree > vol->sb.r_blocks_count ? (bfree - vol->sb.r_blocks_count) : 0U;
        uint32_t files = vol->sb.inodes_count;
        uint32_t ffree = vol->sb.free_inodes_count <= files ? vol->sb.free_inodes_count : files;

        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->mode = vol->sb.block_size;
        resp->count = MICROS_VFS_NAME_MAX;
        resp->node = ((uint64_t)blocks << 32) | (uint64_t)bfree;
        resp->file_size = ((uint64_t)files << 32) | (uint64_t)ffree;
        resp->position = (uint64_t)bavail;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_MOUNT:
    case MICROS_VFS_RAMFS_UNMOUNT:
    default:
        return MICROS_VFS_BACKEND_INVARIANT;
    }
}
