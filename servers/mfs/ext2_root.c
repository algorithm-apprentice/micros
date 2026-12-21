#include "servers/mfs/mfs_internal.h"

#include "lib/runtime/memory.h"
#include "micros/blk.h"

/* Native Linux ext2 Rev 0/1 root filesystem engine hosted inside servers/mfs/
 * (Milestone 19.1b). Shares mfs_state's O(1) hashed 4 KiB LRU block cache and
 * POSIX record lock table while supporting >1024 inodes, 255-byte filenames,
 * 1/2/4 KiB blocks, 128/256-byte inodes, direct/single/double/triple indirect
 * files with sparse holes, fast & slow symlinks, open-then-unlink reclamation,
 * VM swap-file pinning, RS live recovery (REOPEN/REPIN_SWAP), and Linux
 * e2fsck -fn clean unmount. */

enum {
    E2R_DIR_SIZE_MAX = 256U * 4096U,
    E2R_OPEN_MASK = EXT2_ROOT_OPEN_CAP - 1U,
};

struct e2r_dir_loc {
    uint32_t ino;
    uint32_t phys_blk;
    uint32_t off;
    uint32_t prev_off;
    bool has_prev;
};

static uint16_t e2r_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t e2r_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static void e2r_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void e2r_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

/* Keep wire generation strictly in 1..0x7fffffff so bit 63 never collides
 * with VFS_TMPFS_NODE_TAG when VFS packs (generation << 32) | (ino - 1). */
static uint32_t e2r_wire_gen(uint32_t disk_gen)
{
    uint32_t g = disk_gen & UINT32_C(0x7fffffff);

    return g != 0U ? g : 1U;
}

static uint32_t e2r_ts_sec(uint64_t ts_ns)
{
    uint64_t sec = ts_ns / UINT64_C(1000000000);

    if (sec > UINT32_MAX) {
        return UINT32_MAX;
    }
    return (uint32_t)sec;
}

static uint32_t e2r_nonzero_sec(uint64_t ts_ns, uint32_t fallback)
{
    uint32_t s = e2r_ts_sec(ts_ns);

    if (s != 0U) {
        return s;
    }
    return fallback != 0U ? fallback : UINT32_C(1700000000);
}

static bool e2r_name_valid(const char *bytes, size_t length)
{
    if (length == 0U || length > MFS_EXT2_NAME_MAX) {
        return false;
    }
    for (size_t i = 0U; i < length; ++i) {
        if (bytes[i] == '\0' || bytes[i] == '/') {
            return false;
        }
    }
    return true;
}

static bool e2r_mode_supported(uint32_t mode)
{
    uint32_t type = mode & MFS_MODE_TYPE_MASK;

    if ((mode & ~(MFS_MODE_TYPE_MASK | MFS_MODE_PERMISSIONS)) != 0U) {
        return false;
    }
    return type == MFS_MODE_REGULAR
        || type == MFS_MODE_DIRECTORY
        || type == MFS_MODE_SYMLINK
        || type == MFS_MODE_FIFO
        || type == MFS_MODE_SOCKET;
}

static bool e2r_inode_valid(const struct ext2_root_state *e2, const struct ext2_inode *in)
{
    uint32_t type = in->mode & MFS_MODE_TYPE_MASK;

    if (!e2r_mode_supported(in->mode) || in->size > MFS_FILE_SIZE_MAX) {
        return false;
    }
    if ((type == MFS_MODE_FIFO || type == MFS_MODE_SOCKET) && in->size != 0U) {
        return false;
    }
    if (type == MFS_MODE_SYMLINK
        && (in->size == 0U || in->size > MFS_SYMLINK_MAX)) {
        return false;
    }
    if (type == MFS_MODE_DIRECTORY
        && (in->size == 0U || (in->size % e2->sb.block_size) != 0U
            || in->size > E2R_DIR_SIZE_MAX)) {
        return false;
    }
    return true;
}

static bool e2r_is_fast_symlink(const struct ext2_inode *in)
{
    return (in->mode & MFS_MODE_TYPE_MASK) == MFS_MODE_SYMLINK
        && in->blocks_512 == 0U
        && in->size <= EXT2_FAST_SYMLINK_MAX;
}

/* Open-addressed hash table with backward-shift deletion (O(1), zero tombstones). */
static uint32_t e2r_open_hash(uint32_t ino)
{
    return (ino * UINT32_C(2654435761)) & E2R_OPEN_MASK;
}

static struct ext2_root_open *e2r_open_find(struct ext2_root_state *e2, uint32_t ino)
{
    uint32_t slot = e2r_open_hash(ino);

    for (uint32_t step = 0U; step < EXT2_ROOT_OPEN_CAP; ++step) {
        struct ext2_root_open *ent = &e2->open_table[(slot + step) & E2R_OPEN_MASK];

        if (ent->ino == 0U) {
            return NULL;
        }
        if (ent->ino == ino) {
            return ent;
        }
    }
    return NULL;
}

static const struct ext2_root_open *e2r_open_find_const(
    const struct ext2_root_state *e2, uint32_t ino
)
{
    uint32_t slot = e2r_open_hash(ino);

    for (uint32_t step = 0U; step < EXT2_ROOT_OPEN_CAP; ++step) {
        const struct ext2_root_open *ent = &e2->open_table[(slot + step) & E2R_OPEN_MASK];

        if (ent->ino == 0U) {
            return NULL;
        }
        if (ent->ino == ino) {
            return ent;
        }
    }
    return NULL;
}

static enum mfs_result e2r_open_inc(struct ext2_root_state *e2, uint32_t ino, uint32_t gen)
{
    uint32_t slot = e2r_open_hash(ino);

    for (uint32_t step = 0U; step < EXT2_ROOT_OPEN_CAP; ++step) {
        struct ext2_root_open *ent = &e2->open_table[(slot + step) & E2R_OPEN_MASK];

        if (ent->ino == ino) {
            if (ent->refs == UINT32_MAX) {
                return MFS_RESULT_RANGE;
            }
            ++ent->refs;
            ent->gen = gen;
            return MFS_RESULT_OK;
        }
        if (ent->ino == 0U) {
            if (e2->open_count >= EXT2_ROOT_OPEN_CAP - 1U) {
                return MFS_RESULT_NO_SPACE;
            }
            ent->ino = ino;
            ent->refs = 1U;
            ent->gen = gen;
            ++e2->open_count;
            return MFS_RESULT_OK;
        }
    }
    return MFS_RESULT_NO_SPACE;
}

static enum mfs_result e2r_open_set(
    struct ext2_root_state *e2, uint32_t ino, uint32_t gen, uint32_t refs
)
{
    uint32_t slot = e2r_open_hash(ino);

    for (uint32_t step = 0U; step < EXT2_ROOT_OPEN_CAP; ++step) {
        struct ext2_root_open *ent = &e2->open_table[(slot + step) & E2R_OPEN_MASK];

        if (ent->ino == ino) {
            ent->refs = refs;
            ent->gen = gen;
            return MFS_RESULT_OK;
        }
        if (ent->ino == 0U) {
            if (e2->open_count >= EXT2_ROOT_OPEN_CAP - 1U) {
                return MFS_RESULT_NO_SPACE;
            }
            ent->ino = ino;
            ent->refs = refs;
            ent->gen = gen;
            ++e2->open_count;
            return MFS_RESULT_OK;
        }
    }
    return MFS_RESULT_NO_SPACE;
}

static void e2r_open_remove_slot(struct ext2_root_state *e2, uint32_t hole)
{
    uint32_t cur = (hole + 1U) & E2R_OPEN_MASK;

    while (e2->open_table[cur].ino != 0U) {
        uint32_t home = e2r_open_hash(e2->open_table[cur].ino);
        uint32_t dist_cur = (cur - home) & E2R_OPEN_MASK;
        uint32_t dist_hole = (hole - home) & E2R_OPEN_MASK;

        if (dist_hole < dist_cur) {
            e2->open_table[hole] = e2->open_table[cur];
            hole = cur;
        }
        cur = (cur + 1U) & E2R_OPEN_MASK;
    }
    e2->open_table[hole].ino = 0U;
    e2->open_table[hole].refs = 0U;
    e2->open_table[hole].gen = 0U;
    --e2->open_count;
}

static uint32_t e2r_open_dec(struct ext2_root_state *e2, uint32_t ino)
{
    uint32_t slot = e2r_open_hash(ino);

    for (uint32_t step = 0U; step < EXT2_ROOT_OPEN_CAP; ++step) {
        uint32_t idx = (slot + step) & E2R_OPEN_MASK;
        struct ext2_root_open *ent = &e2->open_table[idx];

        if (ent->ino == 0U) {
            return 0U;
        }
        if (ent->ino == ino) {
            if (ent->refs > 1U) {
                --ent->refs;
                return ent->refs;
            }
            e2r_open_remove_slot(e2, idx);
            return 0U;
        }
    }
    return 0U;
}

/* Block I/O routed through mfs_state's shared O(1) hashed 4 KiB LRU page cache. */
static enum mfs_result e2r_read_blk(
    struct mfs_request *request, uint32_t e2_blk, uint8_t *dst
)
{
    struct mfs_state *state = request->state;
    uint32_t bs = state->ext2.sb.block_size;

    if (e2_blk >= state->ext2.sb.blocks_count) {
        return MFS_RESULT_IO;
    }
    if (bs == MFS_BLOCK_SIZE) {
        return mfs_cache_read_page(request, e2_blk, dst) ? MFS_RESULT_OK : MFS_RESULT_IO;
    }
    {
        uint32_t bpp = MFS_BLOCK_SIZE / bs;
        uint32_t page = e2_blk / bpp;
        uint32_t off = (e2_blk % bpp) * bs;

        if (!mfs_cache_read_page(request, page, state->scratch.bytes)) {
            return MFS_RESULT_IO;
        }
        micros_runtime_memcpy(dst, state->scratch.bytes + off, bs);
        return MFS_RESULT_OK;
    }
}

static enum mfs_result e2r_write_blk(
    struct mfs_request *request, uint32_t e2_blk, const uint8_t *src, bool fua
)
{
    struct mfs_state *state = request->state;
    uint32_t bs = state->ext2.sb.block_size;
    bool ok;

    if (e2_blk >= state->ext2.sb.blocks_count) {
        return MFS_RESULT_IO;
    }
    if (bs == MFS_BLOCK_SIZE) {
        ok = mfs_cache_write_page(request, e2_blk, src, fua);
    } else {
        uint32_t bpp = MFS_BLOCK_SIZE / bs;
        uint32_t page = e2_blk / bpp;
        uint32_t off = (e2_blk % bpp) * bs;

        if (!mfs_cache_read_page(request, page, state->scratch.bytes)) {
            return MFS_RESULT_IO;
        }
        micros_runtime_memcpy(state->scratch.bytes + off, src, bs);
        ok = mfs_cache_write_page(request, page, state->scratch.bytes, fua);
    }
    if (!ok) {
        return MFS_RESULT_IO;
    }
    state->ext2.dirty = !fua;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_flush_super(struct mfs_request *request, bool fua)
{
    struct mfs_state *state = request->state;
    struct ext2_root_state *e2 = &state->ext2;

    if (!mfs_cache_read_page(request, 0U, state->scratch.bytes)) {
        return MFS_RESULT_IO;
    }
    ext2_patch_super(e2->raw_sb, &e2->sb);
    micros_runtime_memcpy(state->scratch.bytes + EXT2_SUPER_OFFSET, e2->raw_sb, EXT2_SUPER_SIZE);
    if (!mfs_cache_write_page(request, 0U, state->scratch.bytes, fua)) {
        return MFS_RESULT_IO;
    }
    e2->sb_dirty = false;
    if (fua) {
        e2->dirty = false;
    }
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_write_bgd(struct mfs_request *request, uint32_t group)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t per_blk = e2->sb.block_size / EXT2_BGD_SIZE;
    uint32_t b = e2->sb.bgdt_first_block + (group / per_blk);
    uint32_t off = (group % per_blk) * EXT2_BGD_SIZE;
    enum mfs_result r;

    if (group >= e2->sb.group_count) {
        return MFS_RESULT_IO;
    }
    r = e2r_read_blk(request, b, e2->blk2);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    ext2_encode_bgd(e2->blk2 + off, &e2->bgds[group]);
    return e2r_write_blk(request, b, e2->blk2, false);
}

static enum mfs_result e2r_inode_allocated(
    struct mfs_request *request, uint32_t ino, bool *allocated_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t group;
    uint32_t bit;
    enum mfs_result r;

    if (ino == 0U || ino > e2->sb.inodes_count) {
        *allocated_out = false;
        return MFS_RESULT_OK;
    }
    group = (ino - 1U) / e2->sb.inodes_per_group;
    bit = (ino - 1U) % e2->sb.inodes_per_group;
    r = e2r_read_blk(request, e2->bgds[group].inode_bitmap, e2->blk2);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    *allocated_out = mfs_bitmap_get(e2->blk2, bit);
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_read_inode(
    struct mfs_request *request, uint32_t ino, struct ext2_inode *out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t group;
    uint32_t idx;
    uint32_t ipb;
    uint32_t blk;
    uint32_t off;
    enum mfs_result r;

    if (ino == 0U || ino > e2->sb.inodes_count) {
        return MFS_RESULT_NODE;
    }
    group = (ino - 1U) / e2->sb.inodes_per_group;
    idx = (ino - 1U) % e2->sb.inodes_per_group;
    ipb = e2->sb.block_size / e2->sb.inode_size;
    blk = e2->bgds[group].inode_table + (idx / ipb);
    off = (idx % ipb) * e2->sb.inode_size;
    r = e2r_read_blk(request, blk, e2->blk2);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    ext2_decode_inode(e2->blk2 + off, e2->sb.inode_size, out);
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_write_inode(
    struct mfs_request *request, uint32_t ino, const struct ext2_inode *in
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t group;
    uint32_t idx;
    uint32_t ipb;
    uint32_t blk;
    uint32_t off;
    enum mfs_result r;

    if (ino == 0U || ino > e2->sb.inodes_count) {
        return MFS_RESULT_NODE;
    }
    group = (ino - 1U) / e2->sb.inodes_per_group;
    idx = (ino - 1U) % e2->sb.inodes_per_group;
    ipb = e2->sb.block_size / e2->sb.inode_size;
    blk = e2->bgds[group].inode_table + (idx / ipb);
    off = (idx % ipb) * e2->sb.inode_size;
    r = e2r_read_blk(request, blk, e2->blk2);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    ext2_encode_inode(e2->blk2 + off, e2->sb.inode_size, in);
    return e2r_write_blk(request, blk, e2->blk2, false);
}

static enum mfs_result e2r_get_node(
    struct mfs_request *request, size_t offset, uint32_t *ino_out, struct ext2_inode *in_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    uint32_t ino = mfs_read_u32_le(payload + offset);
    uint32_t gen = mfs_read_u32_le(payload + offset + 4U);
    const struct ext2_root_open *open_ent;
    enum mfs_result r;

    if (ino == 0U || ino > e2->sb.inodes_count || gen == 0U) {
        return MFS_RESULT_NODE;
    }
    open_ent = e2r_open_find(e2, ino);
    if (open_ent == NULL || open_ent->refs == 0U || open_ent->gen != gen) {
        return MFS_RESULT_NODE;
    }
    if (in_out != NULL) {
        r = e2r_read_inode(request, ino, in_out);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (e2r_wire_gen(in_out->generation) != gen) {
            return MFS_RESULT_NODE;
        }
    }
    *ino_out = ino;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_get_dir(
    struct mfs_request *request, size_t offset, uint32_t *dir_out, struct ext2_inode *in_out
)
{
    enum mfs_result r = e2r_get_node(request, offset, dir_out, in_out);

    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (mfs_dirent_type(in_out->mode) != MFS_DTYPE_DIR) {
        return MFS_RESULT_NOT_DIRECTORY;
    }
    if (in_out->links_count == 0U) {
        return MFS_RESULT_NOT_FOUND;
    }
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_copy_name(
    struct mfs_request *request, size_t offset, bool allow_dots, char *dst, size_t *len_out
)
{
    const uint8_t *payload = request->message->payload;
    grant_t grant = mfs_read_u32_le(payload + offset);
    uint32_t length = mfs_read_u32_le(payload + offset + 4U);

    if (grant == GRANT_NONE || length == 0U || length > MFS_EXT2_NAME_MAX) {
        return MFS_RESULT_MALFORMED;
    }
    if (!request->backend->copy_from_caller(
            request->backend->context, request->message->source, grant, (uint8_t *)dst, length
        )) {
        return MFS_RESULT_GRANT;
    }
    if (!e2r_name_valid(dst, length)
        || (!allow_dots && dst[0] == '.'
            && (length == 1U || (length == 2U && dst[1] == '.')))) {
        return MFS_RESULT_MALFORMED;
    }
    dst[length] = '\0';
    *len_out = length;
    return MFS_RESULT_OK;
}

static bool e2r_find_free_bit(
    const uint8_t *bitmap, uint32_t start_bit, uint32_t limit_bits, uint32_t *bit_out
)
{
    uint32_t bit = start_bit;

    while (bit < limit_bits && (bit & 63U) != 0U) {
        if (!mfs_bitmap_get(bitmap, bit)) {
            *bit_out = bit;
            return true;
        }
        ++bit;
    }
    while (bit + 64U <= limit_bits) {
        uint64_t word;

        __builtin_memcpy_inline(&word, bitmap + (bit >> 3), sizeof(word));
        if (word != UINT64_MAX) {
            *bit_out = bit + (uint32_t)__builtin_ctzll(~word);
            return true;
        }
        bit += 64U;
    }
    while (bit < limit_bits) {
        if (!mfs_bitmap_get(bitmap, bit)) {
            *bit_out = bit;
            return true;
        }
        ++bit;
    }
    return false;
}

static enum mfs_result e2r_alloc_block(
    struct mfs_request *request,
    uint32_t pref_group,
    const uint8_t *init_data,
    uint32_t *blk_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;

    if (e2->sb.free_blocks_count == 0U) {
        return MFS_RESULT_NO_SPACE;
    }
    for (uint32_t step = 0U; step < e2->sb.group_count; ++step) {
        uint32_t g = (pref_group + step) % e2->sb.group_count;
        uint32_t g_start;
        uint32_t g_len;
        uint32_t bit = 0U;
        enum mfs_result r;

        if (e2->bgds[g].free_blocks_count == 0U) {
            continue;
        }
        g_start = e2->sb.first_data_block + g * e2->sb.blocks_per_group;
        g_len = (g + 1U == e2->sb.group_count)
            ? (e2->sb.blocks_count - g_start)
            : e2->sb.blocks_per_group;
        r = e2r_read_blk(request, e2->bgds[g].block_bitmap, e2->blk2);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (e2r_find_free_bit(e2->blk2, 0U, g_len, &bit)) {
            uint32_t phys = g_start + bit;

            mfs_bitmap_set(e2->blk2, bit);
            r = e2r_write_blk(request, e2->bgds[g].block_bitmap, e2->blk2, false);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            --e2->bgds[g].free_blocks_count;
            r = e2r_write_bgd(request, g);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            --e2->sb.free_blocks_count;
            e2->sb_dirty = true;
            if (init_data != NULL) {
                r = e2r_write_blk(request, phys, init_data, false);
            } else {
                micros_runtime_memset(e2->blk2, 0, e2->sb.block_size);
                r = e2r_write_blk(request, phys, e2->blk2, false);
            }
            if (r != MFS_RESULT_OK) {
                return r;
            }
            *blk_out = phys;
            return MFS_RESULT_OK;
        }
    }
    return MFS_RESULT_NO_SPACE;
}

static enum mfs_result e2r_free_block(struct mfs_request *request, uint32_t phys)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t rel;
    uint32_t g;
    uint32_t bit;
    enum mfs_result r;

    if (phys < e2->sb.first_data_block || phys >= e2->sb.blocks_count) {
        return MFS_RESULT_IO;
    }
    rel = phys - e2->sb.first_data_block;
    g = rel / e2->sb.blocks_per_group;
    bit = rel % e2->sb.blocks_per_group;
    r = e2r_read_blk(request, e2->bgds[g].block_bitmap, e2->blk2);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (!mfs_bitmap_get(e2->blk2, bit)) {
        return MFS_RESULT_OK;
    }
    mfs_bitmap_clear(e2->blk2, bit);
    r = e2r_write_blk(request, e2->bgds[g].block_bitmap, e2->blk2, false);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    ++e2->bgds[g].free_blocks_count;
    r = e2r_write_bgd(request, g);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    ++e2->sb.free_blocks_count;
    e2->sb_dirty = true;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_alloc_inode(
    struct mfs_request *request, uint32_t pref_group, bool is_dir, uint32_t *ino_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;

    if (e2->sb.free_inodes_count == 0U) {
        return MFS_RESULT_NO_SPACE;
    }
    for (uint32_t step = 0U; step < e2->sb.group_count; ++step) {
        uint32_t g = (pref_group + step) % e2->sb.group_count;
        uint32_t start_bit;
        enum mfs_result r;

        if (e2->bgds[g].free_inodes_count == 0U) {
            continue;
        }
        r = e2r_read_blk(request, e2->bgds[g].inode_bitmap, e2->blk2);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        start_bit = (g == 0U && e2->sb.first_ino > 1U) ? (e2->sb.first_ino - 1U) : 0U;
        {
            uint32_t bit = 0U;

            if (e2r_find_free_bit(e2->blk2, start_bit, e2->sb.inodes_per_group, &bit)) {
                uint32_t ino = g * e2->sb.inodes_per_group + bit + 1U;

                mfs_bitmap_set(e2->blk2, bit);
                r = e2r_write_blk(request, e2->bgds[g].inode_bitmap, e2->blk2, false);
                if (r != MFS_RESULT_OK) {
                    return r;
                }
                --e2->bgds[g].free_inodes_count;
                if (is_dir) {
                    ++e2->bgds[g].used_dirs_count;
                }
                r = e2r_write_bgd(request, g);
                if (r != MFS_RESULT_OK) {
                    return r;
                }
                --e2->sb.free_inodes_count;
                e2->sb_dirty = true;
                *ino_out = ino;
                return MFS_RESULT_OK;
            }
        }
    }
    return MFS_RESULT_NO_SPACE;
}

static enum mfs_result e2r_free_inode_bitmap(
    struct mfs_request *request, uint32_t ino, bool was_dir
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t g;
    uint32_t bit;
    enum mfs_result r;

    if (ino < EXT2_GOOD_OLD_FIRST_INO || ino > e2->sb.inodes_count) {
        return MFS_RESULT_IO;
    }
    g = (ino - 1U) / e2->sb.inodes_per_group;
    bit = (ino - 1U) % e2->sb.inodes_per_group;
    r = e2r_read_blk(request, e2->bgds[g].inode_bitmap, e2->blk2);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (!mfs_bitmap_get(e2->blk2, bit)) {
        return MFS_RESULT_OK;
    }
    mfs_bitmap_clear(e2->blk2, bit);
    r = e2r_write_blk(request, e2->bgds[g].inode_bitmap, e2->blk2, false);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    ++e2->bgds[g].free_inodes_count;
    if (was_dir && e2->bgds[g].used_dirs_count > 0U) {
        --e2->bgds[g].used_dirs_count;
    }
    r = e2r_write_bgd(request, g);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    ++e2->sb.free_inodes_count;
    e2->sb_dirty = true;
    return MFS_RESULT_OK;
}

/* Direct, single, double, and triple indirect block lookup / allocation. */
static void e2r_clear_ind_entry(
    struct mfs_request *request, uint32_t parent_blk, uint32_t entry_idx
)
{
    struct ext2_root_state *e2 = &request->state->ext2;

    if (e2r_read_blk(request, parent_blk, e2->blk1) == MFS_RESULT_OK) {
        e2r_w32(e2->blk1 + entry_idx * 4U, 0U);
        (void)e2r_write_blk(request, parent_blk, e2->blk1, false);
    }
}

static enum mfs_result e2r_bmap_step(
    struct mfs_request *request,
    struct ext2_inode *in,
    uint32_t *ptr_slot,
    uint32_t pref_group,
    bool allocate,
    const uint8_t *init_data,
    bool *in_dirty,
    bool *alloc_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t sec_per_blk = e2->sb.block_size / BLK_SECTOR_SIZE;

    if (alloc_out != NULL) {
        *alloc_out = false;
    }
    if (*ptr_slot != 0U) {
        return MFS_RESULT_OK;
    }
    if (!allocate) {
        return MFS_RESULT_OK;
    }
    {
        uint32_t nb = 0U;
        enum mfs_result r = e2r_alloc_block(request, pref_group, init_data, &nb);

        if (r != MFS_RESULT_OK) {
            return r;
        }
        *ptr_slot = nb;
        in->blocks_512 += sec_per_blk;
        *in_dirty = true;
        if (alloc_out != NULL) {
            *alloc_out = true;
        }
        return MFS_RESULT_OK;
    }
}

static enum mfs_result e2r_bmap_indirect_level(
    struct mfs_request *request,
    struct ext2_inode *in,
    uint32_t parent_blk,
    uint32_t entry_idx,
    uint32_t pref_group,
    bool allocate,
    const uint8_t *init_data,
    uint32_t *child_out,
    bool *in_dirty,
    bool *alloc_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t sec_per_blk = e2->sb.block_size / BLK_SECTOR_SIZE;
    enum mfs_result r = e2r_read_blk(request, parent_blk, e2->blk1);
    uint32_t child;

    if (alloc_out != NULL) {
        *alloc_out = false;
    }
    if (r != MFS_RESULT_OK) {
        return r;
    }
    child = e2r_r32(e2->blk1 + entry_idx * 4U);
    if (child == 0U && allocate) {
        r = e2r_alloc_block(request, pref_group, init_data, &child);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        r = e2r_read_blk(request, parent_blk, e2->blk1);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        e2r_w32(e2->blk1 + entry_idx * 4U, child);
        r = e2r_write_blk(request, parent_blk, e2->blk1, false);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        in->blocks_512 += sec_per_blk;
        *in_dirty = true;
        if (alloc_out != NULL) {
            *alloc_out = true;
        }
    }
    *child_out = child;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_bmap_ex(
    struct mfs_request *request,
    uint32_t ino,
    struct ext2_inode *in,
    uint32_t logical,
    bool allocate,
    const uint8_t *leaf_init_data,
    uint32_t *phys_out,
    bool *in_dirty,
    bool *leaf_alloc_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t ppb = e2->sb.block_size / 4U;
    uint32_t sec_per_blk = e2->sb.block_size / BLK_SECTOR_SIZE;
    uint32_t pref_g = (ino - 1U) / e2->sb.inodes_per_group;
    uint64_t ppb2 = (uint64_t)ppb * (uint64_t)ppb;
    uint64_t ppb3 = ppb2 * (uint64_t)ppb;
    bool prev_dirty = *in_dirty;
    enum mfs_result r;

    *phys_out = 0U;
    if (leaf_alloc_out != NULL) {
        *leaf_alloc_out = false;
    }
    if (logical < EXT2_NDIR_BLOCKS) {
        r = e2r_bmap_step(
            request, in, &in->block[logical], pref_g, allocate, leaf_init_data,
            in_dirty, leaf_alloc_out
        );
        if (r != MFS_RESULT_OK) {
            return r;
        }
        *phys_out = in->block[logical];
        return MFS_RESULT_OK;
    }
    logical -= EXT2_NDIR_BLOCKS;
    if (logical < ppb) {
        bool ind_new = false;

        r = e2r_bmap_step(
            request, in, &in->block[EXT2_IND_BLOCK], pref_g, allocate, NULL, in_dirty, &ind_new
        );
        if (r != MFS_RESULT_OK || in->block[EXT2_IND_BLOCK] == 0U) {
            return r;
        }
        r = e2r_bmap_indirect_level(
            request, in, in->block[EXT2_IND_BLOCK], logical, pref_g, allocate, leaf_init_data,
            phys_out, in_dirty, leaf_alloc_out
        );
        if (r != MFS_RESULT_OK && ind_new) {
            (void)e2r_free_block(request, in->block[EXT2_IND_BLOCK]);
            in->block[EXT2_IND_BLOCK] = 0U;
            in->blocks_512 -= sec_per_blk;
            *in_dirty = prev_dirty;
        }
        return r;
    }
    logical -= ppb;
    if ((uint64_t)logical < ppb2) {
        uint32_t l1 = logical / ppb;
        uint32_t l2 = logical % ppb;
        uint32_t ind = 0U;
        bool dind_new = false;
        bool ind_new = false;

        r = e2r_bmap_step(
            request, in, &in->block[EXT2_DIND_BLOCK], pref_g, allocate, NULL, in_dirty, &dind_new
        );
        if (r != MFS_RESULT_OK || in->block[EXT2_DIND_BLOCK] == 0U) {
            return r;
        }
        r = e2r_bmap_indirect_level(
            request, in, in->block[EXT2_DIND_BLOCK], l1, pref_g, allocate, NULL,
            &ind, in_dirty, &ind_new
        );
        if (r != MFS_RESULT_OK || ind == 0U) {
            if (r != MFS_RESULT_OK && dind_new) {
                (void)e2r_free_block(request, in->block[EXT2_DIND_BLOCK]);
                in->block[EXT2_DIND_BLOCK] = 0U;
                in->blocks_512 -= sec_per_blk;
                *in_dirty = prev_dirty;
            }
            return r;
        }
        r = e2r_bmap_indirect_level(
            request, in, ind, l2, pref_g, allocate, leaf_init_data,
            phys_out, in_dirty, leaf_alloc_out
        );
        if (r != MFS_RESULT_OK) {
            if (ind_new) {
                if (!dind_new) {
                    e2r_clear_ind_entry(request, in->block[EXT2_DIND_BLOCK], l1);
                }
                (void)e2r_free_block(request, ind);
                in->blocks_512 -= sec_per_blk;
            }
            if (dind_new) {
                (void)e2r_free_block(request, in->block[EXT2_DIND_BLOCK]);
                in->block[EXT2_DIND_BLOCK] = 0U;
                in->blocks_512 -= sec_per_blk;
            }
            if (ind_new || dind_new) {
                *in_dirty = prev_dirty;
            }
        }
        return r;
    }
    if ((uint64_t)logical - ppb2 < ppb3) {
        uint64_t rem = (uint64_t)logical - ppb2;
        uint32_t l1 = (uint32_t)(rem / ppb2);
        uint32_t rem2 = (uint32_t)(rem % ppb2);
        uint32_t l2 = rem2 / ppb;
        uint32_t l3 = rem2 % ppb;
        uint32_t dind = 0U;
        uint32_t ind = 0U;
        bool tind_new = false;
        bool dind_new = false;
        bool ind_new = false;

        r = e2r_bmap_step(
            request, in, &in->block[EXT2_TIND_BLOCK], pref_g, allocate, NULL, in_dirty, &tind_new
        );
        if (r != MFS_RESULT_OK || in->block[EXT2_TIND_BLOCK] == 0U) {
            return r;
        }
        r = e2r_bmap_indirect_level(
            request, in, in->block[EXT2_TIND_BLOCK], l1, pref_g, allocate, NULL,
            &dind, in_dirty, &dind_new
        );
        if (r != MFS_RESULT_OK || dind == 0U) {
            if (r != MFS_RESULT_OK && tind_new) {
                (void)e2r_free_block(request, in->block[EXT2_TIND_BLOCK]);
                in->block[EXT2_TIND_BLOCK] = 0U;
                in->blocks_512 -= sec_per_blk;
                *in_dirty = prev_dirty;
            }
            return r;
        }
        r = e2r_bmap_indirect_level(
            request, in, dind, l2, pref_g, allocate, NULL, &ind, in_dirty, &ind_new
        );
        if (r != MFS_RESULT_OK || ind == 0U) {
            if (r != MFS_RESULT_OK) {
                if (dind_new) {
                    if (!tind_new) {
                        e2r_clear_ind_entry(request, in->block[EXT2_TIND_BLOCK], l1);
                    }
                    (void)e2r_free_block(request, dind);
                    in->blocks_512 -= sec_per_blk;
                }
                if (tind_new) {
                    (void)e2r_free_block(request, in->block[EXT2_TIND_BLOCK]);
                    in->block[EXT2_TIND_BLOCK] = 0U;
                    in->blocks_512 -= sec_per_blk;
                }
                if (dind_new || tind_new) {
                    *in_dirty = prev_dirty;
                }
            }
            return r;
        }
        r = e2r_bmap_indirect_level(
            request, in, ind, l3, pref_g, allocate, leaf_init_data,
            phys_out, in_dirty, leaf_alloc_out
        );
        if (r != MFS_RESULT_OK) {
            if (ind_new) {
                if (!dind_new) {
                    e2r_clear_ind_entry(request, dind, l2);
                }
                (void)e2r_free_block(request, ind);
                in->blocks_512 -= sec_per_blk;
            }
            if (dind_new) {
                if (!tind_new) {
                    e2r_clear_ind_entry(request, in->block[EXT2_TIND_BLOCK], l1);
                }
                (void)e2r_free_block(request, dind);
                in->blocks_512 -= sec_per_blk;
            }
            if (tind_new) {
                (void)e2r_free_block(request, in->block[EXT2_TIND_BLOCK]);
                in->block[EXT2_TIND_BLOCK] = 0U;
                in->blocks_512 -= sec_per_blk;
            }
            if (ind_new || dind_new || tind_new) {
                *in_dirty = prev_dirty;
            }
        }
        return r;
    }
    return MFS_RESULT_RANGE;
}

static enum mfs_result e2r_bmap(
    struct mfs_request *request,
    uint32_t ino,
    struct ext2_inode *in,
    uint32_t logical,
    bool allocate,
    uint32_t *phys_out,
    bool *in_dirty
)
{
    return e2r_bmap_ex(request, ino, in, logical, allocate, NULL, phys_out, in_dirty, NULL);
}

static enum mfs_result e2r_free_indirect_tree(
    struct mfs_request *request,
    struct ext2_inode *in,
    uint32_t blk,
    uint32_t depth,
    uint32_t first_keep,
    bool *empty_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t bs = e2->sb.block_size;
    uint32_t ppb = bs / 4U;
    uint32_t sec_per_blk = bs / BLK_SECTOR_SIZE;
    bool all_zero = true;
    bool modified = false;
    enum mfs_result r;

    if (blk == 0U) {
        *empty_out = true;
        return MFS_RESULT_OK;
    }
    if (depth == 1U) {
        bool batch_valid = false;
        uint32_t batch_group = 0U;

        r = e2r_read_blk(request, blk, e2->ind_free);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        for (uint32_t i = 0U; i < ppb; ++i) {
            uint32_t child = e2r_r32(e2->ind_free + i * 4U);

            if (child == 0U) {
                continue;
            }
            if (i >= first_keep) {
                uint32_t rel;
                uint32_t g;
                uint32_t bit;

                if (child < e2->sb.first_data_block || child >= e2->sb.blocks_count) {
                    r = MFS_RESULT_IO;
                    break;
                }
                rel = child - e2->sb.first_data_block;
                g = rel / e2->sb.blocks_per_group;
                bit = rel % e2->sb.blocks_per_group;
                if (!batch_valid || g != batch_group) {
                    if (batch_valid) {
                        r = e2r_write_blk(request, e2->bgds[batch_group].block_bitmap, e2->blk2, false);
                        if (r == MFS_RESULT_OK) {
                            r = e2r_write_bgd(request, batch_group);
                        }
                        if (r != MFS_RESULT_OK) {
                            batch_valid = false;
                            break;
                        }
                    }
                    r = e2r_read_blk(request, e2->bgds[g].block_bitmap, e2->blk2);
                    if (r != MFS_RESULT_OK) {
                        batch_valid = false;
                        break;
                    }
                    batch_group = g;
                    batch_valid = true;
                }
                if (mfs_bitmap_get(e2->blk2, bit)) {
                    mfs_bitmap_clear(e2->blk2, bit);
                    ++e2->bgds[g].free_blocks_count;
                    ++e2->sb.free_blocks_count;
                    e2->sb_dirty = true;
                }
                if (in->blocks_512 >= sec_per_blk) {
                    in->blocks_512 -= sec_per_blk;
                }
                e2r_w32(e2->ind_free + i * 4U, 0U);
                modified = true;
            } else {
                all_zero = false;
            }
        }
        if (batch_valid) {
            enum mfs_result fr = e2r_write_blk(
                request, e2->bgds[batch_group].block_bitmap, e2->blk2, false
            );

            if (fr == MFS_RESULT_OK) {
                fr = e2r_write_bgd(request, batch_group);
            }
            if (r == MFS_RESULT_OK) {
                r = fr;
            }
        }
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (all_zero) {
            r = e2r_free_block(request, blk);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            if (in->blocks_512 >= sec_per_blk) {
                in->blocks_512 -= sec_per_blk;
            }
            *empty_out = true;
            return MFS_RESULT_OK;
        }
        if (modified) {
            r = e2r_write_blk(request, blk, e2->ind_free, false);
            if (r != MFS_RESULT_OK) {
                return r;
            }
        }
        *empty_out = false;
        return MFS_RESULT_OK;
    }
    /* Depth 2 (dind) or 3 (tind): re-read parent per entry to keep stack flat. */
    {
        uint64_t span = (depth == 2U) ? (uint64_t)ppb : ((uint64_t)ppb * (uint64_t)ppb);

        for (uint32_t i = 0U; i < ppb; ++i) {
            uint32_t child;
            uint64_t child_start = (uint64_t)i * span;
            uint64_t child_end = child_start + span;

            r = e2r_read_blk(request, blk, e2->blk1);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            child = e2r_r32(e2->blk1 + i * 4U);
            if (child == 0U) {
                continue;
            }
            if (child_end <= first_keep) {
                all_zero = false;
                continue;
            }
            {
                uint32_t sub_keep = (first_keep > child_start)
                    ? (uint32_t)(first_keep - child_start) : 0U;
                bool sub_empty = false;

                r = e2r_free_indirect_tree(request, in, child, depth - 1U, sub_keep, &sub_empty);
                if (r != MFS_RESULT_OK) {
                    return r;
                }
                if (sub_empty) {
                    r = e2r_read_blk(request, blk, e2->blk1);
                    if (r != MFS_RESULT_OK) {
                        return r;
                    }
                    e2r_w32(e2->blk1 + i * 4U, 0U);
                    r = e2r_write_blk(request, blk, e2->blk1, false);
                    if (r != MFS_RESULT_OK) {
                        return r;
                    }
                } else {
                    all_zero = false;
                }
            }
        }
        if (all_zero) {
            r = e2r_free_block(request, blk);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            if (in->blocks_512 >= sec_per_blk) {
                in->blocks_512 -= sec_per_blk;
            }
            *empty_out = true;
            return MFS_RESULT_OK;
        }
        *empty_out = false;
        return MFS_RESULT_OK;
    }
}

static enum mfs_result e2r_truncate_blocks(
    struct mfs_request *request, uint32_t ino, struct ext2_inode *in, uint64_t new_size
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t bs = e2->sb.block_size;
    uint32_t ppb = bs / 4U;
    uint32_t sec_per_blk = bs / BLK_SECTOR_SIZE;
    uint64_t old_size = in->size;
    uint32_t keep_blocks = (uint32_t)((new_size + bs - 1U) / bs);
    enum mfs_result r;

    if (new_size < old_size && (new_size % bs) != 0U) {
        uint32_t last_lb = (uint32_t)(new_size / bs);
        uint32_t pb = 0U;
        bool dummy = false;

        r = e2r_bmap(request, ino, in, last_lb, false, &pb, &dummy);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (pb != 0U) {
            uint32_t tail_off = (uint32_t)(new_size % bs);

            r = e2r_read_blk(request, pb, e2->blk0);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            micros_runtime_memset(e2->blk0 + tail_off, 0, bs - tail_off);
            r = e2r_write_blk(request, pb, e2->blk0, false);
            if (r != MFS_RESULT_OK) {
                return r;
            }
        }
    }
    for (uint32_t i = keep_blocks; i < EXT2_NDIR_BLOCKS; ++i) {
        if (in->block[i] != 0U) {
            r = e2r_free_block(request, in->block[i]);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            in->block[i] = 0U;
            if (in->blocks_512 >= sec_per_blk) {
                in->blocks_512 -= sec_per_blk;
            }
        }
    }
    if (in->block[EXT2_IND_BLOCK] != 0U) {
        uint32_t sub = keep_blocks > EXT2_NDIR_BLOCKS ? (keep_blocks - EXT2_NDIR_BLOCKS) : 0U;
        bool empty = false;

        if (sub < ppb) {
            r = e2r_free_indirect_tree(request, in, in->block[EXT2_IND_BLOCK], 1U, sub, &empty);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            if (empty) {
                in->block[EXT2_IND_BLOCK] = 0U;
            }
        }
    }
    if (in->block[EXT2_DIND_BLOCK] != 0U) {
        uint32_t dind_start = EXT2_NDIR_BLOCKS + ppb;
        uint32_t sub = keep_blocks > dind_start ? (keep_blocks - dind_start) : 0U;
        bool empty = false;

        if ((uint64_t)sub < (uint64_t)ppb * (uint64_t)ppb) {
            r = e2r_free_indirect_tree(request, in, in->block[EXT2_DIND_BLOCK], 2U, sub, &empty);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            if (empty) {
                in->block[EXT2_DIND_BLOCK] = 0U;
            }
        }
    }
    if (in->block[EXT2_TIND_BLOCK] != 0U) {
        uint64_t tind_start = (uint64_t)EXT2_NDIR_BLOCKS + ppb + (uint64_t)ppb * ppb;
        uint32_t sub = (uint64_t)keep_blocks > tind_start
            ? (uint32_t)((uint64_t)keep_blocks - tind_start) : 0U;
        bool empty = false;

        r = e2r_free_indirect_tree(request, in, in->block[EXT2_TIND_BLOCK], 3U, sub, &empty);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (empty) {
            in->block[EXT2_TIND_BLOCK] = 0U;
        }
    }
    in->size = new_size;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_reclaim_inode(
    struct mfs_request *request, uint32_t ino, struct ext2_inode *in, uint64_t ts_ns
)
{
    bool was_dir = mfs_dirent_type(in->mode) == MFS_DTYPE_DIR;
    enum mfs_result r;

    if (!e2r_is_fast_symlink(in)) {
        r = e2r_truncate_blocks(request, ino, in, 0U);
        if (r != MFS_RESULT_OK) {
            return r;
        }
    } else {
        micros_runtime_memset(in->block, 0, sizeof(in->block));
        in->size = 0U;
    }
    in->links_count = 0U;
    in->dtime = e2r_nonzero_sec(ts_ns, request->state->ext2.sb.wtime);
    in->blocks_512 = 0U;
    in->mode = 0U;
    r = e2r_write_inode(request, ino, in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    return e2r_free_inode_bitmap(request, ino, was_dir);
}

/* Directory helpers (ext2 variable-length records). */
static enum mfs_result e2r_dir_find(
    struct mfs_request *request,
    uint32_t dir_ino,
    struct ext2_inode *dir_in,
    const char *name,
    size_t nlen,
    struct e2r_dir_loc *loc_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t bs = e2->sb.block_size;
    uint64_t capped = dir_in->size > E2R_DIR_SIZE_MAX ? E2R_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped / bs);

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum mfs_result r = e2r_bmap(request, dir_ino, dir_in, lb, false, &pb, &dirty);
        uint32_t off = 0U;
        uint32_t prev_off = 0U;
        bool has_prev = false;

        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = e2r_read_blk(request, pb, e2->blk0);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        while (off + 8U <= bs) {
            uint32_t de_ino = e2r_r32(e2->blk0 + off);
            uint16_t rec_len = e2r_r16(e2->blk0 + off + 4U);
            uint8_t d_nlen = e2->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return MFS_RESULT_CORRUPT;
            }
            if (de_ino != 0U && d_nlen == nlen && 8U + (uint32_t)d_nlen <= rec_len) {
                bool match = true;

                for (size_t i = 0U; i < nlen; ++i) {
                    if (e2->blk0[off + 8U + i] != (uint8_t)name[i]) {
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
                    return MFS_RESULT_OK;
                }
            }
            prev_off = off;
            has_prev = true;
            off += rec_len;
        }
    }
    return MFS_RESULT_NOT_FOUND;
}

static enum mfs_result e2r_dir_is_empty(
    struct mfs_request *request, uint32_t dir_ino, struct ext2_inode *dir_in, bool *empty_out
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t bs = e2->sb.block_size;
    uint64_t capped = dir_in->size > E2R_DIR_SIZE_MAX ? E2R_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped / bs);

    *empty_out = true;
    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum mfs_result r = e2r_bmap(request, dir_ino, dir_in, lb, false, &pb, &dirty);
        uint32_t off = 0U;

        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = e2r_read_blk(request, pb, e2->blk0);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        while (off + 8U <= bs) {
            uint32_t de_ino = e2r_r32(e2->blk0 + off);
            uint16_t rec_len = e2r_r16(e2->blk0 + off + 4U);
            uint8_t d_nlen = e2->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return MFS_RESULT_CORRUPT;
            }
            if (de_ino != 0U && 8U + (uint32_t)d_nlen <= rec_len) {
                const uint8_t *dn = e2->blk0 + off + 8U;
                bool is_dot = (d_nlen == 1U && dn[0] == (uint8_t)'.')
                    || (d_nlen == 2U && dn[0] == (uint8_t)'.' && dn[1] == (uint8_t)'.');

                if (!is_dot) {
                    *empty_out = false;
                    return MFS_RESULT_OK;
                }
            }
            off += rec_len;
        }
    }
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_dir_add(
    struct mfs_request *request,
    uint32_t dir_ino,
    struct ext2_inode *dir_in,
    uint32_t child_ino,
    uint16_t child_mode,
    const char *name,
    size_t nlen
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t bs = e2->sb.block_size;
    uint64_t capped = dir_in->size > E2R_DIR_SIZE_MAX ? E2R_DIR_SIZE_MAX : dir_in->size;
    uint32_t nblks = (uint32_t)(capped / bs);
    uint16_t need = ext2_dirent_min_rec_len((uint8_t)nlen);
    uint8_t ft = (e2->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
        ? ext2_mode_to_ft(child_mode)
        : EXT2_FT_UNKNOWN;

    /* Clear EXT2_INDEX_FL (0x1000) when mutating a dir_index directory linearly. */
    dir_in->flags &= ~UINT32_C(0x1000);

    for (uint32_t lb = 0U; lb < nblks; ++lb) {
        uint32_t pb = 0U;
        bool dirty = false;
        enum mfs_result r = e2r_bmap(request, dir_ino, dir_in, lb, false, &pb, &dirty);
        uint32_t off = 0U;

        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            continue;
        }
        r = e2r_read_blk(request, pb, e2->blk0);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        while (off + 8U <= bs) {
            uint32_t de_ino = e2r_r32(e2->blk0 + off);
            uint16_t rec_len = e2r_r16(e2->blk0 + off + 4U);
            uint8_t d_nlen = e2->blk0[off + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || off + rec_len > bs) {
                return MFS_RESULT_CORRUPT;
            }
            if (de_ino == 0U && rec_len >= need) {
                e2r_w32(e2->blk0 + off, child_ino);
                e2r_w16(e2->blk0 + off + 4U, rec_len);
                e2->blk0[off + 6U] = (uint8_t)nlen;
                e2->blk0[off + 7U] = ft;
                micros_runtime_memcpy(e2->blk0 + off + 8U, name, nlen);
                return e2r_write_blk(request, pb, e2->blk0, false);
            }
            if (de_ino != 0U) {
                uint16_t actual = ext2_dirent_min_rec_len(d_nlen);

                if (rec_len >= (uint32_t)actual + (uint32_t)need) {
                    uint16_t rem = (uint16_t)(rec_len - actual);
                    uint32_t noff = off + actual;

                    e2r_w16(e2->blk0 + off + 4U, actual);
                    e2r_w32(e2->blk0 + noff, child_ino);
                    e2r_w16(e2->blk0 + noff + 4U, rem);
                    e2->blk0[noff + 6U] = (uint8_t)nlen;
                    e2->blk0[noff + 7U] = ft;
                    micros_runtime_memcpy(e2->blk0 + noff + 8U, name, nlen);
                    return e2r_write_blk(request, pb, e2->blk0, false);
                }
            }
            off += rec_len;
        }
    }
    if (dir_in->size + bs > E2R_DIR_SIZE_MAX) {
        return MFS_RESULT_NO_SPACE;
    }
    {
        uint32_t new_pb = 0U;
        bool idirty = false;
        enum mfs_result r = e2r_bmap(request, dir_ino, dir_in, nblks, true, &new_pb, &idirty);

        if (r != MFS_RESULT_OK) {
            return r;
        }
        micros_runtime_memset(e2->blk0, 0, bs);
        e2r_w32(e2->blk0 + 0U, child_ino);
        e2r_w16(e2->blk0 + 4U, (uint16_t)bs);
        e2->blk0[6U] = (uint8_t)nlen;
        e2->blk0[7U] = ft;
        micros_runtime_memcpy(e2->blk0 + 8U, name, nlen);
        r = e2r_write_blk(request, new_pb, e2->blk0, false);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        dir_in->size += bs;
        return MFS_RESULT_OK;
    }
}

static enum mfs_result e2r_dir_remove_loc(
    struct mfs_request *request, const struct e2r_dir_loc *loc
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    enum mfs_result r = e2r_read_blk(request, loc->phys_blk, e2->blk0);

    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (loc->has_prev) {
        uint16_t prev_rl = e2r_r16(e2->blk0 + loc->prev_off + 4U);
        uint16_t cur_rl = e2r_r16(e2->blk0 + loc->off + 4U);

        e2r_w16(e2->blk0 + loc->prev_off + 4U, (uint16_t)(prev_rl + cur_rl));
    } else {
        e2r_w32(e2->blk0 + loc->off, 0U);
    }
    return e2r_write_blk(request, loc->phys_blk, e2->blk0, false);
}

static enum mfs_result e2r_dir_update_dotdot(
    struct mfs_request *request, uint32_t dir_ino, struct ext2_inode *dir_in, uint32_t new_parent
)
{
    struct e2r_dir_loc loc;
    struct ext2_root_state *e2 = &request->state->ext2;
    enum mfs_result r = e2r_dir_find(request, dir_ino, dir_in, "..", 2U, &loc);

    if (r != MFS_RESULT_OK) {
        return r == MFS_RESULT_NOT_FOUND ? MFS_RESULT_CORRUPT : r;
    }
    r = e2r_read_blk(request, loc.phys_blk, e2->blk0);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    e2r_w32(e2->blk0 + loc.off, new_parent);
    return e2r_write_blk(request, loc.phys_blk, e2->blk0, false);
}

static enum mfs_result e2r_init_dir(
    struct mfs_request *request, uint32_t ino, struct ext2_inode *in, uint32_t parent_ino
)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    uint32_t bs = e2->sb.block_size;
    uint32_t pb = 0U;
    bool idirty = false;
    uint8_t ft = (e2->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
        ? EXT2_FT_DIR : EXT2_FT_UNKNOWN;
    enum mfs_result r = e2r_bmap(request, ino, in, 0U, true, &pb, &idirty);

    if (r != MFS_RESULT_OK) {
        return r;
    }
    micros_runtime_memset(e2->blk0, 0, bs);
    /* "." entry (12 bytes) */
    e2r_w32(e2->blk0 + 0U, ino);
    e2r_w16(e2->blk0 + 4U, 12U);
    e2->blk0[6U] = 1U;
    e2->blk0[7U] = ft;
    e2->blk0[8U] = (uint8_t)'.';
    /* ".." entry (remainder of block) */
    e2r_w32(e2->blk0 + 12U, parent_ino);
    e2r_w16(e2->blk0 + 16U, (uint16_t)(bs - 12U));
    e2->blk0[18U] = 2U;
    e2->blk0[19U] = ft;
    e2->blk0[20U] = (uint8_t)'.';
    e2->blk0[21U] = (uint8_t)'.';
    r = e2r_write_blk(request, pb, e2->blk0, false);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    in->size = bs;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_reply_node(
    struct mfs_request *request, uint32_t ino, const struct ext2_inode *in
)
{
    uint32_t gen = e2r_wire_gen(in->generation);
    enum mfs_result r = e2r_open_inc(&request->state->ext2, ino, gen);

    if (r != MFS_RESULT_OK) {
        return r;
    }
    request->reply.aux[0] = ino;
    request->reply.aux[1] = gen;
    request->reply.aux[2] = (uint32_t)in->mode;
    request->reply.value[0] = in->size;
    request->reply.value[1] = (uint64_t)in->uid | ((uint64_t)in->gid << 32);
    return MFS_RESULT_OK;
}

/* File data read/write helpers across arbitrary offsets and block boundaries. */
static enum mfs_result e2r_read_data(
    struct mfs_request *request,
    uint32_t ino,
    struct ext2_inode *in,
    uint64_t offset,
    uint32_t length,
    uint8_t *dst
)
{
    uint32_t bs = request->state->ext2.sb.block_size;
    uint32_t done = 0U;

    while (done < length) {
        uint64_t pos = offset + done;
        uint32_t lb = (uint32_t)(pos / bs);
        uint32_t boff = (uint32_t)(pos % bs);
        uint32_t take = bs - boff;
        uint32_t pb = 0U;
        bool dummy = false;
        enum mfs_result r;

        if (take > length - done) {
            take = length - done;
        }
        r = e2r_bmap(request, ino, in, lb, false, &pb, &dummy);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            micros_runtime_memset(dst + done, 0, take);
        } else {
            r = e2r_read_blk(request, pb, request->state->ext2.blk0);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            micros_runtime_memcpy(dst + done, request->state->ext2.blk0 + boff, take);
        }
        done += take;
    }
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_write_data(
    struct mfs_request *request,
    uint32_t ino,
    struct ext2_inode *in,
    uint64_t offset,
    uint32_t length,
    const uint8_t *src,
    uint64_t ts_ns
)
{
    uint32_t bs = request->state->ext2.sb.block_size;
    uint32_t done = 0U;
    bool in_dirty = false;
    uint32_t now_s = e2r_ts_sec(ts_ns);

    while (done < length) {
        uint64_t pos = offset + done;
        uint32_t lb = (uint32_t)(pos / bs);
        uint32_t boff = (uint32_t)(pos % bs);
        uint32_t take = bs - boff;
        uint32_t pb = 0U;
        enum mfs_result r;

        if (take > length - done) {
            take = length - done;
        }
        bool full_block = (boff == 0U && take == bs);
        bool leaf_alloc = false;

        r = e2r_bmap_ex(
            request, ino, in, lb, true, full_block ? (src + done) : NULL,
            &pb, &in_dirty, &leaf_alloc
        );
        if (r != MFS_RESULT_OK) {
            if (in_dirty) {
                (void)e2r_write_inode(request, ino, in);
            }
            return r;
        }
        if (full_block) {
            if (!leaf_alloc) {
                r = e2r_write_blk(request, pb, src + done, false);
            }
        } else {
            r = e2r_read_blk(request, pb, request->state->ext2.blk0);
            if (r == MFS_RESULT_OK) {
                micros_runtime_memcpy(request->state->ext2.blk0 + boff, src + done, take);
                r = e2r_write_blk(request, pb, request->state->ext2.blk0, false);
            }
        }
        if (r != MFS_RESULT_OK) {
            return r;
        }
        done += take;
    }
    if (offset + length > in->size) {
        in->size = offset + length;
    }
    if (now_s != 0U) {
        in->mtime = now_s;
        in->ctime = now_s;
    }
    return e2r_write_inode(request, ino, in);
}

/* Top-level ext2 root handlers matching the MFS wire protocol. */
enum mfs_result ext2_root_mount(
    struct mfs_request *request, const uint8_t block0[MFS_BLOCK_SIZE]
)
{
    struct mfs_state *state = request->state;
    struct ext2_root_state *e2 = &state->ext2;
    struct ext2_super sb;
    struct ext2_inode root_in;
    uint64_t dev_bytes = (uint64_t)state->device_blocks * MFS_BLOCK_SIZE;
    bool dirty;
    enum mfs_result r;

    if (!ext2_parse_super(block0 + EXT2_SUPER_OFFSET, dev_bytes, &sb)) {
        return MFS_RESULT_CORRUPT;
    }
    if (sb.has_unknown_ro_compat || sb.group_count == 0U || sb.group_count > EXT2_MAX_GROUPS) {
        return MFS_RESULT_CORRUPT;
    }
    mfs_invalidate_cache(state);
    micros_runtime_memset(e2, 0, sizeof(*e2));
    micros_runtime_memcpy(&e2->sb, &sb, sizeof(sb));
    micros_runtime_memcpy(e2->raw_sb, block0 + EXT2_SUPER_OFFSET, EXT2_SUPER_SIZE);
    state->is_ext2 = true;

    for (uint32_t g = 0U; g < e2->sb.group_count; ++g) {
        uint32_t per_blk = e2->sb.block_size / EXT2_BGD_SIZE;
        uint32_t b = e2->sb.bgdt_first_block + (g / per_blk);
        uint32_t off = (g % per_blk) * EXT2_BGD_SIZE;

        r = e2r_read_blk(request, b, e2->blk2);
        if (r != MFS_RESULT_OK) {
            state->is_ext2 = false;
            return r;
        }
        ext2_decode_bgd(e2->blk2 + off, &e2->bgds[g]);
        if (!ext2_validate_bgd(&e2->sb, g, &e2->bgds[g])) {
            state->is_ext2 = false;
            return MFS_RESULT_CORRUPT;
        }
    }
    r = e2r_read_inode(request, EXT2_ROOT_INO, &root_in);
    if (r != MFS_RESULT_OK) {
        state->is_ext2 = false;
        return r;
    }
    if (!e2r_inode_valid(e2, &root_in)
        || mfs_dirent_type(root_in.mode) != MFS_DTYPE_DIR
        || root_in.links_count < 2U) {
        state->is_ext2 = false;
        return MFS_RESULT_CORRUPT;
    }

    dirty = (e2->sb.state & EXT2_VALID_FS) == 0U;
    ++e2->sb.mnt_count;
    e2->sb.state &= (uint16_t)~EXT2_VALID_FS;
    e2->mount_gen = (uint64_t)(e2->sb.mnt_count != 0U ? e2->sb.mnt_count : 1U);
    e2->gen_counter = 1U;
    r = e2r_flush_super(request, true);
    if (r != MFS_RESULT_OK) {
        state->is_ext2 = false;
        return r;
    }

    state->lock_count = 0U;
    state->swap_pinned_ino = 0U;
    state->mounted = true;
    r = e2r_open_inc(e2, EXT2_ROOT_INO, e2r_wire_gen(root_in.generation));
    if (r != MFS_RESULT_OK) {
        state->mounted = false;
        state->is_ext2 = false;
        return r;
    }

    request->reply.aux[0] = EXT2_ROOT_INO;
    request->reply.aux[1] = e2r_wire_gen(root_in.generation);
    request->reply.aux[2] = MFS_MOUNT_FLAG_EXT2 | (dirty ? MFS_MOUNT_FLAG_RECOVERED : 0U);
    request->reply.value[0] = (uint64_t)e2->sb.inodes_count | ((uint64_t)e2->sb.block_size << 32);
    request->reply.value[1] = 0U;
    request->reply.value[2] = e2->mount_gen;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_unmount(struct mfs_request *request)
{
    struct mfs_state *state = request->state;
    struct ext2_root_state *e2 = &state->ext2;
    const struct ext2_root_open *root_ent;
    enum mfs_result r;

    if (!mfs_bytes_are_zero(request->message->payload + 4U, 44U)) {
        return MFS_RESULT_MALFORMED;
    }
    root_ent = e2r_open_find(e2, EXT2_ROOT_INO);
    if (state->swap_pinned_ino != 0U || e2->open_count != 1U
        || root_ent == NULL || root_ent->refs != 1U) {
        return MFS_RESULT_BUSY;
    }
    if ((e2->sb.state & EXT2_ERROR_FS) == 0U) {
        e2->sb.state |= EXT2_VALID_FS;
    }
    r = e2r_flush_super(request, true);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (!request->backend->flush(request->backend->context)) {
        state->failed = true;
        return MFS_RESULT_IO;
    }
    request->reply.value[0] = e2->mount_gen;
    state->mounted = false;
    state->is_ext2 = false;
    mfs_invalidate_cache(state);
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_fsync(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t ino = mfs_read_u32_le(payload + 8U);
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 16U, 32U)
        || (ino == 0U && mfs_read_u32_le(payload + 12U) != 0U)) {
        return MFS_RESULT_MALFORMED;
    }
    if (ino != 0U) {
        r = e2r_get_node(request, 8U, &ino, NULL);
        if (r != MFS_RESULT_OK) {
            return r;
        }
    }
    r = e2r_flush_super(request, true);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (!request->backend->flush(request->backend->context)) {
        request->state->failed = true;
        return MFS_RESULT_IO;
    }
    request->reply.value[0] = request->state->ext2.mount_gen;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_lookup(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    uint32_t dir_ino;
    struct ext2_inode dir_in;
    struct ext2_inode child_in;
    struct e2r_dir_loc loc;
    size_t nlen = 0U;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 24U, 24U)) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_dir(request, 8U, &dir_ino, &dir_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    r = e2r_copy_name(request, 16U, true, e2->name_buf0, &nlen);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    r = e2r_dir_find(request, dir_ino, &dir_in, e2->name_buf0, nlen, &loc);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    r = e2r_read_inode(request, loc.ino, &child_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (!e2r_inode_valid(e2, &child_in) || child_in.links_count == 0U) {
        return MFS_RESULT_CORRUPT;
    }
    return e2r_reply_node(request, loc.ino, &child_in);
}

static enum mfs_result e2r_create(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    bool symlink = request->message->type == MFS_MESSAGE_SYMLINK;
    bool directory = request->message->type == MFS_MESSAGE_MKDIR;
    bool fifo = request->message->type == MFS_MESSAGE_MKFIFO;
    bool sock = request->message->type == MFS_MESSAGE_MKSOCK;
    uint32_t permissions = mfs_read_u32_le(payload + 4U);
    uint64_t ts_ns = mfs_read_u64_le(payload + (symlink ? 40U : 32U));
    uint32_t now_s = e2r_nonzero_sec(ts_ns, e2->sb.wtime);
    uint32_t mode = directory ? MFS_MODE_DIRECTORY
        : (fifo ? MFS_MODE_FIFO
            : (sock ? MFS_MODE_SOCKET : MFS_MODE_REGULAR));
    uint32_t target_len = 0U;
    uint32_t dir_ino;
    struct ext2_inode dir_in;
    struct ext2_inode new_in;
    uint32_t new_ino = 0U;
    size_t nlen = 0U;
    enum mfs_result r;

    if ((symlink && permissions != 0U)
        || (!symlink
            && ((permissions & ~MFS_MODE_PERMISSIONS) != 0U
                || !mfs_bytes_are_zero(payload + 40U, 8U)))) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_dir(request, 8U, &dir_ino, &dir_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (directory && dir_in.links_count == UINT16_MAX) {
        return MFS_RESULT_NO_SPACE;
    }
    r = e2r_copy_name(request, 16U, false, e2->name_buf0, &nlen);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    r = e2r_dir_find(request, dir_ino, &dir_in, e2->name_buf0, nlen, NULL);
    if (r != MFS_RESULT_NOT_FOUND) {
        return r == MFS_RESULT_OK ? MFS_RESULT_EXISTS : r;
    }
    if (symlink) {
        grant_t target_grant = mfs_read_u32_le(payload + 24U);

        target_len = mfs_read_u32_le(payload + 28U);
        if (target_grant == GRANT_NONE || target_len == 0U || target_len > MFS_SYMLINK_MAX) {
            return MFS_RESULT_MALFORMED;
        }
        if (!request->backend->copy_from_caller(
                request->backend->context, request->message->source,
                target_grant, request->state->bounce, target_len
            )) {
            return MFS_RESULT_GRANT;
        }
        for (uint32_t i = 0U; i < target_len; ++i) {
            if (request->state->bounce[i] == 0U) {
                return MFS_RESULT_MALFORMED;
            }
        }
        mode = MFS_MODE_SYMLINK;
        permissions = 0777U;
    }
    if (e2->open_count >= EXT2_ROOT_OPEN_CAP - 1U) {
        return MFS_RESULT_NO_SPACE;
    }
    r = e2r_alloc_inode(request, (dir_ino - 1U) / e2->sb.inodes_per_group, directory, &new_ino);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    {
        struct ext2_inode prev_in;
        uint32_t old_gen = 0U;

        if (e2r_read_inode(request, new_ino, &prev_in) == MFS_RESULT_OK) {
            old_gen = e2r_wire_gen(prev_in.generation);
        }
        e2->gen_counter = e2r_wire_gen(e2->gen_counter + 1U);
        if (e2->gen_counter == old_gen) {
            e2->gen_counter = e2r_wire_gen(e2->gen_counter + 1U);
        }
        micros_runtime_memset(&new_in, 0, sizeof(new_in));
        new_in.mode = (uint16_t)(mode | permissions);
        new_in.uid = mfs_read_u32_le(payload + (symlink ? 32U : 24U));
        new_in.gid = mfs_read_u32_le(payload + (symlink ? 36U : 28U));
        new_in.links_count = directory ? 2U : 1U;
        new_in.atime = now_s;
        new_in.ctime = now_s;
        new_in.mtime = now_s;
        new_in.generation = e2->gen_counter;
    }
    if (directory) {
        r = e2r_init_dir(request, new_ino, &new_in, dir_ino);
    } else if (symlink) {
        if (target_len <= EXT2_FAST_SYMLINK_MAX) {
            micros_runtime_memcpy(new_in.block, request->state->bounce, target_len);
            new_in.size = target_len;
            r = MFS_RESULT_OK;
        } else {
            r = e2r_write_data(
                request, new_ino, &new_in, 0U, target_len, request->state->bounce, ts_ns
            );
        }
    }
    if (r == MFS_RESULT_OK) {
        r = e2r_write_inode(request, new_ino, &new_in);
    }
    if (r == MFS_RESULT_OK) {
        r = e2r_dir_add(request, dir_ino, &dir_in, new_ino, new_in.mode, e2->name_buf0, nlen);
    }
    if (r != MFS_RESULT_OK) {
        (void)e2r_reclaim_inode(request, new_ino, &new_in, ts_ns);
        return r;
    }
    if (directory) {
        ++dir_in.links_count;
    }
    dir_in.mtime = now_s;
    dir_in.ctime = now_s;
    r = e2r_write_inode(request, dir_ino, &dir_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    return e2r_reply_node(request, new_ino, &new_in);
}

static enum mfs_result e2r_link(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    uint64_t ts_ns = mfs_read_u64_le(payload + 32U);
    uint32_t now_s = e2r_ts_sec(ts_ns);
    uint32_t dir_ino;
    uint32_t target_ino;
    struct ext2_inode dir_in;
    struct ext2_inode target_in;
    size_t nlen = 0U;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 40U, 8U)) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_dir(request, 8U, &dir_ino, &dir_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    r = e2r_get_node(request, 16U, &target_ino, &target_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (mfs_dirent_type(target_in.mode) == MFS_DTYPE_DIR) {
        return MFS_RESULT_IS_DIRECTORY;
    }
    if (target_in.links_count == 0U) {
        return MFS_RESULT_NOT_FOUND;
    }
    if (target_in.links_count == UINT16_MAX) {
        return MFS_RESULT_NO_SPACE;
    }
    r = e2r_copy_name(request, 24U, false, e2->name_buf0, &nlen);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    r = e2r_dir_find(request, dir_ino, &dir_in, e2->name_buf0, nlen, NULL);
    if (r != MFS_RESULT_NOT_FOUND) {
        return r == MFS_RESULT_OK ? MFS_RESULT_EXISTS : r;
    }
    r = e2r_dir_add(request, dir_ino, &dir_in, target_ino, target_in.mode, e2->name_buf0, nlen);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    ++target_in.links_count;
    if (now_s != 0U) {
        target_in.ctime = now_s;
        dir_in.ctime = now_s;
        dir_in.mtime = now_s;
    }
    r = e2r_write_inode(request, target_ino, &target_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    return e2r_write_inode(request, dir_ino, &dir_in);
}

static enum mfs_result e2r_drop_link(
    struct mfs_request *request,
    uint32_t ino,
    struct ext2_inode *in,
    uint32_t dir_ino,
    struct ext2_inode *dir_in,
    bool directory,
    uint64_t ts_ns
)
{
    uint32_t now_s = e2r_ts_sec(ts_ns);
    const struct ext2_root_open *open_ent;
    enum mfs_result r;

    if (directory && dir_in->links_count > 0U) {
        --dir_in->links_count;
    }
    in->links_count = directory ? 0U : (in->links_count > 0U ? (uint16_t)(in->links_count - 1U) : 0U);
    if (now_s != 0U) {
        dir_in->mtime = now_s;
        dir_in->ctime = now_s;
        in->ctime = now_s;
    }
    r = e2r_write_inode(request, dir_ino, dir_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    open_ent = e2r_open_find(&request->state->ext2, ino);
    if (in->links_count == 0U && (open_ent == NULL || open_ent->refs == 0U)) {
        return e2r_reclaim_inode(request, ino, in, ts_ns);
    }
    return e2r_write_inode(request, ino, in);
}

static enum mfs_result e2r_unlink(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    bool directory = request->message->type == MFS_MESSAGE_RMDIR;
    uint64_t ts_ns = mfs_read_u64_le(payload + 24U);
    uint32_t dir_ino;
    struct ext2_inode dir_in;
    struct ext2_inode child_in;
    struct e2r_dir_loc loc;
    size_t nlen = 0U;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 32U, 16U)) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_dir(request, 8U, &dir_ino, &dir_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    r = e2r_copy_name(request, 16U, false, e2->name_buf0, &nlen);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    r = e2r_dir_find(request, dir_ino, &dir_in, e2->name_buf0, nlen, &loc);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (loc.ino == EXT2_ROOT_INO) {
        return MFS_RESULT_BUSY;
    }
    if (request->state->swap_pinned_ino != 0U && loc.ino == request->state->swap_pinned_ino) {
        return MFS_RESULT_BUSY;
    }
    r = e2r_read_inode(request, loc.ino, &child_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if ((mfs_dirent_type(child_in.mode) == MFS_DTYPE_DIR) != directory) {
        return directory ? MFS_RESULT_NOT_DIRECTORY : MFS_RESULT_IS_DIRECTORY;
    }
    if (directory) {
        bool empty = false;

        r = e2r_dir_is_empty(request, loc.ino, &child_in, &empty);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (!empty) {
            return MFS_RESULT_NOT_EMPTY;
        }
    }
    r = e2r_dir_remove_loc(request, &loc);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    dir_in.flags &= ~UINT32_C(0x1000);
    return e2r_drop_link(request, loc.ino, &child_in, dir_ino, &dir_in, directory, ts_ns);
}

static enum mfs_result e2r_check_move_cycle(
    struct mfs_request *request, uint32_t src_ino, uint32_t dst_dir
)
{
    uint32_t cur = dst_dir;

    for (uint32_t depth = 0U; depth < 256U; ++depth) {
        struct ext2_inode cur_in;
        struct e2r_dir_loc dotdot;
        enum mfs_result r;

        if (cur == src_ino) {
            return MFS_RESULT_INVALID_OP;
        }
        if (cur == EXT2_ROOT_INO) {
            return MFS_RESULT_OK;
        }
        r = e2r_read_inode(request, cur, &cur_in);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        r = e2r_dir_find(request, cur, &cur_in, "..", 2U, &dotdot);
        if (r != MFS_RESULT_OK) {
            return r == MFS_RESULT_NOT_FOUND ? MFS_RESULT_CORRUPT : r;
        }
        cur = dotdot.ino;
    }
    return MFS_RESULT_CORRUPT;
}

static enum mfs_result e2r_rename(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    uint64_t ts_ns = mfs_read_u64_le(payload + 40U);
    uint32_t now_s = e2r_ts_sec(ts_ns);
    uint32_t old_dir;
    uint32_t new_dir;
    struct ext2_inode old_dir_in;
    struct ext2_inode new_dir_in;
    struct ext2_inode src_in;
    struct ext2_inode dst_in;
    struct e2r_dir_loc src_loc;
    struct e2r_dir_loc dst_loc;
    size_t old_nlen = 0U;
    size_t new_nlen = 0U;
    bool directory;
    bool replacing = false;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_dir(request, 8U, &old_dir, &old_dir_in);
    if (r == MFS_RESULT_OK) {
        r = e2r_get_dir(request, 24U, &new_dir, &new_dir_in);
    }
    if (r == MFS_RESULT_OK) {
        r = e2r_copy_name(request, 16U, false, e2->name_buf0, &old_nlen);
    }
    if (r == MFS_RESULT_OK) {
        r = e2r_copy_name(request, 32U, false, e2->name_buf1, &new_nlen);
    }
    if (r == MFS_RESULT_OK) {
        r = e2r_dir_find(request, old_dir, &old_dir_in, e2->name_buf0, old_nlen, &src_loc);
    }
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (request->state->swap_pinned_ino != 0U && src_loc.ino == request->state->swap_pinned_ino) {
        return MFS_RESULT_BUSY;
    }
    r = e2r_read_inode(request, src_loc.ino, &src_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    directory = mfs_dirent_type(src_in.mode) == MFS_DTYPE_DIR;

    r = e2r_dir_find(request, new_dir, &new_dir_in, e2->name_buf1, new_nlen, &dst_loc);
    if (r == MFS_RESULT_OK) {
        if (request->state->swap_pinned_ino != 0U
            && dst_loc.ino == request->state->swap_pinned_ino) {
            return MFS_RESULT_BUSY;
        }
        if (dst_loc.ino == src_loc.ino) {
            return MFS_RESULT_OK;
        }
        r = e2r_read_inode(request, dst_loc.ino, &dst_in);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if ((mfs_dirent_type(dst_in.mode) == MFS_DTYPE_DIR) != directory) {
            return directory ? MFS_RESULT_NOT_DIRECTORY : MFS_RESULT_IS_DIRECTORY;
        }
        if (directory) {
            bool empty = false;

            r = e2r_dir_is_empty(request, dst_loc.ino, &dst_in, &empty);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            if (!empty) {
                return MFS_RESULT_NOT_EMPTY;
            }
        }
        replacing = true;
    } else if (r != MFS_RESULT_NOT_FOUND) {
        return r;
    }
    if (directory && old_dir != new_dir) {
        if (!replacing && new_dir_in.links_count == UINT16_MAX) {
            return MFS_RESULT_NO_SPACE;
        }
        r = e2r_check_move_cycle(request, src_loc.ino, new_dir);
        if (r != MFS_RESULT_OK) {
            return r;
        }
    }

    if (replacing) {
        uint8_t ft = (e2->sb.feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0U
            ? ext2_mode_to_ft(src_in.mode) : EXT2_FT_UNKNOWN;

        r = e2r_read_blk(request, dst_loc.phys_blk, e2->blk0);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        e2r_w32(e2->blk0 + dst_loc.off, src_loc.ino);
        e2->blk0[dst_loc.off + 7U] = ft;
        r = e2r_write_blk(request, dst_loc.phys_blk, e2->blk0, false);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        /* Re-locate src_loc in case old_dir == new_dir and block was updated. */
        r = e2r_dir_find(request, old_dir, &old_dir_in, e2->name_buf0, old_nlen, &src_loc);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        r = e2r_dir_remove_loc(request, &src_loc);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (old_dir == new_dir) {
            r = e2r_drop_link(request, dst_loc.ino, &dst_in, old_dir, &old_dir_in, directory, ts_ns);
        } else {
            r = e2r_drop_link(request, dst_loc.ino, &dst_in, new_dir, &new_dir_in, directory, ts_ns);
        }
        if (r != MFS_RESULT_OK) {
            return r;
        }
    } else {
        if (old_dir == new_dir) {
            r = e2r_dir_add(
                request, old_dir, &old_dir_in, src_loc.ino, src_in.mode, e2->name_buf1, new_nlen
            );
            if (r != MFS_RESULT_OK) {
                return r;
            }
            r = e2r_dir_find(request, old_dir, &old_dir_in, e2->name_buf0, old_nlen, &src_loc);
            if (r != MFS_RESULT_OK) {
                return r;
            }
            r = e2r_dir_remove_loc(request, &src_loc);
            if (r != MFS_RESULT_OK) {
                return r;
            }
        } else {
            r = e2r_dir_add(
                request, new_dir, &new_dir_in, src_loc.ino, src_in.mode, e2->name_buf1, new_nlen
            );
            if (r != MFS_RESULT_OK) {
                return r;
            }
            r = e2r_dir_remove_loc(request, &src_loc);
            if (r != MFS_RESULT_OK) {
                return r;
            }
        }
    }

    if (directory && old_dir != new_dir) {
        r = e2r_dir_update_dotdot(request, src_loc.ino, &src_in, new_dir);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (old_dir_in.links_count > 0U) {
            --old_dir_in.links_count;
        }
        ++new_dir_in.links_count;
    }
    old_dir_in.flags &= ~UINT32_C(0x1000);
    new_dir_in.flags &= ~UINT32_C(0x1000);
    if (now_s != 0U) {
        old_dir_in.mtime = now_s;
        old_dir_in.ctime = now_s;
        new_dir_in.mtime = now_s;
        new_dir_in.ctime = now_s;
        src_in.ctime = now_s;
    }
    r = e2r_write_inode(request, old_dir, &old_dir_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (old_dir != new_dir) {
        r = e2r_write_inode(request, new_dir, &new_dir_in);
        if (r != MFS_RESULT_OK) {
            return r;
        }
    }
    return e2r_write_inode(request, src_loc.ino, &src_in);
}

static enum mfs_result e2r_read(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint64_t offset = mfs_read_u64_le(payload + 16U);
    uint32_t length = mfs_read_u32_le(payload + 24U);
    grant_t grant = mfs_read_u32_le(payload + 28U);
    uint32_t ino;
    struct ext2_inode in;
    uint64_t remaining;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 40U, 8U)
        || grant == GRANT_NONE || length == 0U || length > MFS_TRANSFER_MAX) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_node(request, 8U, &ino, &in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    switch (mfs_dirent_type(in.mode)) {
    case MFS_DTYPE_REG: break;
    case MFS_DTYPE_DIR: return MFS_RESULT_IS_DIRECTORY;
    default: return MFS_RESULT_INVALID_OP;
    }
    if (offset >= in.size) {
        return MFS_RESULT_OK;
    }
    remaining = in.size - offset;
    if (length > remaining) {
        length = (uint32_t)remaining;
    }
    r = e2r_read_data(request, ino, &in, offset, length, request->state->bounce);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (!request->backend->copy_to_caller(
            request->backend->context, request->message->source, grant, request->state->bounce, length
        )) {
        return MFS_RESULT_GRANT;
    }
    request->reply.aux[0] = length;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_write(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint64_t offset = mfs_read_u64_le(payload + 16U);
    uint32_t length = mfs_read_u32_le(payload + 24U);
    grant_t grant = mfs_read_u32_le(payload + 28U);
    uint64_t ts_ns = mfs_read_u64_le(payload + 32U);
    uint32_t ino;
    struct ext2_inode in;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 40U, 8U)
        || grant == GRANT_NONE || length == 0U || length > MFS_TRANSFER_MAX) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_node(request, 8U, &ino, &in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    switch (mfs_dirent_type(in.mode)) {
    case MFS_DTYPE_REG: break;
    case MFS_DTYPE_DIR: return MFS_RESULT_IS_DIRECTORY;
    default: return MFS_RESULT_INVALID_OP;
    }
    if (request->state->swap_pinned_ino != 0U && ino == request->state->swap_pinned_ino) {
        return MFS_RESULT_BUSY;
    }
    if (offset > MFS_FILE_SIZE_MAX - length) {
        return MFS_RESULT_RANGE;
    }
    if (!request->backend->copy_from_caller(
            request->backend->context, request->message->source, grant, request->state->bounce, length
        )) {
        return MFS_RESULT_GRANT;
    }
    r = e2r_write_data(request, ino, &in, offset, length, request->state->bounce, ts_ns);
    if (r == MFS_RESULT_OK) {
        request->reply.aux[0] = length;
    }
    return r;
}

static enum mfs_result e2r_readlink(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    grant_t grant = mfs_read_u32_le(payload + 16U);
    uint32_t length = mfs_read_u32_le(payload + 20U);
    uint32_t ino;
    struct ext2_inode in;
    uint32_t copy_len;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 24U, 24U)
        || grant == GRANT_NONE || length == 0U || length > MFS_TRANSFER_MAX) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_node(request, 8U, &ino, &in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (mfs_dirent_type(in.mode) != MFS_DTYPE_SYMLINK) {
        return MFS_RESULT_INVALID_OP;
    }
    if (in.size == 0U || in.size > MFS_SYMLINK_MAX) {
        return MFS_RESULT_CORRUPT;
    }
    copy_len = in.size < length ? (uint32_t)in.size : length;
    if (e2r_is_fast_symlink(&in)) {
        micros_runtime_memcpy(request->state->bounce, in.block, copy_len);
    } else {
        r = e2r_read_data(request, ino, &in, 0U, copy_len, request->state->bounce);
        if (r != MFS_RESULT_OK) {
            return r;
        }
    }
    if (!request->backend->copy_to_caller(
            request->backend->context, request->message->source, grant,
            request->state->bounce, copy_len
        )) {
        return MFS_RESULT_GRANT;
    }
    request->reply.aux[0] = copy_len;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_truncate(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint64_t new_size = mfs_read_u64_le(payload + 16U);
    uint64_t ts_ns = mfs_read_u64_le(payload + 24U);
    uint32_t now_s = e2r_ts_sec(ts_ns);
    uint32_t ino;
    struct ext2_inode in;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 32U, 16U)) {
        return MFS_RESULT_MALFORMED;
    }
    if (new_size > MFS_FILE_SIZE_MAX) {
        return MFS_RESULT_RANGE;
    }
    r = e2r_get_node(request, 8U, &ino, &in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    switch (mfs_dirent_type(in.mode)) {
    case MFS_DTYPE_REG: break;
    case MFS_DTYPE_DIR: return MFS_RESULT_IS_DIRECTORY;
    default: return MFS_RESULT_INVALID_OP;
    }
    if (request->state->swap_pinned_ino != 0U && ino == request->state->swap_pinned_ino) {
        return MFS_RESULT_BUSY;
    }
    r = e2r_truncate_blocks(request, ino, &in, new_size);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (now_s != 0U) {
        in.mtime = now_s;
        in.ctime = now_s;
    }
    return e2r_write_inode(request, ino, &in);
}

static enum mfs_result e2r_stat(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    grant_t grant = mfs_read_u32_le(payload + 16U);
    uint32_t ino;
    struct ext2_inode in;
    struct mfs_stat st;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 24U, 24U)
        || grant == GRANT_NONE || mfs_read_u32_le(payload + 20U) != sizeof(st)) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_node(request, 8U, &ino, &in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    micros_runtime_memset(&st, 0, sizeof(st));
    st.ino = ino;
    st.generation = e2r_wire_gen(in.generation);
    st.mode = (uint32_t)in.mode;
    st.nlink = in.links_count;
    st.uid = in.uid;
    st.gid = in.gid;
    st.size = in.size;
    st.blocks = in.blocks_512;
    st.atime = (uint64_t)in.atime * UINT64_C(1000000000);
    st.mtime = (uint64_t)in.mtime * UINT64_C(1000000000);
    st.ctime = (uint64_t)in.ctime * UINT64_C(1000000000);
    return request->backend->copy_to_caller(
        request->backend->context, request->message->source, grant, (const uint8_t *)&st, sizeof(st)
    ) ? MFS_RESULT_OK : MFS_RESULT_GRANT;
}

static enum mfs_result e2r_statvfs(struct mfs_request *request)
{
    const struct ext2_super *sb = &request->state->ext2.sb;

    if (mfs_read_u32_le(request->message->payload + 4U) != 0U
        || !mfs_bytes_are_zero(request->message->payload + 8U, 40U)) {
        return MFS_RESULT_MALFORMED;
    }
    request->reply.aux[0] = sb->block_size;
    request->reply.aux[1] = MFS_EXT2_NAME_MAX;
    request->reply.aux[2] = MFS_EXT2_FSID;
    request->reply.value[0] = (uint64_t)sb->blocks_count | ((uint64_t)sb->free_blocks_count << 32);
    request->reply.value[1] = (uint64_t)sb->inodes_count | ((uint64_t)sb->free_inodes_count << 32);
    request->reply.value[2] = 0U;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_setattr(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t mask = mfs_read_u32_le(payload + 4U);
    uint32_t mode = mfs_read_u32_le(payload + 16U);
    uint32_t ino;
    struct ext2_inode in;
    enum mfs_result r;

    if ((mask & ~MFS_SETATTR_DEFINED_MASK) != 0U || !mfs_bytes_are_zero(payload + 28U, 4U)
        || ((mask & MFS_SETATTR_CTIME) != 0U
            && ((mask & (MFS_SETATTR_MODE | MFS_SETATTR_UID | MFS_SETATTR_GID)) != 0U
                || !mfs_bytes_are_zero(payload + 24U, 4U)))
        || ((mask & MFS_SETATTR_MODE) != 0U && (mode & ~MFS_MODE_PERMISSIONS) != 0U)) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_node(request, 8U, &ino, &in);
    if (r != MFS_RESULT_OK || mask == 0U) {
        return r;
    }
    if ((mask & MFS_SETATTR_CTIME) != 0U) {
        in.ctime = e2r_ts_sec(mfs_read_u64_le(payload + 16U));
    } else {
        if ((mask & MFS_SETATTR_MODE) != 0U) {
            in.mode = (uint16_t)(((uint32_t)in.mode & MFS_MODE_TYPE_MASK) | mode);
        }
        if ((mask & MFS_SETATTR_UID) != 0U) {
            in.uid = mfs_read_u32_le(payload + 20U);
        }
    }
    if ((mask & MFS_SETATTR_GID) != 0U) {
        in.gid = mfs_read_u32_le(payload + 24U);
    }
    if ((mask & MFS_SETATTR_ATIME) != 0U) {
        in.atime = e2r_ts_sec(mfs_read_u64_le(payload + 32U));
    }
    if ((mask & MFS_SETATTR_MTIME) != 0U) {
        in.mtime = e2r_ts_sec(mfs_read_u64_le(payload + 40U));
    }
    return e2r_write_inode(request, ino, &in);
}

static enum mfs_result e2r_getdents(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    uint32_t flags = mfs_read_u32_le(payload + 4U);
    uint32_t cursor = mfs_read_u32_le(payload + 16U);
    grant_t grant = mfs_read_u32_le(payload + 20U);
    uint32_t capacity = mfs_read_u32_le(payload + 24U);
    uint32_t bs = e2->sb.block_size;
    uint32_t dir_ino;
    struct ext2_inode dir_in;
    uint64_t capped;
    uint32_t end_off;
    uint32_t written = 0U;
    uint32_t pos;
    enum mfs_result r;

    if (flags != MFS_GETDENTS_FLAG_EXT256 || !mfs_bytes_are_zero(payload + 28U, 20U)
        || grant == GRANT_NONE || capacity < MFS_DIRENT_EXT256_SIZE
        || capacity > MFS_TRANSFER_MAX) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_dir(request, 8U, &dir_ino, &dir_in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    capped = dir_in.size > E2R_DIR_SIZE_MAX ? E2R_DIR_SIZE_MAX : dir_in.size;
    end_off = (uint32_t)capped;
    if (cursor >= end_off) {
        request->reply.aux[0] = 0U;
        request->reply.aux[1] = MFS_EXT2_CURSOR_END;
        request->reply.aux[2] = 1U;
        return MFS_RESULT_OK;
    }
    pos = cursor;
    while (pos < end_off && capacity - written >= MFS_DIRENT_EXT256_SIZE) {
        uint32_t lb = pos / bs;
        uint32_t target_off = pos % bs;
        uint32_t cur = 0U;
        uint32_t pb = 0U;
        bool dummy = false;

        r = e2r_bmap(request, dir_ino, &dir_in, lb, false, &pb, &dummy);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (pb == 0U) {
            pos = (lb + 1U) * bs;
            continue;
        }
        r = e2r_read_blk(request, pb, e2->blk0);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        while (cur < bs) {
            uint32_t de_ino;
            uint16_t rec_len;
            uint8_t d_nlen;

            if (cur + 8U > bs) {
                return MFS_RESULT_CORRUPT;
            }
            de_ino = e2r_r32(e2->blk0 + cur);
            rec_len = e2r_r16(e2->blk0 + cur + 4U);
            d_nlen = e2->blk0[cur + 6U];

            if (rec_len < 8U || (rec_len & 3U) != 0U || cur + rec_len > bs) {
                return MFS_RESULT_CORRUPT;
            }
            if (cur >= target_off) {
                if (capacity - written < MFS_DIRENT_EXT256_SIZE) {
                    pos = lb * bs + cur;
                    break;
                }
                if (de_ino != 0U) {
                    struct ext2_inode child_in;
                    uint16_t ftype;
                    uint8_t *dst = request->state->bounce + written;

                    if (d_nlen == 0U || 8U + (uint32_t)d_nlen > rec_len
                        || !e2r_name_valid((const char *)(e2->blk0 + cur + 8U), d_nlen)) {
                        return MFS_RESULT_CORRUPT;
                    }
                    r = e2r_read_inode(request, de_ino, &child_in);
                    if (r != MFS_RESULT_OK) {
                        return r;
                    }
                    ftype = mfs_dirent_type(child_in.mode);
                    if (ftype == MFS_DTYPE_UNKNOWN) {
                        return MFS_RESULT_CORRUPT;
                    }
                    micros_runtime_memset(dst, 0, MFS_DIRENT_EXT256_SIZE);
                    e2r_w32(dst + 0U, de_ino);
                    e2r_w32(dst + 4U, e2r_wire_gen(child_in.generation));
                    e2r_w16(dst + 8U, d_nlen);
                    e2r_w16(dst + 10U, ftype);
                    e2r_w32(dst + 12U, 0U);
                    micros_runtime_memcpy(dst + 16U, e2->blk0 + cur + 8U, d_nlen);
                    written += MFS_DIRENT_EXT256_SIZE;
                }
            }
            cur += rec_len;
            if (cur >= target_off) {
                pos = lb * bs + cur;
            }
        }
        if (cur >= bs) {
            pos = (lb + 1U) * bs;
        }
    }
    if (written != 0U && !request->backend->copy_to_caller(
            request->backend->context, request->message->source, grant,
            request->state->bounce, written
        )) {
        return MFS_RESULT_GRANT;
    }
    {
        bool eof = pos >= end_off;

        request->reply.aux[0] = written;
        request->reply.aux[1] = eof ? MFS_EXT2_CURSOR_END : pos;
        request->reply.aux[2] = eof ? 1U : 0U;
    }
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_lock(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t op = mfs_read_u32_le(payload + 4U);
    uint32_t type = mfs_read_u32_le(payload + 20U);
    uint64_t length = mfs_read_u64_le(payload + 32U);
    struct mfs_lock wanted;
    struct ext2_inode in;
    enum mfs_result r;

    micros_runtime_memset(&wanted, 0, sizeof(wanted));
    wanted.owner_id = mfs_read_u32_le(payload + 16U);
    wanted.type = (uint8_t)type;
    wanted.start = mfs_read_u64_le(payload + 24U);
    wanted.unbounded = length == 0U;

    if ((op != MFS_LOCK_OP_SETLK && op != MFS_LOCK_OP_GETLK)
        || type > MFS_LOCK_WRLCK || wanted.owner_id == 0U
        || (op == MFS_LOCK_OP_GETLK && type == MFS_LOCK_UNLCK)
        || !mfs_bytes_are_zero(payload + 40U, 8U)) {
        return MFS_RESULT_MALFORMED;
    }
    if (length > UINT64_MAX - wanted.start) {
        return MFS_RESULT_RANGE;
    }
    wanted.end = wanted.unbounded ? UINT64_MAX : wanted.start + length;
    r = e2r_get_node(request, 8U, &wanted.ino, &in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (mfs_dirent_type(in.mode) != MFS_DTYPE_REG) {
        return MFS_RESULT_INVALID_OP;
    }
    return mfs_lock_apply(request, op, &wanted);
}

static enum mfs_result e2r_putnode(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    uint32_t ino;
    struct ext2_root_open *open_ent;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 16U, 32U)) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_node(request, 8U, &ino, NULL);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    open_ent = e2r_open_find(e2, ino);
    if (open_ent == NULL) {
        return MFS_RESULT_NODE;
    }
    if (ino == EXT2_ROOT_INO && open_ent->refs == 1U) {
        return MFS_RESULT_STATE;
    }
    if (open_ent->refs == 1U) {
        struct ext2_inode in;

        r = e2r_read_inode(request, ino, &in);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (in.links_count == 0U) {
            r = e2r_reclaim_inode(request, ino, &in, 0U);
            if (r != MFS_RESULT_OK) {
                return r;
            }
        }
    }
    if (e2r_open_dec(e2, ino) == 0U) {
        mfs_purge_locks(request->state, ino);
    }
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_swap_map(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    uint32_t chunk_pages = mfs_read_u32_le(payload + 16U);
    grant_t grant = mfs_read_u32_le(payload + 20U);
    uint32_t byte_len = mfs_read_u32_le(payload + 24U);
    uint32_t start_slot = mfs_read_u32_le(payload + 28U);
    uint32_t total_slots = mfs_read_u32_le(payload + 32U);
    uint32_t ino;
    struct ext2_inode in;
    bool is_final_chunk;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 36U, 12U)
        || grant == GRANT_NONE || chunk_pages == 0U || byte_len != chunk_pages * 4U) {
        return MFS_RESULT_MALFORMED;
    }
    if (start_slot == 0U && total_slots == 0U) {
        if (chunk_pages > 512U) {
            return MFS_RESULT_MALFORMED;
        }
        total_slots = chunk_pages;
    } else if (chunk_pages > MFS_SWAP_MAP_MAX_CHUNK || total_slots == 0U || total_slots > 16384U
               || start_slot >= total_slots || chunk_pages > total_slots - start_slot) {
        return MFS_RESULT_MALFORMED;
    }
    if (e2->sb.block_size != MFS_BLOCK_SIZE) {
        return MFS_RESULT_INVALID_OP;
    }
    if (request->state->swap_pinned_ino != 0U) {
        return MFS_RESULT_BUSY;
    }
    r = e2r_get_node(request, 8U, &ino, &in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (mfs_dirent_type(in.mode) != MFS_DTYPE_REG) {
        return MFS_RESULT_INVALID_OP;
    }
    if (in.size < (uint64_t)(total_slots + 1U) * MFS_BLOCK_SIZE) {
        return MFS_RESULT_RANGE;
    }
    for (uint32_t i = 0U; i < chunk_pages; ++i) {
        uint32_t phys = 0U;
        bool dummy = false;

        r = e2r_bmap(request, ino, &in, start_slot + i + 1U, false, &phys, &dummy);
        if (r != MFS_RESULT_OK) {
            return r;
        }
        if (phys == 0U || phys < e2->sb.first_data_block || phys >= e2->sb.blocks_count) {
            return MFS_RESULT_INVALID_OP;
        }
        e2r_w32(request->state->bounce + (size_t)i * 4U, phys);
    }
    is_final_chunk = (start_slot + chunk_pages == total_slots);
    if (is_final_chunk) {
        if (!request->backend->flush(request->backend->context)) {
            request->state->failed = true;
            return MFS_RESULT_IO;
        }
        mfs_invalidate_cache(request->state);
    }
    if (!request->backend->copy_to_caller(
            request->backend->context, request->message->source, grant,
            request->state->bounce, byte_len
        )) {
        return MFS_RESULT_GRANT;
    }
    if (is_final_chunk) {
        request->state->swap_pinned_ino = ino;
    }
    request->reply.aux[0] = chunk_pages;
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_swap_unpin(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t ino;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 16U, 32U)) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_node(request, 8U, &ino, NULL);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (request->state->swap_pinned_ino != ino) {
        return MFS_RESULT_STATE;
    }
    request->state->swap_pinned_ino = 0U;
    mfs_invalidate_cache(request->state);
    return MFS_RESULT_OK;
}

static enum mfs_result e2r_reopen(struct mfs_request *request)
{
    struct ext2_root_state *e2 = &request->state->ext2;
    const uint8_t *payload = request->message->payload;
    uint32_t ino = mfs_read_u32_le(payload + 8U);
    uint32_t gen = mfs_read_u32_le(payload + 12U);
    uint32_t refs = mfs_read_u32_le(payload + 16U);
    struct ext2_inode in;
    bool allocated = false;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || refs == 0U
        || !mfs_bytes_are_zero(payload + 20U, 28U)) {
        return MFS_RESULT_MALFORMED;
    }
    if (ino == 0U || ino > e2->sb.inodes_count || gen == 0U) {
        return MFS_RESULT_NODE;
    }
    r = e2r_inode_allocated(request, ino, &allocated);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (!allocated) {
        return MFS_RESULT_NOT_FOUND;
    }
    r = e2r_read_inode(request, ino, &in);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    if (in.mode == 0U || e2r_wire_gen(in.generation) != gen) {
        return MFS_RESULT_NOT_FOUND;
    }
    if (!e2r_inode_valid(e2, &in)) {
        return MFS_RESULT_CORRUPT;
    }
    return e2r_open_set(e2, ino, gen, refs);
}

static enum mfs_result e2r_repin_swap(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t ino = 0U;
    enum mfs_result r;

    if (mfs_read_u32_le(payload + 4U) != 0U || !mfs_bytes_are_zero(payload + 16U, 32U)) {
        return MFS_RESULT_MALFORMED;
    }
    r = e2r_get_node(request, 8U, &ino, NULL);
    if (r != MFS_RESULT_OK) {
        return r;
    }
    request->state->swap_pinned_ino = ino;
    mfs_invalidate_cache(request->state);
    return MFS_RESULT_OK;
}

bool ext2_root_putnode_needs_io(
    const struct mfs_state *state, const struct ipc_message *request
)
{
    uint32_t ino = mfs_read_u32_le(request->payload + 8U);
    uint32_t gen = mfs_read_u32_le(request->payload + 12U);
    const struct ext2_root_open *ent;

    if (!state->mounted || !state->is_ext2 || ino == 0U || gen == 0U) {
        return false;
    }
    ent = e2r_open_find_const(&state->ext2, ino);
    return ent != NULL && ent->gen == gen && ent->refs == 1U && ino != EXT2_ROOT_INO;
}

enum mfs_result ext2_root_dispatch(struct mfs_request *request)
{
    enum mfs_result r;

    switch (request->message->type) {
    case MFS_MESSAGE_UNMOUNT: return e2r_unmount(request);
    case MFS_MESSAGE_LOOKUP: return e2r_lookup(request);
    case MFS_MESSAGE_CREATE:
    case MFS_MESSAGE_MKDIR:
    case MFS_MESSAGE_SYMLINK:
    case MFS_MESSAGE_MKFIFO:
    case MFS_MESSAGE_MKSOCK: r = e2r_create(request); break;
    case MFS_MESSAGE_READLINK: return e2r_readlink(request);
    case MFS_MESSAGE_LINK: r = e2r_link(request); break;
    case MFS_MESSAGE_UNLINK:
    case MFS_MESSAGE_RMDIR: r = e2r_unlink(request); break;
    case MFS_MESSAGE_RENAME: r = e2r_rename(request); break;
    case MFS_MESSAGE_READ: return e2r_read(request);
    case MFS_MESSAGE_WRITE: r = e2r_write(request); break;
    case MFS_MESSAGE_TRUNCATE: r = e2r_truncate(request); break;
    case MFS_MESSAGE_STAT: return e2r_stat(request);
    case MFS_MESSAGE_STATVFS: return e2r_statvfs(request);
    case MFS_MESSAGE_SETATTR: r = e2r_setattr(request); break;
    case MFS_MESSAGE_GETDENTS: return e2r_getdents(request);
    case MFS_MESSAGE_LOCK: return e2r_lock(request);
    case MFS_MESSAGE_FSYNC: return e2r_fsync(request);
    case MFS_MESSAGE_PUTNODE: r = e2r_putnode(request); break;
    case MFS_MESSAGE_SWAP_MAP: return e2r_swap_map(request);
    case MFS_MESSAGE_SWAP_UNPIN: return e2r_swap_unpin(request);
    case MFS_MESSAGE_REOPEN: return e2r_reopen(request);
    case MFS_MESSAGE_REPIN_SWAP: return e2r_repin_swap(request);
    default: return MFS_RESULT_BAD_TYPE;
    }
    if (!request->state->failed && r != MFS_RESULT_IO) {
        struct ext2_root_state *e2 = &request->state->ext2;

        if (e2->sb_dirty) {
            enum mfs_result fr = e2r_flush_super(request, true);

            if (fr != MFS_RESULT_OK) {
                return fr;
            }
        } else if (e2->dirty) {
            if (!request->backend->flush(request->backend->context)) {
                request->state->failed = true;
                return MFS_RESULT_IO;
            }
            e2->dirty = false;
        }
    }
    return r;
}
