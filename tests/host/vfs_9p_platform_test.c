#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/p9_wire.h"
#include "micros/platform_control.h"
#include "micros/syscall_abi.h"
#include "micros/vfs.h"
#include "servers/vfs/vfs_core.h"
#include "servers/vfs/vfs_internal.h"
#include "tests/host/vfs_core_test_fixture.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

/* ---------- Minimal in-memory 9P2000.L mock server ---------- */
enum {
    MOCK_P9_MAX_NODES = 32,
    MOCK_P9_MAX_FIDS = 64,
    MOCK_P9_MAX_DATA = 1024,
};

struct mock_p9_inode {
    bool used;
    uint64_t qid_path;
    uint8_t qid_type;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t nlink;
    int parent;
    char name[64];
    uint8_t data[MOCK_P9_MAX_DATA];
    size_t size;
};

struct mock_p9_fid {
    bool used;
    uint32_t fid;
    int inode;
    bool opened;
};

struct mock_p9_server {
    char tag[32];
    uint32_t msize;
    uint64_t next_qid;
    uint32_t active_fids;
    uint32_t fsync_calls;
    uint32_t max_read_chunk;
    uint32_t fail_lopen_ecode;
    uint32_t fail_setattr_ecode;
    bool bogus_statfs;
    uint32_t lcreate_calls;
    struct mock_p9_inode inodes[MOCK_P9_MAX_NODES];
    struct mock_p9_fid fids[MOCK_P9_MAX_FIDS];
};

static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get_u64(const uint8_t *p)
{
    return (uint64_t)get_u32(p) | ((uint64_t)get_u32(p + 4) << 32);
}

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, (uint32_t)v);
    put_u32(p + 4, (uint32_t)(v >> 32));
}

static void put_qid(uint8_t *p, const struct mock_p9_inode *in)
{
    p[0] = in->qid_type;
    put_u32(p + 1, 1U);
    put_u64(p + 5, in->qid_path);
}

static uint32_t emit_rlerror(uint8_t *rx, uint16_t tag, uint32_t ecode)
{
    put_u32(rx, 11U);
    rx[4] = MICROS_P9_RLERROR;
    put_u16(rx + 5, tag);
    put_u32(rx + 7, ecode);
    return 11U;
}

static void mock_p9_init(struct mock_p9_server *srv, const char *tag)
{
    memset(srv, 0, sizeof(*srv));
    strncpy(srv->tag, tag, sizeof(srv->tag) - 1U);
    srv->msize = 4096U;
    srv->next_qid = 100U;

    /* inode 0: root directory */
    srv->inodes[0].used = true;
    srv->inodes[0].qid_path = 1U;
    srv->inodes[0].qid_type = MICROS_P9_QTDIR;
    srv->inodes[0].mode = 0040755U;
    srv->inodes[0].nlink = 2U;
    srv->inodes[0].parent = 0;

    /* inode 1: host-seeded greeting.txt */
    srv->inodes[1].used = true;
    srv->inodes[1].qid_path = 2U;
    srv->inodes[1].qid_type = MICROS_P9_QTFILE;
    srv->inodes[1].mode = 0100644U;
    srv->inodes[1].nlink = 1U;
    srv->inodes[1].parent = 0;
    strcpy(srv->inodes[1].name, "greeting.txt");
    memcpy(srv->inodes[1].data, "hello-from-host\n", 16U);
    srv->inodes[1].size = 16U;
}

static struct mock_p9_fid *mock_find_fid(struct mock_p9_server *srv, uint32_t fid)
{
    for (size_t i = 0; i < MOCK_P9_MAX_FIDS; ++i) {
        if (srv->fids[i].used && srv->fids[i].fid == fid) {
            return &srv->fids[i];
        }
    }
    return NULL;
}

static bool mock_add_fid(struct mock_p9_server *srv, uint32_t fid, int inode)
{
    if (mock_find_fid(srv, fid) != NULL) {
        return false;
    }
    for (size_t i = 0; i < MOCK_P9_MAX_FIDS; ++i) {
        if (!srv->fids[i].used) {
            srv->fids[i].used = true;
            srv->fids[i].fid = fid;
            srv->fids[i].inode = inode;
            srv->fids[i].opened = false;
            ++srv->active_fids;
            return true;
        }
    }
    return false;
}

static int mock_find_child(const struct mock_p9_server *srv, int parent, const uint8_t *name, size_t nlen)
{
    if (nlen == 1U && name[0] == '.') {
        return parent;
    }
    if (nlen == 2U && name[0] == '.' && name[1] == '.') {
        return srv->inodes[parent].parent;
    }
    for (int i = 1; i < MOCK_P9_MAX_NODES; ++i) {
        if (srv->inodes[i].used && srv->inodes[i].parent == parent
            && strlen(srv->inodes[i].name) == nlen
            && memcmp(srv->inodes[i].name, name, nlen) == 0) {
            return i;
        }
    }
    return -1;
}

static int mock_alloc_inode(struct mock_p9_server *srv)
{
    for (int i = 1; i < MOCK_P9_MAX_NODES; ++i) {
        if (!srv->inodes[i].used) {
            memset(&srv->inodes[i], 0, sizeof(srv->inodes[i]));
            srv->inodes[i].used = true;
            srv->inodes[i].qid_path = ++srv->next_qid;
            return i;
        }
    }
    return -1;
}

static bool mock_p9_transact(
    struct mock_p9_server *srv,
    const uint8_t *tx,
    uint32_t tx_len,
    uint8_t *rx,
    uint32_t rx_cap,
    uint32_t *rx_len_out
)
{
    if (tx_len < 7U || rx_cap < 64U) {
        return false;
    }
    uint8_t type = tx[4];
    uint16_t tag = get_u16(tx + 5);

    switch (type) {
    case MICROS_P9_TVERSION: {
        uint32_t req_msize = get_u32(tx + 7);
        uint32_t m = req_msize < srv->msize ? req_msize : srv->msize;

        put_u32(rx, 21U);
        rx[4] = MICROS_P9_RVERSION;
        put_u16(rx + 5, tag);
        put_u32(rx + 7, m);
        put_u16(rx + 11, 8U);
        memcpy(rx + 13, "9P2000.L", 8U);
        *rx_len_out = 21U;
        return true;
    }
    case MICROS_P9_TATTACH: {
        uint32_t fid = get_u32(tx + 7);
        if (!mock_add_fid(srv, fid, 0)) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_EINVAL);
            return true;
        }
        put_u32(rx, 20U);
        rx[4] = MICROS_P9_RATTACH;
        put_u16(rx + 5, tag);
        put_qid(rx + 7, &srv->inodes[0]);
        *rx_len_out = 20U;
        return true;
    }
    case MICROS_P9_TWALK: {
        uint32_t fid = get_u32(tx + 7);
        uint32_t newfid = get_u32(tx + 11);
        uint16_t nwname = get_u16(tx + 15);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL || f->opened) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_EBADF);
            return true;
        }
        int cur = f->inode;
        uint32_t pos = 17U;
        uint16_t nwqid = 0U;
        for (uint16_t i = 0U; i < nwname; ++i) {
            uint16_t nlen = get_u16(tx + pos);
            pos += 2U;
            int child = mock_find_child(srv, cur, tx + pos, nlen);
            pos += nlen;
            if (child < 0) {
                break;
            }
            cur = child;
            put_qid(rx + 9U + (uint32_t)nwqid * 13U, &srv->inodes[cur]);
            ++nwqid;
        }
        if (nwname != 0U && nwqid == 0U) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOENT);
            return true;
        }
        if (nwqid == nwname && !mock_add_fid(srv, newfid, cur)) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOMEM);
            return true;
        }
        uint32_t rlen = 9U + (uint32_t)nwqid * 13U;
        put_u32(rx, rlen);
        rx[4] = MICROS_P9_RWALK;
        put_u16(rx + 5, tag);
        put_u16(rx + 7, nwqid);
        *rx_len_out = rlen;
        return true;
    }
    case MICROS_P9_TGETATTR: {
        uint32_t fid = get_u32(tx + 7);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOENT);
            return true;
        }
        const struct mock_p9_inode *in = &srv->inodes[f->inode];
        memset(rx, 0, 160U);
        put_u32(rx, 160U);
        rx[4] = MICROS_P9_RGETATTR;
        put_u16(rx + 5, tag);
        put_u64(rx + 7, MICROS_P9_GETATTR_BASIC);
        put_qid(rx + 15, in);
        put_u32(rx + 28, in->mode);
        put_u32(rx + 32, in->uid);
        put_u32(rx + 36, in->gid);
        put_u64(rx + 40, in->nlink);
        put_u64(rx + 56, in->size);
        put_u64(rx + 64, 4096U);
        *rx_len_out = 160U;
        return true;
    }
    case MICROS_P9_TLOPEN: {
        uint32_t fid = get_u32(tx + 7);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_EBADF);
            return true;
        }
        if (srv->fail_lopen_ecode != 0U) {
            *rx_len_out = emit_rlerror(rx, tag, srv->fail_lopen_ecode);
            return true;
        }
        f->opened = true;
        put_u32(rx, 24U);
        rx[4] = MICROS_P9_RLOPEN;
        put_u16(rx + 5, tag);
        put_qid(rx + 7, &srv->inodes[f->inode]);
        put_u32(rx + 20, 1024U);
        *rx_len_out = 24U;
        return true;
    }
    case MICROS_P9_TLCREATE: {
        ++srv->lcreate_calls;
        uint32_t fid = get_u32(tx + 7);
        uint16_t nlen = get_u16(tx + 11);
        const uint8_t *name = tx + 13;
        uint32_t mode = get_u32(tx + 13 + nlen + 4);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL || mock_find_child(srv, f->inode, name, nlen) >= 0) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_EEXIST);
            return true;
        }
        int idx = mock_alloc_inode(srv);
        if (idx < 0) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOSPC);
            return true;
        }
        srv->inodes[idx].qid_type = MICROS_P9_QTFILE;
        srv->inodes[idx].mode = 0100000U | (mode & 07777U);
        /* Simulate unprivileged host QEMU security_model=none returning host uid/gid. */
        srv->inodes[idx].uid = 1000U;
        srv->inodes[idx].gid = 1000U;
        srv->inodes[idx].nlink = 1U;
        srv->inodes[idx].parent = f->inode;
        memcpy(srv->inodes[idx].name, name, nlen);
        srv->inodes[idx].name[nlen] = '\0';
        f->inode = idx;
        f->opened = true;
        put_u32(rx, 24U);
        rx[4] = MICROS_P9_RLCREATE;
        put_u16(rx + 5, tag);
        put_qid(rx + 7, &srv->inodes[idx]);
        put_u32(rx + 20, 1024U);
        *rx_len_out = 24U;
        return true;
    }
    case MICROS_P9_TMKDIR: {
        uint32_t dfid = get_u32(tx + 7);
        uint16_t nlen = get_u16(tx + 11);
        const uint8_t *name = tx + 13;
        uint32_t mode = get_u32(tx + 13 + nlen);
        struct mock_p9_fid *f = mock_find_fid(srv, dfid);
        if (f == NULL || mock_find_child(srv, f->inode, name, nlen) >= 0) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_EEXIST);
            return true;
        }
        int idx = mock_alloc_inode(srv);
        if (idx < 0) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOSPC);
            return true;
        }
        srv->inodes[idx].qid_type = MICROS_P9_QTDIR;
        srv->inodes[idx].mode = 0040000U | (mode & 07777U);
        srv->inodes[idx].nlink = 2U;
        srv->inodes[idx].parent = f->inode;
        memcpy(srv->inodes[idx].name, name, nlen);
        srv->inodes[idx].name[nlen] = '\0';
        put_u32(rx, 20U);
        rx[4] = MICROS_P9_RMKDIR;
        put_u16(rx + 5, tag);
        put_qid(rx + 7, &srv->inodes[idx]);
        *rx_len_out = 20U;
        return true;
    }
    case MICROS_P9_TSYMLINK: {
        uint32_t dfid = get_u32(tx + 7);
        uint16_t nlen = get_u16(tx + 11);
        const uint8_t *name = tx + 13;
        uint16_t tlen = get_u16(tx + 13 + nlen);
        const uint8_t *tgt = tx + 15 + nlen;
        struct mock_p9_fid *f = mock_find_fid(srv, dfid);
        int idx = mock_alloc_inode(srv);
        if (f == NULL || idx < 0) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOSPC);
            return true;
        }
        srv->inodes[idx].qid_type = MICROS_P9_QTSYMLINK;
        srv->inodes[idx].mode = 0120777U;
        srv->inodes[idx].nlink = 1U;
        srv->inodes[idx].parent = f->inode;
        memcpy(srv->inodes[idx].name, name, nlen);
        srv->inodes[idx].name[nlen] = '\0';
        memcpy(srv->inodes[idx].data, tgt, tlen);
        srv->inodes[idx].size = tlen;
        put_u32(rx, 20U);
        rx[4] = MICROS_P9_RSYMLINK;
        put_u16(rx + 5, tag);
        put_qid(rx + 7, &srv->inodes[idx]);
        *rx_len_out = 20U;
        return true;
    }
    case MICROS_P9_TREADLINK: {
        uint32_t fid = get_u32(tx + 7);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOENT);
            return true;
        }
        const struct mock_p9_inode *in = &srv->inodes[f->inode];
        uint32_t rlen = 9U + (uint32_t)in->size;
        put_u32(rx, rlen);
        rx[4] = MICROS_P9_RREADLINK;
        put_u16(rx + 5, tag);
        put_u16(rx + 7, (uint16_t)in->size);
        memcpy(rx + 9, in->data, in->size);
        *rx_len_out = rlen;
        return true;
    }
    case MICROS_P9_TREAD: {
        uint32_t fid = get_u32(tx + 7);
        uint64_t off = get_u64(tx + 11);
        uint32_t cnt = get_u32(tx + 19);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL || !f->opened) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_EBADF);
            return true;
        }
        const struct mock_p9_inode *in = &srv->inodes[f->inode];
        uint32_t avail = off < in->size ? (uint32_t)(in->size - off) : 0U;
        uint32_t take = avail < cnt ? avail : cnt;
        if (srv->max_read_chunk != 0U && take > srv->max_read_chunk) {
            take = srv->max_read_chunk;
        }
        put_u32(rx, 11U + take);
        rx[4] = MICROS_P9_RREAD;
        put_u16(rx + 5, tag);
        put_u32(rx + 7, take);
        if (take > 0U) {
            memcpy(rx + 11, in->data + off, take);
        }
        *rx_len_out = 11U + take;
        return true;
    }
    case MICROS_P9_TWRITE: {
        uint32_t fid = get_u32(tx + 7);
        uint64_t off = get_u64(tx + 11);
        uint32_t cnt = get_u32(tx + 19);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL || !f->opened || off + cnt > MOCK_P9_MAX_DATA) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOSPC);
            return true;
        }
        struct mock_p9_inode *in = &srv->inodes[f->inode];
        memcpy(in->data + off, tx + 23, cnt);
        if (off + cnt > in->size) {
            in->size = (size_t)(off + cnt);
        }
        put_u32(rx, 11U);
        rx[4] = MICROS_P9_RWRITE;
        put_u16(rx + 5, tag);
        put_u32(rx + 7, cnt);
        *rx_len_out = 11U;
        return true;
    }
    case MICROS_P9_TREADDIR: {
        uint32_t fid = get_u32(tx + 7);
        uint64_t off = get_u64(tx + 11);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL || !f->opened) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_EBADF);
            return true;
        }
        uint32_t dpos = 0U;
        uint8_t *out = rx + 11U;
        /* Emit entries with large non-sequential host-like d_off cookies */
        uint64_t cookie = 0x10000000ULL;
        for (int i = 1; i < MOCK_P9_MAX_NODES; ++i) {
            if (!srv->inodes[i].used || srv->inodes[i].parent != f->inode) {
                continue;
            }
            cookie += 0x12345U;
            if (cookie <= off) {
                continue;
            }
            uint16_t nlen = (uint16_t)strlen(srv->inodes[i].name);
            put_qid(out + dpos, &srv->inodes[i]);
            put_u64(out + dpos + 13U, cookie);
            out[dpos + 21U] = srv->inodes[i].qid_type == MICROS_P9_QTDIR
                ? MICROS_P9_DT_DIR
                : (srv->inodes[i].qid_type == MICROS_P9_QTSYMLINK
                   ? MICROS_P9_DT_LNK : MICROS_P9_DT_REG);
            put_u16(out + dpos + 22U, nlen);
            memcpy(out + dpos + 24U, srv->inodes[i].name, nlen);
            dpos += 24U + nlen;
        }
        put_u32(rx, 11U + dpos);
        rx[4] = MICROS_P9_RREADDIR;
        put_u16(rx + 5, tag);
        put_u32(rx + 7, dpos);
        *rx_len_out = 11U + dpos;
        return true;
    }
    case MICROS_P9_TSETATTR: {
        uint32_t fid = get_u32(tx + 7);
        uint32_t valid = get_u32(tx + 11);
        uint32_t mode = get_u32(tx + 15);
        uint64_t size = get_u64(tx + 27);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f == NULL) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOENT);
            return true;
        }
        if (srv->fail_setattr_ecode != 0U) {
            *rx_len_out = emit_rlerror(rx, tag, srv->fail_setattr_ecode);
            return true;
        }
        struct mock_p9_inode *in = &srv->inodes[f->inode];
        if ((valid & MICROS_P9_SETATTR_MODE) != 0U) {
            in->mode = (in->mode & 0170000U) | (mode & 07777U);
        }
        if ((valid & MICROS_P9_SETATTR_SIZE) != 0U) {
            if (size < in->size) {
                memset(in->data + size, 0, in->size - (size_t)size);
            }
            in->size = (size_t)size;
        }
        put_u32(rx, 7U);
        rx[4] = MICROS_P9_RSETATTR;
        put_u16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    case MICROS_P9_TRENAMEAT: {
        uint32_t old_dfid = get_u32(tx + 7);
        uint16_t olen = get_u16(tx + 11);
        const uint8_t *oname = tx + 13;
        uint32_t new_dfid = get_u32(tx + 13 + olen);
        uint16_t nlen = get_u16(tx + 17 + olen);
        const uint8_t *nname = tx + 19 + olen;
        struct mock_p9_fid *of = mock_find_fid(srv, old_dfid);
        struct mock_p9_fid *nf = mock_find_fid(srv, new_dfid);
        if (of == NULL || nf == NULL) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOENT);
            return true;
        }
        int child = mock_find_child(srv, of->inode, oname, olen);
        if (child < 0) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOENT);
            return true;
        }
        srv->inodes[child].parent = nf->inode;
        memcpy(srv->inodes[child].name, nname, nlen);
        srv->inodes[child].name[nlen] = '\0';
        put_u32(rx, 7U);
        rx[4] = MICROS_P9_RRENAMEAT;
        put_u16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    case MICROS_P9_TUNLINKAT: {
        uint32_t dfid = get_u32(tx + 7);
        uint16_t nlen = get_u16(tx + 11);
        const uint8_t *name = tx + 13;
        struct mock_p9_fid *f = mock_find_fid(srv, dfid);
        if (f == NULL) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOENT);
            return true;
        }
        int child = mock_find_child(srv, f->inode, name, nlen);
        if (child < 0) {
            *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_ENOENT);
            return true;
        }
        srv->inodes[child].used = false;
        put_u32(rx, 7U);
        rx[4] = MICROS_P9_RUNLINKAT;
        put_u16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    case MICROS_P9_TSTATFS: {
        memset(rx, 0, 67U);
        put_u32(rx, 67U);
        rx[4] = MICROS_P9_RSTATFS;
        put_u16(rx + 5, tag);
        put_u32(rx + 7, 0x01021997U);
        put_u32(rx + 11, 4096U);
        put_u64(rx + 15, 8192U);
        put_u64(rx + 23, srv->bogus_statfs ? 99999U : 4096U);
        put_u64(rx + 31, srv->bogus_statfs ? 99999U : 4096U);
        put_u64(rx + 39, 1024U);
        put_u64(rx + 47, srv->bogus_statfs ? 5000U : 900U);
        put_u64(rx + 55, 0x99U);
        put_u32(rx + 63, 255U);
        *rx_len_out = 67U;
        return true;
    }
    case MICROS_P9_TFSYNC: {
        ++srv->fsync_calls;
        put_u32(rx, 7U);
        rx[4] = MICROS_P9_RFSYNC;
        put_u16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    case MICROS_P9_TCLUNK: {
        uint32_t fid = get_u32(tx + 7);
        struct mock_p9_fid *f = mock_find_fid(srv, fid);
        if (f != NULL) {
            f->used = false;
            --srv->active_fids;
        }
        put_u32(rx, 7U);
        rx[4] = MICROS_P9_RCLUNK;
        put_u16(rx + 5, tag);
        *rx_len_out = 7U;
        return true;
    }
    default:
        *rx_len_out = emit_rlerror(rx, tag, MICROS_P9_EOPNOTSUPP);
        return true;
    }
}

/* ---------- Test harness ---------- */
struct harness {
    struct vfs_core_test_context vfs;
    struct micros_vfs_io io;
    struct micros_platform_snapshot snap;
    struct mock_p9_server p9;
    bool hw_rng_online;
    uint32_t hw_rng_calls;
    uint8_t hw_rng_seq;
};

static struct harness *g_h;

static bool h_query_platform(void *ctx, struct micros_platform_snapshot *out)
{
    (void)ctx;
    *out = g_h->snap;
    return true;
}

static bool h_read_hw_entropy(void *ctx, uint8_t *buf, size_t len)
{
    (void)ctx;
    ++g_h->hw_rng_calls;
    if (!g_h->hw_rng_online) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        buf[i] = (uint8_t)(0xA5U ^ (g_h->hw_rng_seq++));
    }
    g_h->snap.rng_bytes_generated += len;
    return true;
}

static bool h_p9_info(void *ctx, uint32_t device_index, struct micros_p9_device_info *out)
{
    (void)ctx;
    if (device_index != 0U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->version = MICROS_PLATFORM_CONTROL_VERSION;
    out->device_index = 0U;
    out->slot_index = 6U;
    out->irq_source = 7U;
    out->mmio_base = 0x10007000U;
    out->max_message_size = 4096U;
    out->tag_len = (uint32_t)strlen(g_h->p9.tag);
    strcpy(out->tag, g_h->p9.tag);
    return true;
}

static bool h_p9_transact(
    void *ctx, uint32_t device_index,
    const uint8_t *tx, uint32_t tx_len,
    uint8_t *rx, uint32_t rx_cap, uint32_t *rx_len_out
)
{
    (void)ctx;
    if (device_index != 0U) {
        return false;
    }
    return mock_p9_transact(&g_h->p9, tx, tx_len, rx, rx_cap, rx_len_out);
}

static bool init_h(struct harness *h, bool rng_online)
{
    memset(h, 0, sizeof(*h));
    g_h = h;
    CHECK(vfs_core_test_initialize_full(&h->vfs));
    h->io = h->vfs.fixture.io;
    h->io.query_platform_info = h_query_platform;
    h->io.read_hw_entropy = h_read_hw_entropy;
    h->io.p9_info = h_p9_info;
    h->io.p9_transact = h_p9_transact;
    h->hw_rng_online = rng_online;

    h->snap.version = MICROS_PLATFORM_SNAPSHOT_VERSION;
    h->snap.size = sizeof(h->snap);
    h->snap.flags = MICROS_PLATFORM_SNAPSHOT_FLAG_FROM_FDT
        | MICROS_PLATFORM_SNAPSHOT_FLAG_RTC_PRESENT
        | (rng_online ? MICROS_PLATFORM_SNAPSHOT_FLAG_RNG_PRESENT : 0U);
    h->snap.online_harts = 4U;
    h->snap.boot_hart_id = 0U;
    h->snap.timebase_hz = 10000000U;
    strcpy(h->snap.model, "riscv-virtio,qemu");
    strcpy(h->snap.compatible, "riscv-virtio");
    h->snap.sv39_cpu_count = 4U;
    for (size_t i = 0; i < 4U; ++i) {
        h->snap.sv39_hart_ids[i] = i;
    }
    h->snap.uart_kind = MICROS_UART_KIND_NS16550A;
    h->snap.uart_page_base = 0x10000000U;
    h->snap.uart_mapped_length = 0x1000U;
    h->snap.uart_irq_source = 10U;
    h->snap.uart_reg_io_width = 1U;
    h->snap.plic_base = 0x0c000000U;
    h->snap.plic_size = 0x00600000U;
    h->snap.plic_context = 1U;
    h->snap.plic_source_count = 96U;
    h->snap.rtc_base = 0x00101000U;
    h->snap.rtc_size = 0x1000U;
    h->snap.rtc_irq_source = 11U;
    h->snap.rng_slot_index = 7U;
    h->snap.rng_mmio_base = 0x10008000U;
    h->snap.rng_irq_source = 8U;
    h->snap.p9_device_count = 1U;
    h->snap.fdt_ram_bytes = UINT64_C(2) * 1024 * 1024 * 1024;
    h->snap.managed_ram_bytes = UINT64_C(1) * 1024 * 1024 * 1024;
    h->snap.clamped_ram_bytes = UINT64_C(1) * 1024 * 1024 * 1024;
    h->snap.virtio_slot_count = 2U;
    h->snap.virtio_slots[0].base = 0x10007000U;
    h->snap.virtio_slots[0].irq_source = 7U;
    h->snap.virtio_slots[0].version = 2U;
    h->snap.virtio_slots[0].device_id = 9U;
    h->snap.virtio_slots[0].tag_len = 9U;
    strcpy(h->snap.virtio_slots[0].tag, "hostshare");
    h->snap.virtio_slots[1].base = 0x10008000U;
    h->snap.virtio_slots[1].irq_source = 8U;
    h->snap.virtio_slots[1].version = 2U;
    h->snap.virtio_slots[1].device_id = 4U;

    mock_p9_init(&h->p9, "hostshare");
    return true;
}

static bool vfs_call(struct harness *h, const struct micros_vfs_request *req, struct micros_vfs_result_action *act)
{
    return micros_vfs_handle_request(&h->vfs.state, req, &h->io, act) == MICROS_VFS_CORE_OK;
}

static bool path_op(
    struct harness *h, uint32_t msg_type, const char *path, uint32_t flags, uint32_t mode,
    struct micros_vfs_result_action *act
)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, msg_type);
    micros_endpoint_t ep = h->vfs.application_endpoint;
    size_t plen = strlen(path) + 1U;
    micros_grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, ep, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)path, plen
    );
    CHECK(g != MICROS_GRANT_NONE);
    req.grant = g;
    req.path_length = (uint32_t)plen;
    req.open_flags = flags;
    req.mode = mode;
    CHECK(vfs_call(h, &req, act));
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return true;
}

static bool read_all(struct harness *h, uint32_t fd, uint8_t *out, size_t cap, size_t *got_out)
{
    size_t total = 0U;
    while (total < cap) {
        struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_READ);
        struct micros_vfs_result_action act;
        size_t want = cap - total > 256U ? 256U : cap - total;
        uint8_t tmp[256] = {0};
        micros_grant_t g = vfs_test_fixture_add_application_grant(
            &h->vfs.fixture, h->vfs.application_endpoint, MICROS_GRANT_PERMISSION_WRITE, tmp, want
        );
        CHECK(g != MICROS_GRANT_NONE);
        req.descriptor = fd;
        req.grant = g;
        req.count = (uint32_t)want;
        CHECK(vfs_call(h, &req, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK);
        if (act.transferred_count > 0U) {
            uint8_t *gbytes = vfs_test_fixture_application_bytes(&h->vfs.fixture, g);

            CHECK(gbytes != NULL);
            memcpy(out + total, gbytes, (size_t)act.transferred_count);
            total += (size_t)act.transferred_count;
        }
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
        if (act.transferred_count == 0U) {
            break;
        }
    }
    *got_out = total;
    return true;
}

static bool close_fd(struct harness *h, uint32_t fd)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    struct micros_vfs_result_action act;

    req.descriptor = fd;
    CHECK(vfs_call(h, &req, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    return true;
}

static bool mount_9p(struct harness *h, const char *tag, const char *target, uint32_t flags, const char *opts)
{
    struct micros_vfs_mount_wire wire;
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_MOUNT);
    struct micros_vfs_result_action act;

    memset(&wire, 0, sizeof(wire));
    wire.flags = flags;
    strcpy(wire.fstype, "9p");
    wire.fstype_len = 2U;
    strcpy(wire.source, tag);
    wire.source_len = (uint32_t)strlen(tag);
    strcpy(wire.target, target);
    wire.target_len = (uint32_t)strlen(target);
    if (opts != NULL && opts[0] != '\0') {
        strcpy(wire.options, opts);
        wire.options_len = (uint32_t)strlen(opts);
    }
    micros_grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, h->vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
        (const uint8_t *)&wire, sizeof(wire)
    );
    CHECK(g != MICROS_GRANT_NONE);
    req.grant = g;
    req.path_length = sizeof(wire);
    CHECK(vfs_call(h, &req, &act));
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return act.result == MICROS_VFS_RESULT_OK;
}

static bool test_proc_platform_and_hw_urandom(void)
{
    static struct harness h;
    struct micros_vfs_result_action act;
    char text[2048];
    size_t n = 0U;

    CHECK(init_h(&h, true));

    /* Read /dev/urandom -> must pull hardware entropy on seed */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/dev/urandom", MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    uint8_t r1[32], r2[32];
    size_t rn = 0U;
    CHECK(read_all(&h, act.descriptor, r1, sizeof(r1), &rn) && rn == 32U);
    CHECK(read_all(&h, act.descriptor, r2, sizeof(r2), &rn) && rn == 32U);
    CHECK(close_fd(&h, act.descriptor));
    CHECK(memcmp(r1, r2, sizeof(r1)) != 0);
    CHECK(h.vfs.state.csprng_hw_seeded);
    CHECK(h.hw_rng_calls >= 1U);
    CHECK(h.snap.rng_bytes_generated >= 32U);

    /* Read /proc/platform -> verify state stays valid while FD is open + fields */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/proc/platform", MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    memset(text, 0, sizeof(text));
    CHECK(read_all(&h, act.descriptor, (uint8_t *)text, sizeof(text) - 1U, &n));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(strstr(text, "riscv-virtio,qemu") != NULL);
    CHECK(strstr(text, "ns16550a") != NULL);
    CHECK(strstr(text, "virtio-rng") != NULL);
    CHECK(strstr(text, "tag=hostshare") != NULL);
    CHECK(strstr(text, "timebase_hz\t: 10000000") != NULL);
    CHECK(strstr(text, "ram_fdt_bytes\t: 2147483648") != NULL);
    CHECK(strstr(text, "ram_managed_bytes\t: 1073741824") != NULL);
    CHECK(strstr(text, "ram_clamped_bytes\t: 1073741824") != NULL);

    /* Fallback without hardware RNG (sifive_u case): serves /dev/urandom cleanly
     * with at most 1 initial probe syscall across multi-chunk reads (no syscall storm). */
    CHECK(init_h(&h, false));
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/dev/urandom", MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    uint8_t big_rand[1024];
    CHECK(read_all(&h, act.descriptor, big_rand, sizeof(big_rand), &rn) && rn == sizeof(big_rand));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(!h.vfs.state.csprng_hw_seeded);
    CHECK(h.hw_rng_calls == 1U);
    return true;
}

static bool test_9p_mount_lifecycle(void)
{
    static struct harness h;
    struct micros_vfs_result_action act;

    CHECK(init_h(&h, true));
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mnt", 0U, 0755U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);

    /* Non-existent tag fails cleanly */
    CHECK(!mount_9p(&h, "nosuchtag", "/mnt", 0U, NULL));

    /* Mount with Linux-standard options */
    CHECK(mount_9p(&h, "hostshare", "/mnt", 0U, "trans=virtio,version=9p2000.L"));
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);

    /* Verify /proc/mounts shows 9p */
    char mounts[1024] = {0};
    size_t mn = 0U;
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/proc/mounts", MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    CHECK(read_all(&h, act.descriptor, (uint8_t *)mounts, sizeof(mounts) - 1U, &mn));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(strstr(mounts, "hostshare /mnt 9p rw") != NULL);

    /* Read host-authored file */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mnt/greeting.txt", MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    char gbuf[64] = {0};
    size_t gn = 0U;
    CHECK(read_all(&h, act.descriptor, (uint8_t *)gbuf, sizeof(gbuf) - 1U, &gn));
    CHECK(close_fd(&h, act.descriptor));
    CHECK(gn == 16U && strcmp(gbuf, "hello-from-host\n") == 0);

    /* Create & write guest file + fsync + read back */
    CHECK(path_op(
        &h, MICROS_VFS_MESSAGE_OPEN, "/mnt/guest.txt",
        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CREATE, 0644U, &act
    ));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    uint32_t wfd = act.descriptor;
    {
        const char *msg = "written-by-micros\n";
        struct micros_vfs_request wreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_WRITE);
        micros_grant_t wg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)msg, strlen(msg)
        );
        CHECK(wg != MICROS_GRANT_NONE);
        wreq.descriptor = wfd;
        wreq.grant = wg;
        wreq.count = (uint32_t)strlen(msg);
        CHECK(vfs_call(&h, &wreq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count == strlen(msg));
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, wg));

        struct micros_vfs_request freq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_FSYNC);
        freq.descriptor = wfd;
        CHECK(vfs_call(&h, &freq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK && h.p9.fsync_calls >= 1U);
    }
    CHECK(close_fd(&h, wfd));

    /* Verify mock host server actually received guest.txt */
    int gi = mock_find_child(&h.p9, 0, (const uint8_t *)"guest.txt", 9U);
    CHECK(gi > 0 && h.p9.inodes[gi].size == 18U
          && memcmp(h.p9.inodes[gi].data, "written-by-micros\n", 18U) == 0);

    /* Mkdir + getdents + unlink + rmdir + umount */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mnt/sub", 0U, 0755U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);

    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mnt", MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    uint32_t dfd = act.descriptor;
    {
        uint8_t dbuf[1024] = {0};
        struct micros_vfs_request dreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_GETDENTS);
        micros_grant_t dg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint, MICROS_GRANT_PERMISSION_WRITE, dbuf, sizeof(dbuf)
        );
        CHECK(dg != MICROS_GRANT_NONE);
        dreq.descriptor = dfd;
        dreq.grant = dg;
        dreq.flags = MICROS_VFS_GETDENTS_POSIX;
        dreq.count = sizeof(dbuf);
        CHECK(vfs_call(&h, &dreq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count > 0U);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, dg));
    }
    CHECK(close_fd(&h, dfd));

    /* Symlink + readlink */
    {
        struct micros_vfs_request sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SYMLINK);
        const char *tgt = "greeting.txt";
        const char *lnk = "/mnt/link1";
        uint8_t sbuf[64] = {0};
        size_t tlen = strlen(tgt) + 1U;
        size_t llen = strlen(lnk) + 1U;
        memcpy(sbuf, tgt, tlen);
        memcpy(sbuf + tlen, lnk, llen);
        micros_grant_t sg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
            sbuf, tlen + llen
        );
        CHECK(sg != MICROS_GRANT_NONE);
        sreq.grant = sg;
        sreq.path_length = (uint32_t)tlen;
        sreq.count = (uint32_t)llen;
        CHECK(vfs_call(&h, &sreq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, sg));
    }

    /* Chmod + Truncate */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_CHMOD, "/mnt/guest.txt", 0U, 0600U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    {
        struct micros_vfs_request treq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_TRUNCATE);
        const char *p = "/mnt/guest.txt";
        micros_grant_t tg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)p, strlen(p) + 1U
        );
        CHECK(tg != MICROS_GRANT_NONE);
        treq.grant = tg;
        treq.path_length = (uint32_t)(strlen(p) + 1U);
        treq.seek_offset = 7;
        CHECK(vfs_call(&h, &treq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, tg));
        CHECK(h.p9.inodes[gi].size == 7U && (h.p9.inodes[gi].mode & 0777U) == 0600U);
    }

    /* Rename */
    {
        struct micros_vfs_request rreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_RENAME);
        const char *oldp = "/mnt/guest.txt";
        const char *newp = "/mnt/renamed.txt";
        uint8_t rbuf[64] = {0};
        size_t olen = strlen(oldp) + 1U;
        size_t nlen = strlen(newp) + 1U;
        memcpy(rbuf, oldp, olen);
        memcpy(rbuf + olen, newp, nlen);
        micros_grant_t rg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
            rbuf, olen + nlen
        );
        CHECK(rg != MICROS_GRANT_NONE);
        rreq.grant = rg;
        rreq.path_length = (uint32_t)olen;
        rreq.count = (uint32_t)nlen;
        CHECK(vfs_call(&h, &rreq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, rg));
    }

    /* Remount read-only -> write must fail with READ_ONLY */
    CHECK(mount_9p(&h, "hostshare", "/mnt", MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY, NULL));
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mnt/deny", 0U, 0755U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_READ_ONLY);

    /* Remount rw -> unlink + rmdir succeed */
    CHECK(mount_9p(&h, "hostshare", "/mnt", MICROS_VFS_MOUNT_REMOUNT, NULL));
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UNLINK, "/mnt/link1", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UNLINK, "/mnt/renamed.txt", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_RMDIR, "/mnt/sub", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);

    /* Unmount -> MUST clunk EVERY FID cleanly (active_fids == 0)! */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UMOUNT, "/mnt", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    CHECK(h.p9.active_fids == 0U);
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool test_9p_review_regressions(void)
{
    static struct harness h;
    struct micros_vfs_result_action act;

    CHECK(init_h(&h, true));
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKDIR, "/mnt", 0U, 0755U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    CHECK(mount_9p(&h, "hostshare", "/mnt", 0U, NULL));

    /* (a) mkfifo on 9P returns NOT_SUPPORTED cleanly (no VFS invariant error) */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_MKFIFO, "/mnt/fifo1", 0U, 0644U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);

    /* (b) Host char device node lookup returns NOT_SUPPORTED cleanly */
    int cidx = mock_alloc_inode(&h.p9);
    CHECK(cidx > 0);
    h.p9.inodes[cidx].qid_type = MICROS_P9_QTFILE;
    h.p9.inodes[cidx].mode = 0020666U; /* S_IFCHR */
    h.p9.inodes[cidx].nlink = 1U;
    h.p9.inodes[cidx].parent = 0;
    strcpy(h.p9.inodes[cidx].name, "chrdev");
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/mnt/chrdev", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_NOT_SUPPORTED);

    /* (c) Oversized (>255 B) host symlink returns RANGE cleanly; FIFO with st_size!=0 zeroes size */
    int sidx = mock_alloc_inode(&h.p9);
    CHECK(sidx > 0);
    h.p9.inodes[sidx].qid_type = MICROS_P9_QTSYMLINK;
    h.p9.inodes[sidx].mode = 0120777U;
    h.p9.inodes[sidx].nlink = 1U;
    h.p9.inodes[sidx].parent = 0;
    h.p9.inodes[sidx].size = 300U;
    strcpy(h.p9.inodes[sidx].name, "bigsym");
    {
        struct micros_vfs_request lsreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_STAT);
        const char *sp = "/mnt/bigsym";
        micros_grant_t lsg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)sp, strlen(sp) + 1U
        );
        CHECK(lsg != MICROS_GRANT_NONE);
        lsreq.grant = lsg;
        lsreq.path_length = (uint32_t)(strlen(sp) + 1U);
        lsreq.flags = MICROS_VFS_STAT_NOFOLLOW;
        CHECK(vfs_call(&h, &lsreq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_RANGE);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, lsg));
    }

    int fidx = mock_alloc_inode(&h.p9);
    CHECK(fidx > 0);
    h.p9.inodes[fidx].qid_type = MICROS_P9_QTFILE;
    h.p9.inodes[fidx].mode = 0010644U; /* S_IFIFO */
    h.p9.inodes[fidx].nlink = 1U;
    h.p9.inodes[fidx].parent = 0;
    h.p9.inodes[fidx].size = 123U;
    strcpy(h.p9.inodes[fidx].name, "hostfifo");
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_STAT, "/mnt/hostfifo", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 0U);

    /* (d) Rstatfs with bfree > blocks & ffree > files is clamped cleanly */
    h.p9.bogus_statfs = true;
    {
        struct micros_vfs_statvfs sv;
        struct micros_vfs_request sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_STATVFS);
        const char *mp = "/mnt";
        uint8_t sbuf[sizeof(sv) + 16] = {0};
        memcpy(sbuf, mp, 5U);
        micros_grant_t sg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, sbuf, sizeof(sbuf)
        );
        CHECK(sg != MICROS_GRANT_NONE);
        sreq.grant = sg;
        sreq.path_length = 5U;
        sreq.count = sizeof(sv);
        CHECK(vfs_call(&h, &sreq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, sg));
    }
    h.p9.bogus_statfs = false;

    /* (e) Host EACCES on Tlopen (read) and Tsetattr (chmod) return ACCESS cleanly */
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_OPEN, "/mnt/greeting.txt", MICROS_VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    uint32_t gfd = act.descriptor;

    h.p9.fail_lopen_ecode = MICROS_P9_EACCES;
    {
        struct micros_vfs_request rreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_READ);
        uint8_t rbuf[16] = {0};
        micros_grant_t rg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint, MICROS_GRANT_PERMISSION_WRITE, rbuf, sizeof(rbuf)
        );
        CHECK(rg != MICROS_GRANT_NONE);
        rreq.descriptor = gfd;
        rreq.grant = rg;
        rreq.count = 16U;
        CHECK(vfs_call(&h, &rreq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_ACCESS);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, rg));
    }
    h.p9.fail_lopen_ecode = 0U;

    h.p9.fail_setattr_ecode = MICROS_P9_EPERM;
    CHECK(path_op(&h, MICROS_VFS_MESSAGE_CHMOD, "/mnt/greeting.txt", 0U, 0600U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_PERM);
    h.p9.fail_setattr_ecode = 0U;

    /* (f) Short Tread chunking (max_read_chunk = 5) + external host shrink + fstat sync */
    h.p9.max_read_chunk = 5U;
    uint8_t srbuf[32] = {0};
    size_t srn = 0U;
    CHECK(read_all(&h, gfd, srbuf, 16U, &srn) && srn == 16U
          && memcmp(srbuf, "hello-from-host\n", 16U) == 0);
    h.p9.max_read_chunk = 0U;

    /* Externally truncate greeting.txt on host from 16 -> 5 bytes while gfd is open */
    h.p9.inodes[1].size = 5U;
    {
        struct micros_vfs_stat_info si = {0};
        struct micros_vfs_request fsreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_FSTAT);
        micros_grant_t fsg = vfs_test_fixture_add_application_grant(
            &h.vfs.fixture, h.vfs.application_endpoint, MICROS_GRANT_PERMISSION_WRITE,
            (const uint8_t *)&si, sizeof(si)
        );
        CHECK(fsg != MICROS_GRANT_NONE);
        fsreq.descriptor = gfd;
        fsreq.grant = fsg;
        fsreq.count = sizeof(si);
        CHECK(vfs_call(&h, &fsreq, &act));
        CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 5U);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, fsg));
    }
    /* Now shrink externally again (5 -> 2) WITHOUT fstat and read from offset 0 -> EOF-shortened cleanly! */
    h.p9.inodes[1].size = 2U;
    {
        struct micros_vfs_request lreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_LSEEK);
        lreq.descriptor = gfd;
        lreq.command = MICROS_VFS_SEEK_SET;
        lreq.seek_offset = 0;
        CHECK(vfs_call(&h, &lreq, &act) && act.result == MICROS_VFS_RESULT_OK);

        memset(srbuf, 0, sizeof(srbuf));
        CHECK(read_all(&h, gfd, srbuf, 5U, &srn) && srn == 2U && memcmp(srbuf, "he", 2U) == 0);
    }
    CHECK(close_fd(&h, gfd));

    /* (g) Node-table exhaustion during CREATE preflights NO_SPACE without issuing Tlcreate */
    struct micros_vfs_9p_vol *vol = &h.vfs.state.p9_vols[0];
    for (size_t i = 1U; i < MICROS_VFS_9P_NODE_CAPACITY; ++i) {
        if (vol->nodes[i].in_use == 0U) {
            vol->nodes[i].in_use = 1U;
            vol->nodes[i].generation = 999U;
            vol->nodes[i].refcount = 1U;
        }
    }
    uint32_t before_lcreate = h.p9.lcreate_calls;
    CHECK(path_op(
        &h, MICROS_VFS_MESSAGE_OPEN, "/mnt/no_orphan.txt",
        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act
    ));
    CHECK(act.result == MICROS_VFS_RESULT_NO_SPACE);
    CHECK(h.p9.lcreate_calls == before_lcreate);
    CHECK(mock_find_child(&h.p9, 0, (const uint8_t *)"no_orphan.txt", 13U) < 0);
    for (size_t i = 1U; i < MICROS_VFS_9P_NODE_CAPACITY; ++i) {
        if (vol->nodes[i].generation == 999U) {
            memset(&vol->nodes[i], 0, sizeof(vol->nodes[i]));
        }
    }

    CHECK(path_op(&h, MICROS_VFS_MESSAGE_UMOUNT, "/mnt", 0U, 0U, &act));
    CHECK(act.result == MICROS_VFS_RESULT_OK && h.p9.active_fids == 0U);
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    return true;
}

int main(void)
{
    if (!test_proc_platform_and_hw_urandom()) {
        return 1;
    }
    if (!test_9p_mount_lifecycle()) {
        return 1;
    }
    if (!test_9p_review_regressions()) {
        return 1;
    }
    printf("vfs-9p-platform: all tests passed\n");
    return 0;
}
