#include "servers/vfs/vfs_internal.h"

#include "micros/p9_wire.h"

enum {
    VFS_9P_IO_NONE = 0,
    VFS_9P_IO_READ = 1,
    VFS_9P_IO_WRITE = 2,
    VFS_9P_IO_RDWR = 3,
    VFS_9P_IO_DIR = 4,
};

#define VFS_9P_FILE_SIZE_MAX UINT64_C(0x40000000)
#define VFS_9P_NS_PER_SEC UINT64_C(1000000000)

enum {
    /* > 8192 bytes satisfies QEMU 9p msize recommendation without degraded-perf warning. */
    VFS_9P_BUF_SIZE = MICROS_P9_MAX_MESSAGE_SIZE,
};

/* Shared static 9P wire buffers keep VFS's 4 KiB service stack bounded.
 * VFS is single-threaded and non-reentrant. */
static uint8_t p9_tx_buf[VFS_9P_BUF_SIZE];
static uint8_t p9_rx_buf[VFS_9P_BUF_SIZE];

static bool p9_str_eq(const char *a, const char *b)
{
    size_t i = 0U;

    if (a == NULL || b == NULL) {
        return false;
    }
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return false;
        }
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static bool p9_bytes_eq_lit(const uint8_t *buf, uint16_t len, const char *lit)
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

static void p9_copy_str(char *dst, size_t cap, const char *src)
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

static void p9_store_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void p9_store_u64(uint8_t *p, uint64_t v)
{
    p9_store_u32(p, (uint32_t)(v & UINT32_C(0xffffffff)));
    p9_store_u32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t p9_make_node(uint8_t mount_id, uint32_t gen, uint16_t slot_idx)
{
    return MICROS_VFS_TMPFS_NODE_TAG
        | ((uint64_t)(mount_id & 0xfU) << 48)
        | ((uint64_t)gen << 16)
        | (uint64_t)(slot_idx + 1U);
}

static uint64_t p9_make_dirent_handle(uint8_t mount_id, uint64_t qid_path)
{
    uint64_t low = qid_path & UINT64_C(0x0000ffffffffffff);

    if (low == 0U) {
        low = 1U;
    }
    return MICROS_VFS_TMPFS_NODE_TAG | ((uint64_t)(mount_id & 0xfU) << 48) | low;
}

static uint16_t p9_next_tag(struct micros_vfs_9p_vol *vol)
{
    uint16_t t = ++vol->next_tag;

    if (t == 0U || t == MICROS_P9_NOTAG) {
        vol->next_tag = 1U;
        t = 1U;
    }
    return t;
}

static uint32_t p9_next_gen(struct micros_vfs_9p_vol *vol)
{
    if (vol->generation_counter == UINT32_MAX) {
        vol->generation_counter = 1U;
    } else {
        ++vol->generation_counter;
    }
    return vol->generation_counter;
}

static bool p9_fid_in_use(const struct micros_vfs_9p_vol *vol, uint32_t fid)
{
    for (size_t i = 0U; i < MICROS_VFS_9P_NODE_CAPACITY; ++i) {
        if (vol->nodes[i].in_use != 0U
            && (vol->nodes[i].walk_fid == fid || vol->nodes[i].io_fid == fid)) {
            return true;
        }
    }
    return false;
}

static uint32_t p9_alloc_fid(struct micros_vfs_9p_vol *vol)
{
    for (uint32_t tries = 0U; tries < MICROS_VFS_9P_NODE_CAPACITY * 4U + 8U; ++tries) {
        uint32_t cand = ++vol->next_fid;

        if (cand == 0U || cand == MICROS_P9_NOFID) {
            vol->next_fid = 1U;
            cand = 1U;
        }
        if (!p9_fid_in_use(vol, cand)) {
            return cand;
        }
    }
    return MICROS_P9_NOFID;
}

static enum micros_vfs_result p9_ecode_to_vfs(uint32_t ecode)
{
    switch (ecode) {
    case MICROS_P9_EPERM: return MICROS_VFS_RESULT_PERM;
    case MICROS_P9_ENOENT: return MICROS_VFS_RESULT_NOT_FOUND;
    case MICROS_P9_EACCES: return MICROS_VFS_RESULT_ACCESS;
    case MICROS_P9_EBUSY: return MICROS_VFS_RESULT_BUSY;
    case MICROS_P9_EEXIST: return MICROS_VFS_RESULT_EXISTS;
    case MICROS_P9_EXDEV: return MICROS_VFS_RESULT_EXDEV;
    case MICROS_P9_ENODEV: return MICROS_VFS_RESULT_NO_DEVICE;
    case MICROS_P9_ENOTDIR: return MICROS_VFS_RESULT_NOT_DIRECTORY;
    case MICROS_P9_EISDIR: return MICROS_VFS_RESULT_IS_DIRECTORY;
    case MICROS_P9_EINVAL: return MICROS_VFS_RESULT_MALFORMED;
    case MICROS_P9_ENOSPC:
    case MICROS_P9_ENOMEM: return MICROS_VFS_RESULT_NO_SPACE;
    case MICROS_P9_EROFS: return MICROS_VFS_RESULT_READ_ONLY;
    case MICROS_P9_ENAMETOOLONG:
    case MICROS_P9_ERANGE: return MICROS_VFS_RESULT_RANGE;
    case MICROS_P9_ENOTEMPTY: return MICROS_VFS_RESULT_NOT_EMPTY;
    case MICROS_P9_ELOOP: return MICROS_VFS_RESULT_LOOP;
    case MICROS_P9_EOPNOTSUPP: return MICROS_VFS_RESULT_NOT_SUPPORTED;
    default: return MICROS_VFS_RESULT_IO;
    }
}

static void p9_fail_vfs(struct micros_vfs_ramfs_response *resp, enum micros_vfs_result vr)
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

static bool p9_canonicalize_mode(uint32_t host_mode, uint32_t *mode_out)
{
    uint32_t ftype = host_mode & UINT32_C(0170000);
    uint32_t perms = host_mode & MICROS_RAMFS_MODE_PERMISSIONS;

    switch (ftype) {
    case UINT32_C(0100000):
        *mode_out = MICROS_RAMFS_MODE_REGULAR | perms;
        return true;
    case UINT32_C(0040000):
        *mode_out = MICROS_RAMFS_MODE_DIRECTORY | perms;
        return true;
    case UINT32_C(0120000):
        *mode_out = MICROS_VFS_MODE_SYMLINK | perms;
        return true;
    case UINT32_C(0010000):
        *mode_out = MICROS_RAMFS_MODE_FIFO | perms;
        return true;
    case UINT32_C(0140000):
        *mode_out = MICROS_VFS_MODE_SOCK | perms;
        return true;
    default:
        return false;
    }
}

static uint32_t p9_dirent_mode(uint8_t dtype, uint8_t qid_type)
{
    switch (dtype) {
    case MICROS_P9_DT_REG: return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644);
    case MICROS_P9_DT_DIR: return MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
    case MICROS_P9_DT_LNK: return MICROS_VFS_MODE_SYMLINK | UINT32_C(0777);
    case MICROS_P9_DT_FIFO: return MICROS_RAMFS_MODE_FIFO | UINT32_C(0644);
    case MICROS_P9_DT_SOCK: return MICROS_VFS_MODE_SOCK | UINT32_C(0644);
    case MICROS_P9_DT_UNKNOWN:
        if ((qid_type & MICROS_P9_QTDIR) != 0U) {
            return MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
        }
        if ((qid_type & MICROS_P9_QTSYMLINK) != 0U) {
            return MICROS_VFS_MODE_SYMLINK | UINT32_C(0777);
        }
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644);
    default:
        return 0U;
    }
}

static uint64_t p9_timespec_to_ns(uint64_t sec, uint64_t nsec)
{
    if (sec > (UINT64_MAX - VFS_9P_NS_PER_SEC) / VFS_9P_NS_PER_SEC) {
        return UINT64_MAX;
    }
    if (nsec >= VFS_9P_NS_PER_SEC) {
        nsec = VFS_9P_NS_PER_SEC - 1U;
    }
    return sec * VFS_9P_NS_PER_SEC + nsec;
}

static bool p9_rpc(
    const struct micros_vfs_9p_vol *vol,
    const struct micros_vfs_io *io,
    uint32_t tx_len,
    uint32_t *rx_len_out
)
{
    if (
        vol == NULL
        || io == NULL
        || io->p9_transact == NULL
        || tx_len < MICROS_P9_HEADER_SIZE
        || tx_len > vol->msize
        || rx_len_out == NULL
    ) {
        return false;
    }
    return io->p9_transact(
        io->context,
        vol->device_index,
        p9_tx_buf,
        tx_len,
        p9_rx_buf,
        vol->msize,
        rx_len_out
    );
}

static void p9_clunk_fid(
    struct micros_vfs_9p_vol *vol,
    const struct micros_vfs_io *io,
    uint32_t fid
)
{
    uint16_t tag;
    uint32_t tx_len;
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;

    if (fid == 0U || fid == MICROS_P9_NOFID || io == NULL || io->p9_transact == NULL) {
        return;
    }
    tag = p9_next_tag(vol);
    tx_len = micros_p9_encode_tclunk(p9_tx_buf, vol->msize, tag, fid);
    if (tx_len != 0U && p9_rpc(vol, io, tx_len, &rx_len)) {
        (void)micros_p9_decode_empty_reply(p9_rx_buf, rx_len, MICROS_P9_RCLUNK, tag, &ecode);
    }
}

static enum micros_vfs_result p9_do_getattr(
    struct micros_vfs_9p_vol *vol,
    const struct micros_vfs_io *io,
    uint32_t fid,
    struct micros_p9_getattr *out
)
{
    uint16_t tag = p9_next_tag(vol);
    uint32_t tx_len = micros_p9_encode_tgetattr(
        p9_tx_buf, vol->msize, tag, fid, MICROS_P9_GETATTR_BASIC
    );
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    enum micros_p9_decode_status st;

    if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
        return MICROS_VFS_RESULT_IO;
    }
    st = micros_p9_decode_rgetattr(p9_rx_buf, rx_len, tag, out, &ecode);
    if (st == MICROS_P9_DECODE_RLERROR) {
        return p9_ecode_to_vfs(ecode);
    }
    return st == MICROS_P9_DECODE_OK ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_IO;
}

static enum micros_vfs_result p9_do_walk_single(
    struct micros_vfs_9p_vol *vol,
    const struct micros_vfs_io *io,
    uint32_t fid,
    uint32_t newfid,
    const uint8_t *name,
    uint16_t name_len,
    struct micros_p9_qid *qid_out
)
{
    uint16_t tag = p9_next_tag(vol);
    struct micros_p9_str_slice slice = { .data = name, .len = name_len };
    uint16_t nwname = name_len == 0U ? 0U : 1U;
    uint32_t tx_len = micros_p9_encode_twalk(
        p9_tx_buf, vol->msize, tag, fid, newfid, nwname != 0U ? &slice : NULL, nwname
    );
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    struct micros_p9_qid qid;
    uint16_t nwqid = 0U;
    enum micros_p9_decode_status st;

    if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
        return MICROS_VFS_RESULT_IO;
    }
    st = micros_p9_decode_rwalk(p9_rx_buf, rx_len, tag, &qid, 1U, &nwqid, &ecode);
    if (st == MICROS_P9_DECODE_RLERROR) {
        return p9_ecode_to_vfs(ecode);
    }
    if (st != MICROS_P9_DECODE_OK) {
        return MICROS_VFS_RESULT_IO;
    }
    if (nwqid != nwname) {
        return MICROS_VFS_RESULT_NOT_FOUND;
    }
    if (qid_out != NULL && nwqid == 1U) {
        *qid_out = qid;
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result p9_do_lopen(
    struct micros_vfs_9p_vol *vol,
    const struct micros_vfs_io *io,
    uint32_t fid,
    uint32_t flags,
    uint32_t *iounit_out
)
{
    uint16_t tag = p9_next_tag(vol);
    uint32_t tx_len = micros_p9_encode_tlopen(p9_tx_buf, vol->msize, tag, fid, flags);
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    struct micros_p9_qid qid;
    enum micros_p9_decode_status st;

    if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
        return MICROS_VFS_RESULT_IO;
    }
    st = micros_p9_decode_rlopen_or_lcreate(
        p9_rx_buf, rx_len, MICROS_P9_RLOPEN, tag, &qid, iounit_out, &ecode
    );
    if (st == MICROS_P9_DECODE_RLERROR) {
        return p9_ecode_to_vfs(ecode);
    }
    return st == MICROS_P9_DECODE_OK ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_IO;
}

static enum micros_vfs_result p9_ensure_io_fid(
    struct micros_vfs_9p_vol *vol,
    const struct micros_vfs_io *io,
    struct micros_vfs_9p_node *node,
    uint8_t want_mode
)
{
    uint32_t open_flags;
    uint8_t granted_mode = want_mode;
    uint32_t new_fid;
    uint32_t iounit = 0U;
    enum micros_vfs_result r;

    if (node->io_fid != 0U) {
        if (
            node->io_mode == want_mode
            || (node->io_mode == VFS_9P_IO_RDWR
                && (want_mode == VFS_9P_IO_READ || want_mode == VFS_9P_IO_WRITE))
        ) {
            return MICROS_VFS_RESULT_OK;
        }
        p9_clunk_fid(vol, io, node->io_fid);
        node->io_fid = 0U;
        node->io_mode = VFS_9P_IO_NONE;
        node->iounit = 0U;
    }

    new_fid = p9_alloc_fid(vol);
    if (new_fid == MICROS_P9_NOFID) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    r = p9_do_walk_single(vol, io, node->walk_fid, new_fid, NULL, 0U, NULL);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (want_mode == VFS_9P_IO_DIR) {
        open_flags = MICROS_P9_O_RDONLY | MICROS_P9_O_DIRECTORY;
    } else if (want_mode == VFS_9P_IO_READ) {
        open_flags = MICROS_P9_O_RDONLY;
    } else {
        open_flags = MICROS_P9_O_RDWR;
        granted_mode = VFS_9P_IO_RDWR;
    }

    r = p9_do_lopen(vol, io, new_fid, open_flags, &iounit);
    if (r == MICROS_VFS_RESULT_ACCESS && want_mode == VFS_9P_IO_WRITE) {
        /* Host file may be write-only (e.g. 0200): retry with O_WRONLY on a fresh clone. */
        p9_clunk_fid(vol, io, new_fid);
        new_fid = p9_alloc_fid(vol);
        if (new_fid == MICROS_P9_NOFID) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        r = p9_do_walk_single(vol, io, node->walk_fid, new_fid, NULL, 0U, NULL);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        granted_mode = VFS_9P_IO_WRITE;
        r = p9_do_lopen(vol, io, new_fid, MICROS_P9_O_WRONLY, &iounit);
    }
    if (r != MICROS_VFS_RESULT_OK) {
        p9_clunk_fid(vol, io, new_fid);
        return r;
    }
    node->io_fid = new_fid;
    node->io_mode = granted_mode;
    node->iounit = iounit;
    return MICROS_VFS_RESULT_OK;
}

static struct micros_vfs_9p_vol *p9_vol_for_node(
    struct micros_vfs_state *state,
    uint64_t node
)
{
    uint8_t mid;
    uint8_t vslot;

    if (state == NULL || !vfs_node_is_tmpfs(node)) {
        return NULL;
    }
    mid = vfs_tmpfs_node_mount_id(node);
    if (mid == 0U || mid >= MICROS_VFS_MOUNT_CAPACITY
        || state->mounts[mid].kind != MICROS_VFS_MOUNT_KIND_9P) {
        return NULL;
    }
    vslot = state->mounts[mid].tmpfs_slot;
    if (vslot >= MICROS_VFS_9P_CAPACITY
        || state->p9_vols[vslot].in_use == 0U
        || state->p9_vols[vslot].mount_id != mid) {
        return NULL;
    }
    return &state->p9_vols[vslot];
}

static struct micros_vfs_9p_node *p9_resolve_node(
    struct micros_vfs_state *state,
    uint64_t node,
    struct micros_vfs_9p_vol **vol_out,
    uint16_t *slot_out
)
{
    struct micros_vfs_9p_vol *vol = p9_vol_for_node(state, node);
    uint32_t gen = (uint32_t)((node >> 16) & UINT64_C(0xffffffff));
    uint32_t raw = (uint32_t)(node & UINT64_C(0xffff));
    uint16_t idx;
    struct micros_vfs_9p_node *n;

    if (vol == NULL || gen == 0U || raw == 0U || raw > MICROS_VFS_9P_NODE_CAPACITY) {
        return NULL;
    }
    idx = (uint16_t)(raw - 1U);
    n = &vol->nodes[idx];
    if (n->in_use == 0U || n->generation != gen) {
        return NULL;
    }
    if (vol_out != NULL) {
        *vol_out = vol;
    }
    if (slot_out != NULL) {
        *slot_out = idx;
    }
    return n;
}

static uint64_t p9_effective_size(uint32_t canon_mode, uint64_t raw_size)
{
    if (
        vfs_mode_is_directory(canon_mode)
        || vfs_mode_is_fifo(canon_mode)
        || vfs_mode_is_socket(canon_mode)
    ) {
        return 0U;
    }
    if (raw_size > VFS_9P_FILE_SIZE_MAX) {
        return VFS_9P_FILE_SIZE_MAX;
    }
    return raw_size;
}

static void p9_sync_active_vnode(
    struct micros_vfs_state *state,
    uint64_t node_handle,
    uint32_t canon_mode,
    uint32_t uid,
    uint32_t gid,
    uint64_t eff_size
)
{
    size_t vslot = 0U;

    if (vfs_find_vnode_by_node(state, node_handle, &vslot)) {
        struct micros_vfs_vnode *vnode = &state->vnodes[vslot];

        if ((vnode->mode & MICROS_RAMFS_MODE_TYPE_MASK)
            == (canon_mode & MICROS_RAMFS_MODE_TYPE_MASK)) {
            vnode->mode = canon_mode;
            vnode->uid = uid;
            vnode->gid = gid;
            vnode->size = eff_size;
        }
    }
}

static void p9_fill_node_resp(
    const struct micros_vfs_9p_vol *vol,
    uint16_t slot_idx,
    const struct micros_vfs_9p_node *n,
    struct micros_vfs_ramfs_response *resp
)
{
    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->node = p9_make_node(vol->mount_id, n->generation, slot_idx);
    resp->mode = n->mode;
    resp->file_size = n->size;
    resp->position = (uint64_t)n->uid | ((uint64_t)n->gid << 32);
}

static enum micros_vfs_result p9_register_or_dedup_node(
    struct micros_vfs_state *state,
    struct micros_vfs_9p_vol *vol,
    const struct micros_vfs_io *io,
    uint32_t walk_fid,
    uint32_t opt_io_fid,
    uint8_t opt_io_mode,
    uint32_t opt_iounit,
    const struct micros_p9_getattr *ga,
    uint16_t *slot_out
)
{
    uint32_t canon_mode = 0U;
    uint64_t eff_size;
    size_t free_slot = MICROS_VFS_9P_NODE_CAPACITY;

    if (!p9_canonicalize_mode(ga->mode, &canon_mode)) {
        p9_clunk_fid(vol, io, opt_io_fid);
        p9_clunk_fid(vol, io, walk_fid);
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
    if (vfs_mode_is_symlink(canon_mode)
        && (ga->size == 0U || ga->size > MICROS_VFS_SYMLINK_MAX)) {
        p9_clunk_fid(vol, io, opt_io_fid);
        p9_clunk_fid(vol, io, walk_fid);
        return MICROS_VFS_RESULT_RANGE;
    }
    eff_size = p9_effective_size(canon_mode, ga->size);

    for (size_t i = 0U; i < MICROS_VFS_9P_NODE_CAPACITY; ++i) {
        struct micros_vfs_9p_node *n = &vol->nodes[i];

        if (n->in_use == 0U) {
            if (free_slot == MICROS_VFS_9P_NODE_CAPACITY) {
                free_slot = i;
            }
            continue;
        }
        if (
            n->qid_path == ga->qid.path
            && n->qid_type == ga->qid.type
            && (n->mode & MICROS_RAMFS_MODE_TYPE_MASK)
                == (canon_mode & MICROS_RAMFS_MODE_TYPE_MASK)
        ) {
            if (n->refcount == UINT32_MAX) {
                p9_clunk_fid(vol, io, opt_io_fid);
                p9_clunk_fid(vol, io, walk_fid);
                return MICROS_VFS_RESULT_NO_SPACE;
            }
            p9_clunk_fid(vol, io, walk_fid);
            if (opt_io_fid != 0U) {
                if (n->io_fid != 0U) {
                    p9_clunk_fid(vol, io, n->io_fid);
                }
                n->io_fid = opt_io_fid;
                n->io_mode = opt_io_mode;
                n->iounit = opt_iounit;
            }
            ++n->refcount;
            n->mode = canon_mode;
            n->uid = ga->uid;
            n->gid = ga->gid;
            n->size = eff_size;
            p9_sync_active_vnode(
                state, p9_make_node(vol->mount_id, n->generation, (uint16_t)i),
                canon_mode, ga->uid, ga->gid, eff_size
            );
            *slot_out = (uint16_t)i;
            return MICROS_VFS_RESULT_OK;
        }
    }

    if (free_slot == MICROS_VFS_9P_NODE_CAPACITY) {
        p9_clunk_fid(vol, io, opt_io_fid);
        p9_clunk_fid(vol, io, walk_fid);
        return MICROS_VFS_RESULT_NO_SPACE;
    }

    struct micros_vfs_9p_node *dst = &vol->nodes[free_slot];
    vfs_zero_bytes(dst, sizeof(*dst));
    dst->in_use = 1U;
    dst->qid_type = ga->qid.type;
    dst->walk_fid = walk_fid;
    dst->io_fid = opt_io_fid;
    dst->io_mode = opt_io_mode;
    dst->iounit = opt_iounit;
    dst->generation = p9_next_gen(vol);
    dst->refcount = 1U;
    dst->mode = canon_mode;
    dst->uid = ga->uid;
    dst->gid = ga->gid;
    dst->qid_path = ga->qid.path;
    dst->size = eff_size;
    *slot_out = (uint16_t)free_slot;
    return MICROS_VFS_RESULT_OK;
}

bool vfs_node_is_9p(const struct micros_vfs_state *state, uint64_t node)
{
    uint8_t mid;

    if (state == NULL || !vfs_node_is_tmpfs(node)) {
        return false;
    }
    mid = vfs_tmpfs_node_mount_id(node);
    return mid > 0U && mid < MICROS_VFS_MOUNT_CAPACITY
        && state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_9P;
}

bool vfs_9p_node_is_valid(const struct micros_vfs_state *state, uint64_t node)
{
    return p9_resolve_node((struct micros_vfs_state *)state, node, NULL, NULL) != NULL;
}

enum micros_vfs_result vfs_9p_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t mount_id,
    const char *tag,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
)
{
    uint32_t dev_index = UINT32_MAX;
    struct micros_p9_device_info dev_info;
    uint8_t free_vslot = MICROS_VFS_9P_CAPACITY;
    struct micros_vfs_9p_vol *vol;
    uint32_t tx_len;
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    uint32_t neg_msize = 0U;
    const uint8_t *neg_ver = NULL;
    uint16_t neg_vlen = 0U;
    struct micros_p9_qid root_qid;
    struct micros_p9_getattr ga;
    uint32_t root_mode = 0U;
    enum micros_p9_decode_status st;
    enum micros_vfs_result r;

    if (
        state == NULL
        || io == NULL
        || io->p9_info == NULL
        || io->p9_transact == NULL
        || tag == NULL
        || tag[0] == '\0'
        || vol_slot_out == NULL
        || root_node_out == NULL
        || root_mode_out == NULL
        || root_owner_out == NULL
    ) {
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }

    for (uint32_t d = 0U; d < MICROS_PLATFORM_MAX_P9_DEVICES; ++d) {
        vfs_zero_bytes(&dev_info, sizeof(dev_info));
        if (!io->p9_info(io->context, d, &dev_info)) {
            continue;
        }
        if (p9_str_eq(dev_info.tag, tag)) {
            dev_index = d;
            break;
        }
    }
    if (dev_index == UINT32_MAX) {
        return MICROS_VFS_RESULT_NO_DEVICE;
    }

    for (uint8_t i = 0U; i < MICROS_VFS_9P_CAPACITY; ++i) {
        if (state->p9_vols[i].in_use != 0U) {
            if (state->p9_vols[i].device_index == dev_index) {
                return MICROS_VFS_RESULT_BUSY;
            }
        } else if (free_vslot == MICROS_VFS_9P_CAPACITY) {
            free_vslot = i;
        }
    }
    if (free_vslot == MICROS_VFS_9P_CAPACITY) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }

    vol = &state->p9_vols[free_vslot];
    vfs_zero_bytes(vol, sizeof(*vol));
    vol->device_index = dev_index;
    vol->msize = dev_info.max_message_size;
    if (vol->msize == 0U || vol->msize > VFS_9P_BUF_SIZE) {
        vol->msize = VFS_9P_BUF_SIZE;
    }

    /* 1. Tversion ("9P2000.L") */
    tx_len = micros_p9_encode_tversion(
        p9_tx_buf, vol->msize, MICROS_P9_NOTAG, vol->msize, "9P2000.L"
    );
    if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
        vfs_zero_bytes(vol, sizeof(*vol));
        return MICROS_VFS_RESULT_IO;
    }
    st = micros_p9_decode_rversion(
        p9_rx_buf, rx_len, MICROS_P9_NOTAG, &neg_msize, &neg_ver, &neg_vlen, &ecode
    );
    if (st != MICROS_P9_DECODE_OK
        || !p9_bytes_eq_lit(neg_ver, neg_vlen, "9P2000.L")
        || neg_msize < 256U
        || neg_msize > VFS_9P_BUF_SIZE) {
        vfs_zero_bytes(vol, sizeof(*vol));
        return st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
    vol->msize = neg_msize;

    /* 2. Tattach (root fid = 1) */
    uint16_t tag_id = p9_next_tag(vol);
    vol->next_fid = 1U;
    tx_len = micros_p9_encode_tattach(
        p9_tx_buf, vol->msize, tag_id, 1U, MICROS_P9_NOFID, "", "", 0U
    );
    if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
        vfs_zero_bytes(vol, sizeof(*vol));
        return MICROS_VFS_RESULT_IO;
    }
    st = micros_p9_decode_rqid(
        p9_rx_buf, rx_len, MICROS_P9_RATTACH, tag_id, &root_qid, &ecode
    );
    if (st != MICROS_P9_DECODE_OK) {
        vfs_zero_bytes(vol, sizeof(*vol));
        return st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO;
    }

    /* 3. Tgetattr on root fid */
    r = p9_do_getattr(vol, io, 1U, &ga);
    if (r != MICROS_VFS_RESULT_OK
        || !p9_canonicalize_mode(ga.mode, &root_mode)
        || !vfs_mode_is_directory(root_mode)) {
        p9_clunk_fid(vol, io, 1U);
        vfs_zero_bytes(vol, sizeof(*vol));
        return r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_NOT_DIRECTORY;
    }

    vol->in_use = 1U;
    vol->readonly = readonly ? 1U : 0U;
    vol->mount_id = mount_id;
    vol->generation_counter = 1U;
    p9_copy_str(vol->tag, sizeof(vol->tag), dev_info.tag);

    vol->nodes[0].in_use = 1U;
    vol->nodes[0].is_root = 1U;
    vol->nodes[0].qid_type = ga.qid.type;
    vol->nodes[0].walk_fid = 1U;
    vol->nodes[0].generation = 1U;
    vol->nodes[0].refcount = 1U;
    vol->nodes[0].mode = root_mode;
    vol->nodes[0].uid = ga.uid;
    vol->nodes[0].gid = ga.gid;
    vol->nodes[0].qid_path = ga.qid.path;
    vol->nodes[0].size = 0U;

    *vol_slot_out = free_vslot;
    *root_node_out = p9_make_node(mount_id, 1U, 0U);
    *root_mode_out = root_mode;
    *root_owner_out = (uint64_t)ga.uid | ((uint64_t)ga.gid << 32);
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_9p_set_readonly(
    struct micros_vfs_state *state,
    uint8_t vol_slot,
    bool readonly
)
{
    if (state == NULL || vol_slot >= MICROS_VFS_9P_CAPACITY
        || state->p9_vols[vol_slot].in_use == 0U) {
        return MICROS_VFS_RESULT_STATE;
    }
    state->p9_vols[vol_slot].readonly = readonly ? 1U : 0U;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_9p_unmount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot
)
{
    struct micros_vfs_9p_vol *vol;

    if (state == NULL || vol_slot >= MICROS_VFS_9P_CAPACITY
        || state->p9_vols[vol_slot].in_use == 0U) {
        return MICROS_VFS_RESULT_OK;
    }
    vol = &state->p9_vols[vol_slot];
    for (size_t i = 0U; i < MICROS_VFS_9P_NODE_CAPACITY; ++i) {
        if (vol->nodes[i].in_use != 0U) {
            if (vol->nodes[i].io_fid != 0U) {
                p9_clunk_fid(vol, io, vol->nodes[i].io_fid);
            }
            if (vol->nodes[i].walk_fid != 0U) {
                p9_clunk_fid(vol, io, vol->nodes[i].walk_fid);
            }
        }
    }
    vfs_zero_bytes(vol, sizeof(*vol));
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_9p_fsync(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node
)
{
    struct micros_vfs_9p_vol *vol = NULL;
    struct micros_vfs_9p_node *n = p9_resolve_node(state, node, &vol, NULL);
    uint16_t tag;
    uint32_t tx_len;
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    enum micros_p9_decode_status st;
    enum micros_vfs_result r;

    if (n == NULL || vol == NULL) {
        return MICROS_VFS_RESULT_STATE;
    }
    if (n->io_fid == 0U) {
        r = p9_ensure_io_fid(
            vol, io, n, vfs_mode_is_directory(n->mode) ? VFS_9P_IO_DIR : VFS_9P_IO_READ
        );
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
    }
    tag = p9_next_tag(vol);
    tx_len = micros_p9_encode_tfsync(p9_tx_buf, vol->msize, tag, n->io_fid, 0U);
    if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
        return MICROS_VFS_RESULT_IO;
    }
    st = micros_p9_decode_empty_reply(p9_rx_buf, rx_len, MICROS_P9_RFSYNC, tag, &ecode);
    if (st == MICROS_P9_DECODE_RLERROR) {
        return p9_ecode_to_vfs(ecode);
    }
    return st == MICROS_P9_DECODE_OK ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_IO;
}

static enum micros_vfs_backend_status p9_handle_lookup(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    const uint8_t *path = req->path != NULL ? req->path : state->client_page;
    struct micros_vfs_9p_vol *vol = NULL;
    uint16_t start_slot = 0U;
    struct micros_vfs_9p_node *start_node = p9_resolve_node(state, req->start, &vol, &start_slot);
    uint64_t root_handle;
    struct micros_vfs_9p_node *cur_node;
    uint32_t tmp_fid;
    bool tmp_is_live = false;
    struct micros_p9_getattr ga;
    enum micros_vfs_result r;

    if (start_node == NULL || vol == NULL) {
        p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_FOUND);
        return MICROS_VFS_BACKEND_OK;
    }
    if (req->length < 2U || path[req->length - 1U] != 0U) {
        resp->result = MICROS_RAMFS_RESULT_MALFORMED;
        return MICROS_VFS_BACKEND_OK;
    }
    root_handle = (req->root != 0U && vfs_node_is_tmpfs(req->root)
                   && vfs_tmpfs_node_mount_id(req->root) == vol->mount_id)
        ? req->root
        : state->mounts[vol->mount_id].root_node;

    if (path[0] == '/') {
        cur_node = p9_resolve_node(state, root_handle, NULL, NULL);
        if (cur_node == NULL) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
    } else {
        cur_node = start_node;
    }

    tmp_fid = p9_alloc_fid(vol);
    if (tmp_fid == MICROS_P9_NOFID) {
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    r = p9_do_walk_single(vol, io, cur_node->walk_fid, tmp_fid, NULL, 0U, NULL);
    if (r != MICROS_VFS_RESULT_OK) {
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }
    tmp_is_live = true;

    r = p9_do_getattr(vol, io, tmp_fid, &ga);
    if (r != MICROS_VFS_RESULT_OK) {
        p9_clunk_fid(vol, io, tmp_fid);
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }

    const struct micros_vfs_9p_node *root_node_rec = p9_resolve_node(state, root_handle, NULL, NULL);
    uint64_t root_qid_path = root_node_rec != NULL ? root_node_rec->qid_path : vol->nodes[0].qid_path;
    size_t len = (size_t)(req->length - 1U);
    size_t pos = 0U;

    while (pos < len) {
        while (pos < len && path[pos] == '/') {
            ++pos;
        }
        if (pos >= len) {
            break;
        }
        uint32_t cur_mode = 0U;
        if (!p9_canonicalize_mode(ga.mode, &cur_mode) || !vfs_mode_is_directory(cur_mode)) {
            p9_clunk_fid(vol, io, tmp_fid);
            resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            return MICROS_VFS_BACKEND_OK;
        }
        size_t cs = pos;
        while (pos < len && path[pos] != '/') {
            ++pos;
        }
        size_t clen = pos - cs;
        if (clen > MICROS_VFS_NAME_MAX) {
            p9_clunk_fid(vol, io, tmp_fid);
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        if (clen == 1U && path[cs] == '.') {
            continue;
        }
        if (clen == 2U && path[cs] == '.' && path[cs + 1U] == '.'
            && ga.qid.path == root_qid_path) {
            continue;
        }
        uint32_t next_fid = p9_alloc_fid(vol);
        if (next_fid == MICROS_P9_NOFID) {
            p9_clunk_fid(vol, io, tmp_fid);
            resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
            return MICROS_VFS_BACKEND_OK;
        }
        r = p9_do_walk_single(vol, io, tmp_fid, next_fid, path + cs, (uint16_t)clen, NULL);
        p9_clunk_fid(vol, io, tmp_fid);
        tmp_is_live = false;
        if (r != MICROS_VFS_RESULT_OK) {
            p9_fail_vfs(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        tmp_fid = next_fid;
        tmp_is_live = true;
        r = p9_do_getattr(vol, io, tmp_fid, &ga);
        if (r != MICROS_VFS_RESULT_OK) {
            p9_clunk_fid(vol, io, tmp_fid);
            p9_fail_vfs(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t next_mode = 0U;
        if (!p9_canonicalize_mode(ga.mode, &next_mode)) {
            p9_clunk_fid(vol, io, tmp_fid);
            p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_SUPPORTED);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vfs_mode_is_symlink(next_mode) && pos < len) {
            p9_clunk_fid(vol, io, tmp_fid);
            resp->result = MICROS_RAMFS_RESULT_SYMLINK;
            return MICROS_VFS_BACKEND_OK;
        }
    }

    if (!tmp_is_live) {
        p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
        return MICROS_VFS_BACKEND_OK;
    }

    uint16_t out_slot = 0U;
    r = p9_register_or_dedup_node(state, vol, io, tmp_fid, 0U, VFS_9P_IO_NONE, 0U, &ga, &out_slot);
    if (r != MICROS_VFS_RESULT_OK) {
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }
    p9_fill_node_resp(vol, out_slot, &vol->nodes[out_slot], resp);
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status p9_handle_create_or_mkdir(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    const uint8_t *name = req->path != NULL ? req->path : state->client_page;
    struct micros_vfs_9p_vol *vol = NULL;
    struct micros_vfs_9p_node *parent = p9_resolve_node(state, req->node, &vol, NULL);
    size_t nlen;

    if (parent == NULL || vol == NULL) {
        p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_FOUND);
        return MICROS_VFS_BACKEND_OK;
    }
    if (vol->readonly != 0U) {
        p9_fail_vfs(resp, MICROS_VFS_RESULT_READ_ONLY);
        return MICROS_VFS_BACKEND_OK;
    }
    if (!vfs_mode_is_directory(parent->mode)) {
        resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }
    if (req->length < 2U) {
        resp->result = MICROS_RAMFS_RESULT_MALFORMED;
        return MICROS_VFS_BACKEND_OK;
    }
    nlen = (size_t)(req->length - 1U);
    if (nlen > MICROS_VFS_NAME_MAX) {
        resp->result = MICROS_RAMFS_RESULT_RANGE;
        return MICROS_VFS_BACKEND_OK;
    }

    if (req->operation == MICROS_VFS_RAMFS_MKFIFO || req->operation == MICROS_VFS_RAMFS_MKSOCK) {
        p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_SUPPORTED);
        return MICROS_VFS_BACKEND_OK;
    }

    if (req->operation == MICROS_VFS_RAMFS_MKDIR) {
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_tmkdir(
            p9_tx_buf, vol->msize, tag, parent->walk_fid,
            name, (uint16_t)nlen, req->mode & MICROS_RAMFS_MODE_PERMISSIONS, req->gid
        );
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        struct micros_p9_qid qid;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_rqid(p9_rx_buf, rx_len, MICROS_P9_RMKDIR, tag, &qid, &ecode);
        if (st == MICROS_P9_DECODE_RLERROR) {
            p9_fail_vfs(resp, p9_ecode_to_vfs(ecode));
            return MICROS_VFS_BACKEND_OK;
        }
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }

    /* MICROS_VFS_RAMFS_CREATE: preflight free node slot before Tlcreate so table
     * exhaustion cannot leave an orphaned file on the host. */
    bool has_free_node = false;
    for (size_t i = 0U; i < MICROS_VFS_9P_NODE_CAPACITY; ++i) {
        if (vol->nodes[i].in_use == 0U) {
            has_free_node = true;
            break;
        }
    }
    if (!has_free_node) {
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }

    uint32_t open_fid = p9_alloc_fid(vol);
    if (open_fid == MICROS_P9_NOFID) {
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    enum micros_vfs_result r = p9_do_walk_single(vol, io, parent->walk_fid, open_fid, NULL, 0U, NULL);
    if (r != MICROS_VFS_RESULT_OK) {
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }

    uint16_t tag = p9_next_tag(vol);
    uint32_t tx_len = micros_p9_encode_tlcreate(
        p9_tx_buf, vol->msize, tag, open_fid,
        name, (uint16_t)nlen, MICROS_P9_O_RDWR,
        req->mode & MICROS_RAMFS_MODE_PERMISSIONS, req->gid
    );
    uint32_t rx_len = 0U;
    uint32_t ecode = 0U;
    struct micros_p9_qid qid;
    uint32_t iounit = 0U;
    enum micros_p9_decode_status st;

    if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
        p9_clunk_fid(vol, io, open_fid);
        p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
        return MICROS_VFS_BACKEND_OK;
    }
    st = micros_p9_decode_rlopen_or_lcreate(
        p9_rx_buf, rx_len, MICROS_P9_RLCREATE, tag, &qid, &iounit, &ecode
    );
    if (st != MICROS_P9_DECODE_OK) {
        p9_clunk_fid(vol, io, open_fid);
        p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
        return MICROS_VFS_BACKEND_OK;
    }

    /* Obtain a separate unopened walk_fid for metadata/future walks while keeping open_fid as io_fid. */
    uint32_t walk_fid = p9_alloc_fid(vol);
    if (walk_fid == MICROS_P9_NOFID) {
        p9_clunk_fid(vol, io, open_fid);
        resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
        return MICROS_VFS_BACKEND_OK;
    }
    r = p9_do_walk_single(vol, io, parent->walk_fid, walk_fid, name, (uint16_t)nlen, NULL);
    if (r != MICROS_VFS_RESULT_OK) {
        p9_clunk_fid(vol, io, open_fid);
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }
    struct micros_p9_getattr ga;
    r = p9_do_getattr(vol, io, walk_fid, &ga);
    if (r != MICROS_VFS_RESULT_OK) {
        p9_clunk_fid(vol, io, open_fid);
        p9_clunk_fid(vol, io, walk_fid);
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }
    uint16_t out_slot = 0U;
    r = p9_register_or_dedup_node(
        state, vol, io, walk_fid, open_fid, VFS_9P_IO_RDWR, iounit, &ga, &out_slot
    );
    if (r != MICROS_VFS_RESULT_OK) {
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }
    p9_fill_node_resp(vol, out_slot, &vol->nodes[out_slot], resp);
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status p9_handle_read_write(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    struct micros_vfs_9p_vol *vol = NULL;
    struct micros_vfs_9p_node *node = p9_resolve_node(state, req->node, &vol, NULL);
    uint8_t *buf = req->direct_buf != NULL ? req->direct_buf : state->backend_page;
    bool is_write = req->operation == MICROS_VFS_RAMFS_WRITE;
    enum micros_vfs_result r;

    if (node == NULL || vol == NULL || req->count > MICROS_VFS_TRANSFER_MAX) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    if (is_write && vol->readonly != 0U) {
        p9_fail_vfs(resp, MICROS_VFS_RESULT_READ_ONLY);
        return MICROS_VFS_BACKEND_OK;
    }
    if (vfs_mode_is_directory(node->mode)) {
        resp->result = MICROS_RAMFS_RESULT_IS_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }

    r = p9_ensure_io_fid(vol, io, node, is_write ? VFS_9P_IO_WRITE : VFS_9P_IO_READ);
    if (r != MICROS_VFS_RESULT_OK) {
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }

    uint32_t max_chunk = vol->msize > 32U ? (vol->msize - 32U) : 64U;
    if (node->iounit != 0U && node->iounit < max_chunk) {
        max_chunk = node->iounit;
    }

    if (is_write) {
        if (req->file_offset > VFS_9P_FILE_SIZE_MAX
            || req->count > VFS_9P_FILE_SIZE_MAX - req->file_offset) {
            resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t done = 0U;

        while (done < req->count) {
            uint32_t step = req->count - done;
            uint16_t tag = p9_next_tag(vol);
            uint32_t tx_len;
            uint32_t rx_len = 0U;
            uint32_t wrote = 0U;
            uint32_t ecode = 0U;
            enum micros_p9_decode_status st;

            if (step > max_chunk) {
                step = max_chunk;
            }
            tx_len = micros_p9_encode_twrite(
                p9_tx_buf, vol->msize, tag, node->io_fid,
                req->file_offset + done, buf + done, step
            );
            if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
                p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
            st = micros_p9_decode_rwrite(p9_rx_buf, rx_len, tag, &wrote, &ecode);
            if (st != MICROS_P9_DECODE_OK) {
                p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
            if (wrote == 0U || wrote > step) {
                p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
            done += wrote;
        }
        if (req->file_offset + done > node->size) {
            node->size = req->file_offset + done;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = done;
        resp->file_size = node->size;
        resp->position = req->file_offset + done;
        return MICROS_VFS_BACKEND_OK;
    }

    uint32_t done = 0U;
    for (uint32_t round = 0U; round < 64U && done < req->count; ++round) {
        uint32_t step = req->count - done;
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len;
        uint32_t rx_len = 0U;
        const uint8_t *rdata = NULL;
        uint32_t rcnt = 0U;
        uint32_t ecode = 0U;
        enum micros_p9_decode_status st;

        if (step > max_chunk) {
            step = max_chunk;
        }
        tx_len = micros_p9_encode_tread(
            p9_tx_buf, vol->msize, tag, node->io_fid, req->file_offset + done, step
        );
        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_rread_or_rreaddir(
            p9_rx_buf, rx_len, MICROS_P9_RREAD, tag, &rdata, &rcnt, &ecode
        );
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        if (rcnt > step) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        if (rcnt == 0U) {
            if (req->file_offset + done < node->size) {
                node->size = req->file_offset + done;
            }
            break;
        }
        vfs_copy_bytes(buf + done, rdata, rcnt);
        done += rcnt;
    }
    if (req->file_offset + done > node->size) {
        node->size = req->file_offset + done;
    }
    p9_sync_active_vnode(state, req->node, node->mode, node->uid, node->gid, node->size);
    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->count = done;
    resp->file_size = node->size;
    resp->position = req->file_offset + done;
    return MICROS_VFS_BACKEND_OK;
}

static enum micros_vfs_backend_status p9_handle_getdents(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    struct micros_vfs_9p_vol *vol = NULL;
    struct micros_vfs_9p_node *node = p9_resolve_node(state, req->node, &vol, NULL);
    uint8_t *out = req->direct_buf != NULL ? req->direct_buf : state->backend_page;
    size_t rec_size = MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
    uint64_t dir_end = vfs_node_directory_end(state, req->node);
    enum micros_vfs_result r;

    if (node == NULL || vol == NULL) {
        p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_FOUND);
        return MICROS_VFS_BACKEND_OK;
    }
    if (!vfs_mode_is_directory(node->mode)) {
        resp->result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return MICROS_VFS_BACKEND_OK;
    }
    r = p9_ensure_io_fid(vol, io, node, VFS_9P_IO_DIR);
    if (r != MICROS_VFS_RESULT_OK) {
        p9_fail_vfs(resp, r);
        return MICROS_VFS_BACKEND_OK;
    }

    uint64_t target_idx = req->cursor;
    uint64_t cur_idx = 0U;
    uint64_t p9_off = 0U;

    if (target_idx != 0U && target_idx == node->readdir_idx) {
        cur_idx = node->readdir_idx;
        p9_off = node->readdir_p9_off;
    }

    size_t written = 0U;
    bool reached_eof = false;
    uint32_t max_chunk = vol->msize > 32U ? (vol->msize - 32U) : 128U;

    for (uint32_t round = 0U; round < 64U && written + rec_size <= req->count; ++round) {
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_treaddir(
            p9_tx_buf, vol->msize, tag, node->io_fid, p9_off, max_chunk
        );
        uint32_t rx_len = 0U;
        const uint8_t *ddata = NULL;
        uint32_t dcnt = 0U;
        uint32_t ecode = 0U;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_rread_or_rreaddir(
            p9_rx_buf, rx_len, MICROS_P9_RREADDIR, tag, &ddata, &dcnt, &ecode
        );
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        if (dcnt == 0U) {
            reached_eof = true;
            break;
        }
        uint32_t cur = 0U;
        struct micros_p9_dirent_view ev;
        bool parsed_any = false;
        bool out_full = false;

        while (micros_p9_readdir_next(ddata, dcnt, &cur, &ev)) {
            parsed_any = true;
            if (cur_idx < target_idx) {
                ++cur_idx;
                p9_off = ev.offset;
                continue;
            }
            if (written + rec_size > req->count) {
                out_full = true;
                break;
            }
            uint32_t dmode = p9_dirent_mode(ev.type, ev.qid.type);
            bool name_ok = ev.name_len > 0U && ev.name_len <= MICROS_RAMFS_NAME_MAX;
            for (uint16_t k = 0U; name_ok && k < ev.name_len; ++k) {
                if (ev.name[k] == 0U || ev.name[k] == (uint8_t)'/') {
                    name_ok = false;
                }
            }
            ++cur_idx;
            p9_off = ev.offset;
            if (!name_ok || dmode == 0U) {
                continue;
            }
            uint8_t *rec = out + written;
            vfs_zero_bytes(rec, rec_size);
            p9_store_u64(rec + 0, p9_make_dirent_handle(vol->mount_id, ev.qid.path));
            p9_store_u32(rec + 8, dmode);
            p9_store_u32(rec + 12, ev.name_len);
            vfs_copy_bytes(rec + 16, ev.name, ev.name_len);
            written += rec_size;
        }
        if (!out_full && cur != dcnt) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!parsed_any) {
            reached_eof = true;
            break;
        }
        if (out_full || (written > 0U && written + rec_size > req->count)) {
            break;
        }
    }

    node->readdir_idx = cur_idx;
    node->readdir_p9_off = p9_off;
    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->count = (uint32_t)written;
    if (reached_eof || written == 0U || cur_idx >= dir_end) {
        resp->position = dir_end;
    } else {
        resp->position = cur_idx > req->cursor ? cur_idx : (req->cursor + 1U);
    }
    return MICROS_VFS_BACKEND_OK;
}

enum micros_vfs_backend_status vfs_9p_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    if (state == NULL || req == NULL || resp == NULL) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    vfs_zero_bytes(resp, sizeof(*resp));

    switch (req->operation) {
    case MICROS_VFS_RAMFS_LOOKUP:
        return p9_handle_lookup(state, io, req, resp);
    case MICROS_VFS_RAMFS_CREATE:
    case MICROS_VFS_RAMFS_MKDIR:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK:
        return p9_handle_create_or_mkdir(state, io, req, resp);
    case MICROS_VFS_RAMFS_SYMLINK: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_node *parent = p9_resolve_node(state, req->node, &vol, NULL);
        const uint8_t *buf = req->path != NULL ? req->path : state->backend_page;

        if (parent == NULL || vol == NULL || req->length < 2U
            || req->length > MICROS_VFS_NAME_MAX + 1U
            || req->count == 0U || req->count > MICROS_VFS_SYMLINK_MAX) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if (vol->readonly != 0U) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_tsymlink(
            p9_tx_buf, vol->msize, tag, parent->walk_fid,
            buf, (uint16_t)(req->length - 1U),
            buf + req->length, (uint16_t)req->count, req->gid
        );
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        struct micros_p9_qid qid;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_rqid(p9_rx_buf, rx_len, MICROS_P9_RSYMLINK, tag, &qid, &ecode);
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_READLINK: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_node *node = p9_resolve_node(state, req->node, &vol, NULL);
        uint8_t *dst = req->direct_buf != NULL ? req->direct_buf : state->backend_page;

        if (node == NULL || vol == NULL || req->count == 0U) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if (!vfs_mode_is_symlink(node->mode)) {
            resp->result = MICROS_RAMFS_RESULT_MALFORMED;
            return MICROS_VFS_BACKEND_OK;
        }
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_treadlink(p9_tx_buf, vol->msize, tag, node->walk_fid);
        uint32_t rx_len = 0U;
        const uint8_t *tgt = NULL;
        uint16_t tlen = 0U;
        uint32_t ecode = 0U;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_rreadlink(p9_rx_buf, rx_len, tag, &tgt, &tlen, &ecode);
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        if (tlen == 0U) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        if (tlen > MICROS_VFS_SYMLINK_MAX) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_RANGE);
            return MICROS_VFS_BACKEND_OK;
        }
        size_t copy_len = tlen < req->count ? (size_t)tlen : (size_t)req->count;
        if (copy_len > MICROS_VFS_SYMLINK_MAX) {
            copy_len = MICROS_VFS_SYMLINK_MAX;
        }
        vfs_copy_bytes(dst, tgt, copy_len);
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)copy_len;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_READ:
    case MICROS_VFS_RAMFS_WRITE:
        return p9_handle_read_write(state, io, req, resp);
    case MICROS_VFS_RAMFS_GETDENTS:
        return p9_handle_getdents(state, io, req, resp);
    case MICROS_VFS_RAMFS_PUTNODE: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_node *node = p9_resolve_node(state, req->node, &vol, NULL);

        if (node == NULL || vol == NULL || req->count == 0U || node->refcount < req->count) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        node->refcount -= req->count;
        if (node->refcount == 0U) {
            if (node->io_fid != 0U) {
                p9_clunk_fid(vol, io, node->io_fid);
            }
            if (node->walk_fid != 0U) {
                p9_clunk_fid(vol, io, node->walk_fid);
            }
            vfs_zero_bytes(node, sizeof(*node));
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_node *parent = p9_resolve_node(state, req->node, &vol, NULL);
        const uint8_t *name = req->path != NULL ? req->path : state->client_page;
        bool is_rmdir = req->operation == MICROS_VFS_RAMFS_RMDIR;

        if (parent == NULL || vol == NULL) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->length < 2U || req->length > MICROS_VFS_NAME_MAX + 1U) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_tunlinkat(
            p9_tx_buf, vol->msize, tag, parent->walk_fid,
            name, (uint16_t)(req->length - 1U),
            is_rmdir ? MICROS_P9_AT_REMOVEDIR : 0U
        );
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_empty_reply(p9_rx_buf, rx_len, MICROS_P9_RUNLINKAT, tag, &ecode);
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_RENAME: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_vol *nvol = NULL;
        struct micros_vfs_9p_node *old_p = p9_resolve_node(state, req->start, &vol, NULL);
        struct micros_vfs_9p_node *new_p = p9_resolve_node(state, req->root, &nvol, NULL);
        const uint8_t *buf = req->path != NULL ? req->path : state->client_page;

        if (old_p == NULL || new_p == NULL || vol != nvol) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->length < 2U || req->count < 2U
            || req->length > MICROS_VFS_NAME_MAX + 1U
            || req->count > MICROS_VFS_NAME_MAX + 1U) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_trenameat(
            p9_tx_buf, vol->msize, tag,
            old_p->walk_fid, buf, (uint16_t)(req->length - 1U),
            new_p->walk_fid, buf + req->length, (uint16_t)(req->count - 1U)
        );
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_empty_reply(p9_rx_buf, rx_len, MICROS_P9_RRENAMEAT, tag, &ecode);
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_LINK: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_vol *tvol = NULL;
        struct micros_vfs_9p_node *dir = p9_resolve_node(state, req->node, &vol, NULL);
        struct micros_vfs_9p_node *target = p9_resolve_node(state, req->start, &tvol, NULL);
        const uint8_t *name = req->path != NULL ? req->path : state->client_page;

        if (dir == NULL || target == NULL || vol != tvol) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->length < 2U || req->length > MICROS_VFS_NAME_MAX + 1U) {
            resp->result = MICROS_RAMFS_RESULT_RANGE;
            return MICROS_VFS_BACKEND_OK;
        }
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_tlink(
            p9_tx_buf, vol->msize, tag, dir->walk_fid, target->walk_fid,
            name, (uint16_t)(req->length - 1U)
        );
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_empty_reply(p9_rx_buf, rx_len, MICROS_P9_RLINK, tag, &ecode);
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_TRUNCATE: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_node *node = p9_resolve_node(state, req->node, &vol, NULL);

        if (node == NULL || vol == NULL) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if (vol->readonly != 0U) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->file_offset > VFS_9P_FILE_SIZE_MAX) {
            resp->result = MICROS_RAMFS_RESULT_NO_SPACE;
            return MICROS_VFS_BACKEND_OK;
        }
        struct micros_p9_setattr sa;
        vfs_zero_bytes(&sa, sizeof(sa));
        sa.valid = MICROS_P9_SETATTR_SIZE;
        sa.size = req->file_offset;

        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_tsetattr(
            p9_tx_buf, vol->msize, tag, node->walk_fid, &sa
        );
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_empty_reply(p9_rx_buf, rx_len, MICROS_P9_RSETATTR, tag, &ecode);
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        node->size = req->file_offset;
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->file_size = node->size;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_FSYNC: {
        enum micros_vfs_result fr = vfs_9p_fsync(state, io, req->node);

        if (fr != MICROS_VFS_RESULT_OK) {
            p9_fail_vfs(resp, fr);
        } else {
            resp->result = MICROS_RAMFS_RESULT_OK;
        }
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_SETATTR: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_node *node = p9_resolve_node(state, req->node, &vol, NULL);

        if (node == NULL || vol == NULL) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if (vol->readonly != 0U) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        struct micros_p9_setattr sa;
        vfs_zero_bytes(&sa, sizeof(sa));
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0U) {
            sa.valid |= MICROS_P9_SETATTR_MODE;
            sa.mode = req->mode & MICROS_RAMFS_MODE_PERMISSIONS;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_UID) != 0U) {
            sa.valid |= MICROS_P9_SETATTR_UID;
            sa.uid = req->uid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_GID) != 0U) {
            sa.valid |= MICROS_P9_SETATTR_GID;
            sa.gid = req->gid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_ATIME) != 0U) {
            sa.valid |= MICROS_P9_SETATTR_ATIME | MICROS_P9_SETATTR_ATIME_SET;
            sa.atime_sec = req->atime_ns / VFS_9P_NS_PER_SEC;
            sa.atime_nsec = req->atime_ns % VFS_9P_NS_PER_SEC;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MTIME) != 0U) {
            sa.valid |= MICROS_P9_SETATTR_MTIME | MICROS_P9_SETATTR_MTIME_SET;
            sa.mtime_sec = req->mtime_ns / VFS_9P_NS_PER_SEC;
            sa.mtime_nsec = req->mtime_ns % VFS_9P_NS_PER_SEC;
        }
        if (sa.valid != 0U) {
            uint16_t tag = p9_next_tag(vol);
            uint32_t tx_len = micros_p9_encode_tsetattr(
                p9_tx_buf, vol->msize, tag, node->walk_fid, &sa
            );
            uint32_t rx_len = 0U;
            uint32_t ecode = 0U;
            enum micros_p9_decode_status st;

            if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
                p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
            st = micros_p9_decode_empty_reply(p9_rx_buf, rx_len, MICROS_P9_RSETATTR, tag, &ecode);
            if (st != MICROS_P9_DECODE_OK) {
                p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0U) {
            node->mode = (node->mode & MICROS_RAMFS_MODE_TYPE_MASK)
                | (req->mode & MICROS_RAMFS_MODE_PERMISSIONS);
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_UID) != 0U) {
            node->uid = req->uid;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_GID) != 0U) {
            node->gid = req->gid;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_STAT_META: {
        struct micros_vfs_9p_vol *vol = NULL;
        struct micros_vfs_9p_node *node = p9_resolve_node(state, req->node, &vol, NULL);
        struct micros_p9_getattr ga;
        enum micros_vfs_result r;
        uint32_t canon_mode = 0U;

        if (node == NULL || vol == NULL) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        r = p9_do_getattr(vol, io, node->walk_fid, &ga);
        if (r != MICROS_VFS_RESULT_OK) {
            p9_fail_vfs(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (p9_canonicalize_mode(ga.mode, &canon_mode)) {
            if (vfs_mode_is_symlink(canon_mode)
                && (ga.size == 0U || ga.size > MICROS_VFS_SYMLINK_MAX)) {
                p9_fail_vfs(resp, MICROS_VFS_RESULT_RANGE);
                return MICROS_VFS_BACKEND_OK;
            }
            node->mode = canon_mode;
            node->uid = ga.uid;
            node->gid = ga.gid;
            node->size = p9_effective_size(canon_mode, ga.size);
            p9_sync_active_vnode(state, req->node, node->mode, node->uid, node->gid, node->size);
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = p9_timespec_to_ns(ga.atime_sec, ga.atime_nsec);
        resp->file_size = p9_timespec_to_ns(ga.mtime_sec, ga.mtime_nsec);
        resp->position = p9_timespec_to_ns(ga.ctime_sec, ga.ctime_nsec);
        resp->count = ga.nlink > UINT32_MAX ? UINT32_MAX : (uint32_t)ga.nlink;
        resp->mode = node->mode;
        return MICROS_VFS_BACKEND_OK;
    }
    case MICROS_VFS_RAMFS_STATVFS: {
        struct micros_vfs_9p_vol *vol = p9_vol_for_node(state, req->node);

        if (vol == NULL || vol->nodes[0].in_use == 0U) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        uint16_t tag = p9_next_tag(vol);
        uint32_t tx_len = micros_p9_encode_tstatfs(
            p9_tx_buf, vol->msize, tag, vol->nodes[0].walk_fid
        );
        uint32_t rx_len = 0U;
        uint32_t ecode = 0U;
        struct micros_p9_statfs sf;
        enum micros_p9_decode_status st;

        if (tx_len == 0U || !p9_rpc(vol, io, tx_len, &rx_len)) {
            p9_fail_vfs(resp, MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        st = micros_p9_decode_rstatfs(p9_rx_buf, rx_len, tag, &sf, &ecode);
        if (st != MICROS_P9_DECODE_OK) {
            p9_fail_vfs(resp, st == MICROS_P9_DECODE_RLERROR ? p9_ecode_to_vfs(ecode) : MICROS_VFS_RESULT_IO);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t bsize = sf.bsize != 0U ? sf.bsize : 4096U;
        uint32_t blocks = sf.blocks > UINT32_MAX ? UINT32_MAX : (uint32_t)sf.blocks;
        uint32_t bfree = sf.bfree > UINT32_MAX ? UINT32_MAX : (uint32_t)sf.bfree;
        uint32_t bavail = sf.bavail > UINT32_MAX ? UINT32_MAX : (uint32_t)sf.bavail;
        uint32_t files = sf.files > UINT32_MAX ? UINT32_MAX : (uint32_t)sf.files;
        uint32_t ffree = sf.ffree > UINT32_MAX ? UINT32_MAX : (uint32_t)sf.ffree;
        uint32_t namelen = (sf.namelen > 0U && sf.namelen <= MICROS_VFS_NAME_MAX)
            ? sf.namelen : MICROS_VFS_NAME_MAX;

        if (bfree > blocks) {
            bfree = blocks;
        }
        if (bavail > blocks) {
            bavail = blocks;
        }
        if (ffree > files) {
            ffree = files;
        }

        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = (uint64_t)bsize | ((uint64_t)blocks << 32);
        resp->file_size = (uint64_t)bfree | ((uint64_t)bavail << 32);
        resp->position = (uint64_t)files | ((uint64_t)ffree << 32);
        resp->count = namelen;
        resp->mode = (uint32_t)(0x300U + vol->mount_id);
        return MICROS_VFS_BACKEND_OK;
    }
    default:
        return MICROS_VFS_BACKEND_INVARIANT;
    }
}
