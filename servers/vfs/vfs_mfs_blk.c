#include "servers/vfs/vfs_internal.h"

#include "micros/mfs.h"

/* Shared static 4 KiB scratch buffers and inode slots keep VFS's 4 KiB service stack bounded.
 * VFS is single-threaded and MFS_BLK is strictly non-reentrant. */
static union {
    uint8_t bytes[MICROS_MFS_BLOCK_SIZE];
    struct micros_mfs_superblock sb;
    struct micros_mfs_disk_inode inodes[MICROS_MFS_BLOCK_SIZE / sizeof(struct micros_mfs_disk_inode)];
    struct micros_mfs_dirent dirents[MICROS_MFS_DIRENTS_PER_BLOCK];
    uint32_t ptrs[MICROS_MFS_INDIRECT_ENTRIES];
} mfsb_blk0, mfsb_blk1, mfsb_blk2;
static struct micros_mfs_disk_inode mfsb_ino_main;
static struct micros_mfs_disk_inode mfsb_ino_aux0;
static struct micros_mfs_disk_inode mfsb_ino_aux1;
static struct micros_mfs_disk_inode mfsb_ino_aux2;
static struct micros_mfs_disk_inode mfsb_ino_helper;

static uint64_t mfsb_fnv1a(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = MICROS_MFS_FNV_OFFSET;

    for (size_t i = 0U; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= MICROS_MFS_FNV_PRIME;
    }
    return h;
}

static uint64_t mfsb_make_node(uint8_t mount_id, uint32_t gen, uint16_t ino)
{
    return MICROS_VFS_TMPFS_NODE_TAG
        | ((uint64_t)(mount_id & 0xfU) << 48)
        | ((uint64_t)gen << 16)
        | (uint64_t)ino;
}

static uint16_t mfsb_node_ino(uint64_t node)
{
    return (uint16_t)(node & UINT64_C(0xffff));
}

static uint32_t mfsb_node_gen(uint64_t node)
{
    return (uint32_t)((node >> 16) & UINT64_C(0xffffffff));
}

static void mfsb_store_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void mfsb_store_u64(uint8_t *p, uint64_t v)
{
    mfsb_store_u32(p, (uint32_t)v);
    mfsb_store_u32(p + 4, (uint32_t)(v >> 32));
}

static bool mfsb_bm_get(const uint8_t bm[MICROS_MFS_BLOCK_SIZE], uint32_t bit)
{
    return (bm[bit / 8U] & (uint8_t)(1U << (bit % 8U))) != 0U;
}

static void mfsb_bm_set(uint8_t bm[MICROS_MFS_BLOCK_SIZE], uint32_t bit)
{
    bm[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
}

static void mfsb_bm_clr(uint8_t bm[MICROS_MFS_BLOCK_SIZE], uint32_t bit)
{
    bm[bit / 8U] &= (uint8_t)~(1U << (bit % 8U));
}

static uint16_t mfsb_mode_to_dtype(uint32_t mode)
{
    switch (mode & MICROS_MFS_MODE_TYPE_MASK) {
    case MICROS_MFS_MODE_REGULAR: return MICROS_MFS_DTYPE_REG;
    case MICROS_MFS_MODE_DIRECTORY: return MICROS_MFS_DTYPE_DIR;
    case MICROS_MFS_MODE_SYMLINK: return MICROS_MFS_DTYPE_SYMLINK;
    case MICROS_MFS_MODE_FIFO: return MICROS_MFS_DTYPE_FIFO;
    case MICROS_MFS_MODE_SOCKET: return MICROS_MFS_DTYPE_SOCK;
    default: return MICROS_MFS_DTYPE_UNKNOWN;
    }
}

static bool mfsb_inode_is_valid(const struct micros_mfs_disk_inode *in)
{
    if (in == NULL || in->generation == 0U) {
        return false;
    }
    if (vfs_mode_is_symlink(in->mode)) {
        return (in->mode & ~(MICROS_RAMFS_MODE_TYPE_MASK | MICROS_RAMFS_MODE_PERMISSIONS)) == 0U
            && in->size != 0U
            && in->size <= MICROS_VFS_SYMLINK_MAX;
    }
    if (!vfs_mode_is_canonical(in->mode)) {
        return false;
    }
    if (vfs_mode_is_directory(in->mode)) {
        return in->size <= (uint64_t)MICROS_MFS_DIRECTORY_BLOCKS_MAX * MICROS_MFS_BLOCK_SIZE;
    }
    if (vfs_mode_is_fifo(in->mode) || vfs_mode_is_socket(in->mode)) {
        return in->size == 0U;
    }
    return in->size <= MICROS_MFS_FILE_SIZE_MAX;
}

static bool mfsb_node_is_open(const struct micros_vfs_state *state, uint64_t node)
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

static enum micros_vfs_result mfsb_read_blk(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t blk,
    uint8_t out[MICROS_MFS_BLOCK_SIZE]
)
{
    if (blk >= vol->total_blocks) {
        return MICROS_VFS_RESULT_IO;
    }
    return vfs_blk_read_block_ex(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot, blk, out
    );
}

static enum micros_vfs_result mfsb_write_blk(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t blk,
    const uint8_t in[MICROS_MFS_BLOCK_SIZE]
)
{
    if (vol->readonly != 0U) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    if (blk >= vol->total_blocks) {
        return MICROS_VFS_RESULT_IO;
    }
    return vfs_blk_write_block_ex(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot, blk, in
    );
}

/* MFS v2 on-disk layout reserves inode 0; valid inodes are 1..(inode_count-1)
 * stored directly at block = inode_table_block + (ino / 32), slot = ino % 32. */
static enum micros_vfs_result mfsb_read_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t ino,
    struct micros_mfs_disk_inode *out
)
{
    if (ino < MICROS_MFS_ROOT_INODE || ino >= vol->inode_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t blk = vol->inode_table_block + (ino / 32U);
    uint32_t slot = ino % 32U;
    enum micros_vfs_result r = mfsb_read_blk(state, io, vol, blk, mfsb_blk0.bytes);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    vfs_copy_bytes(out, &mfsb_blk0.inodes[slot], sizeof(*out));
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result mfsb_write_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t ino,
    const struct micros_mfs_disk_inode *in
)
{
    if (ino < MICROS_MFS_ROOT_INODE || ino >= vol->inode_count) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t blk = vol->inode_table_block + (ino / 32U);
    uint32_t slot = ino % 32U;
    enum micros_vfs_result r = mfsb_read_blk(state, io, vol, blk, mfsb_blk0.bytes);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    vfs_copy_bytes(&mfsb_blk0.inodes[slot], in, sizeof(mfsb_blk0.inodes[slot]));
    return mfsb_write_blk(state, io, vol, blk, mfsb_blk0.bytes);
}

static struct micros_vfs_mfs_blk_vol *mfsb_vol_for_node(
    struct micros_vfs_state *state,
    uint64_t node
)
{
    if (!vfs_node_is_tmpfs(node)) {
        return NULL;
    }
    uint8_t mid = vfs_tmpfs_node_mount_id(node);

    if (mid == 0U || mid >= MICROS_VFS_MOUNT_CAPACITY
        || state->mounts[mid].kind != MICROS_VFS_MOUNT_KIND_MFS_BLK) {
        return NULL;
    }
    uint8_t vslot = state->mounts[mid].tmpfs_slot;

    if (vslot >= MICROS_VFS_MFS_BLK_CAPACITY || state->mfs_vols[vslot].in_use == 0U) {
        return NULL;
    }
    return &state->mfs_vols[vslot];
}

bool vfs_mfs_blk_node_is_valid(const struct micros_vfs_state *state, uint64_t node)
{
    const struct micros_vfs_mfs_blk_vol *vol =
        mfsb_vol_for_node((struct micros_vfs_state *)state, node);
    uint16_t ino = mfsb_node_ino(node);
    uint32_t gen = mfsb_node_gen(node);

    return vol != NULL && gen != 0U && ino >= MICROS_MFS_ROOT_INODE && ino < vol->inode_count;
}

static enum micros_vfs_result mfsb_free_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t blk
)
{
    if (blk < vol->first_data_block || blk >= vol->data_end) {
        return MICROS_VFS_RESULT_OK;
    }
    enum micros_vfs_result r = mfsb_read_blk(state, io, vol, vol->zmap_block, mfsb_blk0.bytes);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    mfsb_bm_clr(mfsb_blk0.bytes, blk);
    return mfsb_write_blk(state, io, vol, vol->zmap_block, mfsb_blk0.bytes);
}

static enum micros_vfs_result mfsb_alloc_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t *blk_out
)
{
    enum micros_vfs_result r = mfsb_read_blk(state, io, vol, vol->zmap_block, mfsb_blk0.bytes);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    for (uint32_t b = vol->first_data_block; b < vol->data_end; ++b) {
        if (!mfsb_bm_get(mfsb_blk0.bytes, b)) {
            mfsb_bm_set(mfsb_blk0.bytes, b);
            r = mfsb_write_blk(state, io, vol, vol->zmap_block, mfsb_blk0.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            vfs_zero_bytes(mfsb_blk0.bytes, MICROS_MFS_BLOCK_SIZE);
            r = mfsb_write_blk(state, io, vol, b, mfsb_blk0.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                (void)mfsb_free_block(state, io, vol, b);
                return r;
            }
            *blk_out = b;
            return MICROS_VFS_RESULT_OK;
        }
    }
    return MICROS_VFS_RESULT_NO_SPACE;
}

static void mfsb_clr_imap_bit(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t ino
)
{
    if (mfsb_read_blk(state, io, vol, vol->imap_block, mfsb_blk0.bytes) == MICROS_VFS_RESULT_OK) {
        mfsb_bm_clr(mfsb_blk0.bytes, ino);
        (void)mfsb_write_blk(state, io, vol, vol->imap_block, mfsb_blk0.bytes);
    }
}

static enum micros_vfs_result mfsb_alloc_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t mode,
    uint32_t uid,
    uint32_t gid,
    uint32_t *ino_out,
    struct micros_mfs_disk_inode *inode_out
)
{
    enum micros_vfs_result r = mfsb_read_blk(state, io, vol, vol->imap_block, mfsb_blk1.bytes);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    for (uint32_t ino = 2U; ino < vol->inode_count; ++ino) {
        if (!mfsb_bm_get(mfsb_blk1.bytes, ino)) {
            r = mfsb_read_inode(state, io, vol, ino, &mfsb_ino_helper);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            if (mfsb_ino_helper.generation == UINT32_MAX) {
                continue;
            }
            uint32_t next_gen = mfsb_ino_helper.generation + 1U;

            mfsb_bm_set(mfsb_blk1.bytes, ino);
            r = mfsb_write_blk(state, io, vol, vol->imap_block, mfsb_blk1.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            vfs_zero_bytes(inode_out, sizeof(*inode_out));
            inode_out->mode = mode;
            inode_out->generation = next_gen;
            inode_out->uid = uid;
            inode_out->gid = gid;
            inode_out->nlink = vfs_mode_is_directory(mode) ? 2U : 1U;
            r = mfsb_write_inode(state, io, vol, ino, inode_out);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_clr_imap_bit(state, io, vol, ino);
                return r;
            }
            *ino_out = ino;
            return MICROS_VFS_RESULT_OK;
        }
    }
    return MICROS_VFS_RESULT_NO_SPACE;
}

static enum micros_vfs_result mfsb_free_inode_blocks_from(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    struct micros_mfs_disk_inode *in,
    uint32_t start_lblk
)
{
    enum micros_vfs_result r;

    for (uint32_t i = start_lblk; i < MICROS_MFS_DIRECT_BLOCKS; ++i) {
        if (in->direct[i] != 0U) {
            r = mfsb_free_block(state, io, vol, in->direct[i]);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            in->direct[i] = 0U;
        }
    }
    if (in->indirect != 0U && start_lblk < MICROS_MFS_SINGLE_INDIRECT_END) {
        uint32_t ind_start = start_lblk > MICROS_MFS_DIRECT_BLOCKS
            ? start_lblk - MICROS_MFS_DIRECT_BLOCKS : 0U;
        r = mfsb_read_blk(state, io, vol, in->indirect, mfsb_blk1.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        bool any_left = false;
        for (uint32_t i = 0U; i < MICROS_MFS_INDIRECT_ENTRIES; ++i) {
            if (i < ind_start) {
                if (mfsb_blk1.ptrs[i] != 0U) {
                    any_left = true;
                }
            } else if (mfsb_blk1.ptrs[i] != 0U) {
                uint32_t b = mfsb_blk1.ptrs[i];

                mfsb_blk1.ptrs[i] = 0U;
                r = mfsb_free_block(state, io, vol, b);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
            }
        }
        if (any_left) {
            r = mfsb_write_blk(state, io, vol, in->indirect, mfsb_blk1.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
        } else {
            uint32_t ib = in->indirect;

            in->indirect = 0U;
            r = mfsb_free_block(state, io, vol, ib);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
        }
    }
    if (in->dindirect != 0U) {
        uint32_t di_base = start_lblk > MICROS_MFS_SINGLE_INDIRECT_END
            ? start_lblk - MICROS_MFS_SINGLE_INDIRECT_END : 0U;
        r = mfsb_read_blk(state, io, vol, in->dindirect, mfsb_blk2.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        bool dany = false;
        for (uint32_t i = 0U; i < MICROS_MFS_INDIRECT_ENTRIES; ++i) {
            uint32_t sub = mfsb_blk2.ptrs[i];

            if (sub == 0U) {
                continue;
            }
            uint32_t seg_start = i * MICROS_MFS_INDIRECT_ENTRIES;
            uint32_t seg_end = seg_start + MICROS_MFS_INDIRECT_ENTRIES;

            if (di_base >= seg_end) {
                dany = true;
                continue;
            }
            uint32_t local_start = di_base > seg_start ? di_base - seg_start : 0U;
            r = mfsb_read_blk(state, io, vol, sub, mfsb_blk1.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            bool sany = false;
            for (uint32_t j = 0U; j < MICROS_MFS_INDIRECT_ENTRIES; ++j) {
                if (j < local_start) {
                    if (mfsb_blk1.ptrs[j] != 0U) {
                        sany = true;
                    }
                } else if (mfsb_blk1.ptrs[j] != 0U) {
                    uint32_t b = mfsb_blk1.ptrs[j];

                    mfsb_blk1.ptrs[j] = 0U;
                    r = mfsb_free_block(state, io, vol, b);
                    if (r != MICROS_VFS_RESULT_OK) {
                        return r;
                    }
                }
            }
            if (sany) {
                dany = true;
                r = mfsb_write_blk(state, io, vol, sub, mfsb_blk1.bytes);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
            } else {
                mfsb_blk2.ptrs[i] = 0U;
                r = mfsb_free_block(state, io, vol, sub);
                if (r != MICROS_VFS_RESULT_OK) {
                    return r;
                }
            }
        }
        if (dany) {
            r = mfsb_write_blk(state, io, vol, in->dindirect, mfsb_blk2.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
        } else {
            uint32_t db = in->dindirect;

            in->dindirect = 0U;
            r = mfsb_free_block(state, io, vol, db);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
        }
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result mfsb_reclaim_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t ino,
    struct micros_mfs_disk_inode *in
)
{
    if (ino <= MICROS_MFS_ROOT_INODE || in->nlink != 0U) {
        return MICROS_VFS_RESULT_OK;
    }
    enum micros_vfs_result r = mfsb_free_inode_blocks_from(state, io, vol, in, 0U);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    uint32_t gen = in->generation;

    vfs_zero_bytes(in, sizeof(*in));
    in->generation = gen;
    r = mfsb_write_inode(state, io, vol, ino, in);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    r = mfsb_read_blk(state, io, vol, vol->imap_block, mfsb_blk0.bytes);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    mfsb_bm_clr(mfsb_blk0.bytes, ino);
    return mfsb_write_blk(state, io, vol, vol->imap_block, mfsb_blk0.bytes);
}

static enum micros_vfs_result mfsb_map_lblock(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    struct micros_mfs_disk_inode *in,
    uint32_t lblk,
    bool allocate,
    uint32_t *phys_out,
    bool *inode_dirty_out
)
{
    enum micros_vfs_result r;

    if (lblk < MICROS_MFS_DIRECT_BLOCKS) {
        if (in->direct[lblk] == 0U && allocate) {
            r = mfsb_alloc_block(state, io, vol, &in->direct[lblk]);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            *inode_dirty_out = true;
        }
        *phys_out = in->direct[lblk];
        return MICROS_VFS_RESULT_OK;
    }
    if (lblk < MICROS_MFS_SINGLE_INDIRECT_END) {
        uint32_t idx = lblk - MICROS_MFS_DIRECT_BLOCKS;
        bool alloc_ind = false;
        bool was_dirty = *inode_dirty_out;

        if (in->indirect == 0U) {
            if (!allocate) {
                *phys_out = 0U;
                return MICROS_VFS_RESULT_OK;
            }
            r = mfsb_alloc_block(state, io, vol, &in->indirect);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            alloc_ind = true;
            *inode_dirty_out = true;
        }
        r = mfsb_read_blk(state, io, vol, in->indirect, mfsb_blk1.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            if (alloc_ind) {
                (void)mfsb_free_block(state, io, vol, in->indirect);
                in->indirect = 0U;
                *inode_dirty_out = was_dirty;
            }
            return r;
        }
        if (mfsb_blk1.ptrs[idx] == 0U && allocate) {
            uint32_t nb = 0U;

            r = mfsb_alloc_block(state, io, vol, &nb);
            if (r != MICROS_VFS_RESULT_OK) {
                if (alloc_ind) {
                    (void)mfsb_free_block(state, io, vol, in->indirect);
                    in->indirect = 0U;
                    *inode_dirty_out = was_dirty;
                }
                return r;
            }
            r = mfsb_read_blk(state, io, vol, in->indirect, mfsb_blk1.bytes);
            if (r == MICROS_VFS_RESULT_OK) {
                mfsb_blk1.ptrs[idx] = nb;
                r = mfsb_write_blk(state, io, vol, in->indirect, mfsb_blk1.bytes);
            }
            if (r != MICROS_VFS_RESULT_OK) {
                (void)mfsb_free_block(state, io, vol, nb);
                if (alloc_ind) {
                    (void)mfsb_free_block(state, io, vol, in->indirect);
                    in->indirect = 0U;
                    *inode_dirty_out = was_dirty;
                }
                return r;
            }
        }
        *phys_out = mfsb_blk1.ptrs[idx];
        return MICROS_VFS_RESULT_OK;
    }
    uint32_t rem = lblk - MICROS_MFS_SINGLE_INDIRECT_END;
    uint32_t di = rem / MICROS_MFS_INDIRECT_ENTRIES;
    uint32_t si = rem % MICROS_MFS_INDIRECT_ENTRIES;
    bool alloc_dind = false;
    bool alloc_sub = false;
    bool was_dirty = *inode_dirty_out;

    if (di >= MICROS_MFS_INDIRECT_ENTRIES) {
        return MICROS_VFS_RESULT_RANGE;
    }
    if (in->dindirect == 0U) {
        if (!allocate) {
            *phys_out = 0U;
            return MICROS_VFS_RESULT_OK;
        }
        r = mfsb_alloc_block(state, io, vol, &in->dindirect);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        alloc_dind = true;
        *inode_dirty_out = true;
    }
    r = mfsb_read_blk(state, io, vol, in->dindirect, mfsb_blk2.bytes);
    if (r != MICROS_VFS_RESULT_OK) {
        if (alloc_dind) {
            (void)mfsb_free_block(state, io, vol, in->dindirect);
            in->dindirect = 0U;
            *inode_dirty_out = was_dirty;
        }
        return r;
    }
    uint32_t sub = mfsb_blk2.ptrs[di];

    if (sub == 0U) {
        if (!allocate) {
            *phys_out = 0U;
            return MICROS_VFS_RESULT_OK;
        }
        r = mfsb_alloc_block(state, io, vol, &sub);
        if (r != MICROS_VFS_RESULT_OK) {
            if (alloc_dind) {
                (void)mfsb_free_block(state, io, vol, in->dindirect);
                in->dindirect = 0U;
                *inode_dirty_out = was_dirty;
            }
            return r;
        }
        r = mfsb_read_blk(state, io, vol, in->dindirect, mfsb_blk2.bytes);
        if (r == MICROS_VFS_RESULT_OK) {
            mfsb_blk2.ptrs[di] = sub;
            r = mfsb_write_blk(state, io, vol, in->dindirect, mfsb_blk2.bytes);
        }
        if (r != MICROS_VFS_RESULT_OK) {
            (void)mfsb_free_block(state, io, vol, sub);
            if (alloc_dind) {
                (void)mfsb_free_block(state, io, vol, in->dindirect);
                in->dindirect = 0U;
                *inode_dirty_out = was_dirty;
            }
            return r;
        }
        alloc_sub = true;
    }
    r = mfsb_read_blk(state, io, vol, sub, mfsb_blk1.bytes);
    if (r != MICROS_VFS_RESULT_OK) {
        goto dind_rollback;
    }
    if (mfsb_blk1.ptrs[si] == 0U && allocate) {
        uint32_t nb = 0U;

        r = mfsb_alloc_block(state, io, vol, &nb);
        if (r != MICROS_VFS_RESULT_OK) {
            goto dind_rollback;
        }
        r = mfsb_read_blk(state, io, vol, sub, mfsb_blk1.bytes);
        if (r == MICROS_VFS_RESULT_OK) {
            mfsb_blk1.ptrs[si] = nb;
            r = mfsb_write_blk(state, io, vol, sub, mfsb_blk1.bytes);
        }
        if (r != MICROS_VFS_RESULT_OK) {
            (void)mfsb_free_block(state, io, vol, nb);
            goto dind_rollback;
        }
    }
    *phys_out = mfsb_blk1.ptrs[si];
    return MICROS_VFS_RESULT_OK;

dind_rollback:
    if (alloc_sub) {
        if (!alloc_dind && mfsb_read_blk(state, io, vol, in->dindirect, mfsb_blk2.bytes) == MICROS_VFS_RESULT_OK) {
            mfsb_blk2.ptrs[di] = 0U;
            (void)mfsb_write_blk(state, io, vol, in->dindirect, mfsb_blk2.bytes);
        }
        (void)mfsb_free_block(state, io, vol, sub);
    }
    if (alloc_dind) {
        (void)mfsb_free_block(state, io, vol, in->dindirect);
        in->dindirect = 0U;
        *inode_dirty_out = was_dirty;
    }
    return r;
}

static bool mfsb_name_eq(const char *a, size_t alen, const uint8_t *b, size_t blen)
{
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0U; i < alen; ++i) {
        if ((uint8_t)a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static enum micros_vfs_result mfsb_dir_find(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    struct micros_mfs_disk_inode *dir,
    const uint8_t *name,
    size_t name_len,
    uint32_t *ino_out,
    uint32_t *blk_out,
    uint32_t *slot_out
)
{
    uint32_t nblks = (uint32_t)((dir->size + MICROS_MFS_BLOCK_SIZE - 1U) / MICROS_MFS_BLOCK_SIZE);

    if (nblks > MICROS_MFS_DIRECTORY_BLOCKS_MAX) {
        nblks = MICROS_MFS_DIRECTORY_BLOCKS_MAX;
    }
    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum micros_vfs_result r = mfsb_map_lblock(state, io, vol, dir, lb, false, &pb, &dirty);

        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = mfsb_read_blk(state, io, vol, pb, mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        for (uint32_t s = 0U; s < MICROS_MFS_DIRENTS_PER_BLOCK; ++s) {
            const struct micros_mfs_dirent *de = &mfsb_blk0.dirents[s];

            if (de->inode != 0U && mfsb_name_eq(de->name, de->name_len, name, name_len)) {
                if (ino_out != NULL) {
                    *ino_out = de->inode;
                }
                if (blk_out != NULL) {
                    *blk_out = pb;
                }
                if (slot_out != NULL) {
                    *slot_out = s;
                }
                return MICROS_VFS_RESULT_OK;
            }
        }
    }
    return MICROS_VFS_RESULT_NOT_FOUND;
}

static enum micros_vfs_result mfsb_dir_is_ancestor(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t anc_ino,
    uint32_t cur_ino,
    bool *is_anc_out
)
{
    static const uint8_t dotdot[2] = {'.', '.'};
    uint32_t walk = cur_ino;

    *is_anc_out = false;
    for (uint32_t steps = 0U; steps < vol->inode_count; ++steps) {
        if (walk == anc_ino) {
            *is_anc_out = true;
            return MICROS_VFS_RESULT_OK;
        }
        if (walk == MICROS_MFS_ROOT_INODE) {
            return MICROS_VFS_RESULT_OK;
        }
        enum micros_vfs_result r = mfsb_read_inode(state, io, vol, walk, &mfsb_ino_helper);

        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (!vfs_mode_is_directory(mfsb_ino_helper.mode)) {
            return MICROS_VFS_RESULT_OK;
        }
        uint32_t parent_ino = 0U;

        r = mfsb_dir_find(state, io, vol, &mfsb_ino_helper, dotdot, 2U, &parent_ino, NULL, NULL);
        if (r != MICROS_VFS_RESULT_OK) {
            return r == MICROS_VFS_RESULT_NOT_FOUND ? MICROS_VFS_RESULT_IO : r;
        }
        if (parent_ino == walk) {
            return MICROS_VFS_RESULT_OK;
        }
        walk = parent_ino;
    }
    return MICROS_VFS_RESULT_IO;
}

static enum micros_vfs_result mfsb_dir_add(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    uint32_t dir_ino,
    struct micros_mfs_disk_inode *dir,
    uint32_t child_ino,
    uint32_t child_mode,
    const uint8_t *name,
    size_t name_len
)
{
    if (name_len == 0U || name_len > MICROS_MFS_NAME_MAX) {
        return MICROS_VFS_RESULT_RANGE;
    }
    uint32_t nblks = (uint32_t)((dir->size + MICROS_MFS_BLOCK_SIZE - 1U) / MICROS_MFS_BLOCK_SIZE);

    if (nblks > MICROS_MFS_DIRECTORY_BLOCKS_MAX) {
        nblks = MICROS_MFS_DIRECTORY_BLOCKS_MAX;
    }
    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum micros_vfs_result r = mfsb_map_lblock(state, io, vol, dir, lb, false, &pb, &dirty);

        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = mfsb_read_blk(state, io, vol, pb, mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        for (uint32_t s = 0U; s < MICROS_MFS_DIRENTS_PER_BLOCK; ++s) {
            if (mfsb_blk0.dirents[s].inode == 0U) {
                struct micros_mfs_dirent *de = &mfsb_blk0.dirents[s];

                vfs_zero_bytes(de, sizeof(*de));
                de->inode = child_ino;
                de->name_len = (uint16_t)name_len;
                de->file_type = mfsb_mode_to_dtype(child_mode);
                vfs_copy_bytes(de->name, name, name_len);
                return mfsb_write_blk(state, io, vol, pb, mfsb_blk0.bytes);
            }
        }
    }
    if (nblks >= MICROS_MFS_DIRECTORY_BLOCKS_MAX) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    uint32_t pb = 0U;
    bool dirty = false;
    enum micros_vfs_result r = mfsb_map_lblock(state, io, vol, dir, nblks, true, &pb, &dirty);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    vfs_zero_bytes(mfsb_blk0.bytes, MICROS_MFS_BLOCK_SIZE);
    mfsb_blk0.dirents[0].inode = child_ino;
    mfsb_blk0.dirents[0].name_len = (uint16_t)name_len;
    mfsb_blk0.dirents[0].file_type = mfsb_mode_to_dtype(child_mode);
    vfs_copy_bytes(mfsb_blk0.dirents[0].name, name, name_len);
    r = mfsb_write_blk(state, io, vol, pb, mfsb_blk0.bytes);
    if (r != MICROS_VFS_RESULT_OK) {
        (void)mfsb_free_inode_blocks_from(state, io, vol, dir, nblks);
        return r;
    }
    uint64_t old_size = dir->size;

    dir->size = (uint64_t)(nblks + 1U) * MICROS_MFS_BLOCK_SIZE;
    r = mfsb_write_inode(state, io, vol, dir_ino, dir);
    if (r != MICROS_VFS_RESULT_OK) {
        dir->size = old_size;
        (void)mfsb_free_inode_blocks_from(state, io, vol, dir, nblks);
    }
    return r;
}

static enum micros_vfs_result mfsb_dir_is_empty(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_mfs_blk_vol *vol,
    struct micros_mfs_disk_inode *dir,
    bool *empty_out
)
{
    uint32_t nblks = (uint32_t)((dir->size + MICROS_MFS_BLOCK_SIZE - 1U) / MICROS_MFS_BLOCK_SIZE);

    if (nblks > MICROS_MFS_DIRECTORY_BLOCKS_MAX) {
        nblks = MICROS_MFS_DIRECTORY_BLOCKS_MAX;
    }
    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum micros_vfs_result r = mfsb_map_lblock(state, io, vol, dir, lb, false, &pb, &dirty);

        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = mfsb_read_blk(state, io, vol, pb, mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        for (uint32_t s = 0U; s < MICROS_MFS_DIRENTS_PER_BLOCK; ++s) {
            const struct micros_mfs_dirent *de = &mfsb_blk0.dirents[s];

            if (de->inode == 0U) {
                continue;
            }
            if ((de->name_len == 1U && de->name[0] == '.')
                || (de->name_len == 2U && de->name[0] == '.' && de->name[1] == '.')) {
                continue;
            }
            *empty_out = false;
            return MICROS_VFS_RESULT_OK;
        }
    }
    *empty_out = true;
    return MICROS_VFS_RESULT_OK;
}

/* ---------- Mount, Remount & Unmount ---------- */

enum micros_vfs_result vfs_mfs_blk_mount(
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
    uint8_t vslot = MICROS_VFS_MFS_BLK_CAPACITY;

    for (uint8_t i = 0U; i < MICROS_VFS_MFS_BLK_CAPACITY; ++i) {
        if (state->mfs_vols[i].in_use == 0U) {
            vslot = i;
            break;
        }
    }
    if (vslot >= MICROS_VFS_MFS_BLK_CAPACITY) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    uint64_t dev_bytes = vfs_blk_dev_size_bytes_ex(state, dev_kind, dev_slot);
    uint64_t dev_blocks = dev_bytes / MICROS_MFS_BLOCK_SIZE;

    if (dev_blocks < MICROS_MFS_MIN_TOTAL_BLOCKS) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    enum micros_vfs_result r = vfs_blk_read_block_ex(
        state, io, dev_kind, dev_slot, 0U, mfsb_blk1.bytes
    );

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    const struct micros_mfs_superblock *sb = &mfsb_blk1.sb;
    uint64_t exp_csum = mfsb_fnv1a(sb, offsetof(struct micros_mfs_superblock, checksum));

    if (
        sb->magic != MICROS_MFS_MAGIC
        || sb->version != MICROS_MFS_ONDISK_VERSION
        || sb->block_size != MICROS_MFS_BLOCK_SIZE
        || sb->total_blocks < MICROS_MFS_MIN_TOTAL_BLOCKS
        || sb->total_blocks > MICROS_MFS_MAX_TOTAL_BLOCKS
        || (uint64_t)sb->total_blocks > dev_blocks
        || sb->inode_count != MICROS_MFS_INODE_CAPACITY
        || sb->imap_block != MICROS_MFS_IMAP_BLOCK
        || sb->zmap_block != MICROS_MFS_ZMAP_BLOCK
        || sb->inode_table_block != MICROS_MFS_INODE_TABLE_BLOCK
        || sb->first_data_block != MICROS_MFS_FIRST_DATA_BLOCK
        || (sb->mount_state != MICROS_MFS_STATE_CLEAN && sb->mount_state != MICROS_MFS_STATE_DIRTY)
        || sb->commit_seq == 0U
        || !vfs_bytes_are_zero(sb->reserved, sizeof(sb->reserved))
        || sb->checksum != exp_csum
    ) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    struct micros_vfs_mfs_blk_vol *vol = &state->mfs_vols[vslot];

    vfs_zero_bytes(vol, sizeof(*vol));
    vol->in_use = 1U;
    vol->readonly = readonly ? 1U : 0U;
    vol->mount_id = mount_id;
    vol->dev_kind = (uint8_t)dev_kind;
    vol->dev_slot = dev_slot;
    vol->total_blocks = sb->total_blocks;
    vol->inode_count = sb->inode_count;
    vol->imap_block = sb->imap_block;
    vol->zmap_block = sb->zmap_block;
    vol->inode_table_block = sb->inode_table_block;
    vol->first_data_block = sb->first_data_block;
    vol->data_end = sb->total_blocks - (uint32_t)MICROS_MFS_JOURNAL_BLOCKS;
    vol->mount_generation = sb->mount_generation + 1U;
    vol->commit_seq = sb->commit_seq;

    /* Read and validate root inode BEFORE marking the on-disk superblock DIRTY. */
    r = mfsb_read_inode(state, io, vol, MICROS_MFS_ROOT_INODE, &mfsb_ino_helper);
    if (r != MICROS_VFS_RESULT_OK || !mfsb_inode_is_valid(&mfsb_ino_helper)
        || !vfs_mode_is_directory(mfsb_ino_helper.mode) || mfsb_ino_helper.nlink < 2U) {
        vfs_zero_bytes(vol, sizeof(*vol));
        return r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_MALFORMED;
    }
    if (!readonly) {
        mfsb_blk1.sb.mount_state = MICROS_MFS_STATE_DIRTY;
        mfsb_blk1.sb.mount_generation = vol->mount_generation;
        mfsb_blk1.sb.checksum = mfsb_fnv1a(
            &mfsb_blk1.sb, offsetof(struct micros_mfs_superblock, checksum)
        );
        r = mfsb_write_blk(state, io, vol, 0U, mfsb_blk1.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            vfs_zero_bytes(vol, sizeof(*vol));
            return r;
        }
    }
    vfs_blk_dev_set_mounted_ex(state, dev_kind, dev_slot, true);
    *vol_slot_out = vslot;
    *root_node_out = mfsb_make_node(mount_id, mfsb_ino_helper.generation, MICROS_MFS_ROOT_INODE);
    *root_mode_out = mfsb_ino_helper.mode;
    *root_owner_out = (uint64_t)mfsb_ino_helper.uid | ((uint64_t)mfsb_ino_helper.gid << 32);
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_mfs_blk_set_readonly(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot,
    bool readonly
)
{
    if (vol_slot >= MICROS_VFS_MFS_BLK_CAPACITY || state->mfs_vols[vol_slot].in_use == 0U) {
        return MICROS_VFS_RESULT_STATE;
    }
    struct micros_vfs_mfs_blk_vol *vol = &state->mfs_vols[vol_slot];

    if ((vol->readonly != 0U) == readonly) {
        return MICROS_VFS_RESULT_OK;
    }
    if (readonly) {
        /* rw -> ro: mark superblock CLEAN and sync while still writable. */
        enum micros_vfs_result r = mfsb_read_blk(state, io, vol, 0U, mfsb_blk0.bytes);

        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        mfsb_blk0.sb.mount_state = MICROS_MFS_STATE_CLEAN;
        mfsb_blk0.sb.commit_seq = vol->commit_seq;
        mfsb_blk0.sb.checksum = mfsb_fnv1a(
            &mfsb_blk0.sb, offsetof(struct micros_mfs_superblock, checksum)
        );
        r = mfsb_write_blk(state, io, vol, 0U, mfsb_blk0.bytes);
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
    /* ro -> rw: verify backing device is writable, mark superblock DIRTY. */
    if (vfs_blk_dev_is_readonly_ex(
            state, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
        )) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    enum micros_vfs_result r = mfsb_read_blk(state, io, vol, 0U, mfsb_blk0.bytes);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    vol->readonly = 0U;
    ++vol->mount_generation;
    mfsb_blk0.sb.mount_state = MICROS_MFS_STATE_DIRTY;
    mfsb_blk0.sb.mount_generation = vol->mount_generation;
    mfsb_blk0.sb.checksum = mfsb_fnv1a(
        &mfsb_blk0.sb, offsetof(struct micros_mfs_superblock, checksum)
    );
    r = mfsb_write_blk(state, io, vol, 0U, mfsb_blk0.bytes);
    if (r != MICROS_VFS_RESULT_OK) {
        vol->readonly = 1U;
        return r;
    }
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_mfs_blk_unmount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot
)
{
    if (vol_slot >= MICROS_VFS_MFS_BLK_CAPACITY || state->mfs_vols[vol_slot].in_use == 0U) {
        return MICROS_VFS_RESULT_STATE;
    }
    struct micros_vfs_mfs_blk_vol *vol = &state->mfs_vols[vol_slot];

    if (vol->readonly == 0U) {
        if (mfsb_read_blk(state, io, vol, 0U, mfsb_blk0.bytes) == MICROS_VFS_RESULT_OK) {
            mfsb_blk0.sb.mount_state = MICROS_MFS_STATE_CLEAN;
            mfsb_blk0.sb.commit_seq = vol->commit_seq;
            mfsb_blk0.sb.checksum = mfsb_fnv1a(
                &mfsb_blk0.sb, offsetof(struct micros_mfs_superblock, checksum)
            );
            (void)mfsb_write_blk(state, io, vol, 0U, mfsb_blk0.bytes);
        }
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

/* ---------- VFS Backend Call Dispatch ---------- */

static void mfsb_fail(struct micros_vfs_ramfs_response *resp, enum micros_vfs_result r)
{
    switch (r) {
    case MICROS_VFS_RESULT_NOT_FOUND: resp->result = MICROS_RAMFS_RESULT_NOT_FOUND; break;
    case MICROS_VFS_RESULT_EXISTS: resp->result = MICROS_RAMFS_RESULT_EXISTS; break;
    case MICROS_VFS_RESULT_NOT_DIRECTORY: resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY; break;
    case MICROS_VFS_RESULT_IS_DIRECTORY: resp->result = MICROS_RAMFS_RESULT_IS_DIRECTORY; break;
    case MICROS_VFS_RESULT_NOT_EMPTY: resp->result = MICROS_RAMFS_RESULT_NOT_EMPTY; break;
    case MICROS_VFS_RESULT_NO_SPACE: resp->result = MICROS_RAMFS_RESULT_NO_SPACE; break;
    case MICROS_VFS_RESULT_RANGE: resp->result = MICROS_RAMFS_RESULT_RANGE; break;
    case MICROS_VFS_RESULT_MALFORMED: resp->result = MICROS_RAMFS_RESULT_MALFORMED; break;
    default:
        resp->result = MICROS_RAMFS_RESULT_STATE;
        resp->failure = MICROS_VFS_RESULT_IO;
        break;
    }
}

static void mfsb_fill_node_resp(
    uint8_t mid,
    uint32_t ino,
    const struct micros_mfs_disk_inode *in,
    struct micros_vfs_ramfs_response *resp
)
{
    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->node = mfsb_make_node(mid, in->generation, (uint16_t)ino);
    resp->mode = in->mode;
    resp->file_size = (vfs_mode_is_directory(in->mode) || vfs_mode_is_fifo(in->mode)
                       || vfs_mode_is_socket(in->mode))
        ? 0U : in->size;
    resp->position = (uint64_t)in->uid | ((uint64_t)in->gid << 32);
    resp->count = 0U;
}

static enum micros_vfs_result mfsb_resolve_inode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node,
    struct micros_vfs_mfs_blk_vol **vol_out,
    uint32_t *ino_out,
    struct micros_mfs_disk_inode *inode_out
)
{
    struct micros_vfs_mfs_blk_vol *vol = mfsb_vol_for_node(state, node);
    uint16_t ino = mfsb_node_ino(node);
    uint32_t gen = mfsb_node_gen(node);

    if (vol == NULL || ino < MICROS_MFS_ROOT_INODE || ino >= vol->inode_count || gen == 0U) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    enum micros_vfs_result r = mfsb_read_inode(state, io, vol, ino, inode_out);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (inode_out->generation != gen) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    if (!mfsb_inode_is_valid(inode_out)) {
        return MICROS_VFS_RESULT_IO;
    }
    *vol_out = vol;
    *ino_out = ino;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_backend_status vfs_mfs_blk_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    struct micros_vfs_mfs_blk_vol *vol = NULL;
    struct micros_mfs_disk_inode *in_ptr = &mfsb_ino_main;
    uint32_t ino = 0U;
    enum micros_vfs_result r;

    #define in (*in_ptr)

    if (state == NULL || req == NULL || resp == NULL) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    vfs_zero_bytes(resp, sizeof(*resp));

    switch (req->operation) {
    case MICROS_VFS_RAMFS_LOOKUP: {
        const uint8_t *path = req->path != NULL ? req->path : state->client_page;

        r = mfsb_resolve_inode(state, io, req->start, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->length < 2U || path[req->length - 1U] != 0U) {
            resp->result = MICROS_RAMFS_RESULT_MALFORMED;
            return MICROS_VFS_BACKEND_OK;
        }
        size_t len = (size_t)(req->length - 1U);
        size_t pos = 0U;
        uint64_t root_handle = (req->root != 0U && vfs_node_is_tmpfs(req->root)
                                && vfs_tmpfs_node_mount_id(req->root) == vol->mount_id)
            ? req->root
            : state->mounts[vol->mount_id].root_node;

        if (path[0] == '/') {
            struct micros_vfs_mfs_blk_vol *rvol = NULL;

            r = mfsb_resolve_inode(state, io, root_handle, &rvol, &ino, &in);
            if (r != MICROS_VFS_RESULT_OK || rvol != vol) {
                mfsb_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_NOT_FOUND);
                return MICROS_VFS_BACKEND_OK;
            }
        } else {
            if (in.nlink == 0U) {
                resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
                return MICROS_VFS_BACKEND_OK;
            }
            if (vfs_mode_is_directory(in.mode)
                && req->root != 0U && vfs_node_is_tmpfs(req->root)
                && vfs_tmpfs_node_mount_id(req->root) == vol->mount_id) {
                bool is_anc = false;

                r = mfsb_dir_is_ancestor(
                    state, io, vol, mfsb_node_ino(req->root), ino, &is_anc
                );
                if (r != MICROS_VFS_RESULT_OK) {
                    mfsb_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (!is_anc) {
                    resp->result = MICROS_RAMFS_RESULT_RANGE;
                    return MICROS_VFS_BACKEND_OK;
                }
            }
        }
        while (pos < len) {
            while (pos < len && path[pos] == '/') {
                ++pos;
            }
            if (pos >= len) {
                break;
            }
            if (!vfs_mode_is_directory(in.mode)) {
                resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
                return MICROS_VFS_BACKEND_OK;
            }
            if (in.nlink == 0U) {
                resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
                return MICROS_VFS_BACKEND_OK;
            }
            size_t cs = pos;

            while (pos < len && path[pos] != '/') {
                ++pos;
            }
            size_t clen = pos - cs;

            if (clen > MICROS_MFS_NAME_MAX) {
                resp->result = MICROS_RAMFS_RESULT_RANGE;
                return MICROS_VFS_BACKEND_OK;
            }
            if (clen == 1U && path[cs] == '.') {
                continue;
            }
            if (clen == 2U && path[cs] == '.' && path[cs + 1U] == '.'
                && mfsb_make_node(vol->mount_id, in.generation, (uint16_t)ino) == root_handle) {
                continue;
            }
            uint32_t next_ino = 0U;

            r = mfsb_dir_find(state, io, vol, &in, path + cs, clen, &next_ino, NULL, NULL);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            ino = next_ino;
            r = mfsb_read_inode(state, io, vol, ino, &in);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!mfsb_inode_is_valid(&in)) {
                mfsb_fail(resp, MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
            if (vfs_mode_is_symlink(in.mode) && pos < len) {
                resp->result = MICROS_RAMFS_RESULT_SYMLINK;
                return MICROS_VFS_BACKEND_OK;
            }
        }
        mfsb_fill_node_resp(vol->mount_id, ino, &in, resp);
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_CREATE:
    case MICROS_VFS_RAMFS_MKDIR:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK: {
        const uint8_t *name = req->path != NULL ? req->path : state->client_page;

        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(in.mode)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (in.nlink == 0U) {
            resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->length < 2U) {
            resp->result = MICROS_RAMFS_RESULT_MALFORMED;
            return MICROS_VFS_BACKEND_OK;
        }
        size_t nlen = (size_t)(req->length - 1U);

        if (nlen > MICROS_MFS_NAME_MAX) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        r = mfsb_dir_find(state, io, vol, &in, name, nlen, NULL, NULL, NULL);
        if (r == MICROS_VFS_RESULT_OK) {
            resp->result = MICROS_RAMFS_RESULT_EXISTS;
            return MICROS_VFS_BACKEND_OK;
        }
        if (r != MICROS_VFS_RESULT_NOT_FOUND) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t child_ino = 0U;
        struct micros_mfs_disk_inode *child_ptr = &mfsb_ino_aux0;
        #define child (*child_ptr)

        r = mfsb_alloc_inode(state, io, vol, req->mode, req->uid, req->gid, &child_ino, &child);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->operation == MICROS_VFS_RAMFS_MKDIR) {
            uint32_t db = 0U;

            r = mfsb_alloc_block(state, io, vol, &db);
            if (r != MICROS_VFS_RESULT_OK) {
                child.nlink = 0U;
                (void)mfsb_reclaim_inode(state, io, vol, child_ino, &child);
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            vfs_zero_bytes(mfsb_blk0.bytes, MICROS_MFS_BLOCK_SIZE);
            mfsb_blk0.dirents[0].inode = child_ino;
            mfsb_blk0.dirents[0].name_len = 1U;
            mfsb_blk0.dirents[0].file_type = MICROS_MFS_DTYPE_DIR;
            mfsb_blk0.dirents[0].name[0] = '.';
            mfsb_blk0.dirents[1].inode = ino;
            mfsb_blk0.dirents[1].name_len = 2U;
            mfsb_blk0.dirents[1].file_type = MICROS_MFS_DTYPE_DIR;
            mfsb_blk0.dirents[1].name[0] = '.';
            mfsb_blk0.dirents[1].name[1] = '.';
            r = mfsb_write_blk(state, io, vol, db, mfsb_blk0.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                (void)mfsb_free_block(state, io, vol, db);
                child.nlink = 0U;
                (void)mfsb_reclaim_inode(state, io, vol, child_ino, &child);
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            child.direct[0] = db;
            child.size = MICROS_MFS_BLOCK_SIZE;
            r = mfsb_write_inode(state, io, vol, child_ino, &child);
            if (r != MICROS_VFS_RESULT_OK) {
                child.nlink = 0U;
                (void)mfsb_reclaim_inode(state, io, vol, child_ino, &child);
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
        }
        r = mfsb_dir_add(state, io, vol, ino, &in, child_ino, child.mode, name, nlen);
        if (r != MICROS_VFS_RESULT_OK) {
            child.nlink = 0U;
            (void)mfsb_reclaim_inode(state, io, vol, child_ino, &child);
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->operation == MICROS_VFS_RAMFS_MKDIR) {
            ++in.nlink;
            r = mfsb_write_inode(state, io, vol, ino, &in);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
        }
        ++vol->commit_seq;
        if (req->operation == MICROS_VFS_RAMFS_CREATE) {
            mfsb_fill_node_resp(vol->mount_id, child_ino, &child, resp);
        } else {
            resp->result = MICROS_RAMFS_RESULT_OK;
        }
        #undef child
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_SYMLINK: {
        const uint8_t *buf = req->path != NULL ? req->path : state->backend_page;

        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(in.mode)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (in.nlink == 0U) {
            resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->length < 2U || req->count == 0U || req->count > MICROS_MFS_SYMLINK_MAX) {
            resp->result = MICROS_RAMFS_RESULT_MALFORMED;
            return MICROS_VFS_BACKEND_OK;
        }
        size_t nlen = (size_t)(req->length - 1U);

        if (nlen > MICROS_MFS_NAME_MAX) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        r = mfsb_dir_find(state, io, vol, &in, buf, nlen, NULL, NULL, NULL);
        if (r == MICROS_VFS_RESULT_OK) {
            resp->result = MICROS_RAMFS_RESULT_EXISTS;
            return MICROS_VFS_BACKEND_OK;
        }
        if (r != MICROS_VFS_RESULT_NOT_FOUND) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t child_ino = 0U;
        uint32_t db = 0U;
        struct micros_mfs_disk_inode *sym_child = &mfsb_ino_aux0;

        r = mfsb_alloc_block(state, io, vol, &db);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        vfs_zero_bytes(mfsb_blk0.bytes, MICROS_MFS_BLOCK_SIZE);
        vfs_copy_bytes(mfsb_blk0.bytes, buf + req->length, req->count);
        r = mfsb_write_blk(state, io, vol, db, mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            (void)mfsb_free_block(state, io, vol, db);
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        r = mfsb_alloc_inode(
            state, io, vol, MICROS_MFS_MODE_SYMLINK | UINT32_C(0777),
            req->uid, req->gid, &child_ino, sym_child
        );
        if (r != MICROS_VFS_RESULT_OK) {
            (void)mfsb_free_block(state, io, vol, db);
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        sym_child->direct[0] = db;
        sym_child->size = req->count;
        r = mfsb_write_inode(state, io, vol, child_ino, sym_child);
        if (r == MICROS_VFS_RESULT_OK) {
            r = mfsb_dir_add(state, io, vol, ino, &in, child_ino, sym_child->mode, buf, nlen);
        }
        if (r != MICROS_VFS_RESULT_OK) {
            sym_child->nlink = 0U;
            (void)mfsb_reclaim_inode(state, io, vol, child_ino, sym_child);
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        ++vol->commit_seq;
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_READLINK: {
        uint8_t *dst = req->direct_buf != NULL ? req->direct_buf : state->backend_page;

        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_symlink(in.mode) || in.direct[0] == 0U || req->count == 0U) {
            resp->result = MICROS_RAMFS_RESULT_MALFORMED;
            return MICROS_VFS_BACKEND_OK;
        }
        r = mfsb_read_blk(state, io, vol, in.direct[0], mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        size_t copy_len = in.size < req->count ? (size_t)in.size : (size_t)req->count;

        vfs_copy_bytes(dst, mfsb_blk0.bytes, copy_len);
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)copy_len;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_READ:
    case MICROS_VFS_RAMFS_WRITE: {
        uint8_t *buf = req->direct_buf != NULL ? req->direct_buf : state->backend_page;
        bool is_write = req->operation == MICROS_VFS_RAMFS_WRITE;

        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->count > MICROS_VFS_TRANSFER_MAX) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if (is_write) {
            if (req->file_offset > MICROS_MFS_FILE_SIZE_MAX
                || req->count > MICROS_MFS_FILE_SIZE_MAX - req->file_offset) {
                resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
                return MICROS_VFS_BACKEND_OK;
            }
            size_t done = 0U;
            bool inode_dirty = false;
            enum micros_vfs_result werr = MICROS_VFS_RESULT_OK;

            while (done < req->count) {
                uint64_t pos = req->file_offset + done;
                uint32_t lblk = (uint32_t)(pos / MICROS_MFS_BLOCK_SIZE);
                size_t boff = (size_t)(pos % MICROS_MFS_BLOCK_SIZE);
                size_t chunk = MICROS_MFS_BLOCK_SIZE - boff;

                if (chunk > req->count - done) {
                    chunk = req->count - done;
                }
                uint32_t pb = 0U;

                werr = mfsb_map_lblock(state, io, vol, &in, lblk, true, &pb, &inode_dirty);
                if (werr != MICROS_VFS_RESULT_OK) {
                    break;
                }
                if (boff != 0U || chunk != MICROS_MFS_BLOCK_SIZE) {
                    werr = mfsb_read_blk(state, io, vol, pb, mfsb_blk0.bytes);
                    if (werr != MICROS_VFS_RESULT_OK) {
                        break;
                    }
                }
                vfs_copy_bytes(&mfsb_blk0.bytes[boff], buf + done, chunk);
                werr = mfsb_write_blk(state, io, vol, pb, mfsb_blk0.bytes);
                if (werr != MICROS_VFS_RESULT_OK) {
                    break;
                }
                done += chunk;
            }
            if (werr != MICROS_VFS_RESULT_OK) {
                /* Never grow on-disk in.size when returning an error (VFS keeps old vnode->size);
                 * roll back any newly allocated blocks at or beyond original in.size. */
                uint32_t keep = (uint32_t)(
                    (in.size + MICROS_MFS_BLOCK_SIZE - 1U) / MICROS_MFS_BLOCK_SIZE
                );

                (void)mfsb_free_inode_blocks_from(state, io, vol, &in, keep);
                if (inode_dirty) {
                    (void)mfsb_write_inode(state, io, vol, ino, &in);
                }
                mfsb_fail(resp, werr);
                return MICROS_VFS_BACKEND_OK;
            }
            if (req->file_offset + done > in.size) {
                in.size = req->file_offset + done;
                inode_dirty = true;
            }
            if (inode_dirty) {
                r = mfsb_write_inode(state, io, vol, ino, &in);
                if (r != MICROS_VFS_RESULT_OK) {
                    mfsb_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
            }
            ++vol->commit_seq;
            resp->result = MICROS_RAMFS_RESULT_OK;
            resp->count = (uint32_t)done;
            resp->file_size = in.size;
            resp->position = req->file_offset + done;
            return MICROS_VFS_BACKEND_OK;
        }
        uint64_t avail = req->file_offset < in.size ? (in.size - req->file_offset) : 0U;
        size_t want = avail < req->count ? (size_t)avail : (size_t)req->count;
        size_t done = 0U;

        while (done < want) {
            uint64_t pos = req->file_offset + done;
            uint32_t lblk = (uint32_t)(pos / MICROS_MFS_BLOCK_SIZE);
            size_t boff = (size_t)(pos % MICROS_MFS_BLOCK_SIZE);
            size_t chunk = MICROS_MFS_BLOCK_SIZE - boff;

            if (chunk > want - done) {
                chunk = want - done;
            }
            uint32_t pb = 0U;
            bool dirty = false;

            r = mfsb_map_lblock(state, io, vol, &in, lblk, false, &pb, &dirty);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (pb == 0U) {
                vfs_zero_bytes(buf + done, chunk);
            } else {
                r = mfsb_read_blk(state, io, vol, pb, mfsb_blk0.bytes);
                if (r != MICROS_VFS_RESULT_OK) {
                    mfsb_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                vfs_copy_bytes(buf + done, &mfsb_blk0.bytes[boff], chunk);
            }
            done += chunk;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)done;
        resp->file_size = in.size;
        resp->position = req->file_offset + done;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_GETDENTS: {
        uint8_t *out = req->direct_buf != NULL ? req->direct_buf : state->backend_page;
        size_t rec_size = MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
        uint64_t dir_end = vfs_node_directory_end(state, req->node);

        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(in.mode)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t nblks = (uint32_t)((in.size + MICROS_MFS_BLOCK_SIZE - 1U) / MICROS_MFS_BLOCK_SIZE);

        if (nblks > MICROS_MFS_DIRECTORY_BLOCKS_MAX) {
            nblks = MICROS_MFS_DIRECTORY_BLOCKS_MAX;
        }
        uint64_t total_slots = (uint64_t)nblks * MICROS_MFS_DIRENTS_PER_BLOCK;
        uint64_t cursor = req->cursor;
        size_t written = 0U;

        while (cursor < total_slots && written + rec_size <= req->count) {
            uint32_t lb = (uint32_t)(cursor / MICROS_MFS_DIRENTS_PER_BLOCK);
            uint32_t s = (uint32_t)(cursor % MICROS_MFS_DIRENTS_PER_BLOCK);
            uint32_t pb = 0U;
            bool dirty = false;

            r = mfsb_map_lblock(state, io, vol, &in, lb, false, &pb, &dirty);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (pb == 0U) {
                cursor = ((uint64_t)lb + 1U) * MICROS_MFS_DIRENTS_PER_BLOCK;
                continue;
            }
            r = mfsb_read_blk(state, io, vol, pb, mfsb_blk1.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            const struct micros_mfs_dirent *de = &mfsb_blk1.dirents[s];

            ++cursor;
            if (de->inode == 0U || de->name_len == 0U || de->name_len > MICROS_MFS_NAME_MAX) {
                continue;
            }
            r = mfsb_read_inode(state, io, vol, de->inode, &mfsb_ino_aux0);
            if (r != MICROS_VFS_RESULT_OK || !mfsb_inode_is_valid(&mfsb_ino_aux0)) {
                mfsb_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
            uint8_t *rec = out + written;

            vfs_zero_bytes(rec, rec_size);
            mfsb_store_u64(rec + 0, mfsb_make_node(vol->mount_id, mfsb_ino_aux0.generation, (uint16_t)de->inode));
            mfsb_store_u32(rec + 8, mfsb_ino_aux0.mode);
            mfsb_store_u32(rec + 12, de->name_len);
            vfs_copy_bytes(rec + 16, de->name, de->name_len);
            written += rec_size;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)written;
        resp->position = cursor >= total_slots ? dir_end : cursor;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_PUTNODE:
        /* When the last local VFS vnode reference drops on an unlinked inode, reclaim on disk. */
        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r == MICROS_VFS_RESULT_OK && in.nlink == 0U && !mfsb_node_is_open(state, req->node)) {
            (void)mfsb_reclaim_inode(state, io, vol, ino, &in);
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR: {
        const uint8_t *name = req->path != NULL ? req->path : state->client_page;
        bool is_rmdir = req->operation == MICROS_VFS_RAMFS_RMDIR;

        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(in.mode)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (in.nlink == 0U) {
            resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
            return MICROS_VFS_BACKEND_OK;
        }
        size_t nlen = (size_t)(req->length - 1U);

        if (nlen == 0U || nlen > MICROS_MFS_NAME_MAX) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t child_ino = 0U;
        uint32_t dblk = 0U;
        uint32_t dslot = 0U;

        r = mfsb_dir_find(state, io, vol, &in, name, nlen, &child_ino, &dblk, &dslot);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        struct micros_mfs_disk_inode *u_child = &mfsb_ino_aux0;

        r = mfsb_read_inode(state, io, vol, child_ino, u_child);
        if (r != MICROS_VFS_RESULT_OK || !mfsb_inode_is_valid(u_child)) {
            mfsb_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_rmdir) {
            if (!vfs_mode_is_directory(u_child->mode)) {
                resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
                return MICROS_VFS_BACKEND_OK;
            }
            bool empty = false;

            r = mfsb_dir_is_empty(state, io, vol, u_child, &empty);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!empty) {
                resp->result = MICROS_RAMFS_RESULT_NOT_EMPTY;
                return MICROS_VFS_BACKEND_OK;
            }
            u_child->nlink = 0U;
            if (in.nlink > 2U) {
                --in.nlink;
            }
        } else {
            if (vfs_mode_is_directory(u_child->mode)) {
                resp->result = MICROS_RAMFS_RESULT_IS_DIRECTORY;
                return MICROS_VFS_BACKEND_OK;
            }
            if (u_child->nlink > 0U) {
                --u_child->nlink;
            }
        }
        r = mfsb_read_blk(state, io, vol, dblk, mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        vfs_zero_bytes(&mfsb_blk0.dirents[dslot], sizeof(struct micros_mfs_dirent));
        r = mfsb_write_blk(state, io, vol, dblk, mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_rmdir) {
            (void)mfsb_write_inode(state, io, vol, ino, &in);
        }
        uint64_t child_node = mfsb_make_node(vol->mount_id, u_child->generation, (uint16_t)child_ino);

        if (u_child->nlink == 0U && !mfsb_node_is_open(state, child_node)) {
            (void)mfsb_reclaim_inode(state, io, vol, child_ino, u_child);
        } else {
            (void)mfsb_write_inode(state, io, vol, child_ino, u_child);
        }
        ++vol->commit_seq;
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_LINK: {
        const uint8_t *name = req->path != NULL ? req->path : state->client_page;
        struct micros_vfs_mfs_blk_vol *tvol = NULL;
        struct micros_mfs_disk_inode *target = &mfsb_ino_aux0;
        uint32_t target_ino = 0U;

        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r == MICROS_VFS_RESULT_OK) {
            r = mfsb_resolve_inode(state, io, req->start, &tvol, &target_ino, target);
        }
        if (r != MICROS_VFS_RESULT_OK || tvol != vol) {
            mfsb_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(in.mode)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (in.nlink == 0U || target->nlink == 0U) {
            resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(target->mode)) {
            resp->result = MICROS_RAMFS_RESULT_IS_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        size_t nlen = (size_t)(req->length - 1U);

        if (nlen == 0U || nlen > MICROS_MFS_NAME_MAX) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        r = mfsb_dir_find(state, io, vol, &in, name, nlen, NULL, NULL, NULL);
        if (r == MICROS_VFS_RESULT_OK) {
            resp->result = MICROS_RAMFS_RESULT_EXISTS;
            return MICROS_VFS_BACKEND_OK;
        }
        if (r != MICROS_VFS_RESULT_NOT_FOUND) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        r = mfsb_dir_add(state, io, vol, ino, &in, target_ino, target->mode, name, nlen);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        ++target->nlink;
        r = mfsb_write_inode(state, io, vol, target_ino, target);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        ++vol->commit_seq;
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_RENAME: {
        const uint8_t *buf = req->path != NULL ? req->path : state->client_page;
        struct micros_vfs_mfs_blk_vol *nvol = NULL;
        struct micros_mfs_disk_inode *new_p = &mfsb_ino_aux0;
        struct micros_mfs_disk_inode *src = &mfsb_ino_aux1;
        struct micros_mfs_disk_inode *dst = &mfsb_ino_aux2;
        uint32_t new_pino = 0U;

        r = mfsb_resolve_inode(state, io, req->start, &vol, &ino, &in);
        if (r == MICROS_VFS_RESULT_OK) {
            r = mfsb_resolve_inode(state, io, req->root, &nvol, &new_pino, new_p);
        }
        if (r != MICROS_VFS_RESULT_OK || nvol != vol) {
            mfsb_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!vfs_mode_is_directory(in.mode) || !vfs_mode_is_directory(new_p->mode)) {
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        if (in.nlink == 0U || new_p->nlink == 0U) {
            resp->result = MICROS_RAMFS_RESULT_NOT_FOUND;
            return MICROS_VFS_BACKEND_OK;
        }
        const uint8_t *old_name = buf;
        size_t old_len = (size_t)(req->length - 1U);
        const uint8_t *new_name = buf + req->length;
        size_t new_len = (size_t)(req->count - 1U);

        if (old_len == 0U || old_len > MICROS_MFS_NAME_MAX
            || new_len == 0U || new_len > MICROS_MFS_NAME_MAX) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t src_ino = 0U, src_blk = 0U, src_slot = 0U;

        r = mfsb_dir_find(state, io, vol, &in, old_name, old_len, &src_ino, &src_blk, &src_slot);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        r = mfsb_read_inode(state, io, vol, src_ino, src);
        if (r != MICROS_VFS_RESULT_OK || !mfsb_inode_is_valid(src)) {
            mfsb_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(src->mode)) {
            bool is_anc = false;

            r = mfsb_dir_is_ancestor(state, io, vol, src_ino, new_pino, &is_anc);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (is_anc) {
                resp->result = MICROS_RAMFS_RESULT_MALFORMED;
                return MICROS_VFS_BACKEND_OK;
            }
        }
        uint32_t dst_ino = 0U, dst_blk = 0U, dst_slot = 0U;
        enum micros_vfs_result dr = mfsb_dir_find(
            state, io, vol, new_p, new_name, new_len, &dst_ino, &dst_blk, &dst_slot
        );
        if (dr != MICROS_VFS_RESULT_OK && dr != MICROS_VFS_RESULT_NOT_FOUND) {
            mfsb_fail(resp, dr);
            return MICROS_VFS_BACKEND_OK;
        }
        bool replaced_dir = false;

        if (dr == MICROS_VFS_RESULT_OK) {
            if (dst_ino == src_ino) {
                resp->result = MICROS_RAMFS_RESULT_OK;
                return MICROS_VFS_BACKEND_OK;
            }
            r = mfsb_read_inode(state, io, vol, dst_ino, dst);
            if (r != MICROS_VFS_RESULT_OK || !mfsb_inode_is_valid(dst)) {
                mfsb_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
            if (vfs_mode_is_directory(src->mode) && !vfs_mode_is_directory(dst->mode)) {
                resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
                return MICROS_VFS_BACKEND_OK;
            }
            if (!vfs_mode_is_directory(src->mode) && vfs_mode_is_directory(dst->mode)) {
                resp->result = MICROS_RAMFS_RESULT_IS_DIRECTORY;
                return MICROS_VFS_BACKEND_OK;
            }
            if (vfs_mode_is_directory(dst->mode)) {
                bool empty = false;

                r = mfsb_dir_is_empty(state, io, vol, dst, &empty);
                if (r != MICROS_VFS_RESULT_OK) {
                    mfsb_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (!empty) {
                    resp->result = MICROS_RAMFS_RESULT_NOT_EMPTY;
                    return MICROS_VFS_BACKEND_OK;
                }
                dst->nlink = 0U;
                replaced_dir = true;
            } else if (dst->nlink > 0U) {
                --dst->nlink;
            }
            r = mfsb_read_blk(state, io, vol, dst_blk, mfsb_blk0.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            mfsb_blk0.dirents[dst_slot].inode = src_ino;
            mfsb_blk0.dirents[dst_slot].file_type = mfsb_mode_to_dtype(src->mode);
            r = mfsb_write_blk(state, io, vol, dst_blk, mfsb_blk0.bytes);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            uint64_t dst_node = mfsb_make_node(vol->mount_id, dst->generation, (uint16_t)dst_ino);

            if (dst->nlink == 0U && !mfsb_node_is_open(state, dst_node)) {
                (void)mfsb_reclaim_inode(state, io, vol, dst_ino, dst);
            } else {
                (void)mfsb_write_inode(state, io, vol, dst_ino, dst);
            }
        } else {
            r = mfsb_dir_add(state, io, vol, new_pino, new_p, src_ino, src->mode, new_name, new_len);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (vfs_mode_is_directory(src->mode) && new_pino != ino) {
                ++new_p->nlink;
                (void)mfsb_write_inode(state, io, vol, new_pino, new_p);
            }
        }
        r = mfsb_read_blk(state, io, vol, src_blk, mfsb_blk0.bytes);
        if (r == MICROS_VFS_RESULT_OK) {
            vfs_zero_bytes(&mfsb_blk0.dirents[src_slot], sizeof(struct micros_mfs_dirent));
            r = mfsb_write_blk(state, io, vol, src_blk, mfsb_blk0.bytes);
        }
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_directory(src->mode)) {
            if (new_pino != ino || replaced_dir) {
                if (in.nlink > 2U) {
                    --in.nlink;
                    (void)mfsb_write_inode(state, io, vol, ino, &in);
                }
            }
            if (new_pino != ino && src->direct[0] != 0U
                && mfsb_read_blk(state, io, vol, src->direct[0], mfsb_blk0.bytes) == MICROS_VFS_RESULT_OK) {
                mfsb_blk0.dirents[1].inode = new_pino;
                (void)mfsb_write_blk(state, io, vol, src->direct[0], mfsb_blk0.bytes);
            }
        }
        ++vol->commit_seq;
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_TRUNCATE: {
        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        uint64_t new_size = req->file_offset;

        if (new_size > MICROS_MFS_FILE_SIZE_MAX) {
            resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
            return MICROS_VFS_BACKEND_OK;
        }
        if (new_size < in.size) {
            uint32_t keep = (uint32_t)((new_size + MICROS_MFS_BLOCK_SIZE - 1U) / MICROS_MFS_BLOCK_SIZE);

            r = mfsb_free_inode_blocks_from(state, io, vol, &in, keep);
            if (r != MICROS_VFS_RESULT_OK) {
                mfsb_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (keep > 0U && (new_size % MICROS_MFS_BLOCK_SIZE) != 0U) {
                uint32_t pb = 0U;
                bool dirty = false;

                r = mfsb_map_lblock(state, io, vol, &in, keep - 1U, false, &pb, &dirty);
                if (r == MICROS_VFS_RESULT_OK && pb != 0U) {
                    if (mfsb_read_blk(state, io, vol, pb, mfsb_blk0.bytes) == MICROS_VFS_RESULT_OK) {
                        size_t toff = (size_t)(new_size % MICROS_MFS_BLOCK_SIZE);

                        vfs_zero_bytes(&mfsb_blk0.bytes[toff], MICROS_MFS_BLOCK_SIZE - toff);
                        (void)mfsb_write_blk(state, io, vol, pb, mfsb_blk0.bytes);
                    }
                }
            }
        }
        in.size = new_size;
        r = mfsb_write_inode(state, io, vol, ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        ++vol->commit_seq;
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->file_size = in.size;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_FSYNC: {
        vol = mfsb_vol_for_node(state, req->node);
        if (vol == NULL) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        r = vfs_blk_sync_dev_ex(
            state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
        );
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
        } else {
            resp->result = MICROS_RAMFS_RESULT_OK;
        }
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_SETATTR: {
        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0U) {
            in.mode = (in.mode & MICROS_MFS_MODE_TYPE_MASK) | (req->mode & MICROS_MFS_MODE_PERMISSIONS);
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_UID) != 0U) {
            in.uid = req->uid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_GID) != 0U) {
            in.gid = req->gid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_ATIME) != 0U) {
            in.atime = req->atime_ns;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MTIME) != 0U) {
            in.mtime = req->mtime_ns;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_CTIME) != 0U) {
            in.ctime = req->ctime_ns;
        }
        r = mfsb_write_inode(state, io, vol, ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
        } else {
            ++vol->commit_seq;
            resp->result = MICROS_RAMFS_RESULT_OK;
        }
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_STAT_META: {
        r = mfsb_resolve_inode(state, io, req->node, &vol, &ino, &in);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = in.atime;
        resp->file_size = in.mtime;
        resp->position = in.ctime;
        resp->count = in.nlink;
        resp->mode = in.mode;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_STATVFS: {
        vol = mfsb_vol_for_node(state, req->node);
        if (vol == NULL) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        uint32_t bfree = 0U;
        uint32_t ffree = 0U;

        r = mfsb_read_blk(state, io, vol, vol->zmap_block, mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        for (uint32_t b = vol->first_data_block; b < vol->data_end; ++b) {
            if (!mfsb_bm_get(mfsb_blk0.bytes, b)) {
                ++bfree;
            }
        }
        r = mfsb_read_blk(state, io, vol, vol->imap_block, mfsb_blk0.bytes);
        if (r != MICROS_VFS_RESULT_OK) {
            mfsb_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        for (uint32_t i = MICROS_MFS_ROOT_INODE; i < vol->inode_count; ++i) {
            if (!mfsb_bm_get(mfsb_blk0.bytes, i)) {
                ++ffree;
            }
        }
        uint32_t data_total = vol->data_end > vol->first_data_block
            ? (vol->data_end - vol->first_data_block) : 0U;
        uint32_t total_files = vol->inode_count > 1U ? (vol->inode_count - 1U) : 0U;

        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = (uint64_t)MICROS_MFS_BLOCK_SIZE | ((uint64_t)data_total << 32);
        resp->file_size = (uint64_t)bfree | ((uint64_t)bfree << 32);
        resp->position = (uint64_t)total_files | ((uint64_t)ffree << 32);
        resp->count = MICROS_MFS_NAME_MAX;
        resp->mode = (uint32_t)(0x200U + vol->mount_id);
        return MICROS_VFS_BACKEND_OK;
    }
    default:
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    #undef in
}
