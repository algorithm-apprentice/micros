#include "lib/fs/p9_fs.h"

#include "micros/ramfs.h"

enum {
    P9_FS_IO_NONE = 0,
    P9_FS_IO_READ = 1,
    P9_FS_IO_WRITE = 2,
    P9_FS_IO_RDWR = 3,
    P9_FS_IO_DIR = 4,
};

static void p9f_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void p9f_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static size_t p9f_strnlen(const char *s, size_t cap)
{
    size_t n = 0U;

    while (n < cap && s[n] != '\0') {
        ++n;
    }
    return n;
}

static bool p9f_str_eq(const char *a, const char *b)
{
    size_t i = 0U;

    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return false;
        }
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static void p9f_str_copy(char *dst, size_t cap, const char *src)
{
    size_t i = 0U;

    if (cap == 0U) {
        return;
    }
    while (src != NULL && src[i] != '\0' && i + 1U < cap) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

static bool p9f_bytes_eq_lit(const uint8_t *buf, uint16_t len, const char *lit)
{
    size_t i = 0U;

    while (i < len && lit[i] != '\0') {
        if (buf[i] != (uint8_t)lit[i]) {
            return false;
        }
        ++i;
    }
    return i == len && lit[i] == '\0';
}

static void p9f_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)(v >> 8);
}

static void p9f_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void p9f_w64(uint8_t *p, uint64_t v)
{
    p9f_w32(p, (uint32_t)v);
    p9f_w32(p + 4U, (uint32_t)(v >> 32));
}

static uint16_t p9f_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t p9f_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t p9f_r64(const uint8_t *p)
{
    return (uint64_t)p9f_r32(p) | ((uint64_t)p9f_r32(p + 4U) << 32);
}

static uint64_t p9f_qid_to_nid(uint64_t qid_path)
{
    return qid_path != 0U ? qid_path : 1U;
}

static bool p9f_perm_ok(uint32_t uid, uint32_t gid, const struct p9_getattr *ga, uint32_t want)
{
    uint32_t bits;

    if (uid == 0U || want == 0U) {
        return true;
    }
    if (uid == ga->uid) {
        bits = (ga->mode >> 6) & 7U;
    } else if (gid == ga->gid) {
        bits = (ga->mode >> 3) & 7U;
    } else {
        bits = ga->mode & 7U;
    }
    return (bits & want) == want;
}

static bool p9f_sticky_ok(
    uint32_t uid,
    const struct p9_getattr *dir_ga,
    const struct p9_getattr *child_ga
)
{
    if (uid == 0U || (dir_ga->mode & UINT32_C(01000)) == 0U) {
        return true;
    }
    return uid == dir_ga->uid || uid == child_ga->uid;
}

static int32_t p9f_ecode_to_status(uint32_t ecode)
{
    switch (ecode) {
    case P9_EPERM:        return USERFS_ERR_PERM;
    case P9_ENOENT:       return USERFS_ERR_NOENT;
    case P9_EACCES:       return USERFS_ERR_ACCESS;
    case P9_EEXIST:       return USERFS_ERR_EXIST;
    case P9_EXDEV:        return USERFS_ERR_XDEV;
    case P9_ENOTDIR:      return USERFS_ERR_NOTDIR;
    case P9_EISDIR:       return USERFS_ERR_ISDIR;
    case P9_EINVAL:       return USERFS_ERR_INVAL;
    case P9_ENOSPC:
    case P9_ENOMEM:       return USERFS_ERR_NOSPC;
    case P9_EROFS:        return USERFS_ERR_ROFS;
    case P9_ENAMETOOLONG:
    case P9_ERANGE:       return USERFS_ERR_RANGE;
    case P9_ENOTEMPTY:    return USERFS_ERR_NOTEMPTY;
    case P9_ELOOP:        return USERFS_ERR_LOOP;
    case P9_EOPNOTSUPP:   return USERFS_ERR_NOSYS;
    default:              return USERFS_ERR_IO;
    }
}

static bool p9f_canonicalize_mode(uint32_t host_mode, uint32_t *mode_out)
{
    uint32_t ftype = host_mode & UINT32_C(0170000);
    uint32_t perms = host_mode & RAMFS_MODE_PERMISSIONS;

    switch (ftype) {
    case UINT32_C(0100000): *mode_out = RAMFS_MODE_REGULAR | perms; return true;
    case UINT32_C(0040000): *mode_out = RAMFS_MODE_DIRECTORY | perms; return true;
    case UINT32_C(0120000): *mode_out = RAMFS_MODE_SYMLINK | perms; return true;
    case UINT32_C(0010000): *mode_out = RAMFS_MODE_FIFO | perms; return true;
    case UINT32_C(0140000): *mode_out = RAMFS_MODE_SOCKET | perms; return true;
    default: return false;
    }
}

static uint32_t p9f_dirent_mode(uint8_t dtype, uint8_t qid_type)
{
    switch (dtype) {
    case P9_DT_REG:  return RAMFS_MODE_REGULAR | UINT32_C(0644);
    case P9_DT_DIR:  return RAMFS_MODE_DIRECTORY | UINT32_C(0755);
    case P9_DT_LNK:  return RAMFS_MODE_SYMLINK | UINT32_C(0777);
    case P9_DT_FIFO: return RAMFS_MODE_FIFO | UINT32_C(0644);
    case P9_DT_SOCK: return RAMFS_MODE_SOCKET | UINT32_C(0644);
    case P9_DT_UNKNOWN:
        if ((qid_type & P9_QTDIR) != 0U) {
            return RAMFS_MODE_DIRECTORY | UINT32_C(0755);
        }
        if ((qid_type & P9_QTSYMLINK) != 0U) {
            return RAMFS_MODE_SYMLINK | UINT32_C(0777);
        }
        return RAMFS_MODE_REGULAR | UINT32_C(0644);
    default:
        return 0U;
    }
}

static uint16_t p9f_next_tag(struct p9_fs_state *fs)
{
    uint16_t t = ++fs->next_tag;

    if (t == 0U || t == P9_NOTAG) {
        fs->next_tag = 1U;
        t = 1U;
    }
    return t;
}

static bool p9f_fid_in_use(const struct p9_fs_state *fs, uint32_t fid)
{
    if (fid == 1U) {
        return true;
    }
    for (size_t i = 0U; i < P9_FS_NODE_CAP; ++i) {
        if (fs->nodes[i].in_use != 0U
            && (fs->nodes[i].walk_fid == fid || fs->nodes[i].io_fid == fid)) {
            return true;
        }
    }
    return false;
}

static uint32_t p9f_alloc_fid(struct p9_fs_state *fs)
{
    for (uint32_t tries = 0U; tries < P9_FS_NODE_CAP * 4U + 16U; ++tries) {
        uint32_t cand = ++fs->next_fid;

        if (cand <= 1U || cand == P9_NOFID) {
            fs->next_fid = 2U;
            cand = 2U;
        }
        if (!p9f_fid_in_use(fs, cand)) {
            return cand;
        }
    }
    return P9_NOFID;
}

static bool p9f_rpc(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t tx_len,
    uint32_t *rx_len_out
)
{
    if (fs == NULL || io == NULL || io->transact == NULL
        || tx_len < P9_HEADER_SIZE || tx_len > fs->msize || rx_len_out == NULL) {
        return false;
    }
    return io->transact(io->ctx, fs->tx_buf, tx_len, fs->rx_buf, fs->msize, rx_len_out);
}

static void p9f_clunk(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t fid
)
{
    uint16_t tag;
    uint32_t tx_len;
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;

    if (fid <= 1U || fid == P9_NOFID) {
        return;
    }
    tag = p9f_next_tag(fs);
    tx_len = p9_encode_tclunk(fs->tx_buf, fs->msize, tag, fid);
    if (tx_len != 0U && p9f_rpc(fs, io, tx_len, &rx_len)) {
        (void)p9_decode_empty_reply(fs->rx_buf, rx_len, P9_RCLUNK, tag, &ecode);
    }
}

static int32_t p9f_getattr(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t fid,
    struct p9_getattr *out
)
{
    uint16_t tag = p9f_next_tag(fs);
    uint32_t tx_len = p9_encode_tgetattr(fs->tx_buf, fs->msize, tag, fid, P9_GETATTR_BASIC);
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    enum p9_decode_status st;

    if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
        return USERFS_ERR_IO;
    }
    st = p9_decode_rgetattr(fs->rx_buf, rx_len, tag, out, &ecode);
    if (st == P9_DECODE_RLERROR) {
        return p9f_ecode_to_status(ecode);
    }
    return st == P9_DECODE_OK ? USERFS_OK : USERFS_ERR_IO;
}

static int32_t p9f_walk_step(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t fid,
    uint32_t newfid,
    const char *name,
    size_t name_len,
    struct p9_qid *qid_out
)
{
    uint16_t tag = p9f_next_tag(fs);
    struct p9_str_slice sl = { .data = (const uint8_t *)name, .len = (uint16_t)name_len };
    uint16_t nwname = name_len == 0U ? 0U : 1U;
    uint32_t tx_len = p9_encode_twalk(
        fs->tx_buf, fs->msize, tag, fid, newfid, nwname != 0U ? &sl : NULL, nwname
    );
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    struct p9_qid qid;
    uint16_t nwqid = 0U;
    enum p9_decode_status st;

    if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
        return USERFS_ERR_IO;
    }
    st = p9_decode_rwalk(fs->rx_buf, rx_len, tag, &qid, 1U, &nwqid, &ecode);
    if (st == P9_DECODE_RLERROR) {
        return p9f_ecode_to_status(ecode);
    }
    if (st != P9_DECODE_OK) {
        return USERFS_ERR_IO;
    }
    if (nwqid != nwname) {
        return USERFS_ERR_NOENT;
    }
    if (qid_out != NULL && nwqid == 1U) {
        p9f_copy(qid_out, &qid, sizeof(qid));
    }
    return USERFS_OK;
}

static int32_t p9f_readlink_fid(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t fid,
    char *dst,
    size_t dst_cap,
    size_t *len_out
)
{
    uint16_t tag = p9f_next_tag(fs);
    uint32_t tx_len = p9_encode_treadlink(fs->tx_buf, fs->msize, tag, fid);
    uint32_t rx_len = 0U;
    const uint8_t *tgt = NULL;
    uint16_t tlen = 0U;
    uint32_t ecode = 0U;
    enum p9_decode_status st;

    if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
        return USERFS_ERR_IO;
    }
    st = p9_decode_rreadlink(fs->rx_buf, rx_len, tag, &tgt, &tlen, &ecode);
    if (st == P9_DECODE_RLERROR) {
        return p9f_ecode_to_status(ecode);
    }
    if (st != P9_DECODE_OK) {
        return USERFS_ERR_IO;
    }
    if (tlen == 0U || (size_t)tlen >= dst_cap) {
        return USERFS_ERR_RANGE;
    }
    p9f_copy(dst, tgt, tlen);
    dst[tlen] = '\0';
    if (len_out != NULL) {
        *len_out = (size_t)tlen;
    }
    return USERFS_OK;
}

/* Compose a symlink target onto walk_dir + remaining suffix into walk_next. */
static bool p9f_expand_symlink(
    struct p9_fs_state *fs,
    const char *dir_prefix,
    const char *target,
    size_t target_len,
    const char *rest,
    size_t rest_len
)
{
    size_t out = 0U;

    if (target_len == 0U) {
        return false;
    }
    if (target[0] == '/') {
        if (target_len >= sizeof(fs->walk_next)) {
            return false;
        }
        p9f_copy(fs->walk_next, target, target_len);
        out = target_len;
    } else {
        size_t dlen = p9f_strnlen(dir_prefix, USERFS_PATH_MAX);

        if (dlen == 0U || dlen >= sizeof(fs->walk_next)) {
            return false;
        }
        p9f_copy(fs->walk_next, dir_prefix, dlen);
        out = dlen;
        if (out > 1U && fs->walk_next[out - 1U] != '/') {
            if (out + 1U >= sizeof(fs->walk_next)) {
                return false;
            }
            fs->walk_next[out++] = '/';
        }
        if (out + target_len >= sizeof(fs->walk_next)) {
            return false;
        }
        p9f_copy(fs->walk_next + out, target, target_len);
        out += target_len;
    }
    if (rest_len > 0U) {
        if (out > 0U && fs->walk_next[out - 1U] != '/' && rest[0] != '/') {
            if (out + 1U >= sizeof(fs->walk_next)) {
                return false;
            }
            fs->walk_next[out++] = '/';
        }
        if (out + rest_len >= sizeof(fs->walk_next)) {
            return false;
        }
        p9f_copy(fs->walk_next + out, rest, rest_len);
        out += rest_len;
    }
    fs->walk_next[out] = '\0';
    return true;
}

static bool p9f_append_dir_comp(
    char *dir_buf,
    size_t cap,
    size_t *dir_len_io,
    const char *comp,
    size_t clen
)
{
    size_t len = *dir_len_io;

    if (clen == 1U && comp[0] == '.') {
        return true;
    }
    if (clen == 2U && comp[0] == '.' && comp[1] == '.') {
        if (len > 1U) {
            while (len > 1U && dir_buf[len - 1U] != '/') {
                --len;
            }
            if (len > 1U) {
                --len;
            }
            dir_buf[len] = '\0';
            *dir_len_io = len;
        }
        return true;
    }
    if (len > 1U) {
        if (len + 1U >= cap) {
            return false;
        }
        dir_buf[len++] = '/';
    }
    if (len + clen >= cap) {
        return false;
    }
    p9f_copy(dir_buf + len, comp, clen);
    len += clen;
    dir_buf[len] = '\0';
    *dir_len_io = len;
    return true;
}

/*
 * Walks `path` from root fid (1), enforcing intermediate directory X_OK for
 * non-root callers and resolving symlinks (up to P9_FS_MAX_SYMLINKS) for
 * intermediate components and, when `follow_final` is true, the final component.
 */
static int32_t p9f_walk_path(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    bool follow_final,
    uint32_t *fid_out,
    struct p9_qid *qid_out,
    char *resolved_out,
    size_t resolved_cap
)
{
    uint32_t sym_depth = 0U;
    size_t plen = p9f_strnlen(path, USERFS_PATH_MAX);

    if (plen == 0U || plen >= USERFS_PATH_MAX || path[0] != '/') {
        return USERFS_ERR_INVAL;
    }
    p9f_str_copy(fs->walk_cur, sizeof(fs->walk_cur), path);

    for (;;) {
        size_t cur_plen = p9f_strnlen(fs->walk_cur, sizeof(fs->walk_cur));
        size_t pos = 0U;
        uint32_t cur_fid = 1U;
        bool cur_is_temp = false;
        struct p9_qid last_qid;
        bool have_qid = false;
        bool restarted = false;
        bool trailing_slash = (cur_plen > 1U && fs->walk_cur[cur_plen - 1U] == '/');
        size_t dir_len = 1U;
        int32_t r;

        p9f_zero(&last_qid, sizeof(last_qid));
        last_qid.type = P9_QTDIR;
        last_qid.path = fs->nodes[0].qid_path;
        fs->walk_dir[0] = '/';
        fs->walk_dir[1] = '\0';

        while (pos < cur_plen) {
            size_t start;
            size_t clen;
            size_t next_pos;
            bool is_last;
            uint32_t next_fid;
            struct p9_qid step_qid;

            while (pos < cur_plen && fs->walk_cur[pos] == '/') {
                ++pos;
            }
            if (pos >= cur_plen) {
                break;
            }
            start = pos;
            while (pos < cur_plen && fs->walk_cur[pos] != '/') {
                ++pos;
            }
            clen = pos - start;
            next_pos = pos;
            while (next_pos < cur_plen && fs->walk_cur[next_pos] == '/') {
                ++next_pos;
            }
            is_last = (next_pos >= cur_plen);

            if ((last_qid.type & P9_QTDIR) == 0U) {
                if (cur_is_temp) {
                    p9f_clunk(fs, io, cur_fid);
                }
                return USERFS_ERR_NOTDIR;
            }
            if (uid != 0U) {
                struct p9_getattr dga;

                r = p9f_getattr(fs, io, cur_fid, &dga);
                if (r != USERFS_OK) {
                    if (cur_is_temp) {
                        p9f_clunk(fs, io, cur_fid);
                    }
                    return r;
                }
                if (!p9f_perm_ok(uid, gid, &dga, 1U)) {
                    if (cur_is_temp) {
                        p9f_clunk(fs, io, cur_fid);
                    }
                    return USERFS_ERR_ACCESS;
                }
            }
            if (clen == 1U && fs->walk_cur[start] == '.') {
                continue;
            }
            if (clen == 2U && fs->walk_cur[start] == '.' && fs->walk_cur[start + 1U] == '.'
                && dir_len == 1U) {
                continue;
            }
            next_fid = p9f_alloc_fid(fs);
            if (next_fid == P9_NOFID) {
                if (cur_is_temp) {
                    p9f_clunk(fs, io, cur_fid);
                }
                return USERFS_ERR_NOSPC;
            }
            p9f_zero(&step_qid, sizeof(step_qid));
            r = p9f_walk_step(
                fs, io, cur_fid, next_fid, fs->walk_cur + start, clen, &step_qid
            );
            if (cur_is_temp) {
                p9f_clunk(fs, io, cur_fid);
            }
            if (r != USERFS_OK) {
                return r;
            }
            if ((step_qid.type & P9_QTSYMLINK) != 0U
                && (!is_last || follow_final || trailing_slash)) {
                size_t tlen = 0U;

                ++sym_depth;
                if (sym_depth > P9_FS_MAX_SYMLINKS) {
                    p9f_clunk(fs, io, next_fid);
                    return USERFS_ERR_LOOP;
                }
                r = p9f_readlink_fid(fs, io, next_fid, fs->sym_buf, sizeof(fs->sym_buf), &tlen);
                p9f_clunk(fs, io, next_fid);
                if (r != USERFS_OK) {
                    return r;
                }
                if (!p9f_expand_symlink(
                        fs, fs->walk_dir, fs->sym_buf, tlen,
                        is_last ? (trailing_slash ? "/" : "") : (fs->walk_cur + next_pos),
                        is_last ? (trailing_slash ? 1U : 0U) : (cur_plen - next_pos)
                    )) {
                    return USERFS_ERR_RANGE;
                }
                p9f_str_copy(fs->walk_cur, sizeof(fs->walk_cur), fs->walk_next);
                restarted = true;
                break;
            }
            if (!p9f_append_dir_comp(
                    fs->walk_dir, sizeof(fs->walk_dir), &dir_len, fs->walk_cur + start, clen
                )) {
                p9f_clunk(fs, io, next_fid);
                return USERFS_ERR_RANGE;
            }
            cur_fid = next_fid;
            cur_is_temp = true;
            p9f_copy(&last_qid, &step_qid, sizeof(last_qid));
            have_qid = true;
        }
        if (restarted) {
            continue;
        }
        if (trailing_slash && (last_qid.type & P9_QTDIR) == 0U) {
            if (cur_is_temp) {
                p9f_clunk(fs, io, cur_fid);
            }
            return USERFS_ERR_NOTDIR;
        }
        if (!cur_is_temp) {
            uint32_t clone_fid = p9f_alloc_fid(fs);

            if (clone_fid == P9_NOFID) {
                return USERFS_ERR_NOSPC;
            }
            r = p9f_walk_step(fs, io, 1U, clone_fid, NULL, 0U, NULL);
            if (r != USERFS_OK) {
                return r;
            }
            cur_fid = clone_fid;
        }
        *fid_out = cur_fid;
        if (qid_out != NULL) {
            if (have_qid) {
                p9f_copy(qid_out, &last_qid, sizeof(last_qid));
            } else {
                p9f_zero(qid_out, sizeof(*qid_out));
                qid_out->type = P9_QTDIR;
                qid_out->path = fs->nodes[0].qid_path;
            }
        }
        if (resolved_out != NULL && resolved_cap > 0U) {
            p9f_str_copy(resolved_out, resolved_cap, fs->walk_dir);
        }
        return USERFS_OK;
    }
}

static int32_t p9f_split_parent_leaf(
    const char *path,
    char parent_out[USERFS_PATH_MAX],
    const char **leaf_out,
    size_t *leaf_len_out
)
{
    size_t plen = p9f_strnlen(path, USERFS_PATH_MAX);
    size_t end = plen;
    size_t slash;

    if (plen == 0U || path[0] != '/') {
        return USERFS_ERR_INVAL;
    }
    while (end > 1U && path[end - 1U] == '/') {
        --end;
    }
    if (end <= 1U) {
        return USERFS_ERR_INVAL;
    }
    slash = end - 1U;
    while (slash > 0U && path[slash] != '/') {
        --slash;
    }
    *leaf_out = path + slash + 1U;
    *leaf_len_out = end - (slash + 1U);
    if (*leaf_len_out == 0U || *leaf_len_out > 255U) {
        return USERFS_ERR_RANGE;
    }
    if ((*leaf_len_out == 1U && (*leaf_out)[0] == '.')
        || (*leaf_len_out == 2U && (*leaf_out)[0] == '.' && (*leaf_out)[1] == '.')) {
        return USERFS_ERR_INVAL;
    }
    if (slash == 0U) {
        parent_out[0] = '/';
        parent_out[1] = '\0';
    } else {
        p9f_copy(parent_out, path, slash);
        parent_out[slash] = '\0';
    }
    return USERFS_OK;
}

static int32_t p9f_check_dir_write_dac(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t dir_fid,
    uint32_t uid,
    uint32_t gid,
    struct p9_getattr *dir_ga_out
)
{
    struct p9_getattr dga;
    int32_t r;

    if (uid == 0U && dir_ga_out == NULL) {
        return USERFS_OK;
    }
    r = p9f_getattr(fs, io, dir_fid, &dga);
    if (r != USERFS_OK) {
        return r;
    }
    if (dir_ga_out != NULL) {
        p9f_copy(dir_ga_out, &dga, sizeof(dga));
    }
    if (!p9f_perm_ok(uid, gid, &dga, 3U)) { /* W_OK | X_OK */
        return USERFS_ERR_ACCESS;
    }
    return USERFS_OK;
}

static int32_t p9f_check_sticky_child(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t dir_fid,
    const struct p9_getattr *dir_ga,
    const char *leaf,
    size_t leaf_len,
    uint32_t uid,
    bool ignore_noent
)
{
    uint32_t cfid;
    struct p9_getattr cga;
    int32_t r;

    if (uid == 0U || (dir_ga->mode & UINT32_C(01000)) == 0U) {
        return USERFS_OK;
    }
    cfid = p9f_alloc_fid(fs);
    if (cfid == P9_NOFID) {
        return USERFS_ERR_NOSPC;
    }
    r = p9f_walk_step(fs, io, dir_fid, cfid, leaf, leaf_len, NULL);
    if (r == USERFS_ERR_NOENT && ignore_noent) {
        return USERFS_OK;
    }
    if (r != USERFS_OK) {
        return r;
    }
    r = p9f_getattr(fs, io, cfid, &cga);
    p9f_clunk(fs, io, cfid);
    if (r != USERFS_OK) {
        return r;
    }
    return p9f_sticky_ok(uid, dir_ga, &cga) ? USERFS_OK : USERFS_ERR_PERM;
}

static int32_t p9f_lopen(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t fid,
    uint32_t flags,
    uint32_t *iounit_out
)
{
    uint16_t tag = p9f_next_tag(fs);
    uint32_t tx_len = p9_encode_tlopen(fs->tx_buf, fs->msize, tag, fid, flags);
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    struct p9_qid qid;
    uint32_t iounit = 0U;
    enum p9_decode_status st;

    if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
        return USERFS_ERR_IO;
    }
    st = p9_decode_rlopen_or_lcreate(fs->rx_buf, rx_len, P9_RLOPEN, tag, &qid, &iounit, &ecode);
    if (st == P9_DECODE_RLERROR) {
        return p9f_ecode_to_status(ecode);
    }
    if (st != P9_DECODE_OK) {
        return USERFS_ERR_IO;
    }
    if (iounit_out != NULL) {
        *iounit_out = iounit;
    }
    return USERFS_OK;
}

static int32_t p9f_ensure_io_fid(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    struct p9_fs_node *n,
    uint8_t want_mode
)
{
    uint32_t p9_flags;
    uint32_t io_fid;
    uint32_t iounit = 0U;
    int32_t r;

    if (n->io_fid != 0U) {
        if (n->io_mode == want_mode
            || (n->io_mode == P9_FS_IO_RDWR
                && (want_mode == P9_FS_IO_READ || want_mode == P9_FS_IO_WRITE))) {
            return USERFS_OK;
        }
        p9f_clunk(fs, io, n->io_fid);
        n->io_fid = 0U;
        n->io_mode = P9_FS_IO_NONE;
    }
    io_fid = p9f_alloc_fid(fs);
    if (io_fid == P9_NOFID) {
        return USERFS_ERR_NOSPC;
    }
    r = p9f_walk_step(fs, io, n->walk_fid, io_fid, NULL, 0U, NULL);
    if (r != USERFS_OK) {
        return r;
    }
    if (want_mode == P9_FS_IO_DIR) {
        p9_flags = P9_O_RDONLY | P9_O_DIRECTORY;
    } else if (want_mode == P9_FS_IO_WRITE || want_mode == P9_FS_IO_RDWR) {
        p9_flags = P9_O_RDWR;
    } else {
        p9_flags = P9_O_RDONLY;
    }
    r = p9f_lopen(fs, io, io_fid, p9_flags, &iounit);
    if (r != USERFS_OK && want_mode == P9_FS_IO_WRITE) {
        p9f_clunk(fs, io, io_fid);
        io_fid = p9f_alloc_fid(fs);
        if (io_fid == P9_NOFID) {
            return USERFS_ERR_NOSPC;
        }
        r = p9f_walk_step(fs, io, n->walk_fid, io_fid, NULL, 0U, NULL);
        if (r != USERFS_OK) {
            return r;
        }
        p9_flags = P9_O_WRONLY;
        r = p9f_lopen(fs, io, io_fid, p9_flags, &iounit);
    }
    if (r != USERFS_OK) {
        p9f_clunk(fs, io, io_fid);
        return r;
    }
    n->io_fid = io_fid;
    n->io_mode = (p9_flags == P9_O_RDWR) ? P9_FS_IO_RDWR : want_mode;
    n->iounit = iounit;
    return USERFS_OK;
}

static struct p9_fs_node *p9f_find_node(struct p9_fs_state *fs, uint64_t node_id)
{
    for (size_t i = 0U; i < P9_FS_NODE_CAP; ++i) {
        if (fs->nodes[i].in_use != 0U && fs->nodes[i].node_id == node_id) {
            fs->nodes[i].last_use = ++fs->use_seq;
            return &fs->nodes[i];
        }
    }
    return NULL;
}

static struct p9_fs_node *p9f_alloc_or_reuse_node(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    const char *rel_path,
    uint32_t walk_fid,
    uint64_t qid_path,
    bool is_dir
)
{
    uint64_t nid = p9f_qid_to_nid(qid_path);
    size_t free_slot = P9_FS_NODE_CAP;
    size_t lru_slot = 1U;
    uint32_t lru_seq = UINT32_MAX;

    if (nid == fs->nodes[0].node_id || p9f_str_eq(rel_path, "/")) {
        if (walk_fid > 1U) {
            p9f_clunk(fs, io, walk_fid);
        }
        fs->nodes[0].last_use = ++fs->use_seq;
        return &fs->nodes[0];
    }
    for (size_t i = 1U; i < P9_FS_NODE_CAP; ++i) {
        struct p9_fs_node *n = &fs->nodes[i];

        if (n->in_use != 0U) {
            if (n->node_id == nid) {
                if (n->io_fid != 0U) {
                    p9f_clunk(fs, io, n->io_fid);
                    n->io_fid = 0U;
                    n->io_mode = P9_FS_IO_NONE;
                }
                if (n->walk_fid != walk_fid) {
                    p9f_clunk(fs, io, n->walk_fid);
                    n->walk_fid = walk_fid;
                }
                n->is_dir = is_dir ? 1U : 0U;
                n->readdir_idx = 0U;
                n->readdir_p9_off = 0U;
                n->last_use = ++fs->use_seq;
                if (rel_path != NULL && rel_path[0] == '/') {
                    p9f_str_copy(n->rel_path, sizeof(n->rel_path), rel_path);
                }
                return n;
            }
            if (n->last_use < lru_seq) {
                lru_seq = n->last_use;
                lru_slot = i;
            }
        } else if (free_slot == P9_FS_NODE_CAP) {
            free_slot = i;
        }
    }
    if (free_slot == P9_FS_NODE_CAP) {
        struct p9_fs_node *victim = &fs->nodes[lru_slot];

        if (victim->io_fid != 0U) {
            p9f_clunk(fs, io, victim->io_fid);
        }
        if (victim->walk_fid > 1U) {
            p9f_clunk(fs, io, victim->walk_fid);
        }
        p9f_zero(victim, sizeof(*victim));
        free_slot = lru_slot;
    }
    {
        struct p9_fs_node *dst = &fs->nodes[free_slot];

        p9f_zero(dst, sizeof(*dst));
        dst->in_use = 1U;
        dst->is_dir = is_dir ? 1U : 0U;
        dst->walk_fid = walk_fid;
        dst->node_id = nid;
        dst->qid_path = qid_path;
        dst->last_use = ++fs->use_seq;
        p9f_str_copy(dst->rel_path, sizeof(dst->rel_path), rel_path);
        return dst;
    }
}

static void p9f_invalidate_cached_path(struct p9_fs_state *fs, const char *path)
{
    size_t plen = p9f_strnlen(path, USERFS_PATH_MAX);

    if (plen < 2U) {
        return;
    }
    for (size_t i = 1U; i < P9_FS_NODE_CAP; ++i) {
        struct p9_fs_node *n = &fs->nodes[i];
        size_t nlen;

        if (n->in_use == 0U || n->rel_path[0] == '\0') {
            continue;
        }
        nlen = p9f_strnlen(n->rel_path, sizeof(n->rel_path));
        if (nlen == plen && p9f_str_eq(n->rel_path, path)) {
            n->rel_path[0] = '\0';
        }
    }
}

static void p9f_rewrite_renamed_paths(
    struct p9_fs_state *fs,
    const char *old_path,
    const char *new_path
)
{
    size_t olen = p9f_strnlen(old_path, USERFS_PATH_MAX);
    size_t nlen = p9f_strnlen(new_path, USERFS_PATH_MAX);

    if (olen < 2U || nlen < 2U) {
        return;
    }
    /* Clear any previously cached node at the overwritten destination path first. */
    p9f_invalidate_cached_path(fs, new_path);

    for (size_t i = 1U; i < P9_FS_NODE_CAP; ++i) {
        struct p9_fs_node *n = &fs->nodes[i];
        size_t clen;

        if (n->in_use == 0U || n->rel_path[0] == '\0') {
            continue;
        }
        clen = p9f_strnlen(n->rel_path, sizeof(n->rel_path));
        if (clen == olen && p9f_str_eq(n->rel_path, old_path)) {
            p9f_str_copy(n->rel_path, sizeof(n->rel_path), new_path);
        } else if (clen > olen && n->rel_path[olen] == '/') {
            bool pref_eq = true;

            for (size_t k = 0U; k < olen; ++k) {
                if (n->rel_path[k] != old_path[k]) {
                    pref_eq = false;
                    break;
                }
            }
            if (pref_eq) {
                size_t tail_len = clen - olen;

                if (nlen + tail_len < sizeof(n->rel_path)) {
                    p9f_copy(fs->walk_next, new_path, nlen);
                    p9f_copy(fs->walk_next + nlen, n->rel_path + olen, tail_len);
                    fs->walk_next[nlen + tail_len] = '\0';
                    p9f_str_copy(n->rel_path, sizeof(n->rel_path), fs->walk_next);
                } else {
                    n->rel_path[0] = '\0';
                }
            }
        }
    }
}

static void p9f_fill_stat_from_getattr(
    struct userfs_resp *resp,
    uint64_t nid,
    const struct p9_getattr *ga,
    uint32_t canon_mode
)
{
    resp->node_id = nid;
    resp->mode = canon_mode;
    resp->size = (canon_mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_DIRECTORY ? 0U : ga->size;
    resp->nlink = ga->nlink <= UINT32_MAX ? (uint32_t)ga->nlink : UINT32_MAX;
    resp->uid = ga->uid;
    resp->gid = ga->gid;
    resp->atime_sec = (int64_t)ga->atime_sec;
    resp->mtime_sec = (int64_t)ga->mtime_sec;
    resp->ctime_sec = (int64_t)ga->ctime_sec;
}

/* ---------- Public API ---------- */

bool p9_fs_mount(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t max_message_size,
    bool readonly
)
{
    uint32_t tx_len;
    uint32_t rx_len = 0U;
    uint32_t neg_msize = 0U;
    const uint8_t *neg_ver = NULL;
    uint16_t neg_vlen = 0U;
    uint32_t ecode = 0U;
    struct p9_qid root_qid;
    struct p9_getattr ga;
    uint32_t root_mode = 0U;
    uint16_t tag_id;
    enum p9_decode_status st;

    if (fs == NULL || io == NULL || io->transact == NULL) {
        return false;
    }
    p9f_zero(fs, sizeof(*fs));
    fs->msize = (max_message_size >= 256U && max_message_size <= P9_MAX_MESSAGE_SIZE)
        ? max_message_size : P9_MAX_MESSAGE_SIZE;

    tx_len = p9_encode_tversion(fs->tx_buf, fs->msize, P9_NOTAG, fs->msize, "9P2000.L");
    if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
        return false;
    }
    st = p9_decode_rversion(
        fs->rx_buf, rx_len, P9_NOTAG, &neg_msize, &neg_ver, &neg_vlen, &ecode
    );
    if (st != P9_DECODE_OK
        || !p9f_bytes_eq_lit(neg_ver, neg_vlen, "9P2000.L")
        || neg_msize < 256U || neg_msize > fs->msize) {
        return false;
    }
    fs->msize = neg_msize;

    tag_id = p9f_next_tag(fs);
    fs->next_fid = 1U;
    tx_len = p9_encode_tattach(fs->tx_buf, fs->msize, tag_id, 1U, P9_NOFID, "", "", 0U);
    if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
        return false;
    }
    st = p9_decode_rqid(fs->rx_buf, rx_len, P9_RATTACH, tag_id, &root_qid, &ecode);
    if (st != P9_DECODE_OK) {
        return false;
    }
    if (p9f_getattr(fs, io, 1U, &ga) != USERFS_OK
        || !p9f_canonicalize_mode(ga.mode, &root_mode)
        || (root_mode & RAMFS_MODE_TYPE_MASK) != RAMFS_MODE_DIRECTORY) {
        return false;
    }

    fs->initialized = true;
    fs->readonly = readonly;
    fs->nodes[0].in_use = 1U;
    fs->nodes[0].is_dir = 1U;
    fs->nodes[0].walk_fid = 1U;
    fs->nodes[0].node_id = p9f_qid_to_nid(ga.qid.path);
    fs->nodes[0].qid_path = ga.qid.path;
    p9f_str_copy(fs->nodes[0].rel_path, sizeof(fs->nodes[0].rel_path), "/");
    return true;
}

uint64_t p9_fs_root_node_id(const struct p9_fs_state *fs)
{
    if (fs == NULL || !fs->initialized) {
        return 1U;
    }
    return fs->nodes[0].node_id;
}

bool p9_fs_set_readonly(
    struct p9_fs_state *fs,
    bool readonly
)
{
    if (fs == NULL || !fs->initialized) {
        return false;
    }
    fs->readonly = readonly;
    return true;
}

void p9_fs_unmount(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io
)
{
    if (fs == NULL || !fs->initialized) {
        return;
    }
    for (size_t i = 0U; i < P9_FS_NODE_CAP; ++i) {
        if (fs->nodes[i].in_use != 0U) {
            if (fs->nodes[i].io_fid != 0U) {
                p9f_clunk(fs, io, fs->nodes[i].io_fid);
            }
            if (fs->nodes[i].walk_fid > 1U) {
                p9f_clunk(fs, io, fs->nodes[i].walk_fid);
            }
        }
    }
    {
        uint16_t tag = p9f_next_tag(fs);
        uint32_t tx_len = p9_encode_tclunk(fs->tx_buf, fs->msize, tag, 1U);
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;

        if (tx_len != 0U && p9f_rpc(fs, io, tx_len, &rx_len)) {
            (void)p9_decode_empty_reply(fs->rx_buf, rx_len, P9_RCLUNK, tag, &ecode);
        }
    }
    p9f_zero(fs, sizeof(*fs));
}

void p9_fs_handle_request(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
)
{
    p9f_zero(resp, sizeof(*resp));
    resp->magic = USERFS_PROTO_MAGIC;
    resp->version = USERFS_PROTO_VERSION;
    resp->req_id = req->req_id;
    resp->op = req->op;

    if (fs == NULL || !fs->initialized || io == NULL) {
        resp->status = USERFS_ERR_IO;
        return;
    }

    switch ((enum userfs_op)req->op) {
    case USERFS_OP_STAT: {
        uint32_t fid = P9_NOFID;
        struct p9_getattr ga;
        uint32_t mode = 0U;
        bool follow = (req->flags & USERFS_FLAG_NOFOLLOW) == 0U;
        int32_t r = p9f_walk_path(
            fs, io, req->path, req->uid, req->gid, follow, &fid, NULL, NULL, 0U
        );

        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_getattr(fs, io, fid, &ga);
        p9f_clunk(fs, io, fid);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (!p9f_canonicalize_mode(ga.mode, &mode)) {
            resp->status = USERFS_ERR_NOSYS;
            return;
        }
        if ((mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_SYMLINK && ga.size > 255U) {
            resp->status = USERFS_ERR_RANGE;
            return;
        }
        p9f_fill_stat_from_getattr(resp, p9f_qid_to_nid(ga.qid.path), &ga, mode);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_FSTAT: {
        struct p9_fs_node *n = p9f_find_node(fs, req->node_id);
        struct p9_getattr ga;
        uint32_t mode = 0U;
        int32_t r;

        if (n == NULL) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        r = p9f_getattr(fs, io, n->walk_fid, &ga);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (!p9f_canonicalize_mode(ga.mode, &mode)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        p9f_fill_stat_from_getattr(resp, n->node_id, &ga, mode);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_OPEN: {
        bool want_create = (req->open_flags & USERFS_OPEN_CREATE) != 0U;
        bool want_excl = (req->open_flags & USERFS_OPEN_EXCLUSIVE) != 0U;
        bool want_dir = (req->open_flags & USERFS_OPEN_DIRECTORY) != 0U;
        bool want_write = (req->open_flags & USERFS_OPEN_WRITE) != 0U;
        bool want_trunc = (req->open_flags & USERFS_OPEN_TRUNC) != 0U;
        bool follow = (req->flags & USERFS_FLAG_NOFOLLOW) == 0U;
        uint32_t fid = P9_NOFID;
        struct p9_getattr ga;
        uint32_t mode = 0U;
        int32_t r = p9f_walk_path(
            fs, io, req->path, req->uid, req->gid, follow, &fid, NULL,
            fs->scratch_path0, sizeof(fs->scratch_path0)
        );

        if (r == USERFS_OK) {
            bool is_dir;
            struct p9_fs_node *n;

            if (want_create && want_excl) {
                p9f_clunk(fs, io, fid);
                resp->status = USERFS_ERR_EXIST;
                return;
            }
            r = p9f_getattr(fs, io, fid, &ga);
            if (r != USERFS_OK || !p9f_canonicalize_mode(ga.mode, &mode)) {
                p9f_clunk(fs, io, fid);
                resp->status = r != USERFS_OK ? r : USERFS_ERR_IO;
                return;
            }
            if ((mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_SYMLINK) {
                p9f_clunk(fs, io, fid);
                resp->status = USERFS_ERR_LOOP;
                return;
            }
            is_dir = (mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_DIRECTORY;
            if (want_dir && !is_dir) {
                p9f_clunk(fs, io, fid);
                resp->status = USERFS_ERR_NOTDIR;
                return;
            }
            if (is_dir && (want_write || want_trunc)) {
                p9f_clunk(fs, io, fid);
                resp->status = USERFS_ERR_ISDIR;
                return;
            }
            if ((want_write || want_trunc) && fs->readonly) {
                p9f_clunk(fs, io, fid);
                resp->status = USERFS_ERR_ROFS;
                return;
            }
            if ((want_write || want_trunc) && !p9f_perm_ok(req->uid, req->gid, &ga, 2U)) {
                p9f_clunk(fs, io, fid);
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
            if (want_trunc && !is_dir) {
                struct p9_setattr sa;
                uint16_t tag = p9f_next_tag(fs);
                uint32_t tx_len;
                uint32_t rx_len = 0U;
                uint32_t ecode = 0U;
                enum p9_decode_status st;

                p9f_zero(&sa, sizeof(sa));
                sa.valid = P9_SETATTR_SIZE;
                sa.size = 0U;
                tx_len = p9_encode_tsetattr(fs->tx_buf, fs->msize, tag, fid, &sa);
                if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
                    p9f_clunk(fs, io, fid);
                    resp->status = USERFS_ERR_IO;
                    return;
                }
                st = p9_decode_empty_reply(fs->rx_buf, rx_len, P9_RSETATTR, tag, &ecode);
                if (st != P9_DECODE_OK) {
                    p9f_clunk(fs, io, fid);
                    resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
                    return;
                }
                ga.size = 0U;
            }
            n = p9f_alloc_or_reuse_node(fs, io, fs->scratch_path0, fid, ga.qid.path, is_dir);
            p9f_fill_stat_from_getattr(resp, n->node_id, &ga, mode);
            resp->status = USERFS_OK;
            return;
        }
        if (r != USERFS_ERR_NOENT || !want_create) {
            resp->status = r;
            return;
        }
        if (want_dir) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        {
            const char *leaf = NULL;
            size_t leaf_len = 0U;
            uint32_t pfid = P9_NOFID;
            uint32_t cfid = P9_NOFID;
            uint16_t tag;
            uint32_t tx_len;
            uint32_t rx_len = 0U;
            uint32_t ecode = 0U;
            struct p9_qid cqid;
            uint32_t iounit = 0U;
            enum p9_decode_status st;
            struct p9_fs_node *n;

            r = p9f_split_parent_leaf(req->path, fs->scratch_path1, &leaf, &leaf_len);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            r = p9f_walk_path(
                fs, io, fs->scratch_path1, req->uid, req->gid, true, &pfid, NULL, NULL, 0U
            );
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            r = p9f_check_dir_write_dac(fs, io, pfid, req->uid, req->gid, NULL);
            if (r != USERFS_OK) {
                p9f_clunk(fs, io, pfid);
                resp->status = r;
                return;
            }
            tag = p9f_next_tag(fs);
            tx_len = p9_encode_tlcreate(
                fs->tx_buf, fs->msize, tag, pfid,
                (const uint8_t *)leaf, (uint16_t)leaf_len,
                P9_O_RDWR, req->mode & RAMFS_MODE_PERMISSIONS, req->gid
            );
            if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
                p9f_clunk(fs, io, pfid);
                resp->status = USERFS_ERR_IO;
                return;
            }
            st = p9_decode_rlopen_or_lcreate(
                fs->rx_buf, rx_len, P9_RLCREATE, tag, &cqid, &iounit, &ecode
            );
            if (st != P9_DECODE_OK) {
                p9f_clunk(fs, io, pfid);
                resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
                return;
            }
            r = p9f_walk_path(
                fs, io, req->path, req->uid, req->gid, false, &cfid, NULL,
                fs->scratch_path0, sizeof(fs->scratch_path0)
            );
            if (r != USERFS_OK) {
                p9f_clunk(fs, io, pfid);
                resp->status = r;
                return;
            }
            r = p9f_getattr(fs, io, cfid, &ga);
            if (r != USERFS_OK || !p9f_canonicalize_mode(ga.mode, &mode)) {
                p9f_clunk(fs, io, pfid);
                p9f_clunk(fs, io, cfid);
                resp->status = r != USERFS_OK ? r : USERFS_ERR_IO;
                return;
            }
            n = p9f_alloc_or_reuse_node(fs, io, fs->scratch_path0, cfid, ga.qid.path, false);
            if (n == &fs->nodes[0]) {
                p9f_clunk(fs, io, pfid);
                resp->status = USERFS_ERR_IO;
                return;
            }
            n->io_fid = pfid;
            n->io_mode = P9_FS_IO_RDWR;
            n->iounit = iounit;
            p9f_fill_stat_from_getattr(resp, n->node_id, &ga, mode);
            resp->flags = USERFS_FLAG_CREATED;
            resp->status = USERFS_OK;
            return;
        }
    }

    case USERFS_OP_READ: {
        struct p9_fs_node *n = p9f_find_node(fs, req->node_id);
        uint32_t want;
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        const uint8_t *rdata = NULL;
        uint32_t rcount = 0U;
        uint32_t ecode = 0U;
        enum p9_decode_status st;
        int32_t r;

        if (n == NULL) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (n->is_dir != 0U) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        r = p9f_ensure_io_fid(fs, io, n, P9_FS_IO_READ);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        want = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        if (n->iounit != 0U && want > n->iounit) {
            want = n->iounit;
        }
        if (want > fs->msize - 16U) {
            want = fs->msize - 16U;
        }
        tag = p9f_next_tag(fs);
        tx_len = p9_encode_tread(fs->tx_buf, fs->msize, tag, n->io_fid, req->offset, want);
        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_rread_or_rreaddir(
            fs->rx_buf, rx_len, P9_RREAD, tag, &rdata, &rcount, &ecode
        );
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        if (rcount > want) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        if (rcount > 0U) {
            p9f_copy(resp->data, rdata, rcount);
        }
        resp->length = rcount;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_WRITE: {
        struct p9_fs_node *n = p9f_find_node(fs, req->node_id);
        uint32_t want;
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        uint32_t wcount = 0U;
        uint32_t ecode = 0U;
        struct p9_getattr ga;
        enum p9_decode_status st;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (n == NULL) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (n->is_dir != 0U) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (req->length > USERFS_DATA_MAX) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        r = p9f_ensure_io_fid(fs, io, n, P9_FS_IO_WRITE);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        want = req->length;
        if (n->iounit != 0U && want > n->iounit) {
            want = n->iounit;
        }
        if (want > fs->msize - 32U) {
            want = fs->msize - 32U;
        }
        tag = p9f_next_tag(fs);
        tx_len = p9_encode_twrite(
            fs->tx_buf, fs->msize, tag, n->io_fid, req->offset, req->data, want
        );
        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_rwrite(fs->rx_buf, rx_len, tag, &wcount, &ecode);
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        if (wcount > want) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        resp->length = wcount;
        if (p9f_getattr(fs, io, n->walk_fid, &ga) == USERFS_OK) {
            resp->size = ga.size;
        } else {
            resp->size = req->offset + (uint64_t)wcount;
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_GETDENTS: {
        struct p9_fs_node *n = p9f_find_node(fs, req->node_id);
        uint64_t want_idx = req->offset;
        uint64_t cur_idx;
        uint64_t p9_off;
        size_t max_ents = USERFS_DATA_MAX / sizeof(struct userfs_dirent);
        size_t out_cnt = 0U;
        int32_t r;

        if (n == NULL) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (n->is_dir == 0U) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        r = p9f_ensure_io_fid(fs, io, n, P9_FS_IO_DIR);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (want_idx == 0U) {
            cur_idx = 0U;
            p9_off = 0U;
        } else if (want_idx == n->readdir_idx) {
            cur_idx = n->readdir_idx;
            p9_off = n->readdir_p9_off;
        } else {
            cur_idx = 0U;
            p9_off = 0U;
        }

        for (uint32_t rounds = 0U; rounds < 64U && out_cnt < max_ents; ++rounds) {
            uint16_t tag = p9f_next_tag(fs);
            uint32_t rmax = fs->msize > 64U ? fs->msize - 32U : 256U;
            uint32_t tx_len = p9_encode_treaddir(
                fs->tx_buf, fs->msize, tag, n->io_fid, p9_off, rmax
            );
            uint32_t rx_len = 0U;
            const uint8_t *rdata = NULL;
            uint32_t rcount = 0U;
            uint32_t ecode = 0U;
            enum p9_decode_status st;
            uint32_t dcur = 0U;
            struct p9_dirent_view dv;
            bool progressed = false;

            if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            st = p9_decode_rread_or_rreaddir(
                fs->rx_buf, rx_len, P9_RREADDIR, tag, &rdata, &rcount, &ecode
            );
            if (st != P9_DECODE_OK) {
                resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
                return;
            }
            if (rcount == 0U) {
                break;
            }
            while (dcur < rcount && out_cnt < max_ents) {
                if (!p9_readdir_next(rdata, rcount, &dcur, &dv)) {
                    resp->status = USERFS_ERR_IO;
                    return;
                }
                progressed = true;
                p9_off = dv.offset;
                if (cur_idx < want_idx) {
                    ++cur_idx;
                    continue;
                }
                if (dv.name_len > 0U && dv.name_len < USERFS_DIRENT_NAME_MAX) {
                    uint32_t dmode = p9f_dirent_mode(dv.type, dv.qid.type);
                    if (dmode != 0U) {
                        struct userfs_dirent de;

                        p9f_zero(&de, sizeof(de));
                        de.node_id = p9f_qid_to_nid(dv.qid.path);
                        de.mode = dmode;
                        de.name_len = (uint32_t)dv.name_len;
                        de.next_cursor = (uint32_t)(cur_idx + 1U);
                        p9f_copy(de.name, dv.name, dv.name_len);
                        p9f_copy(resp->data + out_cnt * sizeof(de), &de, sizeof(de));
                        ++out_cnt;
                    }
                }
                ++cur_idx;
                n->readdir_idx = cur_idx;
                n->readdir_p9_off = p9_off;
            }
            if (!progressed || out_cnt > 0U) {
                break;
            }
        }
        resp->length = (uint32_t)(out_cnt * sizeof(struct userfs_dirent));
        resp->next_cursor = (uint32_t)cur_idx;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_MKDIR: {
        const char *leaf = NULL;
        size_t leaf_len = 0U;
        uint32_t pfid = P9_NOFID;
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        struct p9_qid qid;
        enum p9_decode_status st;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        r = p9f_split_parent_leaf(req->path, fs->scratch_path0, &leaf, &leaf_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_walk_path(
            fs, io, fs->scratch_path0, req->uid, req->gid, true, &pfid, NULL, NULL, 0U
        );
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_check_dir_write_dac(fs, io, pfid, req->uid, req->gid, NULL);
        if (r != USERFS_OK) {
            p9f_clunk(fs, io, pfid);
            resp->status = r;
            return;
        }
        tag = p9f_next_tag(fs);
        tx_len = p9_encode_tmkdir(
            fs->tx_buf, fs->msize, tag, pfid,
            (const uint8_t *)leaf, (uint16_t)leaf_len,
            req->mode & RAMFS_MODE_PERMISSIONS, req->gid
        );
        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            p9f_clunk(fs, io, pfid);
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_rqid(fs->rx_buf, rx_len, P9_RMKDIR, tag, &qid, &ecode);
        p9f_clunk(fs, io, pfid);
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        resp->node_id = p9f_qid_to_nid(qid.path);
        resp->mode = RAMFS_MODE_DIRECTORY | (req->mode & RAMFS_MODE_PERMISSIONS);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_UNLINK:
    case USERFS_OP_RMDIR: {
        const char *leaf = NULL;
        size_t leaf_len = 0U;
        uint32_t pfid = P9_NOFID;
        struct p9_getattr pga;
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        uint32_t uflags = req->op == USERFS_OP_RMDIR ? P9_AT_REMOVEDIR : 0U;
        enum p9_decode_status st;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        r = p9f_split_parent_leaf(req->path, fs->scratch_path0, &leaf, &leaf_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_walk_path(
            fs, io, fs->scratch_path0, req->uid, req->gid, true, &pfid, NULL, NULL, 0U
        );
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        p9f_zero(&pga, sizeof(pga));
        r = p9f_check_dir_write_dac(fs, io, pfid, req->uid, req->gid, &pga);
        if (r == USERFS_OK) {
            r = p9f_check_sticky_child(fs, io, pfid, &pga, leaf, leaf_len, req->uid, false);
        }
        if (r != USERFS_OK) {
            p9f_clunk(fs, io, pfid);
            resp->status = r;
            return;
        }
        tag = p9f_next_tag(fs);
        tx_len = p9_encode_tunlinkat(
            fs->tx_buf, fs->msize, tag, pfid,
            (const uint8_t *)leaf, (uint16_t)leaf_len, uflags
        );
        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            p9f_clunk(fs, io, pfid);
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_empty_reply(fs->rx_buf, rx_len, P9_RUNLINKAT, tag, &ecode);
        p9f_clunk(fs, io, pfid);
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        p9f_invalidate_cached_path(fs, req->path);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_RENAME: {
        const char *old_leaf = NULL;
        const char *new_leaf = NULL;
        size_t old_len = 0U;
        size_t new_len = 0U;
        uint32_t ofid = P9_NOFID;
        uint32_t nfid = P9_NOFID;
        struct p9_getattr oga;
        struct p9_getattr nga;
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        enum p9_decode_status st;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        r = p9f_split_parent_leaf(req->path, fs->scratch_path0, &old_leaf, &old_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_split_parent_leaf(req->path2, fs->scratch_path1, &new_leaf, &new_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_walk_path(
            fs, io, fs->scratch_path0, req->uid, req->gid, true, &ofid, NULL, NULL, 0U
        );
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_walk_path(
            fs, io, fs->scratch_path1, req->uid, req->gid, true, &nfid, NULL, NULL, 0U
        );
        if (r != USERFS_OK) {
            p9f_clunk(fs, io, ofid);
            resp->status = r;
            return;
        }
        p9f_zero(&oga, sizeof(oga));
        p9f_zero(&nga, sizeof(nga));
        r = p9f_check_dir_write_dac(fs, io, ofid, req->uid, req->gid, &oga);
        if (r == USERFS_OK) {
            r = p9f_check_sticky_child(fs, io, ofid, &oga, old_leaf, old_len, req->uid, false);
        }
        if (r == USERFS_OK) {
            r = p9f_check_dir_write_dac(fs, io, nfid, req->uid, req->gid, &nga);
        }
        if (r == USERFS_OK) {
            r = p9f_check_sticky_child(fs, io, nfid, &nga, new_leaf, new_len, req->uid, true);
        }
        if (r != USERFS_OK) {
            p9f_clunk(fs, io, nfid);
            p9f_clunk(fs, io, ofid);
            resp->status = r;
            return;
        }
        tag = p9f_next_tag(fs);
        tx_len = p9_encode_trenameat(
            fs->tx_buf, fs->msize, tag,
            ofid, (const uint8_t *)old_leaf, (uint16_t)old_len,
            nfid, (const uint8_t *)new_leaf, (uint16_t)new_len
        );
        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            p9f_clunk(fs, io, nfid);
            p9f_clunk(fs, io, ofid);
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_empty_reply(fs->rx_buf, rx_len, P9_RRENAMEAT, tag, &ecode);
        p9f_clunk(fs, io, nfid);
        p9f_clunk(fs, io, ofid);
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        p9f_rewrite_renamed_paths(fs, req->path, req->path2);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_SYMLINK: {
        const char *leaf = NULL;
        size_t leaf_len = 0U;
        size_t tgt_len = p9f_strnlen(req->path2, USERFS_PATH_MAX);
        uint32_t pfid = P9_NOFID;
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        struct p9_qid qid;
        enum p9_decode_status st;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (tgt_len == 0U) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        r = p9f_split_parent_leaf(req->path, fs->scratch_path0, &leaf, &leaf_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_walk_path(
            fs, io, fs->scratch_path0, req->uid, req->gid, true, &pfid, NULL, NULL, 0U
        );
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_check_dir_write_dac(fs, io, pfid, req->uid, req->gid, NULL);
        if (r != USERFS_OK) {
            p9f_clunk(fs, io, pfid);
            resp->status = r;
            return;
        }
        tag = p9f_next_tag(fs);
        tx_len = p9_encode_tsymlink(
            fs->tx_buf, fs->msize, tag, pfid,
            (const uint8_t *)leaf, (uint16_t)leaf_len,
            (const uint8_t *)req->path2, (uint16_t)tgt_len, req->gid
        );
        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            p9f_clunk(fs, io, pfid);
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_rqid(fs->rx_buf, rx_len, P9_RSYMLINK, tag, &qid, &ecode);
        p9f_clunk(fs, io, pfid);
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        resp->node_id = p9f_qid_to_nid(qid.path);
        resp->mode = RAMFS_MODE_SYMLINK | UINT32_C(0777);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_READLINK: {
        uint32_t fid = P9_NOFID;
        size_t tlen = 0U;
        int32_t r = p9f_walk_path(
            fs, io, req->path, req->uid, req->gid, false, &fid, NULL, NULL, 0U
        );

        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_readlink_fid(fs, io, fid, fs->sym_buf, sizeof(fs->sym_buf), &tlen);
        p9f_clunk(fs, io, fid);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (tlen == 0U || tlen > USERFS_DATA_MAX) {
            resp->status = USERFS_ERR_RANGE;
            return;
        }
        p9f_copy(resp->data, fs->sym_buf, tlen);
        resp->length = (uint32_t)tlen;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_LINK: {
        const char *leaf = NULL;
        size_t leaf_len = 0U;
        uint32_t tfid = P9_NOFID;
        uint32_t dfid = P9_NOFID;
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        enum p9_decode_status st;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        r = p9f_split_parent_leaf(req->path2, fs->scratch_path0, &leaf, &leaf_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_walk_path(fs, io, req->path, req->uid, req->gid, false, &tfid, NULL, NULL, 0U);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = p9f_walk_path(
            fs, io, fs->scratch_path0, req->uid, req->gid, true, &dfid, NULL, NULL, 0U
        );
        if (r != USERFS_OK) {
            p9f_clunk(fs, io, tfid);
            resp->status = r;
            return;
        }
        r = p9f_check_dir_write_dac(fs, io, dfid, req->uid, req->gid, NULL);
        if (r != USERFS_OK) {
            p9f_clunk(fs, io, dfid);
            p9f_clunk(fs, io, tfid);
            resp->status = r;
            return;
        }
        tag = p9f_next_tag(fs);
        tx_len = p9_encode_tlink(
            fs->tx_buf, fs->msize, tag, dfid, tfid,
            (const uint8_t *)leaf, (uint16_t)leaf_len
        );
        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            p9f_clunk(fs, io, dfid);
            p9f_clunk(fs, io, tfid);
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_empty_reply(fs->rx_buf, rx_len, P9_RLINK, tag, &ecode);
        p9f_clunk(fs, io, dfid);
        p9f_clunk(fs, io, tfid);
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_TRUNCATE:
    case USERFS_OP_SETATTR: {
        uint32_t fid = P9_NOFID;
        bool temp_fid = false;
        struct p9_setattr sa;
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        struct p9_getattr ga;
        uint32_t mode = 0U;
        enum p9_decode_status st;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (req->node_id != 0U) {
            struct p9_fs_node *n = p9f_find_node(fs, req->node_id);

            if (n == NULL) {
                resp->status = USERFS_ERR_NOENT;
                return;
            }
            fid = n->walk_fid;
        } else {
            bool is_chown = req->op == USERFS_OP_SETATTR
                && (req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) != 0U;
            uint32_t call_uid = is_chown ? 0U : req->uid;
            uint32_t call_gid = is_chown ? 0U : req->gid;
            bool follow = req->op == USERFS_OP_TRUNCATE
                || (req->flags & USERFS_FLAG_NOFOLLOW) == 0U;

            r = p9f_walk_path(
                fs, io, req->path, call_uid, call_gid, follow, &fid, NULL, NULL, 0U
            );
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            temp_fid = true;
        }
        r = p9f_getattr(fs, io, fid, &ga);
        if (r != USERFS_OK) {
            if (temp_fid) {
                p9f_clunk(fs, io, fid);
            }
            resp->status = r;
            return;
        }
        p9f_zero(&sa, sizeof(sa));
        if (req->op == USERFS_OP_TRUNCATE) {
            if (req->node_id == 0U && !p9f_perm_ok(req->uid, req->gid, &ga, 2U)) {
                if (temp_fid) {
                    p9f_clunk(fs, io, fid);
                }
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
            sa.valid = P9_SETATTR_SIZE;
            sa.size = req->offset;
        } else {
            /* VFS gates CHOWN/FCHOWN to root and reuses req->uid/gid for target IDs. */
            if ((req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) == 0U
                && (req->flags & (USERFS_SETATTR_MODE | USERFS_SETATTR_ATIME | USERFS_SETATTR_MTIME))
                    != 0U
                && req->uid != 0U && req->uid != ga.uid) {
                if (temp_fid) {
                    p9f_clunk(fs, io, fid);
                }
                resp->status = USERFS_ERR_PERM;
                return;
            }
            if ((req->flags & USERFS_SETATTR_MODE) != 0U) {
                uint32_t perms = req->mode & RAMFS_MODE_PERMISSIONS;

                if (req->uid != 0U && req->gid != ga.gid) {
                    perms &= ~UINT32_C(02000);
                }
                sa.valid |= P9_SETATTR_MODE;
                sa.mode = perms;
            }
            if ((req->flags & USERFS_SETATTR_UID) != 0U) {
                sa.valid |= P9_SETATTR_UID;
                sa.uid = req->uid;
            }
            if ((req->flags & USERFS_SETATTR_GID) != 0U) {
                sa.valid |= P9_SETATTR_GID;
                sa.gid = req->gid;
            }
            if ((req->flags & USERFS_SETATTR_ATIME) != 0U) {
                sa.valid |= P9_SETATTR_ATIME | P9_SETATTR_ATIME_SET;
                sa.atime_sec = req->atime_sec > 0 ? (uint64_t)req->atime_sec : 0U;
            }
            if ((req->flags & USERFS_SETATTR_MTIME) != 0U) {
                sa.valid |= P9_SETATTR_MTIME | P9_SETATTR_MTIME_SET;
                sa.mtime_sec = req->mtime_sec > 0 ? (uint64_t)req->mtime_sec : 0U;
            }
        }
        if (sa.valid != 0U) {
            tag = p9f_next_tag(fs);
            tx_len = p9_encode_tsetattr(fs->tx_buf, fs->msize, tag, fid, &sa);
            if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
                if (temp_fid) {
                    p9f_clunk(fs, io, fid);
                }
                resp->status = USERFS_ERR_IO;
                return;
            }
            st = p9_decode_empty_reply(fs->rx_buf, rx_len, P9_RSETATTR, tag, &ecode);
            if (st != P9_DECODE_OK) {
                if (temp_fid) {
                    p9f_clunk(fs, io, fid);
                }
                resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
                return;
            }
        }
        if (p9f_getattr(fs, io, fid, &ga) == USERFS_OK
            && p9f_canonicalize_mode(ga.mode, &mode)) {
            p9f_fill_stat_from_getattr(
                resp, req->node_id != 0U ? req->node_id : p9f_qid_to_nid(ga.qid.path), &ga, mode
            );
        } else if (req->op == USERFS_OP_TRUNCATE) {
            resp->node_id = req->node_id != 0U ? req->node_id : p9f_qid_to_nid(ga.qid.path);
            resp->size = req->offset;
        }
        if (temp_fid) {
            p9f_clunk(fs, io, fid);
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_STATVFS: {
        uint16_t tag = p9f_next_tag(fs);
        uint32_t tx_len = p9_encode_tstatfs(fs->tx_buf, fs->msize, tag, 1U);
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        struct p9_statfs sfs;
        enum p9_decode_status st;

        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_rstatfs(fs->rx_buf, rx_len, tag, &sfs, &ecode);
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        resp->f_bsize = sfs.bsize != 0U ? (uint64_t)sfs.bsize : 4096U;
        resp->f_blocks = sfs.blocks;
        resp->f_bfree = sfs.bfree;
        resp->f_bavail = sfs.bavail;
        resp->f_files = sfs.files;
        resp->f_ffree = sfs.ffree;
        resp->f_namemax = sfs.namelen != 0U ? sfs.namelen : 255U;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_FSYNC: {
        struct p9_fs_node *n = p9f_find_node(fs, req->node_id);
        uint16_t tag;
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        enum p9_decode_status st;
        int32_t r;

        if (n == NULL) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (n->io_fid == 0U) {
            r = p9f_ensure_io_fid(
                fs, io, n, n->is_dir != 0U ? P9_FS_IO_DIR : P9_FS_IO_READ
            );
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
        }
        tag = p9f_next_tag(fs);
        tx_len = p9_encode_tfsync(fs->tx_buf, fs->msize, tag, n->io_fid, 0U);
        if (tx_len == 0U || !p9f_rpc(fs, io, tx_len, &rx_len)) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        st = p9_decode_empty_reply(fs->rx_buf, rx_len, P9_RFSYNC, tag, &ecode);
        if (st != P9_DECODE_OK) {
            resp->status = st == P9_DECODE_RLERROR ? p9f_ecode_to_status(ecode) : USERFS_ERR_IO;
            return;
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_MKFIFO:
    case USERFS_OP_NONE:
    case USERFS_DRV_OP_REGISTER:
    case USERFS_DRV_OP_DETACH_LU:
    default:
        resp->status = USERFS_ERR_NOSYS;
        return;
    }
}

/* ---------- SEF Live Update Serialization ---------- */

bool p9_fs_serialize(
    const struct p9_fs_state *fs,
    uint8_t *buf,
    size_t buf_cap,
    size_t *out_len
)
{
    size_t pos = 0U;
    uint32_t count = 0U;

    if (fs == NULL || !fs->initialized || buf == NULL || out_len == NULL || buf_cap < 20U) {
        return false;
    }
    for (size_t i = 1U; i < P9_FS_NODE_CAP; ++i) {
        if (fs->nodes[i].in_use != 0U && fs->nodes[i].rel_path[0] == '/'
            && !p9f_str_eq(fs->nodes[i].rel_path, "/")) {
            ++count;
        }
    }
    p9f_w32(buf + 0U, P9_FS_SER_MAGIC);
    p9f_w32(buf + 4U, P9_FS_SER_VERSION);
    p9f_w64(buf + 8U, fs->nodes[0].node_id);
    p9f_w32(buf + 16U, count);
    pos = 20U;

    for (size_t i = 1U; i < P9_FS_NODE_CAP; ++i) {
        const struct p9_fs_node *n = &fs->nodes[i];
        size_t plen;

        if (n->in_use == 0U || n->rel_path[0] != '/' || p9f_str_eq(n->rel_path, "/")) {
            continue;
        }
        plen = p9f_strnlen(n->rel_path, sizeof(n->rel_path));
        if (pos + 12U + plen > buf_cap) {
            return false;
        }
        p9f_w64(buf + pos, n->node_id);
        buf[pos + 8U] = n->is_dir;
        buf[pos + 9U] = 0U;
        p9f_w16(buf + pos + 10U, (uint16_t)plen);
        pos += 12U;
        p9f_copy(buf + pos, n->rel_path, plen);
        pos += plen;
    }
    *out_len = pos;
    return true;
}

bool p9_fs_deserialize(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    const uint8_t *buf,
    size_t len
)
{
    uint32_t magic;
    uint32_t ver;
    uint32_t count;
    size_t pos = 20U;
    uint64_t seen_nids[P9_FS_NODE_CAP];
    size_t dst_slot = 1U;

    if (fs == NULL || !fs->initialized || io == NULL || buf == NULL || len < 20U) {
        return false;
    }
    magic = p9f_r32(buf + 0U);
    ver = p9f_r32(buf + 4U);
    count = p9f_r32(buf + 16U);
    if (magic != P9_FS_SER_MAGIC || ver != P9_FS_SER_VERSION || count >= P9_FS_NODE_CAP) {
        return false;
    }

    /* Pass 1: strict read-only structural & uniqueness validation before mutating fs->nodes. */
    for (uint32_t i = 0U; i < count; ++i) {
        uint64_t nid;
        uint8_t is_dir;
        uint16_t plen;

        if (pos + 12U > len) {
            return false;
        }
        nid = p9f_r64(buf + pos);
        is_dir = buf[pos + 8U];
        plen = p9f_r16(buf + pos + 10U);
        pos += 12U;
        if (nid == 0U || nid == fs->nodes[0].node_id || (is_dir != 0U && is_dir != 1U)
            || plen < 2U || plen >= USERFS_PATH_MAX || pos + plen > len
            || buf[pos] != (uint8_t)'/') {
            return false;
        }
        for (uint16_t k = 0U; k < plen; ++k) {
            if (buf[pos + k] == 0U) {
                return false;
            }
        }
        for (uint32_t j = 0U; j < i; ++j) {
            if (seen_nids[j] == nid) {
                return false;
            }
        }
        seen_nids[i] = nid;
        pos += plen;
    }
    if (pos != len) {
        return false;
    }

    /* Pass 2: re-walk validated paths and verify live qid identity & type before installing. */
    pos = 20U;
    for (uint32_t i = 0U; i < count; ++i) {
        uint64_t nid = p9f_r64(buf + pos);
        uint8_t is_dir = buf[pos + 8U];
        uint16_t plen = p9f_r16(buf + pos + 10U);
        uint32_t fid = P9_NOFID;
        struct p9_qid qid;
        int32_t r;

        pos += 12U;
        p9f_copy(fs->scratch_path0, buf + pos, plen);
        fs->scratch_path0[plen] = '\0';
        pos += plen;

        p9f_zero(&qid, sizeof(qid));
        r = p9f_walk_path(fs, io, fs->scratch_path0, 0U, 0U, false, &fid, &qid, NULL, 0U);
        if (r == USERFS_ERR_IO) {
            for (size_t j = 1U; j < dst_slot; ++j) {
                if (fs->nodes[j].walk_fid > 1U) {
                    p9f_clunk(fs, io, fs->nodes[j].walk_fid);
                }
                p9f_zero(&fs->nodes[j], sizeof(fs->nodes[j]));
            }
            return false;
        }
        if (r == USERFS_OK) {
            bool live_is_dir = (qid.type & P9_QTDIR) != 0U;
            bool live_is_sym = (qid.type & P9_QTSYMLINK) != 0U;

            if (!live_is_sym && live_is_dir == (is_dir != 0U)
                && p9f_qid_to_nid(qid.path) == nid && dst_slot < P9_FS_NODE_CAP) {
                struct p9_fs_node *n = &fs->nodes[dst_slot++];

                p9f_zero(n, sizeof(*n));
                n->in_use = 1U;
                n->is_dir = is_dir;
                n->walk_fid = fid;
                n->node_id = nid;
                n->qid_path = qid.path;
                n->last_use = ++fs->use_seq;
                p9f_str_copy(n->rel_path, sizeof(n->rel_path), fs->scratch_path0);
            } else {
                p9f_clunk(fs, io, fid);
            }
        }
    }
    return true;
}
