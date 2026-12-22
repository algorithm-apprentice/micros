#include "lib/fs/p9_fs.h"
#include "micros/p9_wire.h"
#include "micros/ramfs.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "p9fs_test FAIL at %s:%d: %s\n",                   \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

/* Minimal in-memory 9P2000.L mock server with 64-bit HTree-style Treaddir cookies. */
enum {
    MP9_MAX_NODES = 32,
    MP9_MAX_FIDS = 64,
    MP9_MAX_DATA = 1024,
};

struct mp9_inode {
    bool used;
    uint64_t qid_path;
    uint8_t qid_type;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t nlink;
    int parent;
    char name[64];
    uint8_t data[MP9_MAX_DATA];
    size_t size;
};

struct mp9_fid {
    bool used;
    uint32_t fid;
    int inode;
    bool opened;
    uint32_t open_flags;
};

struct mp9_srv {
    uint32_t msize;
    uint32_t reply_msize_override;
    uint64_t next_qid;
    uint32_t active_fids;
    uint32_t fsync_calls;
    bool reject_rdwr_open;
    bool inflate_rwrite;
    struct mp9_inode inodes[MP9_MAX_NODES];
    struct mp9_fid fids[MP9_MAX_FIDS];
};

static uint16_t r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t r32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t r64(const uint8_t *p)
{
    return (uint64_t)r32(p) | ((uint64_t)r32(p + 4) << 32);
}

static void w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)(v >> 8);
}

static void w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void w64(uint8_t *p, uint64_t v)
{
    w32(p, (uint32_t)v);
    w32(p + 4, (uint32_t)(v >> 32));
}

static void wqid(uint8_t *p, const struct mp9_inode *in)
{
    p[0] = in->qid_type;
    w32(p + 1, 1U);
    w64(p + 5, in->qid_path);
}

static uint32_t reply_err(uint8_t *rx, uint16_t tag, uint32_t ecode)
{
    w32(rx, 11U);
    rx[4] = P9_RLERROR;
    w16(rx + 5, tag);
    w32(rx + 7, ecode);
    return 11U;
}

static void mp9_init(struct mp9_srv *s)
{
    memset(s, 0, sizeof(*s));
    s->msize = P9_MAX_MESSAGE_SIZE;
    s->next_qid = 100U;
    s->inodes[0] = (struct mp9_inode){
        .used = true,
        .qid_path = 1U,
        .qid_type = P9_QTDIR,
        .mode = 0040755U,
        .nlink = 2U,
        .parent = 0,
    };
}

static struct mp9_fid *mp9_get_fid(struct mp9_srv *s, uint32_t fid)
{
    for (int i = 0; i < MP9_MAX_FIDS; ++i) {
        if (s->fids[i].used && s->fids[i].fid == fid) {
            return &s->fids[i];
        }
    }
    return NULL;
}

static struct mp9_fid *mp9_set_fid(struct mp9_srv *s, uint32_t fid, int ino)
{
    struct mp9_fid *f = mp9_get_fid(s, fid);

    if (f != NULL) {
        f->inode = ino;
        return f;
    }
    for (int i = 0; i < MP9_MAX_FIDS; ++i) {
        if (!s->fids[i].used) {
            s->fids[i].used = true;
            s->fids[i].fid = fid;
            s->fids[i].inode = ino;
            s->fids[i].opened = false;
            ++s->active_fids;
            return &s->fids[i];
        }
    }
    return NULL;
}

static int mp9_find_child(const struct mp9_srv *s, int parent, const char *name, size_t nlen)
{
    for (int i = 1; i < MP9_MAX_NODES; ++i) {
        if (s->inodes[i].used && s->inodes[i].parent == parent
            && strlen(s->inodes[i].name) == nlen
            && memcmp(s->inodes[i].name, name, nlen) == 0) {
            return i;
        }
    }
    return -1;
}

static int mp9_alloc_inode(struct mp9_srv *s, int parent, const char *name, size_t nlen, uint8_t qtype, uint32_t mode)
{
    for (int i = 1; i < MP9_MAX_NODES; ++i) {
        if (!s->inodes[i].used) {
            memset(&s->inodes[i], 0, sizeof(s->inodes[i]));
            s->inodes[i].used = true;
            s->inodes[i].qid_path = s->next_qid++;
            s->inodes[i].qid_type = qtype;
            s->inodes[i].mode = mode;
            s->inodes[i].nlink = 1U;
            s->inodes[i].parent = parent;
            if (nlen >= sizeof(s->inodes[i].name)) {
                nlen = sizeof(s->inodes[i].name) - 1U;
            }
            memcpy(s->inodes[i].name, name, nlen);
            s->inodes[i].name[nlen] = '\0';
            return i;
        }
    }
    return -1;
}

static bool mp9_transact(
    void *ctx,
    const uint8_t *tx,
    uint32_t tx_len,
    uint8_t *rx,
    uint32_t rx_cap,
    uint32_t *rx_len_out
)
{
    struct mp9_srv *s = (struct mp9_srv *)ctx;
    uint8_t type;
    uint16_t tag;

    if (tx_len < 7U || r32(tx) != tx_len || rx_cap < 64U) {
        return false;
    }
    type = tx[4];
    tag = r16(tx + 5);

    switch (type) {
    case P9_TVERSION: {
        uint32_t msz = r32(tx + 7);
        const char *ver = "9P2000.L";
        uint16_t vlen = (uint16_t)strlen(ver);
        uint32_t rlen = 7U + 4U + 2U + vlen;

        if (msz < s->msize) {
            s->msize = msz;
        }
        w32(rx, rlen);
        rx[4] = P9_RVERSION;
        w16(rx + 5, tag);
        w32(rx + 7, s->reply_msize_override != 0U ? s->reply_msize_override : s->msize);
        w16(rx + 11, vlen);
        memcpy(rx + 13, ver, vlen);
        *rx_len_out = rlen;
        return true;
    }
    case P9_TATTACH: {
        uint32_t fid = r32(tx + 7);

        mp9_set_fid(s, fid, 0);
        w32(rx, 20U);
        rx[4] = P9_RATTACH;
        w16(rx + 5, tag);
        wqid(rx + 7, &s->inodes[0]);
        *rx_len_out = 20U;
        return true;
    }
    case P9_TCLUNK: {
        uint32_t fid = r32(tx + 7);
        struct mp9_fid *f = mp9_get_fid(s, fid);

        if (f != NULL) {
            f->used = false;
            --s->active_fids;
        }
        w32(rx, 7U);
        rx[4] = P9_RCLUNK;
        w16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    case P9_TWALK: {
        uint32_t fid = r32(tx + 7);
        uint32_t newfid = r32(tx + 11);
        uint16_t nwname = r16(tx + 15);
        struct mp9_fid *f = mp9_get_fid(s, fid);
        int cur;
        uint32_t off = 17U;
        uint16_t nwqid = 0U;

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        cur = f->inode;
        for (uint16_t i = 0U; i < nwname; ++i) {
            uint16_t nlen = r16(tx + off);
            const char *nm = (const char *)(tx + off + 2U);
            int nxt;

            off += 2U + nlen;
            if (nlen == 2U && nm[0] == '.' && nm[1] == '.') {
                nxt = s->inodes[cur].parent;
            } else {
                nxt = mp9_find_child(s, cur, nm, nlen);
            }
            if (nxt < 0) {
                if (i == 0U) {
                    *rx_len_out = reply_err(rx, tag, P9_ENOENT);
                    return true;
                }
                break;
            }
            cur = nxt;
            wqid(rx + 9U + (size_t)nwqid * 13U, &s->inodes[cur]);
            ++nwqid;
        }
        if (nwqid == nwname) {
            mp9_set_fid(s, newfid, cur);
        }
        w32(rx, 9U + (uint32_t)nwqid * 13U);
        rx[4] = P9_RWALK;
        w16(rx + 5, tag);
        w16(rx + 7, nwqid);
        *rx_len_out = 9U + (uint32_t)nwqid * 13U;
        return true;
    }
    case P9_TGETATTR: {
        uint32_t fid = r32(tx + 7);
        struct mp9_fid *f = mp9_get_fid(s, fid);
        const struct mp9_inode *in;
        uint32_t p = 7U;

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        in = &s->inodes[f->inode];
        memset(rx, 0, 152U);
        rx[4] = P9_RGETATTR;
        w16(rx + 5, tag);
        w64(rx + p, P9_GETATTR_BASIC); p += 8U;
        wqid(rx + p, in); p += 13U;
        w32(rx + p, in->mode); p += 4U;
        w32(rx + p, in->uid); p += 4U;
        w32(rx + p, in->gid); p += 4U;
        w64(rx + p, in->nlink); p += 8U;
        w64(rx + p, 0U); p += 8U; /* rdev */
        w64(rx + p, in->size); p += 8U;
        w64(rx + p, 4096U); p += 8U; /* blksize */
        w64(rx + p, (in->size + 511U) / 512U); p += 8U;
        p += 8U * 10U; /* atime/mtime/ctime/btime/gen/data_ver */
        w32(rx, p);
        *rx_len_out = p;
        return true;
    }
    case P9_TLOPEN: {
        uint32_t fid = r32(tx + 7);
        uint32_t flags = r32(tx + 11);
        struct mp9_fid *f = mp9_get_fid(s, fid);

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        if (s->reject_rdwr_open && (flags & 3U) == P9_O_RDWR) {
            *rx_len_out = reply_err(rx, tag, P9_EACCES);
            return true;
        }
        f->opened = true;
        f->open_flags = flags;
        w32(rx, 24U);
        rx[4] = P9_RLOPEN;
        w16(rx + 5, tag);
        wqid(rx + 7, &s->inodes[f->inode]);
        w32(rx + 20, 4096U);
        *rx_len_out = 24U;
        return true;
    }
    case P9_TLCREATE: {
        uint32_t fid = r32(tx + 7);
        uint16_t nlen = r16(tx + 11);
        const char *nm = (const char *)(tx + 13U);
        uint32_t mode = r32(tx + 13U + nlen + 4U);
        struct mp9_fid *f = mp9_get_fid(s, fid);
        int ino;

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        if (mp9_find_child(s, f->inode, nm, nlen) >= 0) {
            *rx_len_out = reply_err(rx, tag, P9_EEXIST);
            return true;
        }
        ino = mp9_alloc_inode(s, f->inode, nm, nlen, P9_QTFILE, 0100000U | (mode & 07777U));
        if (ino < 0) {
            *rx_len_out = reply_err(rx, tag, P9_ENOSPC);
            return true;
        }
        f->inode = ino;
        f->opened = true;
        w32(rx, 24U);
        rx[4] = P9_RLCREATE;
        w16(rx + 5, tag);
        wqid(rx + 7, &s->inodes[ino]);
        w32(rx + 20, 4096U);
        *rx_len_out = 24U;
        return true;
    }
    case P9_TREAD: {
        uint32_t fid = r32(tx + 7);
        uint64_t off = r64(tx + 11);
        uint32_t cnt = r32(tx + 19);
        struct mp9_fid *f = mp9_get_fid(s, fid);
        const struct mp9_inode *in;
        uint32_t got = 0U;

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        if ((f->open_flags & 3U) == P9_O_WRONLY) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        in = &s->inodes[f->inode];
        if (off < in->size) {
            got = (uint32_t)((in->size - off) < cnt ? (in->size - off) : cnt);
            memcpy(rx + 11U, in->data + off, got);
        }
        w32(rx, 11U + got);
        rx[4] = P9_RREAD;
        w16(rx + 5, tag);
        w32(rx + 7, got);
        *rx_len_out = 11U + got;
        return true;
    }
    case P9_TWRITE: {
        uint32_t fid = r32(tx + 7);
        uint64_t off = r64(tx + 11);
        uint32_t cnt = r32(tx + 19);
        struct mp9_fid *f = mp9_get_fid(s, fid);
        struct mp9_inode *in;

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        in = &s->inodes[f->inode];
        if (off + cnt > MP9_MAX_DATA) {
            *rx_len_out = reply_err(rx, tag, P9_ENOSPC);
            return true;
        }
        memcpy(in->data + off, tx + 23U, cnt);
        if (off + cnt > in->size) {
            in->size = (size_t)(off + cnt);
        }
        w32(rx, 11U);
        rx[4] = P9_RWRITE;
        w16(rx + 5, tag);
        w32(rx + 7, s->inflate_rwrite ? (cnt + 1U) : cnt);
        *rx_len_out = 11U;
        return true;
    }
    case P9_TREADDIR: {
        uint32_t fid = r32(tx + 7);
        uint64_t cookie = r64(tx + 11);
        struct mp9_fid *f = mp9_get_fid(s, fid);
        uint32_t pos = 0U;
        uint64_t high_base = UINT64_C(0x1234567800000000); /* > 32-bit HTree cookie! */

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        for (int i = 1; i < MP9_MAX_NODES; ++i) {
            uint64_t ent_cookie = high_base + (uint64_t)i;
            uint16_t nlen;
            uint8_t dt;

            if (!s->inodes[i].used || s->inodes[i].parent != f->inode) {
                continue;
            }
            if (cookie >= ent_cookie) {
                continue;
            }
            nlen = (uint16_t)strlen(s->inodes[i].name);
            if (11U + pos + 24U + nlen > rx_cap) {
                break;
            }
            dt = (s->inodes[i].qid_type & P9_QTDIR) != 0U ? P9_DT_DIR
                : ((s->inodes[i].qid_type & P9_QTSYMLINK) != 0U ? P9_DT_LNK : P9_DT_REG);
            wqid(rx + 11U + pos, &s->inodes[i]); pos += 13U;
            w64(rx + 11U + pos, ent_cookie); pos += 8U;
            rx[11U + pos] = dt; pos += 1U;
            w16(rx + 11U + pos, nlen); pos += 2U;
            memcpy(rx + 11U + pos, s->inodes[i].name, nlen); pos += nlen;
        }
        w32(rx, 11U + pos);
        rx[4] = P9_RREADDIR;
        w16(rx + 5, tag);
        w32(rx + 7, pos);
        *rx_len_out = 11U + pos;
        return true;
    }
    case P9_TMKDIR: {
        uint32_t dfid = r32(tx + 7);
        uint16_t nlen = r16(tx + 11);
        const char *nm = (const char *)(tx + 13U);
        uint32_t mode = r32(tx + 13U + nlen);
        struct mp9_fid *f = mp9_get_fid(s, dfid);
        int ino;

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        ino = mp9_alloc_inode(s, f->inode, nm, nlen, P9_QTDIR, 0040000U | (mode & 07777U));
        if (ino < 0) {
            *rx_len_out = reply_err(rx, tag, P9_ENOSPC);
            return true;
        }
        w32(rx, 20U);
        rx[4] = P9_RMKDIR;
        w16(rx + 5, tag);
        wqid(rx + 7, &s->inodes[ino]);
        *rx_len_out = 20U;
        return true;
    }
    case P9_TSYMLINK: {
        uint32_t dfid = r32(tx + 7);
        uint16_t nlen = r16(tx + 11);
        const char *nm = (const char *)(tx + 13U);
        uint16_t tlen = r16(tx + 13U + nlen);
        const char *tgt = (const char *)(tx + 15U + nlen);
        struct mp9_fid *f = mp9_get_fid(s, dfid);
        int ino;

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        ino = mp9_alloc_inode(s, f->inode, nm, nlen, P9_QTSYMLINK, 0120777U);
        if (ino < 0) {
            *rx_len_out = reply_err(rx, tag, P9_ENOSPC);
            return true;
        }
        memcpy(s->inodes[ino].data, tgt, tlen);
        s->inodes[ino].size = tlen;
        w32(rx, 20U);
        rx[4] = P9_RSYMLINK;
        w16(rx + 5, tag);
        wqid(rx + 7, &s->inodes[ino]);
        *rx_len_out = 20U;
        return true;
    }
    case P9_TREADLINK: {
        uint32_t fid = r32(tx + 7);
        struct mp9_fid *f = mp9_get_fid(s, fid);
        const struct mp9_inode *in;

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        in = &s->inodes[f->inode];
        w32(rx, 9U + (uint32_t)in->size);
        rx[4] = P9_RREADLINK;
        w16(rx + 5, tag);
        w16(rx + 7, (uint16_t)in->size);
        memcpy(rx + 9U, in->data, in->size);
        *rx_len_out = 9U + (uint32_t)in->size;
        return true;
    }
    case P9_TSETATTR: {
        uint32_t fid = r32(tx + 7);
        uint32_t valid = r32(tx + 11);
        uint32_t mode = r32(tx + 15);
        uint32_t uid = r32(tx + 19);
        uint32_t gid = r32(tx + 23);
        uint64_t sz = r64(tx + 27);
        struct mp9_fid *f = mp9_get_fid(s, fid);

        if (f == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        if ((valid & P9_SETATTR_MODE) != 0U) {
            s->inodes[f->inode].mode = (s->inodes[f->inode].mode & 0170000U) | (mode & 07777U);
        }
        if ((valid & P9_SETATTR_UID) != 0U) {
            s->inodes[f->inode].uid = uid;
        }
        if ((valid & P9_SETATTR_GID) != 0U) {
            s->inodes[f->inode].gid = gid;
        }
        if ((valid & P9_SETATTR_SIZE) != 0U && sz <= MP9_MAX_DATA) {
            s->inodes[f->inode].size = (size_t)sz;
        }
        w32(rx, 7U);
        rx[4] = P9_RSETATTR;
        w16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    case P9_TRENAMEAT: {
        uint32_t ofid = r32(tx + 7);
        uint16_t olen = r16(tx + 11);
        const char *onm = (const char *)(tx + 13U);
        uint32_t nfid = r32(tx + 13U + olen);
        uint16_t nlen = r16(tx + 17U + olen);
        const char *nnm = (const char *)(tx + 19U + olen);
        struct mp9_fid *of = mp9_get_fid(s, ofid);
        struct mp9_fid *nf = mp9_get_fid(s, nfid);
        int child;

        if (of == NULL || nf == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        child = mp9_find_child(s, of->inode, onm, olen);
        if (child < 0) {
            *rx_len_out = reply_err(rx, tag, P9_ENOENT);
            return true;
        }
        s->inodes[child].parent = nf->inode;
        memcpy(s->inodes[child].name, nnm, nlen);
        s->inodes[child].name[nlen] = '\0';
        w32(rx, 7U);
        rx[4] = P9_RRENAMEAT;
        w16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    case P9_TUNLINKAT: {
        uint32_t dfid = r32(tx + 7);
        uint16_t nlen = r16(tx + 11);
        const char *nm = (const char *)(tx + 13U);
        struct mp9_fid *df = mp9_get_fid(s, dfid);
        int child;

        if (df == NULL) {
            *rx_len_out = reply_err(rx, tag, P9_EBADF);
            return true;
        }
        child = mp9_find_child(s, df->inode, nm, nlen);
        if (child < 0) {
            *rx_len_out = reply_err(rx, tag, P9_ENOENT);
            return true;
        }
        s->inodes[child].used = false;
        w32(rx, 7U);
        rx[4] = P9_RUNLINKAT;
        w16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    case P9_TSTATFS:
        w32(rx, 67U);
        rx[4] = P9_RSTATFS;
        w16(rx + 5, tag);
        w32(rx + 7, 0x01021997U);
        w32(rx + 11, 4096U);
        w64(rx + 15, 1000U);
        w64(rx + 23, 800U);
        w64(rx + 31, 800U);
        w64(rx + 39, 500U);
        w64(rx + 47, 450U);
        w64(rx + 55, 7U);
        w32(rx + 63, 255U);
        *rx_len_out = 67U;
        return true;
    case P9_TFSYNC:
        ++s->fsync_calls;
        w32(rx, 7U);
        rx[4] = P9_RFSYNC;
        w16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    default:
        *rx_len_out = reply_err(rx, tag, P9_EOPNOTSUPP);
        return true;
    }
}

static bool test_p9_fs_lifecycle_and_lu(void)
{
    static struct mp9_srv srv;
    static struct p9_fs_state fs;
    static struct p9_fs_state fs2;
    static struct userfs_req req;
    static struct userfs_resp resp;
    static uint8_t lu_buf[4096];
    size_t lu_len = 0U;
    struct p9_fs_io io = { .ctx = &srv, .transact = mp9_transact };
    uint64_t f_nid;

    mp9_init(&srv);
    CHECK(p9_fs_mount(&fs, &io, P9_MAX_MESSAGE_SIZE, false));

    /* 1. Create file, write, read, chmod, truncate */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/host.txt");
    req.open_flags = USERFS_OPEN_READ | USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
    req.mode = 0644;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && (resp.flags & USERFS_FLAG_CREATED) != 0U);
    f_nid = resp.node_id;

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 11U;
    memcpy(req.data, "hello-9p2kL", 11U);
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 11U && resp.size == 11U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR;
    req.node_id = f_nid;
    req.flags = USERFS_SETATTR_MODE;
    req.mode = 0600;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && (resp.mode & 0777U) == 0600U);

    /* 2. Mkdir, Symlink, Readlink, Statvfs */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/sub");
    req.mode = 0755;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK;
    strcpy(req.path, "/hl.lnk");
    strcpy(req.path2, "host.txt");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READLINK;
    strcpy(req.path, "/hl.lnk");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 8U && memcmp(resp.data, "host.txt", 8U) == 0);

    /* 3. GETDENTS verifies 64-bit HTree cookie pagination & unified qid.path node_id! */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_GETDENTS;
    req.node_id = p9_fs_root_node_id(&fs);
    req.offset = 0U;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 3U * sizeof(struct userfs_dirent));
    CHECK(resp.next_cursor == 3U);
    {
        struct userfs_dirent de;

        memcpy(&de, resp.data, sizeof(de));
        CHECK(strcmp(de.name, "host.txt") == 0 && de.node_id == f_nid);
    }

    req.offset = 3U;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 0U);

    /* 4. SEF Live Update serialization + clean unmount + remount + open-fd continuity! */
    CHECK(p9_fs_serialize(&fs, lu_buf, sizeof(lu_buf), &lu_len));
    CHECK(lu_len > 20U);
    p9_fs_unmount(&fs, &io);
    CHECK(srv.active_fids == 0U); /* Zero fid leak on unmount! */

    CHECK(p9_fs_mount(&fs2, &io, P9_MAX_MESSAGE_SIZE, false));
    CHECK(p9_fs_deserialize(&fs2, &io, lu_buf, lu_len));

    /* Read from the SAME pre-LU f_nid without reopening! */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 32U;
    p9_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 11U && memcmp(resp.data, "hello-9p2kL", 11U) == 0);

    /* FSYNC + RENAME + UNLINK + STATVFS */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_FSYNC;
    req.node_id = f_nid;
    p9_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && srv.fsync_calls == 1U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME;
    strcpy(req.path, "/host.txt");
    strcpy(req.path2, "/sub/moved.txt");
    p9_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STATVFS;
    p9_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.f_bsize == 4096U && resp.f_blocks == 1000U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_UNLINK;
    strcpy(req.path, "/hl.lnk");
    p9_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    p9_fs_unmount(&fs2, &io);
    CHECK(srv.active_fids == 0U);
    return true;
}

static bool test_p9_fs_review_regressions(void)
{
    static struct mp9_srv srv;
    static struct p9_fs_state fs;
    static struct p9_fs_state fs2;
    static struct userfs_req req;
    static struct userfs_resp resp;
    static uint8_t lu_buf[4096];
    size_t lu_len = 0U;
    struct p9_fs_io io = { .ctx = &srv, .transact = mp9_transact };
    uint64_t f_nid;
    uint64_t stat_nid;

    /* Polish #2: Reject negotiated msize larger than requested */
    mp9_init(&srv);
    srv.reply_msize_override = P9_MAX_MESSAGE_SIZE + 512U;
    CHECK(!p9_fs_mount(&fs, &io, 4096U, false));
    srv.reply_msize_override = 0U;

    /* Mount cleanly with non-trivial root qid.path = 42 to verify root node_id unification */
    mp9_init(&srv);
    srv.inodes[0].qid_path = 42U;
    CHECK(p9_fs_mount(&fs, &io, P9_MAX_MESSAGE_SIZE, false));
    CHECK(p9_fs_root_node_id(&fs) == 42U);

    /* Create /secret (0700), /sticky (01777), /dir_a/deep.txt, /sym -> /dir_a/deep.txt */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/secret");
    req.mode = 0700;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/secret/priv.txt");
    req.open_flags = USERFS_OPEN_READ | USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
    req.mode = 0644;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/sticky");
    req.mode = 01777;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/sticky/root_owned.txt");
    req.open_flags = USERFS_OPEN_READ | USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
    req.mode = 0644;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    strcpy(req.path, "/dir_a");
    req.mode = 0755;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/dir_a/deep.txt");
    req.open_flags = USERFS_OPEN_READ | USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
    req.mode = 0644;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    f_nid = resp.node_id;

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 9U;
    memcpy(req.data, "DEEP-9P!!", 9U);
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    /* Regression #5: STAT, OPEN (second time = dedup!), and FSTAT all share exact qid.path node_id */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/dir_a/deep.txt");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.node_id == f_nid);
    stat_nid = resp.node_id;

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    strcpy(req.path, "/dir_a/deep.txt");
    req.open_flags = USERFS_OPEN_READ;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.node_id == stat_nid);

    /* Regression #1: Non-root DAC (O_TRUNC, MKDIR, UNLINK, intermediate X_OK, sticky bit, CHOWN) */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.uid = 1000U;
    req.gid = 1000U;
    strcpy(req.path, "/dir_a/deep.txt");
    req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_TRUNC;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    /* Verify /dir_a/deep.txt was NOT truncated */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/dir_a/deep.txt");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size == 9U);

    /* Intermediate X_OK blocks traversal into 0700 /secret for uid=1000 */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    req.uid = 1000U;
    req.gid = 1000U;
    strcpy(req.path, "/secret/priv.txt");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    /* Sticky dir blocks non-owner unlink of root_owned.txt with EPERM */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_UNLINK;
    req.uid = 1000U;
    req.gid = 1000U;
    strcpy(req.path, "/sticky/root_owned.txt");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_PERM);

    /* Non-root chmod on root-owned file -> EPERM; root-gated CHOWN (target uid=1000) -> OK */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR;
    req.uid = 1000U;
    strcpy(req.path, "/dir_a/deep.txt");
    req.flags = USERFS_SETATTR_MODE;
    req.mode = 0777;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_PERM);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR;
    req.uid = 1000U;
    req.gid = 1000U;
    strcpy(req.path, "/sticky/root_owned.txt");
    req.flags = USERFS_SETATTR_UID | USERFS_SETATTR_GID;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.uid == 1000U && resp.gid == 1000U);

    /* Regression #4: Symlink following, USERFS_FLAG_NOFOLLOW, and symlink loop detection */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK;
    strcpy(req.path, "/sym_file");
    strcpy(req.path2, "dir_a/deep.txt");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/sym_file");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && (resp.mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_REGULAR
          && resp.node_id == f_nid && resp.size == 9U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    req.flags = USERFS_FLAG_NOFOLLOW;
    strcpy(req.path, "/sym_file");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && (resp.mode & RAMFS_MODE_TYPE_MASK) == RAMFS_MODE_SYMLINK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.flags = USERFS_FLAG_NOFOLLOW;
    req.open_flags = USERFS_OPEN_READ;
    strcpy(req.path, "/sym_file");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_LOOP);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.open_flags = USERFS_OPEN_READ;
    strcpy(req.path, "/sym_file");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.node_id == f_nid);

    /* Symlink loop /loop1 <-> /loop2 -> ELOOP */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK;
    strcpy(req.path, "/loop1");
    strcpy(req.path2, "loop2");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK;
    strcpy(req.path, "/loop2");
    strcpy(req.path2, "loop1");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/loop1");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_ERR_LOOP);

    /* Regression #8: P9_O_WRONLY fallback does NOT mark io_mode as RDWR */
    srv.reject_rdwr_open = true;
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 4U;
    memcpy(req.data, "WRON", 4U);
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 4U);

    /* Subsequent READ must re-open P9_O_RDONLY (mock fails READ on P9_O_WRONLY fid with EBADF!) */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 9U;
    p9_fs_handle_request(&fs, &io, &req, &resp);
    srv.reject_rdwr_open = false;
    CHECK(resp.status == USERFS_OK && resp.length == 9U && memcmp(resp.data, "WRON-9P!!", 9U) == 0);

    /* Polish #1: Inflated Rwrite wcount > want returns USERFS_ERR_IO */
    srv.inflate_rwrite = true;
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 4U;
    memcpy(req.data, "TEST", 4U);
    p9_fs_handle_request(&fs, &io, &req, &resp);
    srv.inflate_rwrite = false;
    CHECK(resp.status == USERFS_ERR_IO);

    /* Regression #9: Rename parent dir updates child cached rel_path -> survives SEF LU! */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME;
    strcpy(req.path, "/dir_a");
    strcpy(req.path2, "/dir_b");
    p9_fs_handle_request(&fs, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    CHECK(p9_fs_serialize(&fs, lu_buf, sizeof(lu_buf), &lu_len));
    p9_fs_unmount(&fs, &io);
    CHECK(srv.active_fids == 0U);

    CHECK(p9_fs_mount(&fs2, &io, P9_MAX_MESSAGE_SIZE, false));
    /* Corrupt/truncated buffer rejected cleanly without leaking fids */
    CHECK(!p9_fs_deserialize(&fs2, &io, lu_buf, lu_len - 1U));
    CHECK(srv.active_fids == 1U); /* only root fid */

    CHECK(p9_fs_deserialize(&fs2, &io, lu_buf, lu_len));
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 9U;
    p9_fs_handle_request(&fs2, &io, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 9U);

    p9_fs_unmount(&fs2, &io);
    CHECK(srv.active_fids == 0U);
    return true;
}

int main(void)
{
    if (!test_p9_fs_lifecycle_and_lu()) {
        return 1;
    }
    if (!test_p9_fs_review_regressions()) {
        return 1;
    }
    printf("p9fs_test: PASS\n");
    return 0;
}
