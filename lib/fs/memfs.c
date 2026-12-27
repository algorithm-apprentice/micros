#include "lib/fs/memfs.h"

#include "micros/ramfs.h"

static void mf_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void mf_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static bool mf_name_eq(const char *a, size_t alen, const char *b, size_t blen)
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

static bool mf_is_dir(const struct memfs_node *n)
{
    return (n->mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_DIRECTORY;
}

static bool mf_is_symlink(const struct memfs_node *n)
{
    return (n->mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_SYMLINK;
}

static bool mf_is_dot_or_dotdot(const char *s, size_t len)
{
    return (len == 1U && s[0] == '.')
        || (len == 2U && s[0] == '.' && s[1] == '.');
}

static bool mf_perm_ok(uint32_t uid, uint32_t gid, const struct memfs_node *n, uint32_t want)
{
    uint32_t bits;

    if (uid == 0U || want == 0U) {
        return true;
    }
    if (uid == n->uid) {
        bits = (n->mode >> 6) & 7U;
    } else if (gid == n->gid) {
        bits = (n->mode >> 3) & 7U;
    } else {
        bits = n->mode & 7U;
    }
    return (bits & want) == want;
}

static bool mf_sticky_ok(uint32_t uid, const struct memfs_node *dir, const struct memfs_node *child)
{
    if (uid == 0U || (dir->mode & UINT32_C(01000)) == 0U) {
        return true;
    }
    return uid == dir->uid || uid == child->uid;
}

static bool mf_is_ancestor(const struct memfs_state *fs, uint32_t anc, uint32_t cur)
{
    for (unsigned step = 0U; step <= MEMFS_NODE_CAP; ++step) {
        if (cur == anc) {
            return true;
        }
        if (cur == MEMFS_ROOT_NODE_ID || cur < 1U || cur > MEMFS_NODE_CAP
            || !fs->nodes[cur - 1U].used) {
            return false;
        }
        cur = fs->nodes[cur - 1U].parent_id;
    }
    return true;
}

static uint16_t mf_alloc_block(struct memfs_state *fs)
{
    for (size_t i = 0U; i < MEMFS_BLOCK_CAP; ++i) {
        if (fs->block_used[i] == 0U) {
            fs->block_used[i] = 1U;
            mf_zero(fs->blocks[i], MEMFS_BLOCK_SIZE);
            ++fs->used_blocks;
            return (uint16_t)(i + 1U);
        }
    }
    return 0U;
}

static void mf_free_block(struct memfs_state *fs, uint16_t blk)
{
    if (blk >= 1U && blk <= MEMFS_BLOCK_CAP && fs->block_used[blk - 1U] != 0U) {
        fs->block_used[blk - 1U] = 0U;
        if (fs->used_blocks > 0U) {
            --fs->used_blocks;
        }
    }
}

static uint32_t mf_alloc_node(
    struct memfs_state *fs,
    uint32_t mode,
    uint32_t uid,
    uint32_t gid,
    uint32_t parent_id
)
{
    for (size_t i = 0U; i < MEMFS_NODE_CAP; ++i) {
        if (!fs->nodes[i].used) {
            struct memfs_node *n = &fs->nodes[i];

            mf_zero(n, sizeof(*n));
            n->used = true;
            n->mode = mode;
            n->nlink = mf_is_dir(n) ? 2U : 1U;
            n->uid = uid;
            n->gid = gid;
            n->parent_id = parent_id;
            n->atime_sec = 1700000000;
            n->mtime_sec = 1700000000;
            n->ctime_sec = 1700000000;
            ++fs->used_nodes;
            return (uint32_t)(i + 1U);
        }
    }
    return 0U;
}

static void mf_release_node(struct memfs_state *fs, uint32_t id)
{
    struct memfs_node *n;

    if (id < 1U || id > MEMFS_NODE_CAP || !fs->nodes[id - 1U].used) {
        return;
    }
    n = &fs->nodes[id - 1U];
    if (n->nlink > 0U) {
        --n->nlink;
    }
    if (n->nlink == 0U || (mf_is_dir(n) && n->nlink <= 1U)) {
        for (size_t b = 0U; b < MEMFS_MAX_BLOCKS_PER_FILE; ++b) {
            if (n->blocks[b] != 0U) {
                mf_free_block(fs, n->blocks[b]);
                n->blocks[b] = 0U;
            }
        }
        mf_zero(n, sizeof(*n));
        if (fs->used_nodes > 0U) {
            --fs->used_nodes;
        }
    }
}

static struct memfs_dirent *mf_find_dirent(
    struct memfs_state *fs,
    uint32_t parent_id,
    const char *name,
    size_t name_len
)
{
    for (size_t i = 0U; i < MEMFS_DIRENT_CAP; ++i) {
        struct memfs_dirent *d = &fs->dirents[i];

        if (d->used && d->parent_id == parent_id
            && mf_name_eq(d->name, (size_t)d->name_len, name, name_len)) {
            return d;
        }
    }
    return NULL;
}

static bool mf_add_dirent(
    struct memfs_state *fs,
    uint32_t parent_id,
    uint32_t child_id,
    const char *name,
    size_t name_len
)
{
    if (name_len == 0U || name_len >= USERFS_DIRENT_NAME_MAX) {
        return false;
    }
    for (size_t i = 0U; i < MEMFS_DIRENT_CAP; ++i) {
        if (!fs->dirents[i].used) {
            struct memfs_dirent *d = &fs->dirents[i];

            mf_zero(d, sizeof(*d));
            d->used = true;
            d->parent_id = parent_id;
            d->child_id = child_id;
            d->name_len = (uint16_t)name_len;
            mf_copy(d->name, name, name_len);
            return true;
        }
    }
    return false;
}

static bool mf_dir_is_empty(const struct memfs_state *fs, uint32_t dir_id)
{
    for (size_t i = 0U; i < MEMFS_DIRENT_CAP; ++i) {
        if (fs->dirents[i].used && fs->dirents[i].parent_id == dir_id) {
            return false;
        }
    }
    return true;
}

static int32_t mf_read_node_bytes(
    const struct memfs_state *fs,
    uint32_t node_id,
    uint64_t offset,
    uint8_t *dst,
    uint32_t len,
    uint32_t *got_out
)
{
    const struct memfs_node *n;
    uint32_t done = 0U;

    if (node_id < 1U || node_id > MEMFS_NODE_CAP || !fs->nodes[node_id - 1U].used) {
        return USERFS_ERR_NOENT;
    }
    n = &fs->nodes[node_id - 1U];
    if (offset >= (uint64_t)n->size || len == 0U) {
        *got_out = 0U;
        return USERFS_OK;
    }
    if ((uint64_t)len > (uint64_t)n->size - offset) {
        len = (uint32_t)((uint64_t)n->size - offset);
    }
    while (done < len) {
        uint32_t pos = (uint32_t)offset + done;
        uint32_t bidx = pos / MEMFS_BLOCK_SIZE;
        uint32_t boff = pos % MEMFS_BLOCK_SIZE;
        uint32_t chunk = MEMFS_BLOCK_SIZE - boff;

        if (chunk > len - done) {
            chunk = len - done;
        }
        if (bidx >= MEMFS_MAX_BLOCKS_PER_FILE || n->blocks[bidx] == 0U) {
            mf_zero(dst + done, chunk);
        } else {
            mf_copy(dst + done, fs->blocks[n->blocks[bidx] - 1U] + boff, chunk);
        }
        done += chunk;
    }
    *got_out = done;
    return USERFS_OK;
}

static int32_t mf_write_node_bytes(
    struct memfs_state *fs,
    uint32_t node_id,
    uint64_t offset,
    const uint8_t *src,
    uint32_t len,
    uint32_t *put_out
)
{
    struct memfs_node *n;
    uint32_t done = 0U;
    uint64_t max_file = (uint64_t)MEMFS_MAX_BLOCKS_PER_FILE * (uint64_t)MEMFS_BLOCK_SIZE;

    if (node_id < 1U || node_id > MEMFS_NODE_CAP || !fs->nodes[node_id - 1U].used) {
        return USERFS_ERR_NOENT;
    }
    if (len == 0U) {
        *put_out = 0U;
        return USERFS_OK;
    }
    n = &fs->nodes[node_id - 1U];
    if (offset >= max_file) {
        return USERFS_ERR_NOSPC;
    }
    if ((uint64_t)len > max_file - offset) {
        len = (uint32_t)(max_file - offset);
    }
    while (done < len) {
        uint32_t pos = (uint32_t)offset + done;
        uint32_t bidx = pos / MEMFS_BLOCK_SIZE;
        uint32_t boff = pos % MEMFS_BLOCK_SIZE;
        uint32_t chunk = MEMFS_BLOCK_SIZE - boff;

        if (chunk > len - done) {
            chunk = len - done;
        }
        if (n->blocks[bidx] == 0U) {
            uint16_t nb = mf_alloc_block(fs);

            if (nb == 0U) {
                if (done > 0U) {
                    break;
                }
                return USERFS_ERR_NOSPC;
            }
            n->blocks[bidx] = nb;
        }
        mf_copy(fs->blocks[n->blocks[bidx] - 1U] + boff, src + done, chunk);
        done += chunk;
    }
    if ((uint32_t)offset + done > n->size) {
        n->size = (uint32_t)offset + done;
    }
    *put_out = done;
    return USERFS_OK;
}

static int32_t mf_truncate_node(struct memfs_state *fs, uint32_t node_id, uint64_t new_size)
{
    struct memfs_node *n;
    uint64_t max_file = (uint64_t)MEMFS_MAX_BLOCKS_PER_FILE * (uint64_t)MEMFS_BLOCK_SIZE;

    if (node_id < 1U || node_id > MEMFS_NODE_CAP || !fs->nodes[node_id - 1U].used) {
        return USERFS_ERR_NOENT;
    }
    n = &fs->nodes[node_id - 1U];
    if (mf_is_dir(n)) {
        return USERFS_ERR_ISDIR;
    }
    if (mf_is_symlink(n)) {
        return USERFS_ERR_INVAL;
    }
    if (new_size > max_file) {
        return USERFS_ERR_NOSPC;
    }
    if (new_size < (uint64_t)n->size) {
        uint32_t keep_blocks = (uint32_t)((new_size + MEMFS_BLOCK_SIZE - 1U) / MEMFS_BLOCK_SIZE);

        for (uint32_t b = keep_blocks; b < MEMFS_MAX_BLOCKS_PER_FILE; ++b) {
            if (n->blocks[b] != 0U) {
                mf_free_block(fs, n->blocks[b]);
                n->blocks[b] = 0U;
            }
        }
        if ((new_size % MEMFS_BLOCK_SIZE) != 0U && keep_blocks > 0U
            && n->blocks[keep_blocks - 1U] != 0U) {
            size_t tail = (size_t)(new_size % MEMFS_BLOCK_SIZE);

            mf_zero(fs->blocks[n->blocks[keep_blocks - 1U] - 1U] + tail, MEMFS_BLOCK_SIZE - tail);
        }
    }
    n->size = (uint32_t)new_size;
    return USERFS_OK;
}

static int32_t mf_resolve_parent(
    struct memfs_state *fs,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    uint32_t *parent_out,
    const char **leaf_out,
    size_t *leaf_len_out
)
{
    uint32_t cur = MEMFS_ROOT_NODE_ID;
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
            struct memfs_dirent *d;

            if (!mf_is_dir(&fs->nodes[cur - 1U])) {
                return USERFS_ERR_NOTDIR;
            }
            if (!mf_perm_ok(uid, gid, &fs->nodes[cur - 1U], 1U)) {
                return USERFS_ERR_ACCESS;
            }
            if (last_len == 1U && path[last_start] == '.') {
                /* stay */
            } else if (last_len == 2U && path[last_start] == '.' && path[last_start + 1U] == '.') {
                cur = fs->nodes[cur - 1U].parent_id;
            } else {
                d = mf_find_dirent(fs, cur, path + last_start, last_len);
                if (d == NULL) {
                    return USERFS_ERR_NOENT;
                }
                cur = d->child_id;
                if (!mf_is_dir(&fs->nodes[cur - 1U])) {
                    return USERFS_ERR_NOTDIR;
                }
            }
        }
        last_start = start;
        last_len = clen;
        has_leaf = true;
    }
    if (!has_leaf) {
        *parent_out = MEMFS_ROOT_NODE_ID;
        *leaf_out = "";
        *leaf_len_out = 0U;
        return USERFS_OK;
    }
    if (!mf_is_dir(&fs->nodes[cur - 1U])) {
        return USERFS_ERR_NOTDIR;
    }
    if (!mf_perm_ok(uid, gid, &fs->nodes[cur - 1U], 1U)) {
        return USERFS_ERR_ACCESS;
    }
    if (last_len >= USERFS_DIRENT_NAME_MAX) {
        return USERFS_ERR_RANGE;
    }
    *parent_out = cur;
    *leaf_out = path + last_start;
    *leaf_len_out = last_len;
    return USERFS_OK;
}

static int32_t mf_follow_node(
    struct memfs_state *fs,
    uint32_t start_dir,
    uint32_t nid,
    uint32_t uid,
    uint32_t gid,
    uint32_t *node_out
)
{
    uint32_t cur_dir = start_dir;
    uint32_t cur = nid;

    for (unsigned depth = 0U; depth < 8U; ++depth) {
        char tgt[USERFS_PATH_MAX];
        uint32_t tlen = 0U;
        size_t i = 0U;

        if (!mf_is_symlink(&fs->nodes[cur - 1U])) {
            *node_out = cur;
            return USERFS_OK;
        }
        if (mf_read_node_bytes(fs, cur, 0U, (uint8_t *)tgt, sizeof(tgt) - 1U, &tlen) != USERFS_OK
            || tlen == 0U) {
            return USERFS_ERR_NOENT;
        }
        tgt[tlen] = '\0';
        if (tgt[0] == '/') {
            cur_dir = MEMFS_ROOT_NODE_ID;
            i = 1U;
        }
        cur = cur_dir;
        while (tgt[i] != '\0') {
            size_t start;
            size_t clen;

            while (tgt[i] == '/') ++i;
            if (tgt[i] == '\0') break;
            start = i;
            while (tgt[i] != '\0' && tgt[i] != '/') ++i;
            clen = i - start;
            if (!mf_is_dir(&fs->nodes[cur - 1U])) {
                return USERFS_ERR_NOTDIR;
            }
            if (!mf_perm_ok(uid, gid, &fs->nodes[cur - 1U], 1U)) {
                return USERFS_ERR_ACCESS;
            }
            cur_dir = cur;
            if (clen == 1U && tgt[start] == '.') {
                continue;
            }
            if (clen == 2U && tgt[start] == '.' && tgt[start + 1U] == '.') {
                cur = fs->nodes[cur - 1U].parent_id;
                continue;
            }
            {
                struct memfs_dirent *d = mf_find_dirent(fs, cur, tgt + start, clen);

                if (d == NULL) {
                    return USERFS_ERR_NOENT;
                }
                cur = d->child_id;
            }
        }
    }
    return USERFS_ERR_LOOP;
}

static int32_t mf_resolve_path(
    struct memfs_state *fs,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    bool follow_final,
    uint32_t *node_out
)
{
    uint32_t parent = MEMFS_ROOT_NODE_ID;
    const char *leaf = NULL;
    size_t leaf_len = 0U;
    int32_t rc = mf_resolve_parent(fs, path, uid, gid, &parent, &leaf, &leaf_len);
    struct memfs_dirent *d;
    uint32_t nid;

    if (rc != USERFS_OK) {
        return rc;
    }
    if (leaf_len == 0U || (leaf_len == 1U && leaf[0] == '.')) {
        *node_out = parent;
        return USERFS_OK;
    }
    if (leaf_len == 2U && leaf[0] == '.' && leaf[1] == '.') {
        *node_out = fs->nodes[parent - 1U].parent_id;
        return USERFS_OK;
    }
    d = mf_find_dirent(fs, parent, leaf, leaf_len);
    if (d == NULL) {
        return USERFS_ERR_NOENT;
    }
    nid = d->child_id;
    if (follow_final && mf_is_symlink(&fs->nodes[nid - 1U])) {
        rc = mf_follow_node(fs, parent, nid, uid, gid, &nid);
        if (rc != USERFS_OK) {
            return rc;
        }
    }
    *node_out = nid;
    return USERFS_OK;
}

static void mf_fill_stat(const struct memfs_state *fs, uint32_t id, struct userfs_resp *resp)
{
    const struct memfs_node *n = &fs->nodes[id - 1U];

    resp->node_id = (uint64_t)id;
    resp->size = (uint64_t)n->size;
    resp->mode = n->mode;
    resp->nlink = n->nlink;
    resp->uid = n->uid;
    resp->gid = n->gid;
    resp->atime_sec = n->atime_sec;
    resp->mtime_sec = n->mtime_sec;
    resp->ctime_sec = n->ctime_sec;
}

void memfs_init(struct memfs_state *fs)
{
    mf_zero(fs, sizeof(*fs));
    (void)mf_alloc_node(fs, RAMFS_MODE_DIRECTORY | UINT32_C(0755), 0U, 0U, MEMFS_ROOT_NODE_ID);
    fs->initialized = true;
}

void memfs_handle_request(
    struct memfs_state *fs,
    const struct userfs_req *req,
    struct userfs_resp *resp
)
{
    uint32_t nid = 0U;
    uint32_t pid = 0U;
    const char *leaf = NULL;
    size_t leaf_len = 0U;
    int32_t rc;

    mf_zero(resp, sizeof(*resp));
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
        rc = mf_resolve_path(fs, req->path, req->uid, req->gid,
                             (req->flags & USERFS_FLAG_NOFOLLOW) == 0U, &nid);
        resp->status = rc;
        if (rc == USERFS_OK) {
            mf_fill_stat(fs, nid, resp);
        }
        return;

    case USERFS_OP_FSTAT:
        if (req->node_id < 1U || req->node_id > MEMFS_NODE_CAP
            || !fs->nodes[req->node_id - 1U].used) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        mf_fill_stat(fs, (uint32_t)req->node_id, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_OPEN: {
        bool want_creat = (req->open_flags & USERFS_OPEN_CREATE) != 0U;
        bool want_excl = (req->open_flags & USERFS_OPEN_EXCLUSIVE) != 0U;
        bool want_dir = (req->open_flags & USERFS_OPEN_DIRECTORY) != 0U;
        bool want_trunc = (req->open_flags & USERFS_OPEN_TRUNC) != 0U;
        bool created = false;

        rc = mf_resolve_parent(fs, req->path, req->uid, req->gid, &pid, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || (leaf_len == 1U && leaf[0] == '.')) {
            nid = pid;
        } else if (leaf_len == 2U && leaf[0] == '.' && leaf[1] == '.') {
            nid = fs->nodes[pid - 1U].parent_id;
        } else {
            struct memfs_dirent *d = mf_find_dirent(fs, pid, leaf, leaf_len);

            if (d != NULL) {
                if (want_creat && want_excl) {
                    resp->status = USERFS_ERR_EXIST;
                    return;
                }
                nid = d->child_id;
            } else {
                uint32_t fmode;

                if (!want_creat) {
                    resp->status = USERFS_ERR_NOENT;
                    return;
                }
                if (!mf_perm_ok(req->uid, req->gid, &fs->nodes[pid - 1U], 3U)) {
                    resp->status = USERFS_ERR_ACCESS;
                    return;
                }
                fmode = RAMFS_MODE_REGULAR | (req->mode & RAMFS_MODE_PERMISSIONS);
                nid = mf_alloc_node(fs, fmode, req->uid, req->gid, pid);
                if (nid == 0U) {
                    resp->status = USERFS_ERR_NOSPC;
                    return;
                }
                if (!mf_add_dirent(fs, pid, nid, leaf, leaf_len)) {
                    mf_release_node(fs, nid);
                    resp->status = USERFS_ERR_NOSPC;
                    return;
                }
                created = true;
            }
        }
        if (mf_is_symlink(&fs->nodes[nid - 1U])) {
            if ((req->flags & USERFS_FLAG_NOFOLLOW) != 0U) {
                resp->status = USERFS_ERR_LOOP;
                return;
            }
            rc = mf_follow_node(fs, pid, nid, req->uid, req->gid, &nid);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
        }
        if (want_dir && !mf_is_dir(&fs->nodes[nid - 1U])) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        if (want_trunc && !mf_is_dir(&fs->nodes[nid - 1U])) {
            if (!created && !mf_perm_ok(req->uid, req->gid, &fs->nodes[nid - 1U], 2U)) {
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
            rc = mf_truncate_node(fs, nid, 0U);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
        }
        mf_fill_stat(fs, nid, resp);
        if (created) {
            resp->flags |= USERFS_FLAG_CREATED;
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_READ: {
        uint32_t got = 0U;
        uint32_t rlen = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;

        if (req->node_id < 1U || req->node_id > MEMFS_NODE_CAP
            || !fs->nodes[req->node_id - 1U].used) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (mf_is_dir(&fs->nodes[req->node_id - 1U])) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        resp->status = mf_read_node_bytes(fs, (uint32_t)req->node_id, req->offset, resp->data, rlen, &got);
        resp->length = got;
        return;
    }

    case USERFS_OP_WRITE: {
        uint32_t put = 0U;
        uint32_t wlen = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;

        if (req->node_id < 1U || req->node_id > MEMFS_NODE_CAP
            || !fs->nodes[req->node_id - 1U].used) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (mf_is_dir(&fs->nodes[req->node_id - 1U])) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        rc = mf_write_node_bytes(fs, (uint32_t)req->node_id, req->offset, req->data, wlen, &put);
        resp->status = rc;
        resp->length = put;
        if (rc == USERFS_OK) {
            resp->size = (uint64_t)fs->nodes[req->node_id - 1U].size;
        }
        return;
    }

    case USERFS_OP_GETDENTS: {
        uint32_t cur;
        uint32_t max_b = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        uint32_t out_off = 0U;
        uint32_t did;

        if (req->node_id < 1U || req->node_id > MEMFS_NODE_CAP
            || !fs->nodes[req->node_id - 1U].used) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        did = (uint32_t)req->node_id;
        if (!mf_is_dir(&fs->nodes[did - 1U])) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        if (req->offset >= (uint64_t)(MEMFS_DIRENT_CAP + 2U)) {
            resp->length = 0U;
            resp->next_cursor = MEMFS_DIRENT_CAP + 2U;
            resp->status = USERFS_OK;
            return;
        }
        cur = (uint32_t)req->offset;
        while (cur < MEMFS_DIRENT_CAP + 2U && out_off + sizeof(struct userfs_dirent) <= max_b) {
            struct userfs_dirent de;

            mf_zero(&de, sizeof(de));
            if (cur == 0U) {
                de.node_id = (uint64_t)did;
                de.mode = fs->nodes[did - 1U].mode;
                de.name_len = 1U;
                de.name[0] = '.';
                de.next_cursor = 1U;
                mf_copy(resp->data + out_off, &de, sizeof(de));
                out_off += (uint32_t)sizeof(de);
                cur = 1U;
            } else if (cur == 1U) {
                uint32_t par = fs->nodes[did - 1U].parent_id;

                de.node_id = (uint64_t)par;
                de.mode = fs->nodes[par - 1U].mode;
                de.name_len = 2U;
                de.name[0] = '.';
                de.name[1] = '.';
                de.next_cursor = 2U;
                mf_copy(resp->data + out_off, &de, sizeof(de));
                out_off += (uint32_t)sizeof(de);
                cur = 2U;
            } else {
                size_t idx = (size_t)(cur - 2U);

                ++cur;
                if (fs->dirents[idx].used && fs->dirents[idx].parent_id == did) {
                    uint32_t cid = fs->dirents[idx].child_id;

                    de.node_id = (uint64_t)cid;
                    de.mode = fs->nodes[cid - 1U].mode;
                    de.name_len = fs->dirents[idx].name_len;
                    de.next_cursor = cur;
                    mf_copy(de.name, fs->dirents[idx].name, de.name_len);
                    mf_copy(resp->data + out_off, &de, sizeof(de));
                    out_off += (uint32_t)sizeof(de);
                }
            }
        }
        resp->length = out_off;
        resp->next_cursor = cur;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_MKDIR:
        rc = mf_resolve_parent(fs, req->path, req->uid, req->gid, &pid, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || mf_is_dot_or_dotdot(leaf, leaf_len)
            || mf_find_dirent(fs, pid, leaf, leaf_len) != NULL) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!mf_perm_ok(req->uid, req->gid, &fs->nodes[pid - 1U], 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        nid = mf_alloc_node(fs, RAMFS_MODE_DIRECTORY | (req->mode & RAMFS_MODE_PERMISSIONS),
                            req->uid, req->gid, pid);
        if (nid == 0U) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        if (!mf_add_dirent(fs, pid, nid, leaf, leaf_len)) {
            mf_release_node(fs, nid);
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        ++fs->nodes[pid - 1U].nlink;
        mf_fill_stat(fs, nid, resp);
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_UNLINK: {
        struct memfs_dirent *d;

        rc = mf_resolve_parent(fs, req->path, req->uid, req->gid, &pid, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || mf_is_dot_or_dotdot(leaf, leaf_len)) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (!mf_perm_ok(req->uid, req->gid, &fs->nodes[pid - 1U], 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        d = mf_find_dirent(fs, pid, leaf, leaf_len);
        if (d == NULL) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (mf_is_dir(&fs->nodes[d->child_id - 1U])) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        if (!mf_sticky_ok(req->uid, &fs->nodes[pid - 1U], &fs->nodes[d->child_id - 1U])) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        nid = d->child_id;
        mf_zero(d, sizeof(*d));
        mf_release_node(fs, nid);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_RMDIR: {
        struct memfs_dirent *d;

        rc = mf_resolve_parent(fs, req->path, req->uid, req->gid, &pid, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || mf_is_dot_or_dotdot(leaf, leaf_len)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        if (!mf_perm_ok(req->uid, req->gid, &fs->nodes[pid - 1U], 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        d = mf_find_dirent(fs, pid, leaf, leaf_len);
        if (d == NULL) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        nid = d->child_id;
        if (!mf_is_dir(&fs->nodes[nid - 1U])) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        if (!mf_sticky_ok(req->uid, &fs->nodes[pid - 1U], &fs->nodes[nid - 1U])) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        if (!mf_dir_is_empty(fs, nid)) {
            resp->status = USERFS_ERR_NOTEMPTY;
            return;
        }
        mf_zero(d, sizeof(*d));
        if (fs->nodes[pid - 1U].nlink > 2U) {
            --fs->nodes[pid - 1U].nlink;
        }
        mf_release_node(fs, nid);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_RENAME: {
        uint32_t opid = 0U, npid = 0U;
        const char *oleaf = NULL, *nleaf = NULL;
        size_t olen = 0U, nlen = 0U;
        struct memfs_dirent *od;
        struct memfs_dirent *nd;

        rc = mf_resolve_parent(fs, req->path, req->uid, req->gid, &opid, &oleaf, &olen);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        rc = mf_resolve_parent(fs, req->path2, req->uid, req->gid, &npid, &nleaf, &nlen);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (olen == 0U || nlen == 0U
            || mf_is_dot_or_dotdot(oleaf, olen) || mf_is_dot_or_dotdot(nleaf, nlen)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        if (!mf_perm_ok(req->uid, req->gid, &fs->nodes[opid - 1U], 3U)
            || !mf_perm_ok(req->uid, req->gid, &fs->nodes[npid - 1U], 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        od = mf_find_dirent(fs, opid, oleaf, olen);
        if (od == NULL) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if (!mf_sticky_ok(req->uid, &fs->nodes[opid - 1U], &fs->nodes[od->child_id - 1U])) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        if (mf_is_dir(&fs->nodes[od->child_id - 1U]) && mf_is_ancestor(fs, od->child_id, npid)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        nd = mf_find_dirent(fs, npid, nleaf, nlen);
        if (nd != NULL) {
            if (nd == od || nd->child_id == od->child_id) {
                resp->status = USERFS_OK;
                return;
            }
            if (!mf_sticky_ok(req->uid, &fs->nodes[npid - 1U], &fs->nodes[nd->child_id - 1U])) {
                resp->status = USERFS_ERR_PERM;
                return;
            }
            if (mf_is_dir(&fs->nodes[nd->child_id - 1U])) {
                if (!mf_is_dir(&fs->nodes[od->child_id - 1U])) {
                    resp->status = USERFS_ERR_ISDIR;
                    return;
                }
                if (!mf_dir_is_empty(fs, nd->child_id)) {
                    resp->status = USERFS_ERR_NOTEMPTY;
                    return;
                }
            } else if (mf_is_dir(&fs->nodes[od->child_id - 1U])) {
                resp->status = USERFS_ERR_NOTDIR;
                return;
            }
            {
                uint32_t old_dst = nd->child_id;
                bool dst_was_dir = mf_is_dir(&fs->nodes[old_dst - 1U]);

                mf_zero(nd, sizeof(*nd));
                if (dst_was_dir && fs->nodes[npid - 1U].nlink > 2U) {
                    --fs->nodes[npid - 1U].nlink;
                }
                mf_release_node(fs, old_dst);
            }
        }
        if (mf_is_dir(&fs->nodes[od->child_id - 1U]) && opid != npid) {
            if (fs->nodes[opid - 1U].nlink > 2U) {
                --fs->nodes[opid - 1U].nlink;
            }
            ++fs->nodes[npid - 1U].nlink;
            fs->nodes[od->child_id - 1U].parent_id = npid;
        }
        od->parent_id = npid;
        od->name_len = (uint16_t)nlen;
        mf_zero(od->name, sizeof(od->name));
        mf_copy(od->name, nleaf, nlen);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_SYMLINK: {
        size_t tlen = 0U;
        uint32_t put = 0U;

        while (tlen < USERFS_PATH_MAX && req->path2[tlen] != '\0') {
            ++tlen;
        }
        if (tlen == 0U || tlen >= MEMFS_BLOCK_SIZE) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        rc = mf_resolve_parent(fs, req->path, req->uid, req->gid, &pid, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || mf_is_dot_or_dotdot(leaf, leaf_len)
            || mf_find_dirent(fs, pid, leaf, leaf_len) != NULL) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!mf_perm_ok(req->uid, req->gid, &fs->nodes[pid - 1U], 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        nid = mf_alloc_node(fs, RAMFS_MODE_SYMLINK | UINT32_C(0777), req->uid, req->gid, pid);
        if (nid == 0U) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        rc = mf_write_node_bytes(fs, nid, 0U, (const uint8_t *)req->path2, (uint32_t)tlen, &put);
        if (rc != USERFS_OK || !mf_add_dirent(fs, pid, nid, leaf, leaf_len)) {
            mf_release_node(fs, nid);
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        mf_fill_stat(fs, nid, resp);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_READLINK: {
        uint32_t got = 0U;

        rc = mf_resolve_path(fs, req->path, req->uid, req->gid, false, &nid);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (!mf_is_symlink(&fs->nodes[nid - 1U])) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        rc = mf_read_node_bytes(fs, nid, 0U, resp->data, USERFS_DATA_MAX, &got);
        resp->length = got;
        resp->status = rc;
        return;
    }

    case USERFS_OP_LINK:
        rc = mf_resolve_path(fs, req->path, req->uid, req->gid, false, &nid);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (mf_is_dir(&fs->nodes[nid - 1U])) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        rc = mf_resolve_parent(fs, req->path2, req->uid, req->gid, &pid, &leaf, &leaf_len);
        if (rc != USERFS_OK) {
            resp->status = rc;
            return;
        }
        if (leaf_len == 0U || mf_is_dot_or_dotdot(leaf, leaf_len)
            || mf_find_dirent(fs, pid, leaf, leaf_len) != NULL) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        if (!mf_perm_ok(req->uid, req->gid, &fs->nodes[pid - 1U], 3U)) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        if (!mf_add_dirent(fs, pid, nid, leaf, leaf_len)) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        ++fs->nodes[nid - 1U].nlink;
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_TRUNCATE:
        if (req->node_id != 0U) {
            if (req->node_id > MEMFS_NODE_CAP || !fs->nodes[req->node_id - 1U].used) {
                resp->status = USERFS_ERR_NOENT;
                return;
            }
            nid = (uint32_t)req->node_id;
        } else {
            rc = mf_resolve_path(fs, req->path, req->uid, req->gid, true, &nid);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
            if (!mf_perm_ok(req->uid, req->gid, &fs->nodes[nid - 1U], 2U)) {
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
        }
        resp->status = mf_truncate_node(fs, nid, req->offset);
        if (resp->status == USERFS_OK) {
            resp->node_id = (uint64_t)nid;
            resp->size = (uint64_t)fs->nodes[nid - 1U].size;
        }
        return;

    case USERFS_OP_SETATTR: {
        struct memfs_node *n;

        if (req->node_id != 0U) {
            if (req->node_id > MEMFS_NODE_CAP || !fs->nodes[req->node_id - 1U].used) {
                resp->status = USERFS_ERR_NOENT;
                return;
            }
            nid = (uint32_t)req->node_id;
        } else {
            uint32_t call_uid = (req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) != 0U
                ? 0U : req->uid;
            uint32_t call_gid = (req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) != 0U
                ? 0U : req->gid;

            rc = mf_resolve_path(fs, req->path, call_uid, call_gid,
                                 (req->flags & USERFS_FLAG_NOFOLLOW) == 0U, &nid);
            if (rc != USERFS_OK) {
                resp->status = rc;
                return;
            }
        }
        n = &fs->nodes[nid - 1U];
        if ((req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) == 0U) {
            if ((req->flags & USERFS_SETATTR_MODE) != 0U) {
                if (req->uid != 0U && req->uid != n->uid) {
                    resp->status = USERFS_ERR_PERM;
                    return;
                }
            }
            if ((req->flags & (USERFS_SETATTR_ATIME | USERFS_SETATTR_MTIME)) != 0U) {
                if (req->uid != 0U && req->uid != n->uid) {
                    resp->status = USERFS_ERR_PERM;
                    return;
                }
            }
        }
        if ((req->flags & USERFS_SETATTR_MODE) != 0U) {
            uint32_t perms = req->mode & RAMFS_MODE_PERMISSIONS;

            if (req->uid != 0U && req->gid != n->gid) {
                perms &= ~UINT32_C(02000);
            }
            n->mode = (n->mode & RAMFS_MODE_TYPE_MASK) | perms;
        }
        if ((req->flags & USERFS_SETATTR_UID) != 0U) {
            n->uid = req->uid;
        }
        if ((req->flags & USERFS_SETATTR_GID) != 0U) {
            n->gid = req->gid;
        }
        if ((req->flags & USERFS_SETATTR_ATIME) != 0U) {
            n->atime_sec = req->atime_sec;
        }
        if ((req->flags & USERFS_SETATTR_MTIME) != 0U) {
            n->mtime_sec = req->mtime_sec;
        }
        mf_fill_stat(fs, nid, resp);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_STATVFS:
        resp->f_bsize = MEMFS_BLOCK_SIZE;
        resp->f_blocks = MEMFS_BLOCK_CAP;
        resp->f_bfree = MEMFS_BLOCK_CAP - fs->used_blocks;
        resp->f_bavail = resp->f_bfree;
        resp->f_files = MEMFS_NODE_CAP;
        resp->f_ffree = MEMFS_NODE_CAP - fs->used_nodes;
        resp->f_namemax = USERFS_DIRENT_NAME_MAX - 1U;
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_FSYNC:
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_MKFIFO:
        resp->status = USERFS_ERR_NOSYS;
        return;

    case USERFS_OP_NONE:
    case USERFS_DRV_OP_REGISTER:
    case USERFS_DRV_OP_DETACH_LU:
    default:
        resp->status = USERFS_ERR_INVAL;
        return;
    }
}

/* --- Compact binary serialization for SEF Live Update (<= 4096 B) --- */
struct memfs_ser_hdr {
    uint32_t magic;
    uint32_t version;
    uint16_t node_count;
    uint16_t dirent_count;
};

struct memfs_ser_node {
    uint16_t id;
    uint16_t parent_id;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint32_t size;
};

struct memfs_ser_dirent {
    uint16_t parent_id;
    uint16_t child_id;
    uint16_t name_len;
    uint16_t pad;
};

bool memfs_serialize(
    const struct memfs_state *fs,
    uint8_t *buf,
    size_t buf_cap,
    size_t *out_len
)
{
    struct memfs_ser_hdr hdr;
    size_t pos = sizeof(hdr);

    if (fs == NULL || !fs->initialized || buf == NULL || out_len == NULL || buf_cap < sizeof(hdr)) {
        return false;
    }
    mf_zero(&hdr, sizeof(hdr));
    hdr.magic = MEMFS_SER_MAGIC;
    hdr.version = 1U;

    for (size_t i = 0U; i < MEMFS_NODE_CAP; ++i) {
        const struct memfs_node *n = &fs->nodes[i];
        struct memfs_ser_node sn;
        uint32_t got = 0U;

        if (!n->used) {
            continue;
        }
        if (pos + sizeof(sn) + n->size > buf_cap) {
            return false;
        }
        sn.id = (uint16_t)(i + 1U);
        sn.parent_id = (uint16_t)n->parent_id;
        sn.mode = n->mode;
        sn.nlink = n->nlink;
        sn.uid = n->uid;
        sn.gid = n->gid;
        sn.size = n->size;
        mf_copy(buf + pos, &sn, sizeof(sn));
        pos += sizeof(sn);
        if (n->size > 0U) {
            if (mf_read_node_bytes(fs, (uint32_t)(i + 1U), 0U, buf + pos, n->size, &got) != USERFS_OK
                || got != n->size) {
                return false;
            }
            pos += n->size;
        }
        ++hdr.node_count;
    }

    for (size_t i = 0U; i < MEMFS_DIRENT_CAP; ++i) {
        const struct memfs_dirent *d = &fs->dirents[i];
        struct memfs_ser_dirent sd;

        if (!d->used) {
            continue;
        }
        if (pos + sizeof(sd) + d->name_len > buf_cap) {
            return false;
        }
        sd.parent_id = (uint16_t)d->parent_id;
        sd.child_id = (uint16_t)d->child_id;
        sd.name_len = d->name_len;
        sd.pad = 0U;
        mf_copy(buf + pos, &sd, sizeof(sd));
        pos += sizeof(sd);
        mf_copy(buf + pos, d->name, d->name_len);
        pos += d->name_len;
        ++hdr.dirent_count;
    }

    mf_copy(buf, &hdr, sizeof(hdr));
    *out_len = pos;
    return true;
}

bool memfs_deserialize(
    struct memfs_state *fs,
    const uint8_t *buf,
    size_t len
)
{
    struct memfs_ser_hdr hdr;
    size_t pos = sizeof(hdr);

    if (fs == NULL || buf == NULL || len < sizeof(hdr)) {
        return false;
    }
    mf_copy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != MEMFS_SER_MAGIC || hdr.version != 1U
        || hdr.node_count == 0U || hdr.node_count > MEMFS_NODE_CAP
        || hdr.dirent_count > MEMFS_DIRENT_CAP) {
        return false;
    }
    mf_zero(fs, sizeof(*fs));

    for (uint16_t i = 0U; i < hdr.node_count; ++i) {
        struct memfs_ser_node sn;
        struct memfs_node *n;

        if (pos + sizeof(sn) > len) {
            return false;
        }
        mf_copy(&sn, buf + pos, sizeof(sn));
        pos += sizeof(sn);
        if (sn.id < 1U || sn.id > MEMFS_NODE_CAP || fs->nodes[sn.id - 1U].used
            || sn.parent_id < 1U || sn.parent_id > MEMFS_NODE_CAP
            || sn.size > MEMFS_MAX_BLOCKS_PER_FILE * MEMFS_BLOCK_SIZE
            || pos + sn.size > len) {
            return false;
        }
        n = &fs->nodes[sn.id - 1U];
        n->used = true;
        n->parent_id = sn.parent_id;
        n->mode = sn.mode;
        n->nlink = sn.nlink;
        n->uid = sn.uid;
        n->gid = sn.gid;
        n->atime_sec = 1700000000;
        n->mtime_sec = 1700000000;
        n->ctime_sec = 1700000000;
        ++fs->used_nodes;
        if (sn.size > 0U) {
            uint32_t put = 0U;

            if (mf_write_node_bytes(fs, sn.id, 0U, buf + pos, sn.size, &put) != USERFS_OK
                || put != sn.size) {
                return false;
            }
            pos += sn.size;
        }
    }

    for (uint16_t i = 0U; i < hdr.dirent_count; ++i) {
        struct memfs_ser_dirent sd;

        if (pos + sizeof(sd) > len) {
            return false;
        }
        mf_copy(&sd, buf + pos, sizeof(sd));
        pos += sizeof(sd);
        if (sd.parent_id < 1U || sd.parent_id > MEMFS_NODE_CAP
            || sd.child_id < 1U || sd.child_id > MEMFS_NODE_CAP
            || !fs->nodes[sd.parent_id - 1U].used || !mf_is_dir(&fs->nodes[sd.parent_id - 1U])
            || !fs->nodes[sd.child_id - 1U].used
            || sd.name_len == 0U || sd.name_len >= USERFS_DIRENT_NAME_MAX
            || pos + sd.name_len > len
            || mf_is_dot_or_dotdot((const char *)(buf + pos), sd.name_len)) {
            return false;
        }
        if (!mf_add_dirent(fs, sd.parent_id, sd.child_id, (const char *)(buf + pos), sd.name_len)) {
            return false;
        }
        pos += sd.name_len;
    }

    if (!fs->nodes[MEMFS_ROOT_NODE_ID - 1U].used
        || !mf_is_dir(&fs->nodes[MEMFS_ROOT_NODE_ID - 1U])
        || pos != len) {
        return false;
    }
    for (size_t i = 0U; i < MEMFS_NODE_CAP; ++i) {
        if (fs->nodes[i].used) {
            uint32_t pid = fs->nodes[i].parent_id;

            if (pid < 1U || pid > MEMFS_NODE_CAP || !fs->nodes[pid - 1U].used
                || !mf_is_dir(&fs->nodes[pid - 1U])) {
                return false;
            }
        }
    }
    fs->initialized = true;
    return true;
}
