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
    return nid >= 1U && nid <= (uint64_t)fs->vol.sb.inodes_count;
}

static uint64_t e2_max_file_bytes(const struct ext2_fs_state *fs)
{
    return ext2_vol_max_file_bytes(&fs->vol);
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

struct e2_byte_ctx {
    const struct ext2_fs_state *fs;
    const struct ext2_fs_io *io;
};

static bool e2_io_read_block(void *vctx, uint32_t e2_blk, uint8_t *dst)
{
    const struct e2_byte_ctx *c = (const struct e2_byte_ctx *)vctx;
    uint32_t bsz = c->fs->vol.sb.block_size;
    uint64_t off = (uint64_t)e2_blk * (uint64_t)bsz;

    if (off + bsz > c->fs->image_bytes || c->io == NULL || c->io->read_bytes == NULL) {
        return false;
    }
    return c->io->read_bytes(c->io->ctx, off, dst, bsz);
}

static bool e2_io_write_block(void *vctx, uint32_t e2_blk, const uint8_t *src, bool fua)
{
    const struct e2_byte_ctx *c = (const struct e2_byte_ctx *)vctx;
    uint32_t bsz = c->fs->vol.sb.block_size;
    uint64_t off = (uint64_t)e2_blk * (uint64_t)bsz;

    (void)fua;
    if (off + bsz > c->fs->image_bytes || c->io == NULL || c->io->write_bytes == NULL) {
        return false;
    }
    return c->io->write_bytes(c->io->ctx, off, src, bsz);
}

static bool e2_io_write_super(void *vctx, const uint8_t raw_sb[EXT2_SUPER_SIZE], bool fua)
{
    const struct e2_byte_ctx *c = (const struct e2_byte_ctx *)vctx;

    (void)fua;
    if (c->io == NULL || c->io->write_bytes == NULL) {
        return false;
    }
    return c->io->write_bytes(c->io->ctx, EXT2_SUPER_OFFSET, raw_sb, EXT2_SUPER_SIZE);
}

static struct ext2_vol_io e2_make_vio(
    struct e2_byte_ctx *bctx, const struct ext2_fs_state *fs, const struct ext2_fs_io *io
)
{
    struct ext2_vol_io vio = {
        .ctx = bctx,
        .read_block = e2_io_read_block,
        .write_block = e2_io_write_block,
        .write_super = e2_io_write_super,
    };

    bctx->fs = fs;
    bctx->io = io;
    return vio;
}

static int32_t e2_map_err(enum ext2_core_err err)
{
    switch (err) {
    case EXT2_CORE_OK: return USERFS_OK;
    case EXT2_CORE_NOENT: return USERFS_ERR_NOENT;
    case EXT2_CORE_NOSPC: return USERFS_ERR_NOSPC;
    case EXT2_CORE_RANGE: return USERFS_ERR_RANGE;
    case EXT2_CORE_ROFS: return USERFS_ERR_ROFS;
    case EXT2_CORE_IO:
    case EXT2_CORE_CORRUPT:
    case EXT2_CORE_NODE:
        return USERFS_ERR_IO;
    }
    return USERFS_ERR_IO;
}

static bool e2_flush_super(struct ext2_fs_state *fs)
{
    fs->vol.sb.wtime = 1700000000U;
    return ext2_vol_flush_super(&fs->vol, false) == EXT2_CORE_OK;
}

static uint32_t e2_alloc_block(struct ext2_fs_state *fs)
{
    uint32_t bno = 0U;

    return ext2_vol_alloc_block(&fs->vol, 0U, NULL, &bno) == EXT2_CORE_OK ? bno : 0U;
}

static uint32_t e2_alloc_inode(struct ext2_fs_state *fs, bool is_dir)
{
    uint32_t ino = 0U;

    return ext2_vol_alloc_inode(&fs->vol, 0U, is_dir, &ino) == EXT2_CORE_OK ? ino : 0U;
}

static bool e2_get_block(
    struct ext2_fs_state *fs, struct ext2_inode *in, uint32_t lblk, bool allocate, uint32_t *pblk_out
)
{
    bool dirty = false;

    return ext2_vol_bmap(&fs->vol, 0U, in, lblk, allocate, pblk_out, &dirty) == EXT2_CORE_OK;
}

static void e2_free_all_blocks(struct ext2_fs_state *fs, struct ext2_inode *in)
{
    if (ext2_vol_is_fast_symlink(in)) {
        e2_zero(in->block, sizeof(in->block));
        in->size = 0U;
        return;
    }
    (void)ext2_vol_truncate_blocks(&fs->vol, 0U, in, 0U);
}

static int32_t e2_truncate(struct ext2_fs_state *fs, uint32_t ino, uint64_t new_size)
{
    struct ext2_inode in;
    enum ext2_core_err r;

    if (fs->vol.readonly) {
        return USERFS_ERR_ROFS;
    }
    if (ext2_vol_read_inode(&fs->vol, ino, &in) != EXT2_CORE_OK) {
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
    r = ext2_vol_truncate_blocks(&fs->vol, ino, &in, new_size);
    if (r != EXT2_CORE_OK) {
        return e2_map_err(r);
    }
    in.mtime = 1700000000U;
    in.ctime = 1700000000U;
    return ext2_vol_write_inode(&fs->vol, ino, &in) == EXT2_CORE_OK ? USERFS_OK : USERFS_ERR_IO;
}

static int32_t e2_dir_lookup(
    struct ext2_fs_state *fs, struct ext2_inode *dir, const char *name, size_t nlen, uint32_t *ino_out
)
{
    struct ext2_dir_loc loc;
    enum ext2_core_err r = ext2_vol_dir_find(&fs->vol, 0U, dir, name, nlen, &loc);

    if (r != EXT2_CORE_OK) {
        return e2_map_err(r);
    }
    if (ino_out != NULL) {
        *ino_out = loc.ino;
    }
    return USERFS_OK;
}

static bool e2_dir_is_empty(struct ext2_fs_state *fs, struct ext2_inode *dir)
{
    bool empty = false;

    return ext2_vol_dir_is_empty(&fs->vol, 0U, dir, &empty) == EXT2_CORE_OK && empty;
}

static int32_t e2_dir_add(
    struct ext2_fs_state *fs, uint32_t dir_ino, struct ext2_inode *dir,
    uint32_t child_ino, uint16_t child_mode, const char *name, size_t nlen
)
{
    uint64_t old_size = dir->size;
    uint32_t old_flags = dir->flags;
    enum ext2_core_err r = ext2_vol_dir_add(&fs->vol, dir_ino, dir, child_ino, child_mode, name, nlen);

    if (r != EXT2_CORE_OK) {
        return e2_map_err(r);
    }
    if ((dir->size != old_size || dir->flags != old_flags)
        && ext2_vol_write_inode(&fs->vol, dir_ino, dir) != EXT2_CORE_OK) {
        return USERFS_ERR_IO;
    }
    return USERFS_OK;
}

static int32_t e2_dir_remove(
    struct ext2_fs_state *fs, struct ext2_inode *dir, const char *name, size_t nlen, uint32_t *removed_ino
)
{
    struct ext2_dir_loc loc;
    enum ext2_core_err r = ext2_vol_dir_find(&fs->vol, 0U, dir, name, nlen, &loc);

    if (r != EXT2_CORE_OK) {
        return e2_map_err(r);
    }
    if (removed_ino != NULL) {
        *removed_ino = loc.ino;
    }
    return e2_map_err(ext2_vol_dir_remove_loc(&fs->vol, &loc));
}

static int32_t e2_dir_replace(
    struct ext2_fs_state *fs, struct ext2_inode *dir,
    const char *name, size_t nlen, uint32_t new_ino, uint16_t new_mode
)
{
    struct ext2_dir_loc loc;
    enum ext2_core_err r = ext2_vol_dir_find(&fs->vol, 0U, dir, name, nlen, &loc);

    if (r != EXT2_CORE_OK) {
        return e2_map_err(r);
    }
    return e2_map_err(ext2_vol_dir_replace_loc(&fs->vol, &loc, new_ino, new_mode));
}

#define e2_rd_blk(fs, b, d) (ext2_vol_read_block(&(fs)->vol, (b), (d)) == EXT2_CORE_OK)
#define e2_wr_blk(fs, b, s) (ext2_vol_write_block(&(fs)->vol, (b), (s), false) == EXT2_CORE_OK)
#define e2_rd_inode(fs, i, o) (ext2_vol_read_inode(&(fs)->vol, (i), (o)) == EXT2_CORE_OK)
#define e2_wr_inode(fs, i, in) (ext2_vol_write_inode(&(fs)->vol, (i), (in)) == EXT2_CORE_OK)
#define e2_free_block(fs, b) ((void)ext2_vol_free_block(&(fs)->vol, (b)))
#define e2_free_inode(fs, i, d) ((void)ext2_vol_free_inode_bitmap(&(fs)->vol, (i), (d)))

static bool e2_is_ancestor(
    struct ext2_fs_state *fs,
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
        if (!e2_rd_inode(fs, cur, &tin) || !e2_is_dir(&tin)
            || e2_dir_lookup(fs, &tin, "..", 2U, &par) != USERFS_OK
            || par == 0U || par == cur) {
            return true;
        }
        cur = par;
    }
    return true;
}

static int32_t e2_resolve_parent(
    struct ext2_fs_state *fs,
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

            if (!e2_rd_inode(fs, cur, &fs->ino0)) {
                return USERFS_ERR_IO;
            }
            if (!e2_is_dir(&fs->ino0)) {
                return USERFS_ERR_NOTDIR;
            }
            if (!e2_perm_ok(uid, gid, &fs->ino0, 1U)) {
                return USERFS_ERR_ACCESS;
            }
            rc = e2_dir_lookup(fs, &fs->ino0, path + last_start, last_len, &next_ino);
            if (rc != USERFS_OK) {
                return rc;
            }
            cur = next_ino;
        }
        last_start = start;
        last_len = clen;
        has_leaf = true;
    }
    if (!e2_rd_inode(fs, cur, &fs->ino0)) {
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

        if (!e2_rd_inode(fs, cur, &fs->ino0)) {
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
        } else if (fs->ino0.block[0] != 0U && e2_rd_blk(fs, fs->ino0.block[0], fs->vol.blk0)) {
            if (tlen > fs->vol.sb.block_size) {
                tlen = fs->vol.sb.block_size;
            }
            e2_copy(tgt, fs->vol.blk0, tlen);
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
            if (!e2_rd_inode(fs, cur, &fs->ino1)) {
                return USERFS_ERR_IO;
            }
            if (!e2_is_dir(&fs->ino1)) {
                return USERFS_ERR_NOTDIR;
            }
            if (!e2_perm_ok(uid, gid, &fs->ino1, 1U)) {
                return USERFS_ERR_ACCESS;
            }
            cur_dir = cur;
            rc = e2_dir_lookup(fs, &fs->ino1, tgt + start, clen, &next_ino);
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
    int32_t rc = e2_resolve_parent(fs, path, uid, gid, &pino, &leaf, &leaf_len);
    uint32_t ino = 0U;

    if (rc != USERFS_OK) {
        return rc;
    }
    if (leaf_len == 0U) {
        *ino_out = pino;
        return USERFS_OK;
    }
    if (!e2_rd_inode(fs, pino, &fs->ino0)) {
        return USERFS_ERR_IO;
    }
    rc = e2_dir_lookup(fs, &fs->ino0, leaf, leaf_len, &ino);
    if (rc != USERFS_OK) {
        return rc;
    }
    if (follow_final) {
        if (!e2_rd_inode(fs, ino, &fs->ino0)) {
            return USERFS_ERR_IO;
        }
        if (e2_is_symlink(&fs->ino0)) {
            rc = e2_follow_inode(fs, pino, ino, uid, gid, &ino);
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
    {
        struct e2_byte_ctx bctx;
        struct ext2_vol_io vio = e2_make_vio(&bctx, fs, io);
        bool ok = true;

        if (!io->read_bytes(io->ctx, EXT2_SUPER_OFFSET, fs->vol.raw_sb, EXT2_SUPER_SIZE)
            || ext2_vol_init(&fs->vol, vio, fs->vol.raw_sb, image_bytes, readonly) != EXT2_CORE_OK
            || !e2_rd_inode(fs, EXT2_ROOT_INO, &fs->ino0)
            || !e2_is_dir(&fs->ino0)) {
            fs->vol.io.ctx = NULL;
            return false;
        }
        fs->had_error = (fs->vol.sb.state & EXT2_ERROR_FS) != 0U;
        if (!fs->vol.readonly && io->write_bytes != NULL) {
            fs->vol.sb.state &= (uint16_t)~EXT2_VALID_FS;
            if (fs->vol.sb.mnt_count < UINT16_MAX) {
                ++fs->vol.sb.mnt_count;
            }
            fs->vol.sb.mtime = 1700000000U;
            ok = e2_flush_super(fs);
        }
        fs->vol.io.ctx = NULL;
        if (!ok) {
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
    struct e2_byte_ctx bctx;
    bool ok = true;

    if (fs == NULL || !fs->initialized || io == NULL) {
        return false;
    }
    if (!readonly && (fs->vol.sb.has_unknown_ro_compat || io->write_bytes == NULL)) {
        return false;
    }
    fs->vol.io = e2_make_vio(&bctx, fs, io);
    if (readonly && !fs->vol.readonly) {
        if (!fs->had_error) {
            fs->vol.sb.state |= EXT2_VALID_FS;
        } else {
            fs->vol.sb.state = (uint16_t)((fs->vol.sb.state & ~EXT2_VALID_FS) | EXT2_ERROR_FS);
        }
        ok = e2_flush_super(fs) && (io->sync_all == NULL || io->sync_all(io->ctx));
        if (ok) {
            fs->vol.readonly = true;
        }
    } else if (!readonly && fs->vol.readonly) {
        fs->vol.readonly = false;
        fs->vol.sb.state &= (uint16_t)~EXT2_VALID_FS;
        ok = e2_flush_super(fs);
        if (!ok) {
            fs->vol.readonly = true;
        }
    }
    fs->vol.io.ctx = NULL;
    return ok;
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
    if (!fs->vol.readonly && io != NULL && io->write_bytes != NULL) {
        struct e2_byte_ctx bctx;

        fs->vol.io = e2_make_vio(&bctx, fs, io);
        if (!fs->had_error) {
            fs->vol.sb.state |= EXT2_VALID_FS;
        } else {
            fs->vol.sb.state = (uint16_t)((fs->vol.sb.state & ~EXT2_VALID_FS) | EXT2_ERROR_FS);
        }
        if (!e2_flush_super(fs)) {
            ok = false;
        }
        if (io->sync_all != NULL && !io->sync_all(io->ctx)) {
            ok = false;
        }
        fs->vol.io.ctx = NULL;
    }
    e2_zero(fs, sizeof(*fs));
    return ok;
}

static void ext2_fs_dispatch(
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
        rc = e2_resolve_path(fs, req->path, req->uid, req->gid,
                             (req->flags & USERFS_FLAG_NOFOLLOW) == 0U, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_FSTAT:
        if (!e2_valid_ino(fs, req->node_id)
            || !e2_rd_inode(fs, (uint32_t)req->node_id, &fs->ino0)) {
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

        if (want_write && fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U) {
            ino = pino;
        } else {
            if (!e2_rd_inode(fs, pino, &fs->ino1)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            rc = e2_dir_lookup(fs, &fs->ino1, leaf, leaf_len, &ino);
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
                ino = e2_alloc_inode(fs, false);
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
                if (!e2_wr_inode(fs, ino, &fs->ino0)
                    || e2_dir_add(fs, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len) != USERFS_OK) {
                    e2_free_inode(fs, ino, false);
                    resp->status = USERFS_ERR_NOSPC;
                    return;
                }
                created = true;
            } else {
                resp->status = rc;
                return;
            }
        }
        if (!e2_rd_inode(fs, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (e2_is_symlink(&fs->ino0)) {
            if ((req->flags & USERFS_FLAG_NOFOLLOW) != 0U) {
                resp->status = USERFS_ERR_LOOP;
                return;
            }
            rc = e2_follow_inode(fs, pino, ino, req->uid, req->gid, &ino);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
            if (!e2_rd_inode(fs, ino, &fs->ino0)) {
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
            rc = e2_truncate(fs, ino, 0U);
            if (rc != USERFS_OK || !e2_rd_inode(fs, ino, &fs->ino0)) {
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
        uint32_t rlen = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        uint64_t max_sz = e2_max_file_bytes(fs);
        size_t done = 0U;
        enum ext2_core_err r;

        if (!e2_valid_ino(fs, req->node_id)
            || !e2_rd_inode(fs, (uint32_t)req->node_id, &fs->ino0)) {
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
        if ((uint64_t)rlen > max_sz - req->offset) {
            rlen = (uint32_t)(max_sz - req->offset);
        }
        r = ext2_vol_read_data(
            &fs->vol, (uint32_t)req->node_id, &fs->ino0, req->offset, resp->data, rlen, &done
        );
        if (r != EXT2_CORE_OK) {
            resp->status = e2_map_err(r);
            return;
        }
        resp->length = (uint32_t)done;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_WRITE: {
        uint32_t wlen = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        uint64_t max_sz = e2_max_file_bytes(fs);
        size_t done = 0U;
        bool dirty = false;
        enum ext2_core_err r;

        if (fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (!e2_valid_ino(fs, req->node_id)
            || !e2_rd_inode(fs, (uint32_t)req->node_id, &fs->ino0)) {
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
        r = ext2_vol_write_data(
            &fs->vol, (uint32_t)req->node_id, &fs->ino0, req->offset, req->data, wlen, &dirty, &done
        );
        if (done == 0U && r != EXT2_CORE_OK) {
            if (dirty) {
                (void)e2_wr_inode(fs, (uint32_t)req->node_id, &fs->ino0);
            }
            resp->status = e2_map_err(r);
            return;
        }
        if (req->offset + done > fs->ino0.size) {
            fs->ino0.size = req->offset + done;
        }
        fs->ino0.mtime = 1700000000U;
        fs->ino0.ctime = 1700000000U;
        if (!e2_wr_inode(fs, (uint32_t)req->node_id, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        resp->length = (uint32_t)done;
        resp->size = fs->ino0.size;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_GETDENTS: {
        uint32_t bsz = fs->vol.sb.block_size;
        uint32_t cursor;
        uint32_t max_b = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        uint32_t out_off = 0U;

        if (!e2_valid_ino(fs, req->node_id)
            || !e2_rd_inode(fs, (uint32_t)req->node_id, &fs->ino0)) {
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

            if (!e2_get_block(fs, &fs->ino0, lb, false, &pb)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            if (pb == 0U) {
                cursor = (lb + 1U) * bsz;
                continue;
            }
            if (!e2_rd_blk(fs, pb, fs->vol.blk0)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            while (off + 8U <= bsz && out_off + sizeof(struct userfs_dirent) <= max_b) {
                uint32_t e_ino = e2_r32(fs->vol.blk0 + off);
                uint16_t rec_len = e2_r16(fs->vol.blk0 + off + 4U);
                uint8_t nlen = fs->vol.blk0[off + 6U];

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
                    if (e2_rd_inode(fs, e_ino, &fs->ino1)) {
                        de.mode = (uint32_t)fs->ino1.mode;
                    }
                    de.name_len = nlen;
                    de.next_cursor = lb * bsz + off + rec_len;
                    e2_copy(de.name, fs->vol.blk0 + off + 8U, nlen);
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

        if (fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, pino, &fs->ino1)) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        if (e2_dir_lookup(fs, &fs->ino1, leaf, leaf_len, &ino) == USERFS_OK) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (fs->ino1.links_count == UINT16_MAX) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        ino = e2_alloc_inode(fs, true);
        if (ino == 0U) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        e2_zero(&fs->ino0, sizeof(fs->ino0));
        fs->ino0.mode = (uint16_t)(RAMFS_MODE_DIRECTORY | (req->mode & RAMFS_MODE_PERMISSIONS));
        fs->ino0.uid = req->uid;
        fs->ino0.gid = req->gid;
        fs->ino0.links_count = 2U;
        fs->ino0.atime = 1700000000U;
        fs->ino0.ctime = 1700000000U;
        fs->ino0.mtime = 1700000000U;
        fs->ino0.generation = 1U;
        {
            enum ext2_core_err ir = ext2_vol_init_dir(&fs->vol, ino, &fs->ino0, pino);

            if (ir != EXT2_CORE_OK) {
                e2_free_inode(fs, ino, true);
                resp->status = e2_map_err(ir);
                return;
            }
        }
        if (!e2_wr_inode(fs, ino, &fs->ino0)
            || e2_dir_add(fs, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len) != USERFS_OK) {
            e2_free_all_blocks(fs, &fs->ino0);
            e2_free_inode(fs, ino, true);
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        ++fs->ino1.links_count;
        (void)e2_wr_inode(fs, pino, &fs->ino1);
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_UNLINK:
        if (fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, pino, &fs->ino1)) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        rc = e2_dir_lookup(fs, &fs->ino1, leaf, leaf_len, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, ino, &fs->ino0)) {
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
        rc = e2_dir_remove(fs, &fs->ino1, leaf, leaf_len, NULL);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (fs->ino0.links_count > 0U) {
            --fs->ino0.links_count;
        }
        if (fs->ino0.links_count == 0U) {
            e2_free_all_blocks(fs, &fs->ino0);
            fs->ino0.dtime = 1700000000U;
            (void)e2_wr_inode(fs, ino, &fs->ino0);
            e2_free_inode(fs, ino, false);
        } else {
            (void)e2_wr_inode(fs, ino, &fs->ino0);
        }
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_RMDIR:
        if (fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, pino, &fs->ino1)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        rc = e2_dir_lookup(fs, &fs->ino1, leaf, leaf_len, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, ino, &fs->ino0)) {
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
        if (!e2_dir_is_empty(fs, &fs->ino0)) {
            resp->status = USERFS_ERR_NOTEMPTY;
            return;
        }
        rc = e2_dir_remove(fs, &fs->ino1, leaf, leaf_len, NULL);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        e2_free_all_blocks(fs, &fs->ino0);
        fs->ino0.links_count = 0U;
        fs->ino0.dtime = 1700000000U;
        (void)e2_wr_inode(fs, ino, &fs->ino0);
        e2_free_inode(fs, ino, true);
        if (fs->ino1.links_count > 2U) {
            --fs->ino1.links_count;
            (void)e2_wr_inode(fs, pino, &fs->ino1);
        }
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_RENAME: {
        uint32_t opino = 0U, npino = 0U, src_ino = 0U, dst_ino = 0U;
        const char *oleaf = NULL, *nleaf = NULL;
        size_t olen = 0U, nlen = 0U;
        bool has_dst = false;
        struct ext2_inode din;

        if (fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, req->path, req->uid, req->gid, &opino, &oleaf, &olen);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        rc = e2_resolve_parent(fs, req->path2, req->uid, req->gid, &npino, &nleaf, &nlen);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (olen == 0U || nlen == 0U
            || e2_is_dot_or_dotdot(oleaf, olen) || e2_is_dot_or_dotdot(nleaf, nlen)
            || !e2_rd_inode(fs, opino, &fs->ino1)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        if (!e2_rd_inode(fs, npino, &fs->ino2)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)
            || !e2_perm_ok(req->uid, req->gid, &fs->ino2, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        rc = e2_dir_lookup(fs, &fs->ino1, oleaf, olen, &src_ino);
        if (rc != USERFS_OK || !e2_rd_inode(fs, src_ino, &fs->ino0)) {
            resp->status = rc != USERFS_OK ? rc : USERFS_ERR_IO;
            return;
        }
        if (!e2_sticky_ok(req->uid, &fs->ino1, &fs->ino0)) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        if (e2_is_dir(&fs->ino0) && e2_is_ancestor(fs, src_ino, npino)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        e2_zero(&din, sizeof(din));
        if (e2_dir_lookup(fs, &fs->ino2, nleaf, nlen, &dst_ino) == USERFS_OK) {
            if (dst_ino == src_ino) {
                resp->status = USERFS_OK;
                return;
            }
            if (!e2_rd_inode(fs, dst_ino, &din)) {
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
                if (!e2_dir_is_empty(fs, &din)) {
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
            rc = e2_dir_replace(fs, &fs->ino2, nleaf, nlen, src_ino, fs->ino0.mode);
        } else {
            rc = e2_dir_add(fs, npino, &fs->ino2, src_ino, fs->ino0.mode, nleaf, nlen);
        }
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (opino == npino) {
            e2_copy(&fs->ino1, &fs->ino2, sizeof(fs->ino1));
        }
        (void)e2_dir_remove(fs, &fs->ino1, oleaf, olen, NULL);
        if (has_dst) {
            if (e2_is_dir(&din)) {
                e2_free_all_blocks(fs, &din);
                din.links_count = 0U;
                din.dtime = 1700000000U;
                (void)e2_wr_inode(fs, dst_ino, &din);
                e2_free_inode(fs, dst_ino, true);
                if (fs->ino2.links_count > 2U) {
                    --fs->ino2.links_count;
                }
            } else {
                if (din.links_count > 0U) {
                    --din.links_count;
                }
                if (din.links_count == 0U) {
                    e2_free_all_blocks(fs, &din);
                    din.dtime = 1700000000U;
                    (void)e2_wr_inode(fs, dst_ino, &din);
                    e2_free_inode(fs, dst_ino, false);
                } else {
                    (void)e2_wr_inode(fs, dst_ino, &din);
                }
            }
        }
        if (e2_is_dir(&fs->ino0) && opino != npino) {
            (void)ext2_vol_dir_update_dotdot(&fs->vol, src_ino, &fs->ino0, npino);
            if (fs->ino1.links_count > 2U) {
                --fs->ino1.links_count;
            }
            ++fs->ino2.links_count;
            (void)e2_wr_inode(fs, opino, &fs->ino1);
            (void)e2_wr_inode(fs, npino, &fs->ino2);
        } else if (has_dst && e2_is_dir(&din)) {
            (void)e2_wr_inode(fs, npino, &fs->ino2);
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_SYMLINK: {
        size_t tlen = 0U;

        if (fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        while (tlen < USERFS_PATH_MAX && req->path2[tlen] != '\0') {
            ++tlen;
        }
        if (tlen == 0U || tlen > fs->vol.sb.block_size) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        rc = e2_resolve_parent(fs, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, pino, &fs->ino1)
            || e2_dir_lookup(fs, &fs->ino1, leaf, leaf_len, &ino) == USERFS_OK) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        ino = e2_alloc_inode(fs, false);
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
            uint32_t pb = e2_alloc_block(fs);

            if (pb == 0U) {
                e2_free_inode(fs, ino, false);
                resp->status = USERFS_ERR_NOSPC;
                return;
            }
            e2_zero(fs->vol.blk0, fs->vol.sb.block_size);
            e2_copy(fs->vol.blk0, req->path2, tlen);
            if (!e2_wr_blk(fs, pb, fs->vol.blk0)) {
                e2_free_block(fs, pb);
                e2_free_inode(fs, ino, false);
                resp->status = USERFS_ERR_IO;
                return;
            }
            fs->ino0.block[0] = pb;
            fs->ino0.blocks_512 = fs->vol.sb.block_size / 512U;
        }
        if (!e2_wr_inode(fs, ino, &fs->ino0)
            || e2_dir_add(fs, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len) != USERFS_OK) {
            e2_free_all_blocks(fs, &fs->ino0);
            e2_free_inode(fs, ino, false);
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_READLINK:
        rc = e2_resolve_path(fs, req->path, req->uid, req->gid, false, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, ino, &fs->ino0)) {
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
            } else if (fs->ino0.block[0] != 0U && e2_rd_blk(fs, fs->ino0.block[0], fs->vol.blk0)) {
                if (n > fs->vol.sb.block_size) {
                    n = fs->vol.sb.block_size;
                }
                e2_copy(resp->data, fs->vol.blk0, n);
            } else {
                resp->status = USERFS_ERR_IO;
                return;
            }
            resp->length = n;
            resp->status = USERFS_OK;
        }
        return;

    case USERFS_OP_LINK:
        if (fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_path(fs, req->path, req->uid, req->gid, false, &ino);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        rc = e2_resolve_parent(fs, req->path2, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!e2_rd_inode(fs, ino, &fs->ino0)) {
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
                || !e2_rd_inode(fs, pino, &fs->ino1)
                || e2_dir_lookup(fs, &fs->ino1, leaf, leaf_len, &existing) == USERFS_OK) {
                resp->status = USERFS_ERR_EXIST;
                return;
            }
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        rc = e2_dir_add(fs, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        ++fs->ino0.links_count;
        (void)e2_wr_inode(fs, ino, &fs->ino0);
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
            rc = e2_resolve_path(fs, req->path, req->uid, req->gid, true, &ino);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
            if (!e2_rd_inode(fs, ino, &fs->ino0)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            if (!e2_perm_ok(req->uid, req->gid, &fs->ino0, 2U)) {
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
        }
        resp->status = e2_truncate(fs, ino, req->offset);
        if (resp->status == USERFS_OK) {
            resp->node_id = (uint64_t)ino;
            resp->size = req->offset;
        }
        return;

    case USERFS_OP_SETATTR:
        if (fs->vol.readonly) {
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

            rc = e2_resolve_path(fs, req->path, call_uid, call_gid,
                                 (req->flags & USERFS_FLAG_NOFOLLOW) == 0U, &ino);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
        }
        if (!e2_rd_inode(fs, ino, &fs->ino0)) {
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
        if (!e2_wr_inode(fs, ino, &fs->ino0)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        e2_fill_stat(ino, &fs->ino0, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_STATVFS:
        resp->f_bsize = fs->vol.sb.block_size;
        resp->f_blocks = fs->vol.sb.blocks_count;
        resp->f_bfree = fs->vol.sb.free_blocks_count;
        resp->f_bavail = fs->vol.sb.free_blocks_count > fs->vol.sb.r_blocks_count
            ? fs->vol.sb.free_blocks_count - fs->vol.sb.r_blocks_count : 0U;
        resp->f_files = fs->vol.sb.inodes_count;
        resp->f_ffree = fs->vol.sb.free_inodes_count;
        resp->f_namemax = USERFS_DIRENT_NAME_MAX - 1U;
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_MKFIFO: {
        if (fs->vol.readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = e2_resolve_parent(fs, req->path, req->uid, req->gid, &pino, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || e2_is_dot_or_dotdot(leaf, leaf_len)
            || !e2_rd_inode(fs, pino, &fs->ino1)) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!e2_perm_ok(req->uid, req->gid, &fs->ino1, 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        if (e2_dir_lookup(fs, &fs->ino1, leaf, leaf_len, &ino) == USERFS_OK) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        ino = e2_alloc_inode(fs, false);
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
        if (!e2_wr_inode(fs, ino, &fs->ino0)) {
            e2_free_inode(fs, ino, false);
            resp->status = USERFS_ERR_IO;
            return;
        }
        rc = e2_dir_add(fs, pino, &fs->ino1, ino, fs->ino0.mode, leaf, leaf_len);
        if (rc != USERFS_OK) {
            e2_free_inode(fs, ino, false);
            resp->status = rc;
            return;
        }
        fs->ino1.mtime = 1700000000U;
        fs->ino1.ctime = 1700000000U;
        (void)e2_wr_inode(fs, pino, &fs->ino1);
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

void ext2_fs_handle_request(
    struct ext2_fs_state *fs,
    const struct ext2_fs_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
)
{
    struct e2_byte_ctx bctx;

    if (fs != NULL) {
        fs->vol.io = e2_make_vio(&bctx, fs, io);
    }
    ext2_fs_dispatch(fs, io, req, resp);
    if (fs != NULL && fs->initialized && !fs->vol.readonly && fs->vol.sb_dirty) {
        if (!e2_flush_super(fs) && resp->status == USERFS_OK) {
            resp->status = USERFS_ERR_IO;
        }
    }
    if (fs != NULL) {
        fs->vol.io.ctx = NULL;
    }
}
