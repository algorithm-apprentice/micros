#include "lib/fs/iso9660.h"

#include "micros/ramfs.h"

struct iso_entry {
    uint64_t node_id;
    uint32_t extent_lba;
    uint32_t data_len;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    bool is_dir;
    bool is_symlink;
    uint32_t name_len;
    uint32_t sl_len;
};

static void iso_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void iso_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static uint16_t iso_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t iso_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static bool iso_str_eq_len(const char *a, size_t alen, const char *b, size_t blen)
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

static bool iso_read_checked(
    const struct iso9660_fs *fs,
    const struct iso9660_io *io,
    uint64_t offset,
    uint8_t *dst,
    size_t len
)
{
    if (io == NULL || io->read_bytes == NULL || len == 0U) {
        return len == 0U;
    }
    if (offset > fs->image_bytes || len > fs->image_bytes - offset) {
        return false;
    }
    return io->read_bytes(io->ctx, offset, dst, len);
}

static bool iso_parse_record(
    struct iso9660_fs *fs,
    const uint8_t *rec,
    size_t max_len,
    uint64_t node_id,
    struct iso_entry *out
)
{
    uint8_t rec_len;
    uint8_t id_len;
    uint8_t flags;
    size_t su_off;
    bool has_nm = false;
    bool has_px = false;
    size_t nm_len = 0U;
    size_t sl_len = 0U;

    if (max_len < 34U) {
        return false;
    }
    rec_len = rec[0];
    if (rec_len < 34U || (size_t)rec_len > max_len) {
        return false;
    }
    id_len = rec[32];
    if (33U + (size_t)id_len > (size_t)rec_len) {
        return false;
    }
    flags = rec[25];
    iso_zero(out, sizeof(*out));
    out->node_id = node_id;
    out->extent_lba = iso_r32(rec + 2U);
    out->data_len = iso_r32(rec + 10U);
    out->is_dir = (flags & 0x02U) != 0U;
    out->mode = out->is_dir ? (RAMFS_MODE_DIRECTORY | UINT32_C(0555))
                            : (RAMFS_MODE_REGULAR | UINT32_C(0444));
    out->nlink = out->is_dir ? 2U : 1U;
    out->uid = 0U;
    out->gid = 0U;

    /* Parse SUSP / Rock Ridge system-use entries (NM, PX, SL). */
    su_off = 33U + (size_t)id_len + (((id_len & 1U) == 0U) ? 1U : 0U);
    while (su_off + 4U <= (size_t)rec_len) {
        uint8_t s0 = rec[su_off];
        uint8_t s1 = rec[su_off + 1U];
        uint8_t slen = rec[su_off + 2U];

        if (slen < 4U || su_off + (size_t)slen > (size_t)rec_len) {
            break;
        }
        if (s0 == 'N' && s1 == 'M' && slen >= 5U) {
            uint8_t nflags = rec[su_off + 4U];
            size_t plen = (size_t)slen - 5U;

            if ((nflags & 0x06U) == 0U) {
                has_nm = true;
                for (size_t i = 0U; i < plen && nm_len + 1U < USERFS_DIRENT_NAME_MAX; ++i) {
                    uint8_t ch = rec[su_off + 5U + i];

                    if (ch == 0U || ch == '/') {
                        break;
                    }
                    fs->name_buf[nm_len++] = (char)ch;
                }
            }
        } else if (s0 == 'P' && s1 == 'X' && slen >= 36U) {
            uint32_t px_mode = iso_r32(rec + su_off + 4U);
            uint32_t px_nlink = iso_r32(rec + su_off + 12U);
            uint32_t px_uid = iso_r32(rec + su_off + 20U);
            uint32_t px_gid = iso_r32(rec + su_off + 28U);
            uint32_t ftype = px_mode & RAMFS_MODE_TYPE_MASK;

            has_px = true;
            if (ftype == RAMFS_MODE_DIRECTORY || ftype == RAMFS_MODE_REGULAR
                || ftype == RAMFS_MODE_SYMLINK) {
                out->mode = px_mode & (RAMFS_MODE_TYPE_MASK | RAMFS_MODE_PERMISSIONS);
                out->is_dir = (ftype == RAMFS_MODE_DIRECTORY);
                out->is_symlink = (ftype == RAMFS_MODE_SYMLINK);
            }
            out->nlink = px_nlink != 0U ? px_nlink : 1U;
            out->uid = px_uid;
            out->gid = px_gid;
        } else if (s0 == 'S' && s1 == 'L' && slen >= 5U) {
            size_t pos = su_off + 5U;
            size_t end = su_off + (size_t)slen;
            bool prev_cont = false;

            while (pos + 2U <= end) {
                uint8_t cflags = rec[pos];
                uint8_t clen = rec[pos + 1U];

                pos += 2U;
                if (pos + (size_t)clen > end) {
                    break;
                }
                if ((cflags & 0x08U) != 0U) {
                    /* ROOT component '/' */
                    sl_len = 0U;
                    if (sl_len + 1U < USERFS_PATH_MAX) {
                        fs->sl_buf[sl_len++] = '/';
                    }
                    prev_cont = false;
                } else {
                    if (!prev_cont && sl_len > 0U && fs->sl_buf[sl_len - 1U] != '/'
                        && sl_len + 1U < USERFS_PATH_MAX) {
                        fs->sl_buf[sl_len++] = '/';
                    }
                    if ((cflags & 0x02U) != 0U) {
                        if (sl_len + 1U < USERFS_PATH_MAX) {
                            fs->sl_buf[sl_len++] = '.';
                        }
                    } else if ((cflags & 0x04U) != 0U) {
                        if (sl_len + 2U < USERFS_PATH_MAX) {
                            fs->sl_buf[sl_len++] = '.';
                            fs->sl_buf[sl_len++] = '.';
                        }
                    } else {
                        for (size_t i = 0U; i < (size_t)clen && sl_len + 1U < USERFS_PATH_MAX; ++i) {
                            fs->sl_buf[sl_len++] = (char)rec[pos + i];
                        }
                    }
                    prev_cont = (cflags & 0x01U) != 0U;
                }
                pos += (size_t)clen;
            }
            if (sl_len > 0U) {
                out->is_symlink = true;
                if (!has_px) {
                    out->mode = RAMFS_MODE_SYMLINK | UINT32_C(0777);
                    out->is_dir = false;
                }
            }
        }
        su_off += (size_t)slen;
    }

    if (has_nm && nm_len > 0U) {
        fs->name_buf[nm_len] = '\0';
        out->name_len = (uint32_t)nm_len;
    } else if (id_len == 1U && rec[33] == 0U) {
        fs->name_buf[0] = '.';
        fs->name_buf[1] = '\0';
        out->name_len = 1U;
    } else if (id_len == 1U && rec[33] == 1U) {
        fs->name_buf[0] = '.';
        fs->name_buf[1] = '.';
        fs->name_buf[2] = '\0';
        out->name_len = 2U;
    } else {
        size_t len = (size_t)id_len;
        size_t o = 0U;

        for (size_t i = 0U; i < len; ++i) {
            if (rec[33U + i] == ';') {
                len = i;
                break;
            }
        }
        if (len > 0U && rec[33U + len - 1U] == '.') {
            --len;
        }
        for (size_t i = 0U; i < len && o + 1U < USERFS_DIRENT_NAME_MAX; ++i) {
            uint8_t ch = rec[33U + i];

            if (ch >= 'A' && ch <= 'Z') {
                ch = (uint8_t)(ch - 'A' + 'a');
            }
            fs->name_buf[o++] = (char)ch;
        }
        fs->name_buf[o] = '\0';
        out->name_len = (uint32_t)o;
    }
    fs->sl_buf[sl_len] = '\0';
    out->sl_len = (uint32_t)sl_len;
    if (out->is_symlink) {
        out->data_len = (uint32_t)sl_len;
    }
    return true;
}

static bool iso_load_node(
    struct iso9660_fs *fs,
    const struct iso9660_io *io,
    uint64_t node_id,
    struct iso_entry *out
)
{
    uint8_t hdr[2];
    uint8_t rlen;

    if (!fs->initialized || node_id < ISO9660_ROOT_NODE_ID || node_id + 34U > fs->image_bytes) {
        return false;
    }
    if (!iso_read_checked(fs, io, node_id, hdr, 2U)) {
        return false;
    }
    rlen = hdr[0];
    if (rlen < 34U) {
        return false;
    }
    if (!iso_read_checked(fs, io, node_id, fs->rec_buf, (size_t)rlen)) {
        return false;
    }
    return iso_parse_record(fs, fs->rec_buf, (size_t)rlen, node_id, out);
}

static int32_t iso_lookup_child(
    struct iso9660_fs *fs,
    const struct iso9660_io *io,
    const struct iso_entry *dir,
    const char *comp,
    size_t comp_len,
    struct iso_entry *out
)
{
    uint64_t dir_base;
    uint32_t off = 0U;

    if (!dir->is_dir) {
        return USERFS_ERR_NOTDIR;
    }
    dir_base = (uint64_t)dir->extent_lba * (uint64_t)fs->block_size;
    while (off < dir->data_len) {
        uint32_t sec_idx = off / fs->block_size;
        uint32_t in_sec = off % fs->block_size;
        uint32_t sec_off = sec_idx * fs->block_size;
        size_t chunk = dir->data_len - sec_off;

        if (chunk > fs->block_size) {
            chunk = fs->block_size;
        }
        if (!iso_read_checked(fs, io, dir_base + (uint64_t)sec_off, fs->dir_buf, chunk)) {
            return USERFS_ERR_IO;
        }
        while (in_sec < chunk) {
            uint8_t rlen = fs->dir_buf[in_sec];
            struct iso_entry cur;

            if (rlen == 0U) {
                break;
            }
            if ((size_t)in_sec + (size_t)rlen > chunk) {
                return USERFS_ERR_IO;
            }
            if (iso_parse_record(
                    fs, fs->dir_buf + in_sec, (size_t)rlen,
                    dir_base + (uint64_t)sec_off + (uint64_t)in_sec, &cur
                )) {
                if (iso_str_eq_len(fs->name_buf, (size_t)cur.name_len, comp, comp_len)) {
                    iso_copy(out, &cur, sizeof(*out));
                    return USERFS_OK;
                }
            }
            in_sec += (uint32_t)rlen;
        }
        if (sec_off > UINT32_MAX - fs->block_size) {
            break;
        }
        off = sec_off + fs->block_size;
    }
    return USERFS_ERR_NOENT;
}

static int32_t iso_resolve_path(
    struct iso9660_fs *fs,
    const struct iso9660_io *io,
    const char *path,
    bool nofollow,
    struct iso_entry *out
)
{
    struct iso_entry root;
    struct iso_entry cur;
    struct iso_entry parent;
    size_t i = 0U;
    size_t plen = 0U;
    unsigned sym_depth = 0U;

    if (!iso_load_node(fs, io, ISO9660_ROOT_NODE_ID, &root)) {
        return USERFS_ERR_IO;
    }
    iso_copy(&cur, &root, sizeof(cur));
    iso_copy(&parent, &root, sizeof(parent));
    if (path == NULL || path[0] == '\0') {
        iso_copy(out, &cur, sizeof(*out));
        return USERFS_OK;
    }
    while (plen + 1U < USERFS_PATH_MAX && path[plen] != '\0') {
        fs->walk_buf0[plen] = path[plen];
        ++plen;
    }
    if (path[plen] != '\0') {
        return USERFS_ERR_RANGE;
    }
    fs->walk_buf0[plen] = '\0';

    while (fs->walk_buf0[i] != '\0') {
        size_t start;
        size_t clen;
        int32_t rc;

        while (fs->walk_buf0[i] == '/') {
            ++i;
        }
        if (fs->walk_buf0[i] == '\0') {
            break;
        }
        start = i;
        while (fs->walk_buf0[i] != '\0' && fs->walk_buf0[i] != '/') {
            ++i;
        }
        clen = i - start;
        if (clen == 1U && fs->walk_buf0[start] == '.') {
            continue;
        }
        iso_copy(&parent, &cur, sizeof(parent));
        rc = iso_lookup_child(fs, io, &parent, fs->walk_buf0 + start, clen, &cur);
        if (rc != USERFS_OK) {
            return rc;
        }
        if (cur.is_symlink) {
            size_t rest = i;

            while (fs->walk_buf0[rest] == '/') {
                ++rest;
            }
            if (fs->walk_buf0[rest] != '\0' || !nofollow) {
                size_t tlen = (size_t)cur.sl_len;
                size_t rlen = 0U;
                size_t npos = 0U;

                if (++sym_depth > 8U) {
                    return USERFS_ERR_LOOP;
                }
                if (tlen == 0U || tlen >= USERFS_PATH_MAX) {
                    return USERFS_ERR_NOENT;
                }
                while (fs->walk_buf0[rest + rlen] != '\0') {
                    ++rlen;
                }
                if (tlen + (rlen > 0U ? (1U + rlen) : 0U) >= USERFS_PATH_MAX) {
                    return USERFS_ERR_RANGE;
                }
                iso_copy(fs->walk_buf1, fs->sl_buf, tlen);
                npos = tlen;
                if (rlen > 0U) {
                    if (npos == 0U || fs->walk_buf1[npos - 1U] != '/') {
                        fs->walk_buf1[npos++] = '/';
                    }
                    iso_copy(fs->walk_buf1 + npos, fs->walk_buf0 + rest, rlen);
                    npos += rlen;
                }
                fs->walk_buf1[npos] = '\0';
                iso_copy(fs->walk_buf0, fs->walk_buf1, npos + 1U);
                if (fs->walk_buf0[0] == '/') {
                    iso_copy(&cur, &root, sizeof(cur));
                } else {
                    iso_copy(&cur, &parent, sizeof(cur));
                }
                iso_copy(&parent, &cur, sizeof(parent));
                i = 0U;
            }
        }
    }
    iso_copy(out, &cur, sizeof(*out));
    return USERFS_OK;
}

bool iso9660_mount(
    struct iso9660_fs *fs,
    const struct iso9660_io *io,
    uint64_t image_bytes
)
{
    struct iso_entry root;

    if (fs == NULL || io == NULL || io->read_bytes == NULL
        || image_bytes < ISO9660_PVD_OFFSET + ISO9660_SECTOR_SIZE) {
        return false;
    }
    iso_zero(fs, sizeof(*fs));
    fs->image_bytes = image_bytes;
    if (!iso_read_checked(fs, io, ISO9660_PVD_OFFSET, fs->sec_buf, ISO9660_SECTOR_SIZE)) {
        return false;
    }
    if (
        fs->sec_buf[0] != 1U
        || fs->sec_buf[1] != 'C' || fs->sec_buf[2] != 'D'
        || fs->sec_buf[3] != '0' || fs->sec_buf[4] != '0' || fs->sec_buf[5] != '1'
        || fs->sec_buf[6] != 1U
    ) {
        return false;
    }
    fs->block_size = (uint32_t)iso_r16(fs->sec_buf + 128U);
    fs->volume_blocks = iso_r32(fs->sec_buf + 80U);
    if (fs->block_size != ISO9660_SECTOR_SIZE || fs->volume_blocks < 17U) {
        return false;
    }
    if (!iso_parse_record(fs, fs->sec_buf + 156U, 34U, ISO9660_ROOT_NODE_ID, &root) || !root.is_dir) {
        return false;
    }
    fs->root_extent_lba = root.extent_lba;
    fs->root_data_len = root.data_len;
    fs->initialized = true;
    return true;
}

static void fill_stat(const struct iso_entry *ent, struct userfs_resp *resp)
{
    resp->node_id = ent->node_id;
    resp->size = (uint64_t)ent->data_len;
    resp->mode = ent->mode;
    resp->nlink = ent->nlink;
    resp->uid = ent->uid;
    resp->gid = ent->gid;
    resp->atime_sec = 1700000000;
    resp->mtime_sec = 1700000000;
    resp->ctime_sec = 1700000000;
}

void iso9660_handle_request(
    struct iso9660_fs *fs,
    const struct iso9660_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
)
{
    struct iso_entry ent;
    int32_t rc;

    iso_zero(resp, sizeof(*resp));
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
        rc = iso_resolve_path(fs, io, req->path, (req->flags & USERFS_FLAG_NOFOLLOW) != 0U, &ent);
        resp->status = rc;
        if (rc == USERFS_OK) {
            fill_stat(&ent, resp);
        }
        return;

    case USERFS_OP_FSTAT:
        if (!iso_load_node(fs, io, req->node_id, &ent)) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        fill_stat(&ent, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_OPEN:
        /* Reject write/create/truncate on read-only ISO 9660 */
        if ((req->open_flags & (USERFS_OPEN_WRITE | USERFS_OPEN_CREATE | USERFS_OPEN_TRUNC)) != 0U) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        rc = iso_resolve_path(fs, io, req->path, (req->flags & USERFS_FLAG_NOFOLLOW) != 0U, &ent);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (ent.is_symlink) {
            resp->status = USERFS_ERR_LOOP;
            return;
        }
        if ((req->open_flags & USERFS_OPEN_DIRECTORY) != 0U && !ent.is_dir) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        fill_stat(&ent, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_READ: {
        uint64_t data_base;
        uint32_t to_read;

        if (!iso_load_node(fs, io, req->node_id, &ent)) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (ent.is_dir) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (ent.is_symlink) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        if (req->offset >= (uint64_t)ent.data_len || req->length == 0U) {
            resp->status = USERFS_OK;
            resp->length = 0U;
            return;
        }
        to_read = req->length;
        if (to_read > USERFS_DATA_MAX) {
            to_read = USERFS_DATA_MAX;
        }
        if ((uint64_t)to_read > (uint64_t)ent.data_len - req->offset) {
            to_read = (uint32_t)((uint64_t)ent.data_len - req->offset);
        }
        data_base = (uint64_t)ent.extent_lba * (uint64_t)fs->block_size + req->offset;
        if (!iso_read_checked(fs, io, data_base, resp->data, (size_t)to_read)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        resp->length = to_read;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_GETDENTS: {
        uint64_t dir_base;
        uint32_t cursor;
        uint32_t max_bytes = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        uint32_t out_off = 0U;

        if (!iso_load_node(fs, io, req->node_id, &ent)) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (!ent.is_dir) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        if (req->offset >= (uint64_t)ent.data_len) {
            resp->length = 0U;
            resp->next_cursor = ent.data_len;
            resp->status = USERFS_OK;
            return;
        }
        cursor = (uint32_t)req->offset;
        dir_base = (uint64_t)ent.extent_lba * (uint64_t)fs->block_size;
        while (cursor < ent.data_len && out_off + sizeof(struct userfs_dirent) <= max_bytes) {
            uint32_t sec_idx = cursor / fs->block_size;
            uint32_t in_sec = cursor % fs->block_size;
            uint32_t sec_off = sec_idx * fs->block_size;
            size_t chunk = ent.data_len - sec_off;

            if (chunk > fs->block_size) {
                chunk = fs->block_size;
            }
            if (!iso_read_checked(fs, io, dir_base + (uint64_t)sec_off, fs->dir_buf, chunk)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            while (in_sec < chunk && out_off + sizeof(struct userfs_dirent) <= max_bytes) {
                uint8_t rlen = fs->dir_buf[in_sec];
                struct iso_entry cur;
                struct userfs_dirent de;

                if (rlen == 0U) {
                    in_sec = (uint32_t)chunk;
                    break;
                }
                if ((size_t)in_sec + (size_t)rlen > chunk) {
                    resp->status = USERFS_ERR_IO;
                    return;
                }
                if (iso_parse_record(
                        fs, fs->dir_buf + in_sec, (size_t)rlen,
                        dir_base + (uint64_t)sec_off + (uint64_t)in_sec, &cur
                    )) {
                    iso_zero(&de, sizeof(de));
                    de.node_id = cur.node_id;
                    de.mode = cur.mode;
                    de.name_len = cur.name_len;
                    de.next_cursor = sec_off + in_sec + (uint32_t)rlen;
                    iso_copy(de.name, fs->name_buf, (size_t)cur.name_len);
                    iso_copy(resp->data + out_off, &de, sizeof(de));
                    out_off += (uint32_t)sizeof(de);
                }
                in_sec += (uint32_t)rlen;
            }
            if (in_sec >= chunk) {
                if (sec_off > UINT32_MAX - fs->block_size) {
                    cursor = ent.data_len;
                    break;
                }
                cursor = sec_off + fs->block_size;
            } else {
                cursor = sec_off + in_sec;
            }
        }
        resp->length = out_off;
        resp->next_cursor = cursor;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_READLINK:
        rc = iso_resolve_path(fs, io, req->path, true, &ent);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!ent.is_symlink) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        {
            uint32_t n = ent.sl_len <= USERFS_DATA_MAX ? ent.sl_len : USERFS_DATA_MAX;

            iso_copy(resp->data, fs->sl_buf, (size_t)n);
            resp->length = n;
            resp->status = USERFS_OK;
        }
        return;

    case USERFS_OP_STATVFS:
        resp->f_bsize = fs->block_size;
        resp->f_blocks = fs->volume_blocks;
        resp->f_bfree = 0U;
        resp->f_bavail = 0U;
        resp->f_files = 1024U;
        resp->f_ffree = 0U;
        resp->f_namemax = USERFS_DIRENT_NAME_MAX - 1U;
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_FSYNC:
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_WRITE:
    case USERFS_OP_MKDIR:
    case USERFS_OP_MKFIFO:
    case USERFS_OP_UNLINK:
    case USERFS_OP_RMDIR:
    case USERFS_OP_RENAME:
    case USERFS_OP_SYMLINK:
    case USERFS_OP_LINK:
    case USERFS_OP_TRUNCATE:
    case USERFS_OP_SETATTR:
        resp->status = USERFS_ERR_ROFS;
        return;

    case USERFS_OP_NONE:
    case USERFS_DRV_OP_REGISTER:
    case USERFS_DRV_OP_DETACH_LU:
    default:
        resp->status = USERFS_ERR_INVAL;
        return;
    }
}
