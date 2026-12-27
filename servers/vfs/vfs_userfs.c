#include "servers/vfs/vfs_internal.h"

/*
 * Acyclic VFS <-> User-Space Filesystem Server Bridge (Milestone 24.3, ADR-0273).
 * Dynamic RS-supervised FS daemons (/sbin/iso9660d, /sbin/memfsd, /sbin/ext2fsd)
 * open root-only /proc/fs_driver (0600), register (fs_type, tag), poll for parked
 * client requests, and write responses back without VFS ever issuing a synchronous
 * CALL to a dynamic FS server (strictly deadlock-free even when the FS daemon does
 * VFS pread/pwrite on its backing file or block device).
 */

/* Static shared transaction request payload pool (keeps struct vfs_state compact
 * while supporting up to USERFS_TXN_POOL_CAP=24 concurrent queued/in-flight
 * transactions across all USERFS_SLOT_MAX=6 dynamic FS daemons). */
_Static_assert(USERFS_SLOT_MAX <= 8U, "USERFS_SLOT_MAX must fit in uint8_t userfs_mount_mask");
_Static_assert(USERFS_TXN_POOL_CAP < USERFS_TXN_NONE, "USERFS_TXN_POOL_CAP must fit before sentinel");
static struct userfs_req vfs_userfs_req_bufs[USERFS_TXN_POOL_CAP];
static struct userfs_req vfs_userfs_build_req;
static char vfs_userfs_path_tmp0[VFS_PATH_MAX];
static char vfs_userfs_path_tmp1[VFS_PATH_MAX];
static char vfs_userfs_canon_tmp0[VFS_PATH_MAX];
static char vfs_userfs_canon_tmp1[VFS_PATH_MAX];
static char vfs_userfs_join_tmp[VFS_PATH_MAX];

#define USERFS_SUB_POSITIONAL  UINT8_C(0x01)
#define USERFS_SUB_CHDIR       UINT8_C(0x02)
#define USERFS_SUB_STAT_INFO   UINT8_C(0x04)
#define USERFS_SUB_ACCESS      UINT8_C(0x08)
#define USERFS_SUB_ACCESS_REAL UINT8_C(0x10)
#define USERFS_SUB_DENTS_POSIX UINT8_C(0x20)
#define USERFS_SUB_DRIVER_RD   UINT8_C(0x40)

_Static_assert(USERFS_OPEN_READ == VFS_OPEN_READ, "USERFS_OPEN_READ mismatch");
_Static_assert(USERFS_OPEN_WRITE == VFS_OPEN_WRITE, "USERFS_OPEN_WRITE mismatch");
_Static_assert(USERFS_OPEN_CREATE == VFS_OPEN_CREATE, "USERFS_OPEN_CREATE mismatch");
_Static_assert(USERFS_OPEN_EXCLUSIVE == VFS_OPEN_EXCLUSIVE, "USERFS_OPEN_EXCLUSIVE mismatch");
_Static_assert(USERFS_OPEN_DIRECTORY == VFS_OPEN_DIRECTORY, "USERFS_OPEN_DIRECTORY mismatch");
_Static_assert(USERFS_OPEN_TRUNC == VFS_OPEN_TRUNC, "USERFS_OPEN_TRUNC mismatch");

static bool ufs_str_eq(const char *a, const char *b)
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

static size_t ufs_str_len(const char *s, size_t cap)
{
    size_t n = 0U;

    while (n < cap && s[n] != '\0') {
        ++n;
    }
    return n;
}

static void ufs_str_copy(char *dst, size_t cap, const char *src)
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

static bool ufs_caller_is_host_root_admin(const struct vfs_state *state, size_t process_slot)
{
    const struct vfs_process_record *proc = &state->processes[process_slot];

    if (
        proc->euid != PM_CRED_UID_ROOT
        || vfs_process_is_chrooted(state, process_slot)
        || state->container[process_slot].uts_ns != 0U
        || state->container[process_slot].pid_ns != 0U
        || state->container[process_slot].net_ns != 0U
        || state->container[process_slot].mnt_ns != 0U
    ) {
        return false;
    }
    if (
        (state->sandbox[process_slot].flags & SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U
        && (state->sandbox[process_slot].promises & SANDBOX_PLEDGE_ADMIN) == 0U
    ) {
        return false;
    }
    return true;
}

static bool ufs_ident_valid(const char *s, size_t cap)
{
    size_t len = ufs_str_len(s, cap);

    if (len == 0U || len >= cap) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        char c = s[i];

        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
              || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) {
            return false;
        }
    }
    return true;
}

static enum vfs_result ufs_status_to_vfs(int32_t st)
{
    switch (st) {
    case USERFS_OK:           return VFS_RESULT_OK;
    case USERFS_ERR_PERM:     return VFS_RESULT_PERM;
    case USERFS_ERR_NOENT:    return VFS_RESULT_NOT_FOUND;
    case USERFS_ERR_ACCESS:   return VFS_RESULT_ACCESS;
    case USERFS_ERR_EXIST:    return VFS_RESULT_EXISTS;
    case USERFS_ERR_XDEV:     return VFS_RESULT_EXDEV;
    case USERFS_ERR_NOTDIR:   return VFS_RESULT_NOT_DIRECTORY;
    case USERFS_ERR_ISDIR:    return VFS_RESULT_IS_DIRECTORY;
    case USERFS_ERR_INVAL:    return VFS_RESULT_MALFORMED;
    case USERFS_ERR_NOSPC:    return VFS_RESULT_NO_SPACE;
    case USERFS_ERR_ROFS:     return VFS_RESULT_READ_ONLY;
    case USERFS_ERR_RANGE:    return VFS_RESULT_RANGE;
    case USERFS_ERR_NOTEMPTY: return VFS_RESULT_NOT_EMPTY;
    case USERFS_ERR_LOOP:     return VFS_RESULT_LOOP;
    case USERFS_ERR_NOSYS:    return VFS_RESULT_NOT_SUPPORTED;
    default:                  return VFS_RESULT_IO;
    }
}

static uint64_t ufs_make_ino(uint8_t mount_id, uint64_t node_id)
{
    return VFS_TMPFS_NODE_TAG
        | ((uint64_t)(mount_id & 0xfU) << 48)
        | (node_id & UINT64_C(0x0000ffffffffffff));
}

static uint8_t ufs_mode_to_dtype(uint32_t mode)
{
    switch (mode & RAMFS_MODE_TYPE_MASK) {
    case RAMFS_MODE_DIRECTORY: return 4U; /* DT_DIR */
    case RAMFS_MODE_REGULAR:   return 8U; /* DT_REG */
    case RAMFS_MODE_SYMLINK:   return 10U; /* DT_LNK */
    case RAMFS_MODE_FIFO:      return 1U; /* DT_FIFO */
    case RAMFS_MODE_SOCKET:    return 12U; /* DT_SOCK */
    default:                   return 0U;
    }
}

static void ufs_put_u16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)(v >> 8);
}

static void ufs_put_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void ufs_put_u64_le(uint8_t *p, uint64_t v)
{
    ufs_put_u32_le(p, (uint32_t)v);
    ufs_put_u32_le(p + 4U, (uint32_t)(v >> 32));
}

static int64_t ufs_now_realtime_sec(const struct vfs_state *state, const struct vfs_io *io)
{
    struct vfs_tty_request req;
    struct vfs_tty_response resp;
    uint64_t ticks;
    uint64_t mono_ns;
    int64_t offset;
    uint64_t now_ns;

    vfs_zero_bytes(&req, sizeof(req));
    req.operation = VFS_TTY_CLOCK;
    req.request_id = UINT64_MAX;
    vfs_zero_bytes(&resp, sizeof(resp));
    if (io == NULL || io->tty_call == NULL
        || vfs_console_call(io, &req, &resp) != VFS_CORE_OK
        || resp.request_id != UINT64_MAX || resp.result != TTY_RESULT_OK) {
        return 0;
    }
    ticks = resp.transferred_count;
    mono_ns = ticks <= UINT64_MAX / PM_CLOCK_NS_PER_TICK
        ? ticks * PM_CLOCK_NS_PER_TICK : UINT64_MAX;
    offset = state->realtime_offset_ns;
    if (offset >= 0) {
        uint64_t add = (uint64_t)offset;

        now_ns = mono_ns <= UINT64_MAX - add ? mono_ns + add : UINT64_MAX;
    } else {
        uint64_t sub = (uint64_t)(-(offset + 1)) + UINT64_C(1);

        now_ns = mono_ns > sub ? mono_ns - sub : 0U;
    }
    return (int64_t)(now_ns / UINT64_C(1000000000));
}

static bool ufs_utimens_flags_valid(uint32_t tf, uint64_t atime_ns, uint64_t mtime_ns)
{
    if ((tf & ~VFS_UTIME_DEFINED_MASK) != 0U) {
        return false;
    }
    if ((tf & (VFS_UTIME_ATIME_SET | VFS_UTIME_ATIME_NOW))
        == (VFS_UTIME_ATIME_SET | VFS_UTIME_ATIME_NOW)) {
        return false;
    }
    if ((tf & (VFS_UTIME_MTIME_SET | VFS_UTIME_MTIME_NOW))
        == (VFS_UTIME_MTIME_SET | VFS_UTIME_MTIME_NOW)) {
        return false;
    }
    if ((tf & VFS_UTIME_ATIME_SET) == 0U && atime_ns != 0U) {
        return false;
    }
    if ((tf & VFS_UTIME_MTIME_SET) == 0U && mtime_ns != 0U) {
        return false;
    }
    return true;
}

static enum vfs_client_result ufs_copy(
    const struct vfs_io *io,
    endpoint_t ep,
    grant_t grant,
    uint64_t off,
    void *buf,
    size_t len,
    bool to_app
)
{
    return io->client_copy(
        io->context,
        to_app ? VFS_CLIENT_TO_APPLICATION : VFS_CLIENT_FROM_APPLICATION,
        ep, grant, off, buf, len
    );
}

/* --- Per-process USERFS CWD helpers --- */
void vfs_userfs_clear_proc_cwd(struct vfs_state *state, size_t process_slot)
{
    for (size_t i = 0U; i < VFS_USERFS_CWD_CAP; ++i) {
        if (state->userfs_cwds[i].in_use != 0U
            && state->userfs_cwds[i].proc_slot == (uint16_t)process_slot) {
            vfs_zero_bytes(&state->userfs_cwds[i], sizeof(state->userfs_cwds[i]));
        }
    }
}

static const char *ufs_get_proc_cwd(const struct vfs_state *state, size_t process_slot, uint8_t *mid_out)
{
    for (size_t i = 0U; i < VFS_USERFS_CWD_CAP; ++i) {
        if (state->userfs_cwds[i].in_use != 0U
            && state->userfs_cwds[i].proc_slot == (uint16_t)process_slot) {
            if (mid_out != NULL) {
                *mid_out = state->userfs_cwds[i].mount_id;
            }
            return state->userfs_cwds[i].rel_path;
        }
    }
    return NULL;
}

static enum vfs_result ufs_set_proc_cwd(
    struct vfs_state *state,
    size_t process_slot,
    uint8_t mount_id,
    const char *rel_path
)
{
    size_t free_idx = VFS_USERFS_CWD_CAP;
    size_t rlen = rel_path != NULL ? ufs_str_len(rel_path, USERFS_PATH_MAX) : 0U;

    if (rlen >= sizeof(state->userfs_cwds[0].rel_path)) {
        return VFS_RESULT_RANGE;
    }
    for (size_t i = 0U; i < VFS_USERFS_CWD_CAP; ++i) {
        if (state->userfs_cwds[i].in_use != 0U
            && state->userfs_cwds[i].proc_slot == (uint16_t)process_slot) {
            state->userfs_cwds[i].mount_id = mount_id;
            ufs_str_copy(state->userfs_cwds[i].rel_path, sizeof(state->userfs_cwds[i].rel_path), rel_path);
            return VFS_RESULT_OK;
        }
        if (state->userfs_cwds[i].in_use == 0U && free_idx == VFS_USERFS_CWD_CAP) {
            free_idx = i;
        }
    }
    if (free_idx == VFS_USERFS_CWD_CAP) {
        return VFS_RESULT_NO_SPACE;
    }
    vfs_zero_bytes(&state->userfs_cwds[free_idx], sizeof(state->userfs_cwds[free_idx]));
    state->userfs_cwds[free_idx].in_use = 1U;
    state->userfs_cwds[free_idx].mount_id = mount_id;
    state->userfs_cwds[free_idx].proc_slot = (uint16_t)process_slot;
    ufs_str_copy(state->userfs_cwds[free_idx].rel_path, sizeof(state->userfs_cwds[free_idx].rel_path), rel_path);
    return VFS_RESULT_OK;
}

void vfs_userfs_inherit_cwd(struct vfs_state *state, size_t parent_slot, size_t child_slot)
{
    uint8_t mid = 0U;
    const char *rel = ufs_get_proc_cwd(state, parent_slot, &mid);

    vfs_userfs_clear_proc_cwd(state, child_slot);
    if (rel != NULL) {
        (void)ufs_set_proc_cwd(state, child_slot, mid, rel);
    }
}

/* --- Handle pool helpers --- */
static bool ufs_alloc_handle(struct vfs_state *state, size_t *slot_out)
{
    for (size_t i = 0U; i < VFS_USERFS_HANDLE_CAP; ++i) {
        if (state->userfs_handles[i].in_use == 0U) {
            vfs_zero_bytes(&state->userfs_handles[i], sizeof(state->userfs_handles[i]));
            state->userfs_handles[i].in_use = 1U;
            *slot_out = i;
            return true;
        }
    }
    return false;
}

static bool ufs_find_free_fd_and_open_file(
    const struct vfs_state *state,
    size_t process_slot,
    size_t *fd_out,
    size_t *of_out
)
{
    const struct vfs_process_record *proc = &state->processes[process_slot];
    uint64_t rlim = state->process_rlimits[process_slot][PM_RLIMIT_NOFILE].cur;
    size_t max_fd = VFS_DESCRIPTOR_CAPACITY;

    if (rlim < (uint64_t)max_fd) {
        max_fd = (size_t)rlim;
    }
    for (size_t fd = 0U; fd < max_fd; ++fd) {
        if (proc->descriptors[fd] == 0U) {
            for (size_t of = 0U; of < VFS_OPEN_FILE_CAPACITY; ++of) {
                if (state->open_files[of].state == VFS_OPEN_FILE_FREE) {
                    *fd_out = fd;
                    *of_out = of;
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

/* --- Path normalization & mount matching --- */
static bool ufs_canonicalize(const char *raw, char *out, size_t cap)
{
    size_t out_len = 0U;
    size_t i = 0U;

    if (raw == NULL || raw[0] != '/' || cap < 2U) {
        return false;
    }
    out[out_len++] = '/';
    out[out_len] = '\0';
    while (raw[i] != '\0') {
        size_t start;
        size_t clen;

        while (raw[i] == '/') {
            ++i;
        }
        if (raw[i] == '\0') {
            break;
        }
        start = i;
        while (raw[i] != '\0' && raw[i] != '/') {
            ++i;
        }
        clen = i - start;
        if (clen == 1U && raw[start] == '.') {
            continue;
        }
        if (clen == 2U && raw[start] == '.' && raw[start + 1U] == '.') {
            if (out_len > 1U) {
                while (out_len > 1U && out[out_len - 1U] != '/') {
                    --out_len;
                }
                if (out_len > 1U) {
                    --out_len;
                }
                out[out_len] = '\0';
            }
            continue;
        }
        if (out_len > 1U) {
            if (out_len + 1U >= cap) {
                return false;
            }
            out[out_len++] = '/';
        }
        if (out_len + clen >= cap) {
            return false;
        }
        vfs_copy_bytes(out + out_len, raw + start, clen);
        out_len += clen;
        out[out_len] = '\0';
    }
    return true;
}

static bool ufs_build_abs_path(
    const struct vfs_state *state,
    size_t process_slot,
    bool use_dirfd,
    uint32_t dirfd,
    const char *raw_path,
    char *canon_out,
    size_t cap
)
{
    char *joined = vfs_userfs_join_tmp;
    size_t pos = 0U;

    if (raw_path == NULL || raw_path[0] == '\0') {
        return false;
    }
    if (raw_path[0] == '/') {
        return ufs_canonicalize(raw_path, canon_out, cap);
    }
    /* Relative path: resolve base from dirfd (if USERFS handle) or USERFS cwd */
    if (use_dirfd) {
        const struct vfs_process_record *proc = &state->processes[process_slot];
        uint16_t of_ref;
        const struct vfs_open_file *of;
        const struct vfs_userfs_handle *h;
        const struct vfs_mount *m;

        if (dirfd >= VFS_DESCRIPTOR_CAPACITY) {
            return false;
        }
        of_ref = proc->descriptors[dirfd];
        if (of_ref == 0U || of_ref > VFS_OPEN_FILE_CAPACITY) {
            return false;
        }
        of = &state->open_files[of_ref - 1U];
        if (of->state != VFS_OPEN_FILE_ACTIVE || of->kind != VFS_OBJECT_VIRTUAL
            || of->virt_subkind != VFS_VIRT_SUB_USERFS || of->special >= VFS_USERFS_HANDLE_CAP) {
            return false;
        }
        h = &state->userfs_handles[of->special];
        if (h->in_use == 0U || h->is_dir == 0U || h->mount_id >= VFS_MOUNT_CAPACITY) {
            return false;
        }
        m = &state->mounts[h->mount_id];
        if (m->kind != VFS_MOUNT_KIND_USERFS) {
            return false;
        }
        ufs_str_copy(joined, sizeof(vfs_userfs_join_tmp), m->target);
        pos = ufs_str_len(joined, sizeof(vfs_userfs_join_tmp));
        if (h->rel_path[0] != '\0' && !(h->rel_path[0] == '/' && h->rel_path[1] == '\0')) {
            size_t rlen = ufs_str_len(h->rel_path, sizeof(h->rel_path));

            if (pos + rlen + 2U >= sizeof(vfs_userfs_join_tmp)) {
                return false;
            }
            vfs_copy_bytes(joined + pos, h->rel_path, rlen);
            pos += rlen;
            joined[pos] = '\0';
        }
    } else {
        uint8_t mid = 0U;
        const char *rel = ufs_get_proc_cwd(state, process_slot, &mid);

        if (rel == NULL || mid >= VFS_MOUNT_CAPACITY
            || state->mounts[mid].kind != VFS_MOUNT_KIND_USERFS) {
            return false;
        }
        ufs_str_copy(joined, sizeof(vfs_userfs_join_tmp), state->mounts[mid].target);
        pos = ufs_str_len(joined, sizeof(vfs_userfs_join_tmp));
        if (rel[0] != '\0' && !(rel[0] == '/' && rel[1] == '\0')) {
            size_t rlen = ufs_str_len(rel, 96U);

            if (pos + rlen + 2U >= sizeof(vfs_userfs_join_tmp)) {
                return false;
            }
            vfs_copy_bytes(joined + pos, rel, rlen);
            pos += rlen;
            joined[pos] = '\0';
        }
    }
    if (pos + 1U + ufs_str_len(raw_path, VFS_PATH_MAX) + 1U >= sizeof(vfs_userfs_join_tmp)) {
        return false;
    }
    if (pos == 0U || joined[pos - 1U] != '/') {
        joined[pos++] = '/';
    }
    ufs_str_copy(joined + pos, sizeof(vfs_userfs_join_tmp) - pos, raw_path);
    return ufs_canonicalize(joined, canon_out, cap);
}

static bool ufs_match_mount(
    const struct vfs_state *state,
    size_t process_slot,
    const char *canon_abs,
    uint8_t *mount_id_out,
    uint8_t *slot_id_out,
    char *rel_out,
    size_t rel_cap,
    bool *too_long_out
)
{
    uint8_t caller_ns = state->container[process_slot].mnt_ns;
    uint8_t ns_bit = (uint8_t)(UINT8_C(1) << caller_ns);
    size_t best_len = 0U;
    uint8_t best_mid = 0U;
    size_t clen = ufs_str_len(canon_abs, VFS_PATH_MAX);

    if (vfs_process_is_chrooted(state, process_slot)) {
        return false;
    }
    for (uint8_t mid = 1U; mid < VFS_MOUNT_CAPACITY; ++mid) {
        const struct vfs_mount *m = &state->mounts[mid];
        size_t tlen;

        if (m->kind != VFS_MOUNT_KIND_USERFS || (m->ns_mask & ns_bit) == 0U) {
            continue;
        }
        tlen = ufs_str_len(m->target, sizeof(m->target));
        if (tlen < 2U || clen < tlen) {
            continue;
        }
        if (clen > tlen && canon_abs[tlen] != '/') {
            continue;
        }
        {
            bool eq = true;

            for (size_t k = 0U; k < tlen; ++k) {
                if (canon_abs[k] != m->target[k]) {
                    eq = false;
                    break;
                }
            }
            if (eq && tlen > best_len) {
                best_len = tlen;
                best_mid = mid;
            }
        }
    }
    if (best_mid == 0U) {
        return false;
    }
    *mount_id_out = best_mid;
    *slot_id_out = state->mounts[best_mid].tmpfs_slot;
    if (too_long_out != NULL) {
        *too_long_out = false;
    }
    if (clen == best_len) {
        ufs_str_copy(rel_out, rel_cap, "/");
    } else {
        if (clen - best_len >= rel_cap) {
            if (too_long_out != NULL) {
                *too_long_out = true;
            }
            if (rel_cap > 0U) {
                rel_out[0] = '\0';
            }
            return true;
        }
        ufs_str_copy(rel_out, rel_cap, canon_abs + best_len);
    }
    return true;
}

/* --- Waiter management --- */
static enum vfs_core_error ufs_reply_waiter_full(
    struct vfs_state *state,
    size_t slot,
    const struct vfs_result_action *act,
    const struct vfs_io *io,
    struct vfs_result_action *sync_out
)
{
    state->processes[slot].waiter_kind = VFS_WAITER_NONE;
    vfs_zero_bytes(&state->waiters[slot], sizeof(state->waiters[slot]));
    if (sync_out != NULL) {
        vfs_copy_bytes(sync_out, act, sizeof(*sync_out));
        return VFS_CORE_OK;
    }
    if (io == NULL || io->reply_application == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return io->reply_application(io->context, act) == VFS_BACKEND_OK
        ? VFS_CORE_OK : VFS_CORE_ERROR_INVARIANT;
}

static enum vfs_core_error ufs_reply_simple(
    struct vfs_state *state,
    size_t slot,
    enum vfs_result res,
    uint64_t xfer,
    const struct vfs_io *io
)
{
    struct vfs_userfs_waiter w;
    struct vfs_result_action act;

    vfs_copy_bytes(&w, &state->waiters[slot].userfs, sizeof(w));
    vfs_zero_bytes(&act, sizeof(act));
    act.active = true;
    act.reply_token = w.reply_token;
    act.request_type = w.orig_msg_type;
    act.result = res;
    act.transferred_count = xfer;
    return ufs_reply_waiter_full(state, slot, &act, io, NULL);
}

static uint8_t ufs_classify_barrier(
    uint8_t op,
    uint8_t sub_flags,
    const struct userfs_req *req
)
{
    switch ((enum userfs_op)op) {
    case USERFS_OP_STAT:
    case USERFS_OP_READLINK:
    case USERFS_OP_STATVFS:
        return UFS_BARRIER_SHARED_PATH;
    case USERFS_OP_OPEN:
        return (req->open_flags & (USERFS_OPEN_CREATE | USERFS_OPEN_TRUNC)) != 0U
            ? UFS_BARRIER_MOUNT
            : UFS_BARRIER_SHARED_PATH;
    case USERFS_OP_FSTAT:
        return UFS_BARRIER_SHARED_NODE;
    case USERFS_OP_READ:
        return (sub_flags & USERFS_SUB_POSITIONAL) != 0U
            ? UFS_BARRIER_SHARED_NODE
            : UFS_BARRIER_OPEN_FILE;
    case USERFS_OP_GETDENTS:
        return UFS_BARRIER_OPEN_FILE;
    case USERFS_OP_WRITE:
    case USERFS_OP_FSYNC:
        return req->node_id != 0U ? UFS_BARRIER_NODE : UFS_BARRIER_MOUNT;
    case USERFS_OP_TRUNCATE:
    case USERFS_OP_SETATTR:
        return req->node_id != 0U ? UFS_BARRIER_NODE : UFS_BARRIER_MOUNT;
    case USERFS_OP_MKDIR:
    case USERFS_OP_MKFIFO:
    case USERFS_OP_UNLINK:
    case USERFS_OP_RMDIR:
    case USERFS_OP_RENAME:
    case USERFS_OP_SYMLINK:
    case USERFS_OP_LINK:
    case USERFS_OP_NONE:
    case USERFS_DRV_OP_REGISTER:
    case USERFS_DRV_OP_DETACH_LU:
    default:
        return UFS_BARRIER_MOUNT;
    }
}

static bool ufs_txns_conflict(
    const struct vfs_userfs_txn_meta *a,
    const struct vfs_userfs_txn_meta *b
)
{
    if (a->barrier_kind == UFS_BARRIER_MOUNT || b->barrier_kind == UFS_BARRIER_MOUNT) {
        return true;
    }
    if ((a->barrier_kind == UFS_BARRIER_NODE && b->barrier_kind == UFS_BARRIER_SHARED_PATH)
        || (a->barrier_kind == UFS_BARRIER_SHARED_PATH && b->barrier_kind == UFS_BARRIER_NODE)) {
        return true;
    }
    if (a->barrier_kind == UFS_BARRIER_OPEN_FILE
        && b->barrier_kind == UFS_BARRIER_OPEN_FILE
        && a->open_file_ref != 0U
        && a->open_file_ref == b->open_file_ref) {
        return true;
    }
    if (a->node_id != 0U && a->node_id == b->node_id) {
        if (a->barrier_kind == UFS_BARRIER_NODE || b->barrier_kind == UFS_BARRIER_NODE) {
            return true;
        }
    }
    return false;
}

static void ufs_slot_queue_reset(struct vfs_userfs_slot *sl)
{
    sl->queued_count = 0U;
    sl->dispatched_count = 0U;
    sl->queue_head = USERFS_TXN_NONE;
    sl->queue_tail = USERFS_TXN_NONE;
}

static void ufs_slot_queue_push(struct vfs_state *state, uint8_t slot_id, uint16_t idx)
{
    struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];

    state->userfs_txns[idx].next_idx = USERFS_TXN_NONE;
    if (sl->queue_tail == USERFS_TXN_NONE) {
        sl->queue_head = idx;
        sl->queue_tail = idx;
    } else {
        state->userfs_txns[sl->queue_tail].next_idx = idx;
        sl->queue_tail = idx;
    }
    ++sl->queued_count;
}

static void ufs_slot_queue_unlink(struct vfs_state *state, uint8_t slot_id, uint16_t target)
{
    struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];
    uint16_t prev = USERFS_TXN_NONE;
    uint16_t cur = sl->queue_head;

    while (cur < USERFS_TXN_POOL_CAP) {
        uint16_t nxt = state->userfs_txns[cur].next_idx;

        if (cur == target) {
            if (prev == USERFS_TXN_NONE) {
                sl->queue_head = nxt;
            } else {
                state->userfs_txns[prev].next_idx = nxt;
            }
            if (sl->queue_tail == cur) {
                sl->queue_tail = prev;
            }
            if (state->userfs_txns[cur].state == VFS_UFS_TXN_QUEUED && sl->queued_count > 0U) {
                --sl->queued_count;
            } else if (state->userfs_txns[cur].state == VFS_UFS_TXN_DISPATCHED
                       && sl->dispatched_count > 0U) {
                --sl->dispatched_count;
            }
            vfs_zero_bytes(&state->userfs_txns[cur], sizeof(state->userfs_txns[cur]));
            return;
        }
        prev = cur;
        cur = nxt;
    }
}

static bool ufs_alloc_txn(
    struct vfs_state *state,
    uint8_t slot_id,
    uint16_t *idx_out
)
{
    const struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];
    uint32_t slot_total = (uint32_t)sl->queued_count + (uint32_t)sl->dispatched_count;
    uint32_t free_count = 0U;
    uint32_t reserve_for_idle_siblings = 0U;
    uint16_t first_free = USERFS_TXN_NONE;

    if (slot_total >= USERFS_SLOT_QUEUE_MAX) {
        return false;
    }
    for (uint16_t i = 0U; i < USERFS_TXN_POOL_CAP; ++i) {
        if (state->userfs_txns[i].state == VFS_UFS_TXN_FREE) {
            if (first_free == USERFS_TXN_NONE) {
                first_free = i;
            }
            ++free_count;
        }
    }
    if (first_free == USERFS_TXN_NONE) {
        return false;
    }
    if (slot_total > 0U) {
        for (uint8_t s = 0U; s < USERFS_SLOT_MAX; ++s) {
            const struct vfs_userfs_slot *other = &state->userfs_slots[s];

            if (s != slot_id && other->in_use != 0U && other->connected != 0U
                && other->queued_count == 0U && other->dispatched_count == 0U) {
                ++reserve_for_idle_siblings;
            }
        }
        if (free_count <= reserve_for_idle_siblings) {
            return false;
        }
    }
    *idx_out = first_free;
    return true;
}

static uint16_t ufs_find_next_dispatchable(const struct vfs_state *state, uint8_t slot_id)
{
    const struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];
    uint8_t win = sl->max_inflight != 0U ? sl->max_inflight : 1U;
    uint16_t cur;

    if (sl->in_use == 0U || sl->connected == 0U
        || sl->queued_count == 0U || sl->dispatched_count >= win) {
        return USERFS_TXN_NONE;
    }
    cur = sl->queue_head;
    while (cur < USERFS_TXN_POOL_CAP) {
        const struct vfs_userfs_txn_meta *cand = &state->userfs_txns[cur];

        if (cand->state == VFS_UFS_TXN_QUEUED) {
            bool blocked = false;
            uint16_t p = sl->queue_head;

            while (p < USERFS_TXN_POOL_CAP && p != cur) {
                if (ufs_txns_conflict(&state->userfs_txns[p], cand)) {
                    blocked = true;
                    break;
                }
                p = state->userfs_txns[p].next_idx;
            }
            if (!blocked) {
                return cur;
            }
        }
        cur = cand->next_idx;
    }
    return USERFS_TXN_NONE;
}

/* Refresh offset from settled open_file->position / handle->size right before dispatch. */
static bool ufs_prepare_dispatch_offset(
    struct vfs_state *state,
    uint16_t txn_idx,
    enum vfs_result *fail_res_out
)
{
    const struct vfs_userfs_txn_meta *tm = &state->userfs_txns[txn_idx];
    struct userfs_req *req = &vfs_userfs_req_bufs[txn_idx];
    size_t p;
    const struct vfs_userfs_waiter *w;
    const struct vfs_open_file *of;
    const struct vfs_userfs_handle *h;

    if (tm->waiter_slot == 0U || tm->waiter_slot > VFS_PROCESS_CAPACITY) {
        *fail_res_out = VFS_RESULT_IO;
        return false;
    }
    p = (size_t)(tm->waiter_slot - 1U);
    if (state->processes[p].state != VFS_PROCESS_ACTIVE
        || state->processes[p].waiter_kind != VFS_WAITER_USERFS) {
        *fail_res_out = VFS_RESULT_IO;
        return false;
    }
    w = &state->waiters[p].userfs;
    if ((w->sub_flags & USERFS_SUB_POSITIONAL) != 0U
        || (req->op != USERFS_OP_READ && req->op != USERFS_OP_WRITE && req->op != USERFS_OP_GETDENTS)) {
        return true;
    }
    if (tm->open_file_ref < 1U || tm->open_file_ref > VFS_OPEN_FILE_CAPACITY) {
        *fail_res_out = VFS_RESULT_IO;
        return false;
    }
    of = &state->open_files[tm->open_file_ref - 1U];
    if (of->state != VFS_OPEN_FILE_ACTIVE || of->virt_subkind != VFS_VIRT_SUB_USERFS
        || of->special >= VFS_USERFS_HANDLE_CAP
        || state->userfs_handles[of->special].in_use == 0U) {
        *fail_res_out = VFS_RESULT_IO;
        return false;
    }
    h = &state->userfs_handles[of->special];
    if (req->op == USERFS_OP_READ || req->op == USERFS_OP_GETDENTS) {
        req->offset = of->position;
        return true;
    }
    /* Non-positional USERFS_OP_WRITE (including O_APPEND): recompute settled offset & limits. */
    {
        uint64_t off = (of->open_flags & VFS_OPEN_APPEND) != 0U ? h->size : of->position;

        if (off > MFS_FILE_SIZE_MAX || (uint64_t)req->length > MFS_FILE_SIZE_MAX - off) {
            *fail_res_out = VFS_RESULT_RANGE;
            return false;
        }
        if (off + (uint64_t)req->length > state->process_rlimits[p][PM_RLIMIT_FSIZE].cur) {
            *fail_res_out = VFS_RESULT_FILE_TOO_LARGE;
            return false;
        }
        req->offset = off;
        return true;
    }
}

static void ufs_sync_node_size(
    struct vfs_state *state,
    uint8_t mount_id,
    uint64_t node_id,
    uint64_t new_size
)
{
    if (node_id == 0U) {
        return;
    }
    for (size_t i = 0U; i < VFS_USERFS_HANDLE_CAP; ++i) {
        struct vfs_userfs_handle *h = &state->userfs_handles[i];

        if (h->in_use != 0U && h->is_dir == 0U && h->mount_id == mount_id && h->node_id == node_id) {
            h->size = new_size;
        }
    }
}

static enum vfs_core_error ufs_fail_slot_client(
    struct vfs_state *state,
    uint8_t slot_id,
    const struct vfs_io *io
)
{
    struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];

    if (sl->in_use == 0U) {
        return VFS_CORE_OK;
    }
    while (sl->queue_head < USERFS_TXN_POOL_CAP) {
        uint16_t idx = sl->queue_head;
        struct vfs_userfs_txn_meta tm;

        vfs_copy_bytes(&tm, &state->userfs_txns[idx], sizeof(tm));
        ufs_slot_queue_unlink(state, slot_id, idx);
        if (tm.canceled == 0U && tm.waiter_slot >= 1U && tm.waiter_slot <= VFS_PROCESS_CAPACITY) {
            size_t p = (size_t)(tm.waiter_slot - 1U);

            if (state->processes[p].state == VFS_PROCESS_ACTIVE
                && state->processes[p].waiter_kind == VFS_WAITER_USERFS
                && state->waiters[p].userfs.userfs_slot == slot_id
                && state->waiters[p].userfs.req_id == tm.req_id
                && (state->waiters[p].userfs.sub_flags & USERFS_SUB_DRIVER_RD) == 0U) {
                if (ufs_reply_simple(state, p, VFS_RESULT_IO, 0U, io) != VFS_CORE_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
            }
        }
    }
    ufs_slot_queue_reset(sl);
    return VFS_CORE_OK;
}

/* Pops & prepares the next dispatchable txn, failing any post-queue limit violations inline. */
static enum vfs_core_error ufs_pick_ready_txn(
    struct vfs_state *state,
    uint8_t slot_id,
    const struct vfs_io *io,
    uint16_t *idx_out
)
{
    for (;;) {
        uint16_t idx = ufs_find_next_dispatchable(state, slot_id);
        enum vfs_result fail_res = VFS_RESULT_IO;

        if (idx == USERFS_TXN_NONE) {
            *idx_out = USERFS_TXN_NONE;
            return VFS_CORE_OK;
        }
        if (ufs_prepare_dispatch_offset(state, idx, &fail_res)) {
            *idx_out = idx;
            return VFS_CORE_OK;
        }
        {
            struct vfs_userfs_txn_meta tm;

            vfs_copy_bytes(&tm, &state->userfs_txns[idx], sizeof(tm));
            ufs_slot_queue_unlink(state, slot_id, idx);
            if (tm.canceled == 0U && tm.waiter_slot >= 1U
                && tm.waiter_slot <= VFS_PROCESS_CAPACITY) {
                size_t p = (size_t)(tm.waiter_slot - 1U);

                if (state->processes[p].state == VFS_PROCESS_ACTIVE
                    && state->processes[p].waiter_kind == VFS_WAITER_USERFS
                    && state->waiters[p].userfs.req_id == tm.req_id
                    && (state->waiters[p].userfs.sub_flags & USERFS_SUB_DRIVER_RD) == 0U) {
                    if (ufs_reply_simple(state, p, fail_res, 0U, io) != VFS_CORE_OK) {
                        return VFS_CORE_ERROR_INVARIANT;
                    }
                }
            }
        }
    }
}

static void ufs_mark_txn_dispatched(struct vfs_state *state, uint8_t slot_id, uint16_t idx)
{
    struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];

    state->userfs_txns[idx].state = VFS_UFS_TXN_DISPATCHED;
    if (sl->queued_count > 0U) {
        --sl->queued_count;
    }
    ++sl->dispatched_count;
    ++sl->total_dispatched;
    if ((uint32_t)sl->dispatched_count > sl->max_observed_inflight) {
        sl->max_observed_inflight = (uint32_t)sl->dispatched_count;
    }
}

static enum vfs_core_error ufs_wake_driver_reader(
    struct vfs_state *state,
    uint8_t slot_id,
    const struct vfs_io *io
)
{
    struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];

    if (sl->connected == 0U) {
        return vfs_poll_wake(state, io);
    }
    for (;;) {
        uint16_t idx = USERFS_TXN_NONE;
        bool dispatched = false;

        if (ufs_pick_ready_txn(state, slot_id, io, &idx) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
        if (idx == USERFS_TXN_NONE) {
            break;
        }
        for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
            struct vfs_userfs_waiter *w;
            enum vfs_client_result cr;

            if (state->processes[p].state != VFS_PROCESS_ACTIVE
                || state->processes[p].waiter_kind != VFS_WAITER_USERFS) {
                continue;
            }
            w = &state->waiters[p].userfs;
            if ((w->sub_flags & USERFS_SUB_DRIVER_RD) == 0U
                || w->open_file_ref != sl->driver_open_file_ref) {
                continue;
            }
            if (w->count < sizeof(struct userfs_req)) {
                if (ufs_reply_simple(state, p, VFS_RESULT_MALFORMED, 0U, io) != VFS_CORE_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                continue;
            }
            cr = ufs_copy(io, w->endpoint, w->grant, w->grant_offset,
                          &vfs_userfs_req_bufs[idx], sizeof(struct userfs_req), true);
            if (cr == VFS_CLIENT_OK) {
                ufs_mark_txn_dispatched(state, slot_id, idx);
                if (ufs_reply_simple(state, p, VFS_RESULT_OK, sizeof(struct userfs_req), io)
                    != VFS_CORE_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                dispatched = true;
                break;
            }
            if (ufs_reply_simple(state, p, VFS_RESULT_GRANT, 0U, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
        if (!dispatched) {
            break;
        }
    }
    return vfs_poll_wake(state, io);
}

static enum vfs_core_error ufs_complete_client_reply(
    struct vfs_state *state,
    uint8_t slot_id,
    uint16_t txn_idx,
    size_t wslot,
    const struct userfs_resp *resp,
    const struct vfs_io *io,
    struct vfs_result_action *sync_out
);

static enum vfs_core_error ufs_submit_req(
    struct vfs_state *state,
    size_t process_slot,
    uint8_t slot_id,
    uint8_t mount_id,
    uint8_t op,
    uint8_t sub_flags,
    uint16_t open_file_ref,
    uint16_t descriptor,
    uint32_t extra_arg,
    const struct userfs_req *req_body,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];
    struct vfs_userfs_waiter *w;
    struct vfs_userfs_txn_meta *tm;
    uint16_t txn_idx = USERFS_TXN_NONE;

    if (sl->in_use == 0U || sl->connected == 0U) {
        vfs_prepare_result(request, VFS_RESULT_IO, action);
        return VFS_CORE_OK;
    }
    if (state->processes[process_slot].waiter_kind != VFS_WAITER_NONE) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    if (!ufs_alloc_txn(state, slot_id, &txn_idx)) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    ++state->userfs_next_req_id;
    if (state->userfs_next_req_id == 0U) {
        state->userfs_next_req_id = 1U;
    }
    vfs_copy_bytes(&vfs_userfs_req_bufs[txn_idx], req_body, sizeof(struct userfs_req));
    vfs_userfs_req_bufs[txn_idx].magic = USERFS_PROTO_MAGIC;
    vfs_userfs_req_bufs[txn_idx].version = USERFS_PROTO_VERSION;
    vfs_userfs_req_bufs[txn_idx].req_id = state->userfs_next_req_id;
    vfs_userfs_req_bufs[txn_idx].op = (uint32_t)op;

    tm = &state->userfs_txns[txn_idx];
    vfs_zero_bytes(tm, sizeof(*tm));
    tm->state = VFS_UFS_TXN_QUEUED;
    tm->slot_id = slot_id;
    tm->barrier_kind = ufs_classify_barrier(op, sub_flags, &vfs_userfs_req_bufs[txn_idx]);
    tm->waiter_slot = (uint16_t)(process_slot + 1U);
    tm->open_file_ref = open_file_ref;
    tm->next_idx = USERFS_TXN_NONE;
    tm->req_id = state->userfs_next_req_id;
    tm->node_id = req_body->node_id;
    ufs_slot_queue_push(state, slot_id, txn_idx);

    state->processes[process_slot].waiter_kind = VFS_WAITER_USERFS;
    w = &state->waiters[process_slot].userfs;
    vfs_zero_bytes(w, sizeof(*w));
    w->reply_token = request->reply_token;
    w->grant_offset = request->grant_offset;
    w->endpoint = request->source;
    w->grant = request->grant;
    w->count = request->count;
    w->req_id = state->userfs_next_req_id;
    w->open_file_ref = open_file_ref;
    w->descriptor = descriptor;
    w->userfs_slot = slot_id;
    w->mount_id = mount_id;
    w->op = op;
    w->sub_flags = sub_flags;
    w->extra_arg = extra_arg;
    w->orig_msg_type = request->type;
    vfs_zero_bytes(action, sizeof(*action));
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    if (sl->builtin_kind != VFS_BUILTIN_FS_NONE) {
        struct userfs_resp *sresp = vfs_builtin_fs_sync_resp_buf();
        enum vfs_core_error cerr;

        vfs_zero_bytes(sresp, sizeof(*sresp));
        vfs_builtin_fs_dispatch(state, io, slot_id, &vfs_userfs_req_bufs[txn_idx], sresp);
        ufs_mark_txn_dispatched(state, slot_id, txn_idx);
        cerr = ufs_complete_client_reply(
            state, slot_id, txn_idx, process_slot, sresp, io, action
        );
        ufs_slot_queue_unlink(state, slot_id, txn_idx);
        return cerr;
    }
#endif
    return ufs_wake_driver_reader(state, slot_id, io);
}

/* --- /proc/fs_driver open / read / write / close / poll --- */
void vfs_userfs_driver_open(
    struct vfs_state *state,
    size_t process_slot,
    size_t descriptor,
    size_t open_file_slot,
    uint32_t mode,
    const struct vfs_request *request,
    struct vfs_result_action *action
)
{
    struct vfs_process_record *proc = &state->processes[process_slot];
    uint32_t flags = request->open_flags;

    if ((flags & VFS_OPEN_DIRECTORY) != 0U) {
        vfs_prepare_result(request, VFS_RESULT_NOT_DIRECTORY, action);
        return;
    }
    if (!ufs_caller_is_host_root_admin(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return;
    }
    state->open_files[open_file_slot] = (struct vfs_open_file){
        .state = VFS_OPEN_FILE_ACTIVE,
        .kind = VFS_OBJECT_VIRTUAL,
        .virt_subkind = VFS_VIRT_SUB_NONE,
        .special = VFS_VIRT_PROC_FS_DRIVER,
        .access = VFS_ACCESS_READ | VFS_ACCESS_WRITE,
        .open_flags = (uint16_t)(VFS_ACCESS_READ | VFS_ACCESS_WRITE | (flags & VFS_STATUS_SETTABLE_MASK)),
        .reference_count = 1U,
    };
    proc->descriptors[descriptor] = (uint16_t)(open_file_slot + 1U);
    proc->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptor;
    action->mode = mode;
}

static bool ufs_find_slot_by_driver_of(const struct vfs_state *state, uint16_t of_ref, uint8_t *slot_out)
{
    for (uint8_t i = 0U; i < USERFS_SLOT_MAX; ++i) {
        if (state->userfs_slots[i].in_use != 0U
            && state->userfs_slots[i].builtin_kind == VFS_BUILTIN_FS_NONE
            && state->userfs_slots[i].connected != 0U
            && state->userfs_slots[i].driver_open_file_ref == of_ref) {
            *slot_out = i;
            return true;
        }
    }
    return false;
}

static enum vfs_core_error ufs_complete_client_reply(
    struct vfs_state *state,
    uint8_t slot_id,
    uint16_t txn_idx,
    size_t wslot,
    const struct userfs_resp *resp,
    const struct vfs_io *io,
    struct vfs_result_action *sync_out
)
{
    struct vfs_userfs_waiter w;
    struct vfs_result_action act;
    enum vfs_result res = ufs_status_to_vfs(resp->status);

    vfs_copy_bytes(&w, &state->waiters[wslot].userfs, sizeof(w));
    vfs_zero_bytes(&act, sizeof(act));
    act.active = true;
    act.reply_token = w.reply_token;
    act.request_type = w.orig_msg_type;
    act.result = res;

    if (res != VFS_RESULT_OK) {
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    switch ((enum userfs_op)w.op) {
    case USERFS_OP_STAT:
    case USERFS_OP_FSTAT: {
        uint64_t ino = ufs_make_ino(w.mount_id, resp->node_id);

        if ((w.sub_flags & USERFS_SUB_CHDIR) != 0U) {
            struct vfs_process_record *proc = &state->processes[wslot];
            uint16_t old_vnode = proc->working_directory_vnode;
            uint16_t mroot_vnode = state->mounts[w.mount_id].root_vnode;

            if (!vfs_mode_is_directory(resp->mode)) {
                act.result = VFS_RESULT_NOT_DIRECTORY;
                return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
            }
            if (!vfs_cred_check_permission(proc, resp->mode, resp->uid, resp->gid, VFS_X_OK, false)) {
                act.result = VFS_RESULT_ACCESS;
                return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
            }
            {
                enum vfs_result cwd_res = ufs_set_proc_cwd(
                    state, wslot, w.mount_id, vfs_userfs_req_bufs[txn_idx].path
                );
                if (cwd_res != VFS_RESULT_OK) {
                    act.result = cwd_res;
                    return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
                }
            }
            if (old_vnode != mroot_vnode) {
                ++state->vnodes[mroot_vnode - 1U].local_reference_count;
                if (vfs_release_vnode_reference(state, (size_t)(old_vnode - 1U), io) != VFS_CORE_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                proc->working_directory_vnode = mroot_vnode;
            }
            proc->cwd_mount_id = w.mount_id;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if ((w.sub_flags & USERFS_SUB_ACCESS) != 0U) {
            const struct vfs_process_record *proc = &state->processes[wslot];
            bool use_real = (w.sub_flags & USERFS_SUB_ACCESS_REAL) != 0U;
            uint32_t want = w.extra_arg & VFS_ACCESS_MODE_MASK;

            if ((want & VFS_W_OK) != 0U && vfs_mount_is_readonly(state, w.mount_id)) {
                act.result = VFS_RESULT_READ_ONLY;
            } else if (!vfs_cred_check_permission(proc, resp->mode, resp->uid, resp->gid, want, use_real)) {
                act.result = VFS_RESULT_ACCESS;
            }
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        uint32_t st_mode = resp->mode & (RAMFS_MODE_TYPE_MASK | RAMFS_MODE_PERMISSIONS);
        uint32_t ftype = st_mode & RAMFS_MODE_TYPE_MASK;
        uint64_t wire_size = resp->size;

        if (ftype == RAMFS_MODE_DIRECTORY || ftype == VFS_MODE_FIFO || ftype == VFS_MODE_SOCK) {
            wire_size = 0U;
        } else if (ftype == RAMFS_MODE_SYMLINK) {
            if (w.op == USERFS_OP_FSTAT) {
                act.result = VFS_RESULT_IO;
                return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
            }
            if (wire_size == 0U) {
                wire_size = 1U;
            } else if (wire_size > VFS_SYMLINK_MAX) {
                wire_size = VFS_SYMLINK_MAX;
            }
        } else if (ftype == RAMFS_MODE_REGULAR) {
            if (wire_size > MFS_FILE_SIZE_MAX) {
                wire_size = MFS_FILE_SIZE_MAX;
            }
        } else {
            /* Disallow unknown/zero/char/block modes that cannot satisfy VFS wire invariants. */
            act.result = VFS_RESULT_IO;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (w.op == USERFS_OP_FSTAT && w.open_file_ref >= 1U && w.open_file_ref <= VFS_OPEN_FILE_CAPACITY) {
            const struct vfs_open_file *of = &state->open_files[w.open_file_ref - 1U];

            if (of->state == VFS_OPEN_FILE_ACTIVE && of->virt_subkind == VFS_VIRT_SUB_USERFS
                && of->special < VFS_USERFS_HANDLE_CAP) {
                state->userfs_handles[of->special].size = wire_size;
                state->userfs_handles[of->special].mode = st_mode;
                state->userfs_handles[of->special].uid = resp->uid;
                state->userfs_handles[of->special].gid = resp->gid;
            }
        }
        if ((w.sub_flags & USERFS_SUB_STAT_INFO) != 0U && w.count == sizeof(struct vfs_stat_info)) {
            struct vfs_stat_info info;

            vfs_zero_bytes(&info, sizeof(info));
            info.ino = ino;
            info.size = wire_size;
            info.blocks = (wire_size + UINT64_C(511)) / UINT64_C(512);
            info.atime_ns = (uint64_t)(resp->atime_sec > 0 ? resp->atime_sec : 0) * UINT64_C(1000000000);
            info.mtime_ns = (uint64_t)(resp->mtime_sec > 0 ? resp->mtime_sec : 0) * UINT64_C(1000000000);
            info.ctime_ns = (uint64_t)(resp->ctime_sec > 0 ? resp->ctime_sec : 0) * UINT64_C(1000000000);
            info.mode = st_mode;
            info.nlink = resp->nlink != 0U ? resp->nlink : 1U;
            info.uid = resp->uid;
            info.gid = resp->gid;
            info.blksize = 4096U;
            info.dev = (uint32_t)w.mount_id;
            if (ufs_copy(io, w.endpoint, w.grant, w.grant_offset, &info, sizeof(info), true) != VFS_CLIENT_OK) {
                act.result = VFS_RESULT_GRANT;
                return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
            }
        }
        act.mode = st_mode;
        act.transferred_count = wire_size;
        act.position = ino;
        act.uid = resp->uid;
        act.gid = resp->gid;
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    case USERFS_OP_OPEN: {
        struct vfs_process_record *proc = &state->processes[wslot];
        uint32_t oflags = w.extra_arg;
        uint16_t acc = (uint16_t)(oflags & VFS_ACCESS_DEFINED_MASK);
        uint32_t omode = resp->mode & (RAMFS_MODE_TYPE_MASK | RAMFS_MODE_PERMISSIONS);
        uint32_t ftype = omode & RAMFS_MODE_TYPE_MASK;
        uint64_t clamped_size = resp->size <= MFS_FILE_SIZE_MAX ? resp->size : MFS_FILE_SIZE_MAX;
        size_t fd = 0U, of_slot = 0U, h_slot = 0U;
        uint32_t perm_want = 0U;
        bool created = ((oflags & VFS_OPEN_CREATE) != 0U) && ((resp->flags & USERFS_FLAG_CREATED) != 0U);

        if ((acc & VFS_ACCESS_DEFINED_MASK) == 0U) {
            act.result = VFS_RESULT_MALFORMED;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (ftype == RAMFS_MODE_SYMLINK) {
            act.result = VFS_RESULT_LOOP;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (ftype == VFS_MODE_SOCK) {
            act.result = VFS_RESULT_NO_DEVICE;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (ftype != RAMFS_MODE_REGULAR && ftype != RAMFS_MODE_DIRECTORY) {
            act.result = VFS_RESULT_IO;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if ((oflags & VFS_OPEN_DIRECTORY) != 0U && ftype != RAMFS_MODE_DIRECTORY) {
            act.result = VFS_RESULT_NOT_DIRECTORY;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if ((acc & VFS_ACCESS_WRITE) != 0U && ftype == RAMFS_MODE_DIRECTORY) {
            act.result = VFS_RESULT_IS_DIRECTORY;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if ((acc & VFS_ACCESS_EXEC) != 0U && ftype != RAMFS_MODE_DIRECTORY
            && vfs_mount_is_noexec(state, w.mount_id)) {
            act.result = VFS_RESULT_ACCESS;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if ((acc & VFS_ACCESS_READ) != 0U) perm_want |= VFS_R_OK;
        if ((acc & VFS_ACCESS_WRITE) != 0U) perm_want |= VFS_W_OK;
        if ((acc & VFS_ACCESS_EXEC) != 0U) perm_want |= VFS_X_OK;
        if (!created && perm_want != 0U
            && !vfs_cred_check_permission(proc, omode, resp->uid, resp->gid, perm_want, false)) {
            act.result = VFS_RESULT_ACCESS;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (ftype == RAMFS_MODE_DIRECTORY
            && ufs_str_len(vfs_userfs_req_bufs[txn_idx].path, USERFS_PATH_MAX)
                >= sizeof(state->userfs_handles[0].rel_path)) {
            act.result = VFS_RESULT_RANGE;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if ((oflags & VFS_OPEN_TRUNC) != 0U && ftype == RAMFS_MODE_REGULAR) {
            ufs_sync_node_size(state, w.mount_id, resp->node_id, clamped_size);
        }
        if (!ufs_find_free_fd_and_open_file(state, wslot, &fd, &of_slot)) {
            act.result = VFS_RESULT_NO_SPACE;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (!ufs_alloc_handle(state, &h_slot)) {
            act.result = VFS_RESULT_NO_SPACE;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        {
            struct vfs_userfs_handle *h = &state->userfs_handles[h_slot];

            h->mount_id = w.mount_id;
            h->slot_id = slot_id;
            h->is_dir = ftype == RAMFS_MODE_DIRECTORY ? 1U : 0U;
            h->mode = omode;
            h->uid = resp->uid;
            h->gid = resp->gid;
            h->node_id = resp->node_id;
            h->size = ftype == RAMFS_MODE_DIRECTORY ? 0U : clamped_size;
            h->dir_cursor = 0U;
            if (h->is_dir != 0U) {
                ufs_str_copy(h->rel_path, sizeof(h->rel_path), vfs_userfs_req_bufs[txn_idx].path);
            } else {
                h->rel_path[0] = '\0';
            }
        }
        state->open_files[of_slot] = (struct vfs_open_file){
            .state = VFS_OPEN_FILE_ACTIVE,
            .kind = VFS_OBJECT_VIRTUAL,
            .virt_subkind = VFS_VIRT_SUB_USERFS,
            .special = (uint16_t)h_slot,
            .access = acc,
            .open_flags = (uint16_t)(acc | (oflags & VFS_STATUS_SETTABLE_MASK)),
            .reference_count = 1U,
        };
        proc->descriptors[fd] = (uint16_t)(of_slot + 1U);
        proc->descriptor_flags[fd] = vfs_open_flags_to_fd_flags(oflags);
        act.descriptor = (uint32_t)fd;
        act.mode = omode;
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    case USERFS_OP_READ: {
        uint32_t n = resp->length;

        if (n > USERFS_DATA_MAX || n > w.count) {
            act.result = VFS_RESULT_IO;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (n > 0U && ufs_copy(io, w.endpoint, w.grant, w.grant_offset,
                               (void *)(uintptr_t)resp->data, (size_t)n, true) != VFS_CLIENT_OK) {
            act.result = VFS_RESULT_GRANT;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if ((w.sub_flags & USERFS_SUB_POSITIONAL) == 0U
            && w.open_file_ref >= 1U && w.open_file_ref <= VFS_OPEN_FILE_CAPACITY) {
            struct vfs_open_file *of = &state->open_files[w.open_file_ref - 1U];

            if ((uint64_t)n <= (uint64_t)INT64_MAX - of->position) {
                of->position += (uint64_t)n;
            } else {
                of->position = (uint64_t)INT64_MAX;
            }
        }
        act.transferred_count = (uint64_t)n;
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    case USERFS_OP_WRITE: {
        uint32_t n = resp->length;
        uint64_t clamped_size = resp->size <= MFS_FILE_SIZE_MAX ? resp->size : MFS_FILE_SIZE_MAX;

        if (n > w.count) {
            n = w.count;
        }
        if (n > USERFS_DATA_MAX) {
            n = USERFS_DATA_MAX;
        }

        if (w.open_file_ref >= 1U && w.open_file_ref <= VFS_OPEN_FILE_CAPACITY) {
            struct vfs_open_file *of = &state->open_files[w.open_file_ref - 1U];

            if (of->state == VFS_OPEN_FILE_ACTIVE && of->virt_subkind == VFS_VIRT_SUB_USERFS
                && of->special < VFS_USERFS_HANDLE_CAP) {
                uint64_t nid = state->userfs_handles[of->special].node_id;

                state->userfs_handles[of->special].size = clamped_size;
                ufs_sync_node_size(state, w.mount_id, nid, clamped_size);
            }
            if ((w.sub_flags & USERFS_SUB_POSITIONAL) == 0U) {
                if ((of->open_flags & VFS_OPEN_APPEND) != 0U) {
                    of->position = clamped_size;
                } else if ((uint64_t)n <= (uint64_t)INT64_MAX - of->position) {
                    of->position += (uint64_t)n;
                } else {
                    of->position = (uint64_t)INT64_MAX;
                }
            }
        }
        act.transferred_count = (uint64_t)n;
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    case USERFS_OP_GETDENTS: {
        bool posix_mode = (w.sub_flags & USERFS_SUB_DENTS_POSIX) != 0U;
        size_t max_bytes = (size_t)(w.count <= VFS_TRANSFER_MAX ? w.count : VFS_TRANSFER_MAX);
        size_t written = 0U;
        size_t n_ent;
        uint64_t last_cursor = 0U;

        if (resp->length > USERFS_DATA_MAX || (resp->length % sizeof(struct userfs_dirent)) != 0U) {
            act.result = VFS_RESULT_IO;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        n_ent = (size_t)resp->length / sizeof(struct userfs_dirent);
        if (w.open_file_ref >= 1U && w.open_file_ref <= VFS_OPEN_FILE_CAPACITY) {
            last_cursor = state->open_files[w.open_file_ref - 1U].position;
        }
        for (size_t i = 0U; i < n_ent; ++i) {
            struct userfs_dirent de;
            uint8_t rec[VFS_DIRECTORY_RECORD_SIZE];
            size_t reclen;
            size_t nlen;

            vfs_copy_bytes(&de, resp->data + i * sizeof(de), sizeof(de));
            nlen = (size_t)de.name_len;
            if (nlen == 0U || nlen >= USERFS_DIRENT_NAME_MAX) {
                last_cursor = (uint64_t)de.next_cursor;
                continue;
            }
            if (posix_mode) {
                reclen = (VFS_POSIX_DENT_HEADER_SIZE + nlen + 1U + (VFS_POSIX_DENT_ALIGN - 1U))
                    & ~(size_t)(VFS_POSIX_DENT_ALIGN - 1U);
                if (reclen > max_bytes - written) {
                    if (written == 0U) {
                        act.result = VFS_RESULT_RANGE;
                        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
                    }
                    break;
                }
                vfs_zero_bytes(rec, reclen);
                ufs_put_u64_le(rec, ufs_make_ino(w.mount_id, de.node_id));
                ufs_put_u16_le(rec + 8U, (uint16_t)reclen);
                rec[10] = ufs_mode_to_dtype(de.mode);
                vfs_copy_bytes(rec + 11U, de.name, nlen);
                rec[11U + nlen] = 0U;
            } else {
                reclen = VFS_DIRECTORY_RECORD_SIZE;
                if (reclen > max_bytes - written) {
                    break;
                }
                vfs_zero_bytes(rec, reclen);
                ufs_put_u32_le(rec, VFS_DIRECTORY_RECORD_SIZE);
                ufs_put_u32_le(rec + 4U, de.mode);
                ufs_put_u32_le(rec + 8U, (uint32_t)nlen);
                vfs_copy_bytes(rec + 16U, de.name, nlen);
            }
            if (ufs_copy(io, w.endpoint, w.grant, w.grant_offset + written, rec, reclen, true)
                != VFS_CLIENT_OK) {
                act.result = VFS_RESULT_GRANT;
                return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
            }
            written += reclen;
            last_cursor = (uint64_t)de.next_cursor;
        }
        if (n_ent == 0U) {
            last_cursor = (uint64_t)resp->next_cursor;
        }
        if (w.open_file_ref >= 1U && w.open_file_ref <= VFS_OPEN_FILE_CAPACITY) {
            state->open_files[w.open_file_ref - 1U].position = last_cursor;
        }
        if (posix_mode) {
            act.mode = VFS_GETDENTS_POSIX;
        }
        act.transferred_count = (uint64_t)written;
        act.position = last_cursor;
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    case USERFS_OP_READLINK: {
        uint32_t n = resp->length;

        if (n == 0U || n > USERFS_DATA_MAX) {
            act.result = VFS_RESULT_IO;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (n > VFS_SYMLINK_MAX) {
            n = VFS_SYMLINK_MAX;
        }
        if (n > w.count) {
            n = w.count;
        }
        if (n == 0U) {
            act.result = VFS_RESULT_MALFORMED;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        if (ufs_copy(io, w.endpoint, w.grant, w.grant_offset,
                     (void *)(uintptr_t)resp->data, (size_t)n, true) != VFS_CLIENT_OK) {
            act.result = VFS_RESULT_GRANT;
            return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
        }
        act.transferred_count = (uint64_t)n;
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    case USERFS_OP_STATVFS: {
        struct vfs_statvfs sv;

        vfs_zero_bytes(&sv, sizeof(sv));
        sv.bsize = resp->f_bsize != 0U ? resp->f_bsize : 4096U;
        sv.frsize = sv.bsize;
        sv.blocks = resp->f_blocks;
        sv.bfree = resp->f_bfree;
        sv.bavail = resp->f_bavail;
        sv.files = resp->f_files;
        sv.ffree = resp->f_ffree;
        sv.favail = resp->f_ffree;
        sv.fsid = (uint64_t)w.mount_id;
        sv.flag = vfs_mount_flags(state, w.mount_id);
        sv.namemax = resp->f_namemax != 0U ? resp->f_namemax : (USERFS_DIRENT_NAME_MAX - 1U);
        if (ufs_copy(io, w.endpoint, w.grant, w.grant_offset, &sv, sizeof(sv), true) != VFS_CLIENT_OK) {
            act.result = VFS_RESULT_GRANT;
        } else {
            act.transferred_count = sizeof(sv);
        }
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    case USERFS_OP_TRUNCATE: {
        uint64_t clamped_sz = resp->size <= MFS_FILE_SIZE_MAX ? resp->size : MFS_FILE_SIZE_MAX;

        if (w.open_file_ref >= 1U && w.open_file_ref <= VFS_OPEN_FILE_CAPACITY) {
            const struct vfs_open_file *of = &state->open_files[w.open_file_ref - 1U];

            if (of->state == VFS_OPEN_FILE_ACTIVE && of->virt_subkind == VFS_VIRT_SUB_USERFS
                && of->special < VFS_USERFS_HANDLE_CAP) {
                uint64_t nid = state->userfs_handles[of->special].node_id;

                state->userfs_handles[of->special].size = clamped_sz;
                ufs_sync_node_size(state, w.mount_id, nid, clamped_sz);
            }
        } else if (resp->node_id != 0U) {
            ufs_sync_node_size(state, w.mount_id, resp->node_id, clamped_sz);
        }
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }

    case USERFS_OP_SETATTR:
        if (w.open_file_ref >= 1U && w.open_file_ref <= VFS_OPEN_FILE_CAPACITY) {
            const struct vfs_open_file *of = &state->open_files[w.open_file_ref - 1U];

            if (of->state == VFS_OPEN_FILE_ACTIVE && of->virt_subkind == VFS_VIRT_SUB_USERFS
                && of->special < VFS_USERFS_HANDLE_CAP) {
                uint32_t smode = resp->mode & (RAMFS_MODE_TYPE_MASK | RAMFS_MODE_PERMISSIONS);

                if ((smode & RAMFS_MODE_TYPE_MASK) != 0U) {
                    state->userfs_handles[of->special].mode = smode;
                }
                state->userfs_handles[of->special].uid = resp->uid;
                state->userfs_handles[of->special].gid = resp->gid;
            }
        }
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);

    case USERFS_OP_MKDIR:
    case USERFS_OP_MKFIFO:
    case USERFS_OP_UNLINK:
    case USERFS_OP_RMDIR:
    case USERFS_OP_RENAME:
    case USERFS_OP_SYMLINK:
    case USERFS_OP_LINK:
    case USERFS_OP_FSYNC:
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);

    case USERFS_OP_NONE:
    case USERFS_DRV_OP_REGISTER:
    case USERFS_DRV_OP_DETACH_LU:
    default:
        act.result = VFS_RESULT_IO;
        return ufs_reply_waiter_full(state, wslot, &act, io, sync_out);
    }
}

enum vfs_core_error vfs_userfs_driver_transfer(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *open_file,
    bool is_write,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    uint16_t of_ref = (uint16_t)((size_t)(open_file - state->open_files) + 1U);
    bool nonblock = (open_file->open_flags & VFS_OPEN_NONBLOCK) != 0U;

    if (!ufs_caller_is_host_root_admin(state, process_slot)) {
        vfs_prepare_result(request, VFS_RESULT_PERM, action);
        return VFS_CORE_OK;
    }
    if (!is_write) {
        uint8_t slot_id = 0U;

        if (request->count < sizeof(struct userfs_req)) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (ufs_find_slot_by_driver_of(state, of_ref, &slot_id)) {
            uint16_t idx = USERFS_TXN_NONE;

            if (ufs_pick_ready_txn(state, slot_id, io, &idx) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            if (idx != USERFS_TXN_NONE) {
                if (ufs_copy(io, request->source, request->grant, request->grant_offset,
                             &vfs_userfs_req_bufs[idx], sizeof(struct userfs_req), true)
                    != VFS_CLIENT_OK) {
                    vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                    return VFS_CORE_OK;
                }
                ufs_mark_txn_dispatched(state, slot_id, idx);
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                action->transferred_count = sizeof(struct userfs_req);
                return VFS_CORE_OK;
            }
        }
        if (nonblock) {
            vfs_prepare_result(request, VFS_RESULT_AGAIN, action);
            return VFS_CORE_OK;
        }
        {
            struct vfs_userfs_waiter *w;

            state->processes[process_slot].waiter_kind = VFS_WAITER_USERFS;
            w = &state->waiters[process_slot].userfs;
            vfs_zero_bytes(w, sizeof(*w));
            w->reply_token = request->reply_token;
            w->grant_offset = request->grant_offset;
            w->endpoint = request->source;
            w->grant = request->grant;
            w->count = request->count;
            w->open_file_ref = of_ref;
            w->sub_flags = USERFS_SUB_DRIVER_RD;
            w->orig_msg_type = request->type;
            vfs_zero_bytes(action, sizeof(*action));
            return VFS_CORE_OK;
        }
    }

    /* Driver write: REGISTER, DETACH_LU, or completion response */
    if (request->count != sizeof(struct userfs_resp)) {
        vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
        return VFS_CORE_OK;
    }
    if (ufs_copy(io, request->source, request->grant, request->grant_offset,
                 state->client_page, sizeof(struct userfs_resp), false) != VFS_CLIENT_OK) {
        vfs_prepare_result(request, VFS_RESULT_GRANT, action);
        return VFS_CORE_OK;
    }
    {
        const struct userfs_resp *resp =
            (const struct userfs_resp *)(const void *)state->client_page;

        if (resp->magic != USERFS_PROTO_MAGIC || resp->version != USERFS_PROTO_VERSION) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (resp->op == USERFS_DRV_OP_REGISTER) {
            uint8_t free_slot = USERFS_SLOT_MAX;
            uint8_t match_slot = USERFS_SLOT_MAX;
            uint8_t existing_of_slot = USERFS_SLOT_MAX;
            uint8_t max_inflight;

            if (!ufs_ident_valid(resp->fs_type, sizeof(resp->fs_type))
                || !ufs_ident_valid(resp->tag, sizeof(resp->tag))
                || resp->max_inflight > USERFS_SLOT_INFLIGHT_MAX) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            max_inflight = resp->max_inflight != 0U ? (uint8_t)resp->max_inflight : 1U;
            for (uint8_t i = 0U; i < USERFS_SLOT_MAX; ++i) {
                const struct vfs_userfs_slot *sl = &state->userfs_slots[i];

                if (sl->in_use != 0U) {
                    if (sl->connected != 0U && sl->driver_open_file_ref == of_ref) {
                        existing_of_slot = i;
                    }
                    if (ufs_str_eq(sl->fs_type, resp->fs_type) && ufs_str_eq(sl->tag, resp->tag)) {
                        match_slot = i;
                    }
                } else if (free_slot == USERFS_SLOT_MAX) {
                    free_slot = i;
                }
            }
            if (existing_of_slot < USERFS_SLOT_MAX && existing_of_slot != match_slot) {
                vfs_prepare_result(request, VFS_RESULT_BUSY, action);
                return VFS_CORE_OK;
            }
            if (match_slot < USERFS_SLOT_MAX) {
                struct vfs_userfs_slot *sl = &state->userfs_slots[match_slot];

                if (sl->connected != 0U && sl->driver_open_file_ref != of_ref) {
                    vfs_prepare_result(request, VFS_RESULT_BUSY, action);
                    return VFS_CORE_OK;
                }
                sl->driver_ep = request->source;
                sl->driver_open_file_ref = of_ref;
                sl->connected = 1U;
                sl->readonly = (resp->flags & USERFS_FLAG_READONLY) != 0U ? 1U : 0U;
                sl->max_inflight = max_inflight;
                sl->root_node_id = resp->node_id;
                if (sl->queued_count == 0U && sl->dispatched_count == 0U) {
                    ufs_slot_queue_reset(sl);
                }
                if (sl->mount_id != 0U && sl->mount_id < VFS_MOUNT_CAPACITY && sl->readonly != 0U) {
                    state->mounts[sl->mount_id].flags |= VFS_MOUNT_RDONLY;
                }
            } else {
                struct vfs_userfs_slot *sl;

                if (free_slot == USERFS_SLOT_MAX) {
                    vfs_prepare_result(request, VFS_RESULT_NO_SPACE, action);
                    return VFS_CORE_OK;
                }
                sl = &state->userfs_slots[free_slot];
                vfs_zero_bytes(sl, sizeof(*sl));
                sl->in_use = 1U;
                sl->connected = 1U;
                sl->readonly = (resp->flags & USERFS_FLAG_READONLY) != 0U ? 1U : 0U;
                sl->max_inflight = max_inflight;
                ufs_slot_queue_reset(sl);
                sl->driver_ep = request->source;
                sl->driver_open_file_ref = of_ref;
                sl->root_node_id = resp->node_id;
                ufs_str_copy(sl->fs_type, sizeof(sl->fs_type), resp->fs_type);
                ufs_str_copy(sl->tag, sizeof(sl->tag), resp->tag);
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(struct userfs_resp);
            return VFS_CORE_OK;
        }
        if (resp->op == USERFS_DRV_OP_DETACH_LU) {
            uint8_t slot_id = 0U;

            if (ufs_find_slot_by_driver_of(state, of_ref, &slot_id)) {
                struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];

                if (ufs_fail_slot_client(state, slot_id, io) != VFS_CORE_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                sl->connected = 0U;
                sl->driver_ep = ENDPOINT_NONE;
                sl->driver_open_file_ref = 0U;
                if (sl->mount_id == 0U) {
                    vfs_zero_bytes(sl, sizeof(*sl));
                }
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(struct userfs_resp);
            return VFS_CORE_OK;
        }
        {
            uint8_t slot_id = 0U;

            if (ufs_find_slot_by_driver_of(state, of_ref, &slot_id)) {
                struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];
                uint16_t cur = sl->queue_head;
                uint16_t found = USERFS_TXN_NONE;

                while (cur < USERFS_TXN_POOL_CAP) {
                    if (state->userfs_txns[cur].state == VFS_UFS_TXN_DISPATCHED
                        && state->userfs_txns[cur].req_id == resp->req_id) {
                        found = cur;
                        break;
                    }
                    cur = state->userfs_txns[cur].next_idx;
                }
                if (found != USERFS_TXN_NONE) {
                    struct vfs_userfs_txn_meta tm;
                    bool completed = false;

                    vfs_copy_bytes(&tm, &state->userfs_txns[found], sizeof(tm));
                    if (tm.canceled == 0U && tm.waiter_slot >= 1U
                        && tm.waiter_slot <= VFS_PROCESS_CAPACITY) {
                        size_t wslot = (size_t)(tm.waiter_slot - 1U);

                        if (state->processes[wslot].state == VFS_PROCESS_ACTIVE
                            && state->processes[wslot].waiter_kind == VFS_WAITER_USERFS
                            && state->waiters[wslot].userfs.userfs_slot == slot_id
                            && state->waiters[wslot].userfs.req_id == resp->req_id
                            && (state->waiters[wslot].userfs.sub_flags & USERFS_SUB_DRIVER_RD) == 0U) {
                            completed = true;
                            if (ufs_complete_client_reply(state, slot_id, found, wslot, resp, io, NULL)
                                != VFS_CORE_OK) {
                                ufs_slot_queue_unlink(state, slot_id, found);
                                return VFS_CORE_ERROR_INVARIANT;
                            }
                        }
                    }
                    if (!completed && resp->status == USERFS_OK && sl->mount_id != 0U) {
                        const struct userfs_req *orig = &vfs_userfs_req_bufs[found];

                        if (orig->op == USERFS_OP_WRITE
                            || orig->op == USERFS_OP_TRUNCATE
                            || (orig->op == USERFS_OP_OPEN
                                && (orig->open_flags & USERFS_OPEN_TRUNC) != 0U)) {
                            uint64_t nid = tm.node_id != 0U ? tm.node_id : resp->node_id;
                            uint64_t clamped_sz = resp->size <= MFS_FILE_SIZE_MAX
                                ? resp->size : MFS_FILE_SIZE_MAX;

                            if (nid != 0U) {
                                ufs_sync_node_size(state, sl->mount_id, nid, clamped_sz);
                            }
                        }
                    }
                    ufs_slot_queue_unlink(state, slot_id, found);
                    if (ufs_wake_driver_reader(state, slot_id, io) != VFS_CORE_OK) {
                        return VFS_CORE_ERROR_INVARIANT;
                    }
                }
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(struct userfs_resp);
            return VFS_CORE_OK;
        }
    }
}

/* --- Mount / Unmount integration --- */
bool vfs_userfs_find_registered_for_mount(
    const struct vfs_state *state,
    const char *fstype,
    const char *source,
    uint8_t *slot_out,
    bool *readonly_out
)
{
    for (uint8_t i = 0U; i < USERFS_SLOT_MAX; ++i) {
        const struct vfs_userfs_slot *sl = &state->userfs_slots[i];

        if (sl->in_use != 0U && sl->connected != 0U && sl->mount_id == 0U && sl->builtin_kind == VFS_BUILTIN_FS_NONE
            && ufs_str_eq(sl->fs_type, fstype) && ufs_str_eq(sl->tag, source)) {
            *slot_out = i;
            if (readonly_out != NULL) {
                *readonly_out = sl->readonly != 0U;
            }
            return true;
        }
    }
    return false;
}

void vfs_userfs_bind_mount(struct vfs_state *state, uint8_t slot_id, uint8_t mount_id)
{
    state->userfs_slots[slot_id].mount_id = mount_id;
    state->userfs_mount_mask |= (uint8_t)(UINT8_C(1) << slot_id);
}

enum vfs_core_error vfs_userfs_unbind_mount(
    struct vfs_state *state,
    uint8_t slot_id,
    const struct vfs_io *io
)
{
    struct vfs_userfs_slot *sl;

    if (slot_id >= USERFS_SLOT_MAX) {
        return VFS_CORE_OK;
    }
    sl = &state->userfs_slots[slot_id];
    if (ufs_fail_slot_client(state, slot_id, io) != VFS_CORE_OK) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    state->userfs_mount_mask &= (uint8_t)~(UINT8_C(1) << slot_id);
    sl->mount_id = 0U;
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    if (sl->builtin_kind != VFS_BUILTIN_FS_NONE) {
        vfs_builtin_fs_unmount(state, io, slot_id);
        vfs_zero_bytes(sl, sizeof(*sl));
        return VFS_CORE_OK;
    }
#endif
    if (sl->connected == 0U) {
        vfs_zero_bytes(sl, sizeof(*sl));
    }
    return VFS_CORE_OK;
}

bool vfs_userfs_mount_is_busy(const struct vfs_state *state, uint8_t mount_id)
{
    for (size_t i = 0U; i < VFS_USERFS_HANDLE_CAP; ++i) {
        if (state->userfs_handles[i].in_use != 0U
            && state->userfs_handles[i].mount_id == mount_id) {
            return true;
        }
    }
    for (size_t i = 0U; i < VFS_USERFS_CWD_CAP; ++i) {
        if (state->userfs_cwds[i].in_use != 0U
            && state->userfs_cwds[i].mount_id == mount_id) {
            return true;
        }
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        if (state->processes[p].state == VFS_PROCESS_ACTIVE
            && state->processes[p].waiter_kind == VFS_WAITER_USERFS
            && (state->waiters[p].userfs.sub_flags & USERFS_SUB_DRIVER_RD) == 0U
            && state->waiters[p].userfs.mount_id == mount_id) {
            return true;
        }
    }
    for (uint8_t s = 0U; s < USERFS_SLOT_MAX; ++s) {
        if (state->userfs_slots[s].in_use != 0U
            && state->userfs_slots[s].mount_id == mount_id
            && (state->userfs_slots[s].queued_count != 0U
                || state->userfs_slots[s].dispatched_count != 0U)) {
            return true;
        }
    }
    return false;
}

bool vfs_userfs_mount_has_writers(const struct vfs_state *state, uint8_t mount_id)
{
    for (size_t f = 0U; f < VFS_OPEN_FILE_CAPACITY; ++f) {
        const struct vfs_open_file *of = &state->open_files[f];

        if (of->state == VFS_OPEN_FILE_ACTIVE
            && of->kind == VFS_OBJECT_VIRTUAL
            && of->virt_subkind == VFS_VIRT_SUB_USERFS
            && of->special < VFS_USERFS_HANDLE_CAP
            && state->userfs_handles[of->special].in_use != 0U
            && state->userfs_handles[of->special].mount_id == mount_id
            && (of->access & VFS_ACCESS_WRITE) != 0U) {
            return true;
        }
    }
    for (uint8_t s = 0U; s < USERFS_SLOT_MAX; ++s) {
        const struct vfs_userfs_slot *sl = &state->userfs_slots[s];
        uint16_t cur;

        if (sl->in_use == 0U || sl->mount_id != mount_id) {
            continue;
        }
        cur = sl->queue_head;
        while (cur < USERFS_TXN_POOL_CAP) {
            const struct vfs_userfs_txn_meta *tm = &state->userfs_txns[cur];
            const struct userfs_req *orig = &vfs_userfs_req_bufs[cur];

            if (tm->barrier_kind >= UFS_BARRIER_NODE
                || (orig->op == USERFS_OP_OPEN && (orig->open_flags & USERFS_OPEN_WRITE) != 0U)) {
                return true;
            }
            cur = tm->next_idx;
        }
    }
    return false;
}

/* --- Poll, Close, Cancel, Exit lifecycle --- */
void vfs_userfs_poll_ready(
    const struct vfs_state *state,
    const struct vfs_open_file *file,
    bool *in_ready_out,
    bool *out_ready_out
)
{
    *in_ready_out = true;
    *out_ready_out = true;
    if (file->virt_subkind == VFS_VIRT_SUB_NONE && file->special == VFS_VIRT_PROC_FS_DRIVER) {
        uint16_t of_ref = (uint16_t)((size_t)(file - state->open_files) + 1U);
        uint8_t slot_id = 0U;

        *in_ready_out = ufs_find_slot_by_driver_of(state, of_ref, &slot_id)
            && ufs_find_next_dispatchable(state, slot_id) != USERFS_TXN_NONE;
        *out_ready_out = true;
    }
}

enum vfs_core_error vfs_userfs_on_close(
    struct vfs_state *state,
    const struct vfs_open_file *slot_ptr,
    const struct vfs_open_file *closing,
    const struct vfs_io *io
)
{
    if (closing == NULL || slot_ptr == NULL) {
        return VFS_CORE_OK;
    }
    if (closing->virt_subkind == VFS_VIRT_SUB_USERFS) {
        if (closing->special < VFS_USERFS_HANDLE_CAP) {
            vfs_zero_bytes(&state->userfs_handles[closing->special],
                           sizeof(state->userfs_handles[closing->special]));
        }
        return VFS_CORE_OK;
    }
    if (closing->virt_subkind == VFS_VIRT_SUB_NONE && closing->special == VFS_VIRT_PROC_FS_DRIVER) {
        uint16_t of_ref = (uint16_t)((size_t)(slot_ptr - state->open_files) + 1U);
        uint8_t slot_id = 0U;

        if (ufs_find_slot_by_driver_of(state, of_ref, &slot_id)) {
            struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];

            if (ufs_fail_slot_client(state, slot_id, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            sl->connected = 0U;
            sl->driver_ep = ENDPOINT_NONE;
            sl->driver_open_file_ref = 0U;
            if (sl->mount_id == 0U) {
                vfs_zero_bytes(sl, sizeof(*sl));
            }
        }
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_userfs_cancel_waiter(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io,
    bool notify_interrupted
)
{
    struct vfs_userfs_waiter *w;
    bool unlinked_queued = false;
    uint8_t wake_sid = USERFS_SLOT_MAX;

    if (state->processes[process_slot].waiter_kind != VFS_WAITER_USERFS) {
        return VFS_CORE_OK;
    }
    w = &state->waiters[process_slot].userfs;
    if ((w->sub_flags & USERFS_SUB_DRIVER_RD) == 0U && w->userfs_slot < USERFS_SLOT_MAX
        && state->userfs_slots[w->userfs_slot].in_use != 0U) {
        uint8_t sid = w->userfs_slot;
        struct vfs_userfs_slot *sl = &state->userfs_slots[sid];
        uint16_t cur = sl->queue_head;

        while (cur < USERFS_TXN_POOL_CAP) {
            struct vfs_userfs_txn_meta *tm = &state->userfs_txns[cur];
            uint16_t nxt = tm->next_idx;

            if (tm->waiter_slot == (uint16_t)(process_slot + 1U) && tm->req_id == w->req_id) {
                if (tm->state == VFS_UFS_TXN_QUEUED) {
                    ufs_slot_queue_unlink(state, sid, cur);
                    unlinked_queued = true;
                    wake_sid = sid;
                } else if (tm->state == VFS_UFS_TXN_DISPATCHED) {
                    tm->canceled = 1U;
                    tm->waiter_slot = 0U;
                }
                break;
            }
            cur = nxt;
        }
    }
    if (notify_interrupted) {
        if (ufs_reply_simple(state, process_slot, VFS_RESULT_INTERRUPTED, 0U, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    } else {
        state->processes[process_slot].waiter_kind = VFS_WAITER_NONE;
        vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    }
    if (unlinked_queued && wake_sid < USERFS_SLOT_MAX) {
        return ufs_wake_driver_reader(state, wake_sid, io);
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_userfs_on_process_exit(
    struct vfs_state *state,
    size_t process_slot,
    endpoint_t exiting_ep,
    const struct vfs_io *io
)
{
    vfs_userfs_clear_proc_cwd(state, process_slot);
    for (uint8_t i = 0U; i < USERFS_SLOT_MAX; ++i) {
        struct vfs_userfs_slot *sl = &state->userfs_slots[i];

        if (sl->in_use != 0U && sl->connected != 0U && sl->driver_ep == exiting_ep) {
            if (ufs_fail_slot_client(state, i, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            sl->connected = 0U;
            sl->driver_ep = ENDPOINT_NONE;
            sl->driver_open_file_ref = 0U;
            if (sl->mount_id == 0U) {
                vfs_zero_bytes(sl, sizeof(*sl));
            }
        }
    }
    return VFS_CORE_OK;
}

bool vfs_userfs_state_names_process(const struct vfs_state *state, endpoint_t ep)
{
    for (uint8_t i = 0U; i < USERFS_SLOT_MAX; ++i) {
        if (state->userfs_slots[i].in_use != 0U && state->userfs_slots[i].driver_ep == ep) {
            return true;
        }
    }
    return false;
}

bool vfs_userfs_canonicalize_for_unveil(
    const struct vfs_state *state,
    size_t process_slot,
    const uint8_t *raw_path,
    uint32_t raw_len,
    char *out,
    size_t cap,
    size_t *out_len
)
{
    uint8_t mid = 0U;
    uint8_t slot_id = 0U;
    bool too_long = false;
    size_t clen;

    if (state->userfs_mount_mask == 0U || raw_path == NULL || raw_len == 0U) {
        return false;
    }
    clen = (size_t)raw_len;
    if (raw_path[clen - 1U] == 0U) {
        --clen;
    }
    if (clen == 0U || clen >= sizeof(vfs_userfs_path_tmp0)) {
        return false;
    }
    for (size_t i = 0U; i < clen; ++i) {
        if (raw_path[i] == 0U) {
            return false;
        }
    }
    vfs_copy_bytes(vfs_userfs_path_tmp0, raw_path, clen);
    vfs_userfs_path_tmp0[clen] = '\0';
    if (!ufs_build_abs_path(state, process_slot, false, 0U, vfs_userfs_path_tmp0, out, cap)) {
        return false;
    }
    if (!ufs_match_mount(
            state, process_slot, out, &mid, &slot_id,
            vfs_userfs_path_tmp1, sizeof(vfs_userfs_path_tmp1), &too_long
        ) || too_long) {
        return false;
    }
    if (out_len != NULL) {
        *out_len = ufs_str_len(out, cap);
    }
    return true;
}

/* --- Sandbox unveil check on USERFS canonical path / mountpoint --- */
static enum vfs_core_error ufs_check_unveil(
    struct vfs_state *state,
    size_t process_slot,
    uint8_t mount_id,
    const char *canon_path,
    uint8_t required_perms,
    const struct vfs_io *io,
    enum vfs_result *result_out
)
{
    const struct vfs_mount *m = &state->mounts[mount_id];
    uint8_t eff_req = required_perms;

    if ((state->active_sandbox_flags & VFS_ACTIVE_SB_SKIP_UNVEIL) == 0U
        && ((state->active_sandbox_flags & VFS_ACTIVE_SB_REQUIRE_VMINFO) != 0U
            || (state->active_sandbox_flags & VFS_ACTIVE_SB_REQUIRE_TMPPATH) != 0U)) {
        *result_out = vfs_sandbox_trigger_pledge_violation(state, process_slot, io);
        return VFS_CORE_OK;
    }
    if ((state->active_sandbox_flags & VFS_ACTIVE_SB_SKIP_UNVEIL) == 0U
        && vfs_sandbox_unveil_is_active(state, process_slot)
        && canon_path != NULL) {
        uint8_t vperms = 0U;
        size_t clen = ufs_str_len(canon_path, VFS_PATH_MAX);

        if (vfs_sandbox_lookup_virtual_prefix(state, process_slot, canon_path, clen, &vperms)) {
            *result_out = (vperms & eff_req) == eff_req ? VFS_RESULT_OK : VFS_RESULT_ACCESS;
            return VFS_CORE_OK;
        }
    }
    return vfs_namespace_check_unveil_node(
        state, process_slot, mount_id, m->root_node, true,
        false, mount_id, m->root_node, NULL, 0U,
        eff_req, true, io, result_out
    );
}

static bool ufs_copy_client_cstr(
    const struct vfs_io *io,
    endpoint_t ep,
    grant_t grant,
    uint64_t off,
    uint32_t len_with_nul,
    char *dst,
    size_t cap,
    enum vfs_result *err_out
)
{
    if (len_with_nul < 2U || len_with_nul > cap || grant == 0U || grant == GRANT_NONE) {
        *err_out = VFS_RESULT_MALFORMED;
        return false;
    }
    if (ufs_copy(io, ep, grant, off, dst, (size_t)len_with_nul, false) != VFS_CLIENT_OK) {
        *err_out = VFS_RESULT_GRANT;
        return false;
    }
    if (dst[len_with_nul - 1U] != '\0') {
        *err_out = VFS_RESULT_MALFORMED;
        return false;
    }
    for (uint32_t i = 0U; i + 1U < len_with_nul; ++i) {
        if (dst[i] == '\0') {
            *err_out = VFS_RESULT_MALFORMED;
            return false;
        }
    }
    *err_out = VFS_RESULT_OK;
    return true;
}

/* --- Descriptor-based USERFS request handler --- */
static bool ufs_try_handle_fd_request(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action,
    enum vfs_core_error *err_out
)
{
    size_t open_slot = 0U;
    struct vfs_open_file *of = NULL;
    struct vfs_userfs_handle *h;
    #define ureq (vfs_userfs_build_req)
    enum vfs_result res;
    uint16_t of_ref;

    switch (request->type) {
    case VFS_MESSAGE_READ:
    case VFS_MESSAGE_WRITE:
    case VFS_MESSAGE_GETDENTS:
    case VFS_MESSAGE_LSEEK:
    case VFS_MESSAGE_FSTAT:
    case VFS_MESSAGE_FTRUNCATE:
    case VFS_MESSAGE_FSYNC:
    case VFS_MESSAGE_FSTATVFS:
    case VFS_MESSAGE_FCHDIR:
    case VFS_MESSAGE_FCHMOD:
    case VFS_MESSAGE_FCHOWN:
    case VFS_MESSAGE_FUTIMENS:
        break;
    case VFS_MESSAGE_MAP_IO:
        if ((request->command != VFS_MAP_IO_PREAD && request->command != VFS_MAP_IO_PWRITE)
            || (request->argument & VFS_MAP_IO_USER_FD) == 0U) {
            return false;
        }
        break;
    default:
        return false;
    }

    res = vfs_resolve_descriptor(state, process_slot, request->descriptor, &open_slot, &of);
    if (res != VFS_RESULT_OK || of->kind != VFS_OBJECT_VIRTUAL || of->virt_subkind != VFS_VIRT_SUB_USERFS) {
        return false;
    }
    if (of->special >= VFS_USERFS_HANDLE_CAP || state->userfs_handles[of->special].in_use == 0U) {
        vfs_prepare_result(request, VFS_RESULT_IO, action);
        *err_out = VFS_CORE_OK;
        return true;
    }
    h = &state->userfs_handles[of->special];
    of_ref = (uint16_t)(open_slot + 1U);
    vfs_zero_bytes(&ureq, sizeof(ureq));
    ureq.node_id = h->node_id;

    if (request->type == VFS_MESSAGE_LSEEK) {
        int64_t base;

        if (h->is_dir != 0U) {
            if ((enum vfs_seek_whence)request->command == VFS_SEEK_SET && request->seek_offset == 0) {
                of->position = 0U;
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                action->position = 0U;
            } else {
                vfs_prepare_result(request, VFS_RESULT_IS_DIRECTORY, action);
            }
            *err_out = VFS_CORE_OK;
            return true;
        }
        switch ((enum vfs_seek_whence)request->command) {
        case VFS_SEEK_SET: base = 0; break;
        case VFS_SEEK_CUR: base = (int64_t)of->position; break;
        case VFS_SEEK_END: base = (int64_t)h->size; break;
        default:
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (request->seek_offset < -base || request->seek_offset > INT64_MAX - base) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
        } else {
            of->position = (uint64_t)(base + request->seek_offset);
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->position = of->position;
        }
        *err_out = VFS_CORE_OK;
        return true;
    }

    if (request->type == VFS_MESSAGE_FCHDIR) {
        struct vfs_process_record *proc = &state->processes[process_slot];
        uint16_t old_vnode = proc->working_directory_vnode;
        uint16_t mroot_vnode = state->mounts[h->mount_id].root_vnode;

        if (vfs_process_is_chrooted(state, process_slot)) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (h->is_dir == 0U) {
            vfs_prepare_result(request, VFS_RESULT_NOT_DIRECTORY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (!vfs_cred_check_permission(proc, h->mode, h->uid, h->gid, VFS_X_OK, false)) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        {
            enum vfs_result cwd_res = ufs_set_proc_cwd(state, process_slot, h->mount_id, h->rel_path);

            if (cwd_res != VFS_RESULT_OK) {
                vfs_prepare_result(request, cwd_res, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
        }
        if (old_vnode != mroot_vnode) {
            ++state->vnodes[mroot_vnode - 1U].local_reference_count;
            if (vfs_release_vnode_reference(state, (size_t)(old_vnode - 1U), io) != VFS_CORE_OK) {
                *err_out = VFS_CORE_ERROR_INVARIANT;
                return true;
            }
            proc->working_directory_vnode = mroot_vnode;
        }
        proc->cwd_mount_id = h->mount_id;
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        *err_out = VFS_CORE_OK;
        return true;
    }

    if (request->type == VFS_MESSAGE_READ
        || (request->type == VFS_MESSAGE_MAP_IO && request->command == VFS_MAP_IO_PREAD)) {
        bool pos_io = request->type == VFS_MESSAGE_MAP_IO;
        uint32_t chunk;

        if ((of->access & VFS_ACCESS_READ) == 0U) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (h->is_dir != 0U) {
            vfs_prepare_result(request, VFS_RESULT_IS_DIRECTORY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (pos_io && request->seek_offset < 0) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (request->count > VFS_TRANSFER_MAX) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (request->count == 0U) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            *err_out = VFS_CORE_OK;
            return true;
        }
        chunk = request->count <= USERFS_DATA_MAX ? request->count : USERFS_DATA_MAX;
        ureq.offset = pos_io ? (uint64_t)request->seek_offset : of->position;
        ureq.length = chunk;
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_READ,
            pos_io ? USERFS_SUB_POSITIONAL : 0U, of_ref, (uint16_t)request->descriptor,
            0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_WRITE
        || (request->type == VFS_MESSAGE_MAP_IO && request->command == VFS_MAP_IO_PWRITE)) {
        bool pos_io = request->type == VFS_MESSAGE_MAP_IO;
        uint32_t chunk;
        uint64_t off;

        if ((of->access & VFS_ACCESS_WRITE) == 0U) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if ((state->shutdown_flags & VFS_SHUTDOWN_QUIESCING) != 0U
            || vfs_mount_is_readonly(state, h->mount_id)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (h->is_dir != 0U) {
            vfs_prepare_result(request, VFS_RESULT_IS_DIRECTORY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (request->count > VFS_TRANSFER_MAX) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (pos_io && request->seek_offset < 0) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (request->count == 0U) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            *err_out = VFS_CORE_OK;
            return true;
        }
        chunk = request->count <= USERFS_DATA_MAX ? request->count : USERFS_DATA_MAX;
        off = pos_io ? (uint64_t)request->seek_offset
                     : ((of->open_flags & VFS_OPEN_APPEND) != 0U ? h->size : of->position);
        if (off > MFS_FILE_SIZE_MAX || (uint64_t)chunk > MFS_FILE_SIZE_MAX - off) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (off + (uint64_t)chunk > state->process_rlimits[process_slot][PM_RLIMIT_FSIZE].cur) {
            vfs_prepare_result(request, VFS_RESULT_FILE_TOO_LARGE, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (ufs_copy(io, request->source, request->grant, request->grant_offset,
                     ureq.data, (size_t)chunk, false) != VFS_CLIENT_OK) {
            vfs_prepare_result(request, VFS_RESULT_GRANT, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        ureq.offset = off;
        ureq.length = chunk;
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_WRITE,
            pos_io ? USERFS_SUB_POSITIONAL : 0U, of_ref, (uint16_t)request->descriptor,
            0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_GETDENTS) {
        bool posix_mode = (request->flags & VFS_GETDENTS_POSIX) != 0U;

        if (request->count > VFS_TRANSFER_MAX
            || (!posix_mode && (request->count % VFS_DIRECTORY_RECORD_SIZE) != 0U)) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if ((of->access & VFS_ACCESS_READ) == 0U) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (h->is_dir == 0U) {
            vfs_prepare_result(request, VFS_RESULT_NOT_DIRECTORY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (request->count == 0U) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            action->position = of->position;
            if (posix_mode) {
                action->mode = VFS_GETDENTS_POSIX;
            }
            *err_out = VFS_CORE_OK;
            return true;
        }
        ureq.offset = of->position;
        ureq.length = USERFS_DATA_MAX;
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_GETDENTS,
            posix_mode ? USERFS_SUB_DENTS_POSIX : 0U,
            of_ref, (uint16_t)request->descriptor, 0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_FSTAT) {
        if (request->count != 0U && request->count != sizeof(struct vfs_stat_info)) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_FSTAT,
            request->count != 0U ? USERFS_SUB_STAT_INFO : 0U,
            of_ref, (uint16_t)request->descriptor, 0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_FTRUNCATE) {
        if ((of->access & VFS_ACCESS_WRITE) == 0U) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (vfs_mount_is_readonly(state, h->mount_id)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (h->is_dir != 0U) {
            vfs_prepare_result(request, VFS_RESULT_IS_DIRECTORY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (request->seek_offset < 0 || (uint64_t)request->seek_offset > MFS_FILE_SIZE_MAX) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if ((uint64_t)request->seek_offset > state->process_rlimits[process_slot][PM_RLIMIT_FSIZE].cur) {
            vfs_prepare_result(request, VFS_RESULT_FILE_TOO_LARGE, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        ureq.uid = state->processes[process_slot].euid;
        ureq.gid = state->processes[process_slot].egid;
        ureq.offset = (uint64_t)request->seek_offset;
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_TRUNCATE,
            0U, of_ref, (uint16_t)request->descriptor, 0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_FSYNC) {
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_FSYNC,
            0U, of_ref, (uint16_t)request->descriptor, 0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_FSTATVFS) {
        if (request->count != sizeof(struct vfs_statvfs)) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_STATVFS,
            0U, of_ref, (uint16_t)request->descriptor, 0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_FCHMOD) {
        const struct vfs_process_record *proc = &state->processes[process_slot];

        if (vfs_mount_is_readonly(state, h->mount_id)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (proc->euid != PM_CRED_UID_ROOT && proc->euid != h->uid) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        ureq.uid = proc->euid;
        ureq.gid = proc->egid;
        ureq.flags = USERFS_SETATTR_MODE;
        ureq.mode = request->mode & VFS_MODE_PERMISSIONS;
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_SETATTR,
            0U, of_ref, (uint16_t)request->descriptor, 0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_FCHOWN) {
        const struct vfs_process_record *proc = &state->processes[process_slot];

        if (vfs_mount_is_readonly(state, h->mount_id)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (proc->euid != PM_CRED_UID_ROOT) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (request->command != PM_CRED_NO_CHANGE) {
            ureq.flags |= USERFS_SETATTR_UID;
            ureq.uid = request->command;
        }
        if (request->argument != PM_CRED_NO_CHANGE) {
            ureq.flags |= USERFS_SETATTR_GID;
            ureq.gid = request->argument;
        }
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_SETATTR,
            0U, of_ref, (uint16_t)request->descriptor, 0U, &ureq, request, io, action
        );
        return true;
    }

    if (request->type == VFS_MESSAGE_FUTIMENS) {
        const struct vfs_process_record *proc = &state->processes[process_slot];
        uint32_t tf = request->open_flags;

        if (!ufs_utimens_flags_valid(tf, request->atime_ns, request->mtime_ns)) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (vfs_mount_is_readonly(state, h->mount_id)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (tf == 0U) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (proc->euid != PM_CRED_UID_ROOT && proc->euid != h->uid) {
            if (tf != (VFS_UTIME_ATIME_NOW | VFS_UTIME_MTIME_NOW)) {
                vfs_prepare_result(request, VFS_RESULT_PERM, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            if (!vfs_cred_check_permission(proc, h->mode, h->uid, h->gid, VFS_W_OK, false)) {
                vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
        }
        ureq.uid = proc->euid;
        ureq.gid = proc->egid;
        if ((tf & (VFS_UTIME_ATIME_SET | VFS_UTIME_ATIME_NOW)) != 0U) {
            ureq.flags |= USERFS_SETATTR_ATIME;
            ureq.atime_sec = (tf & VFS_UTIME_ATIME_SET) != 0U
                ? (int64_t)(request->atime_ns / UINT64_C(1000000000))
                : ufs_now_realtime_sec(state, io);
        }
        if ((tf & (VFS_UTIME_MTIME_SET | VFS_UTIME_MTIME_NOW)) != 0U) {
            ureq.flags |= USERFS_SETATTR_MTIME;
            ureq.mtime_sec = (tf & VFS_UTIME_MTIME_SET) != 0U
                ? (int64_t)(request->mtime_ns / UINT64_C(1000000000))
                : ufs_now_realtime_sec(state, io);
        }
        *err_out = ufs_submit_req(
            state, process_slot, h->slot_id, h->mount_id, USERFS_OP_SETATTR,
            0U, of_ref, (uint16_t)request->descriptor, 0U, &ureq, request, io, action
        );
        return true;
    }

    return false;
}

bool vfs_userfs_rewrite_escaped_relpath(
    const struct vfs_state *state,
    size_t process_slot,
    bool use_dirfd,
    uint32_t dirfd,
    const uint8_t *raw_path,
    uint8_t *out_buf,
    size_t out_cap,
    uint32_t *out_len_with_nul
)
{
    char canon[USERFS_PATH_MAX];
    size_t len;

    if (state->userfs_mount_mask == 0U || raw_path == NULL || raw_path[0] == '/'
        || vfs_process_is_chrooted(state, process_slot)) {
        return false;
    }
    if (!ufs_build_abs_path(state, process_slot, use_dirfd, dirfd,
                            (const char *)raw_path, canon, sizeof(canon))) {
        return false;
    }
    len = ufs_str_len(canon, sizeof(canon));
    if (len == 0U || len + 1U > out_cap) {
        return false;
    }
    vfs_copy_bytes(out_buf, canon, len + 1U);
    *out_len_with_nul = (uint32_t)(len + 1U);
    return true;
}

/* --- Main VFS request intercept for VFS_MOUNT_KIND_USERFS --- */
bool vfs_userfs_try_handle_request(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action,
    enum vfs_core_error *err_out
)
{
    const struct vfs_process_record *proc;
    enum vfs_result perr = VFS_RESULT_OK;
    uint8_t mid = 0U, slot_id = 0U;
    bool use_dirfd = (request->flags & VFS_PATH_AT_DIRFD) != 0U;

    /* Zero-overhead fast path when no USERFS mount is active */
    if (state->userfs_mount_mask == 0U) {
        return false;
    }

    /* 1. Try descriptor-based operations on open USERFS handles */
    if (ufs_try_handle_fd_request(state, process_slot, request, io, action, err_out)) {
        return true;
    }

    /* 2. Check path-based operations */
    proc = &state->processes[process_slot];
    vfs_zero_bytes(&ureq, sizeof(ureq));
    ureq.uid = proc->euid;
    ureq.gid = proc->egid;

    switch (request->type) {
    case VFS_MESSAGE_OPEN:
    case VFS_MESSAGE_STAT:
    case VFS_MESSAGE_ACCESS:
    case VFS_MESSAGE_MKDIR:
    case VFS_MESSAGE_MKFIFO:
    case VFS_MESSAGE_UNLINK:
    case VFS_MESSAGE_RMDIR:
    case VFS_MESSAGE_READLINK:
    case VFS_MESSAGE_TRUNCATE:
    case VFS_MESSAGE_CHMOD:
    case VFS_MESSAGE_CHOWN:
    case VFS_MESSAGE_STATVFS:
    case VFS_MESSAGE_CHDIR: {
        uint8_t uv_req = SANDBOX_UNVEIL_READ;
        bool is_mut = false;
        uint8_t op = USERFS_OP_STAT;
        uint8_t sub_flags = 0U;
        uint32_t extra = 0U;

        if (!ufs_copy_client_cstr(io, request->source, request->grant, request->grant_offset,
                                  request->path_length, vfs_userfs_path_tmp0,
                                  sizeof(vfs_userfs_path_tmp0), &perr)) {
            return false;
        }
        if (!ufs_build_abs_path(state, process_slot, use_dirfd, request->dirfd,
                                vfs_userfs_path_tmp0, vfs_userfs_canon_tmp0,
                                sizeof(vfs_userfs_canon_tmp0))) {
            return false;
        }
        {
            bool rel_too_long = false;

            if (!ufs_match_mount(state, process_slot, vfs_userfs_canon_tmp0,
                                 &mid, &slot_id, ureq.path, sizeof(ureq.path), &rel_too_long)) {
                return false;
            }
            if (rel_too_long) {
                vfs_prepare_result(request, VFS_RESULT_RANGE, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
        }
        /* Matched an active USERFS mount! Enforce sandbox unveil & mount flags centrally. */
        if (request->type == VFS_MESSAGE_OPEN) {
            uint32_t oflags = request->open_flags;

            op = USERFS_OP_OPEN;
            extra = oflags;
            if ((oflags & ~VFS_OPEN_DEFINED_MASK) != 0U
                || (oflags & VFS_ACCESS_DEFINED_MASK) == 0U
                || ((oflags & VFS_OPEN_EXCLUSIVE) != 0U && (oflags & VFS_OPEN_CREATE) == 0U)
                || ((oflags & VFS_OPEN_EXEC) != 0U
                    && (oflags & (VFS_OPEN_READ | VFS_OPEN_WRITE | VFS_OPEN_CREATE | VFS_OPEN_TRUNC)) != 0U)
                || ((oflags & (VFS_OPEN_CREATE | VFS_OPEN_DIRECTORY))
                    == (VFS_OPEN_CREATE | VFS_OPEN_DIRECTORY))
                || ((request->mode & ~RAMFS_MODE_PERMISSIONS) != 0U)
                || ((oflags & VFS_OPEN_CREATE) == 0U && request->mode != 0U)) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            if ((oflags & VFS_OPEN_TRUNC) != 0U && (oflags & VFS_OPEN_WRITE) == 0U) {
                vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            if ((oflags & VFS_OPEN_DIRECTORY) != 0U
                && (oflags & (VFS_OPEN_WRITE | VFS_OPEN_CREATE | VFS_OPEN_TRUNC)) != 0U) {
                vfs_prepare_result(request, VFS_RESULT_IS_DIRECTORY, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            uv_req = 0U;
            if ((oflags & VFS_OPEN_READ) != 0U) {
                uv_req |= SANDBOX_UNVEIL_READ;
            }
            if ((oflags & VFS_OPEN_EXEC) != 0U) {
                uv_req |= SANDBOX_UNVEIL_EXEC;
            }
            ureq.open_flags = oflags;
            ureq.mode = (request->mode & VFS_MODE_PERMISSIONS) & ~proc->umask;
            if ((oflags & VFS_OPEN_NOFOLLOW) != 0U) {
                ureq.flags |= USERFS_FLAG_NOFOLLOW;
            }
            if ((oflags & (VFS_OPEN_WRITE | VFS_OPEN_CREATE | VFS_OPEN_TRUNC)) != 0U) {
                is_mut = true;
                uv_req |= SANDBOX_UNVEIL_WRITE;
                if ((oflags & VFS_OPEN_CREATE) != 0U) {
                    uv_req |= SANDBOX_UNVEIL_CREATE;
                }
            }
            if (uv_req == 0U) {
                uv_req = SANDBOX_UNVEIL_READ;
            }
        } else if (request->type == VFS_MESSAGE_STAT) {
            op = USERFS_OP_STAT;
            if (request->count != 0U && request->count != sizeof(struct vfs_stat_info)) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            if ((request->flags & VFS_STAT_NOFOLLOW) != 0U) {
                ureq.flags |= USERFS_FLAG_NOFOLLOW;
            }
            if (request->count != 0U) {
                sub_flags |= USERFS_SUB_STAT_INFO;
            }
        } else if (request->type == VFS_MESSAGE_ACCESS) {
            op = USERFS_OP_STAT;
            sub_flags |= USERFS_SUB_ACCESS;
            if ((request->mode & VFS_ACCESS_EACCESS) == 0U) {
                sub_flags |= USERFS_SUB_ACCESS_REAL;
            }
            extra = request->mode;
        } else if (request->type == VFS_MESSAGE_CHDIR) {
            op = USERFS_OP_STAT;
            sub_flags |= USERFS_SUB_CHDIR;
        } else if (request->type == VFS_MESSAGE_MKDIR) {
            op = USERFS_OP_MKDIR;
            is_mut = true;
            uv_req = SANDBOX_UNVEIL_WRITE | SANDBOX_UNVEIL_CREATE;
            ureq.mode = (request->mode & VFS_MODE_PERMISSIONS) & ~proc->umask;
        } else if (request->type == VFS_MESSAGE_MKFIFO) {
            op = USERFS_OP_MKFIFO;
            is_mut = true;
            uv_req = SANDBOX_UNVEIL_WRITE | SANDBOX_UNVEIL_CREATE;
            ureq.mode = (request->mode & VFS_MODE_PERMISSIONS) & ~proc->umask;
        } else if (request->type == VFS_MESSAGE_UNLINK) {
            op = USERFS_OP_UNLINK;
            is_mut = true;
            uv_req = SANDBOX_UNVEIL_WRITE | SANDBOX_UNVEIL_CREATE;
        } else if (request->type == VFS_MESSAGE_RMDIR) {
            op = USERFS_OP_RMDIR;
            is_mut = true;
            uv_req = SANDBOX_UNVEIL_WRITE | SANDBOX_UNVEIL_CREATE;
        } else if (request->type == VFS_MESSAGE_READLINK) {
            if (request->count == 0U || request->count > VFS_TRANSFER_MAX) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            op = USERFS_OP_READLINK;
        } else if (request->type == VFS_MESSAGE_TRUNCATE) {
            op = USERFS_OP_TRUNCATE;
            is_mut = true;
            uv_req = SANDBOX_UNVEIL_WRITE;
            if (request->seek_offset < 0 || (uint64_t)request->seek_offset > MFS_FILE_SIZE_MAX) {
                vfs_prepare_result(request, VFS_RESULT_RANGE, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            if ((uint64_t)request->seek_offset
                > state->process_rlimits[process_slot][PM_RLIMIT_FSIZE].cur) {
                vfs_prepare_result(request, VFS_RESULT_FILE_TOO_LARGE, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            ureq.offset = (uint64_t)request->seek_offset;
        } else if (request->type == VFS_MESSAGE_CHMOD) {
            op = USERFS_OP_SETATTR;
            is_mut = true;
            uv_req = SANDBOX_UNVEIL_WRITE;
            ureq.flags = USERFS_SETATTR_MODE;
            if ((request->flags & VFS_PATH_NOFOLLOW) != 0U) {
                ureq.flags |= USERFS_FLAG_NOFOLLOW;
            }
            ureq.mode = request->mode & VFS_MODE_PERMISSIONS;
        } else if (request->type == VFS_MESSAGE_CHOWN) {
            op = USERFS_OP_SETATTR;
            is_mut = true;
            uv_req = SANDBOX_UNVEIL_WRITE;
            if (proc->euid != PM_CRED_UID_ROOT) {
                vfs_prepare_result(request, VFS_RESULT_PERM, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            if ((request->flags & VFS_PATH_NOFOLLOW) != 0U) {
                ureq.flags |= USERFS_FLAG_NOFOLLOW;
            }
            if (request->command != PM_CRED_NO_CHANGE) {
                ureq.flags |= USERFS_SETATTR_UID;
                ureq.uid = request->command;
            }
            if (request->argument != PM_CRED_NO_CHANGE) {
                ureq.flags |= USERFS_SETATTR_GID;
                ureq.gid = request->argument;
            }
        } else if (request->type == VFS_MESSAGE_STATVFS) {
            if (request->count != sizeof(struct vfs_statvfs)) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
            op = USERFS_OP_STATVFS;
        }

        {
            enum vfs_result ures = VFS_RESULT_OK;
            enum vfs_core_error uerr = ufs_check_unveil(state, process_slot, mid, vfs_userfs_canon_tmp0, uv_req, io, &ures);

            if (uerr != VFS_CORE_OK) {
                *err_out = uerr;
                return true;
            }
            if (ures != VFS_RESULT_OK) {
                vfs_prepare_result(request, ures, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
        }
        if (is_mut && vfs_mount_is_readonly(state, mid)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        *err_out = ufs_submit_req(
            state, process_slot, slot_id, mid, op, sub_flags, 0U, 0U, extra, &ureq, request, io, action
        );
        return true;
    }

    case VFS_MESSAGE_UTIMENS: {
        struct vfs_utimens ut;

        if (request->path_length < 2U
            || request->path_length > VFS_PATH_MAX - sizeof(ut)
            || request->grant == 0U || request->grant == GRANT_NONE) {
            return false;
        }
        if (ufs_copy(io, request->source, request->grant, request->grant_offset,
                     &ut, sizeof(ut), false) != VFS_CLIENT_OK) {
            return false;
        }
        if (!ufs_copy_client_cstr(io, request->source, request->grant,
                                  request->grant_offset + sizeof(ut),
                                  request->path_length, vfs_userfs_path_tmp0,
                                  sizeof(vfs_userfs_path_tmp0), &perr)) {
            return false;
        }
        if (!ufs_build_abs_path(state, process_slot, use_dirfd, request->dirfd,
                                vfs_userfs_path_tmp0, vfs_userfs_canon_tmp0,
                                sizeof(vfs_userfs_canon_tmp0))) {
            return false;
        }
        {
            bool rel_too_long = false;

            if (!ufs_match_mount(state, process_slot, vfs_userfs_canon_tmp0,
                                 &mid, &slot_id, ureq.path, sizeof(ureq.path), &rel_too_long)) {
                return false;
            }
            if (rel_too_long) {
                vfs_prepare_result(request, VFS_RESULT_RANGE, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
        }
        {
            enum vfs_result ures = VFS_RESULT_OK;
            enum vfs_core_error uerr = ufs_check_unveil(state, process_slot, mid, vfs_userfs_canon_tmp0,
                                                        SANDBOX_UNVEIL_WRITE, io, &ures);
            if (uerr != VFS_CORE_OK || ures != VFS_RESULT_OK) {
                if (uerr == VFS_CORE_OK) {
                    vfs_prepare_result(request, ures, action);
                }
                *err_out = uerr;
                return true;
            }
        }
        if (ut.reserved != 0U || !ufs_utimens_flags_valid(ut.flags, ut.atime_ns, ut.mtime_ns)) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (vfs_mount_is_readonly(state, mid)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (ut.flags == 0U) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if ((request->flags & VFS_PATH_NOFOLLOW) != 0U) {
            ureq.flags |= USERFS_FLAG_NOFOLLOW;
        }
        if ((ut.flags & (VFS_UTIME_ATIME_SET | VFS_UTIME_ATIME_NOW)) != 0U) {
            ureq.flags |= USERFS_SETATTR_ATIME;
            ureq.atime_sec = (ut.flags & VFS_UTIME_ATIME_SET) != 0U
                ? (int64_t)(ut.atime_ns / UINT64_C(1000000000))
                : ufs_now_realtime_sec(state, io);
        }
        if ((ut.flags & (VFS_UTIME_MTIME_SET | VFS_UTIME_MTIME_NOW)) != 0U) {
            ureq.flags |= USERFS_SETATTR_MTIME;
            ureq.mtime_sec = (ut.flags & VFS_UTIME_MTIME_SET) != 0U
                ? (int64_t)(ut.mtime_ns / UINT64_C(1000000000))
                : ufs_now_realtime_sec(state, io);
        }
        *err_out = ufs_submit_req(
            state, process_slot, slot_id, mid, USERFS_OP_SETATTR, 0U, 0U, 0U, 0U,
            &ureq, request, io, action
        );
        return true;
    }

    case VFS_MESSAGE_SYMLINK: {
        bool use_dirfd2 = (request->flags & VFS_PATH_AT_DIRFD2) != 0U;

        if (!ufs_copy_client_cstr(io, request->source, request->grant, request->grant_offset,
                                  request->path_length, vfs_userfs_path_tmp1,
                                  sizeof(vfs_userfs_path_tmp1), &perr)
            || !ufs_copy_client_cstr(io, request->source, request->grant,
                                     request->grant_offset + request->path_length,
                                     request->count, vfs_userfs_path_tmp0,
                                     sizeof(vfs_userfs_path_tmp0), &perr)) {
            return false;
        }
        if (!ufs_build_abs_path(state, process_slot, use_dirfd2, request->dirfd2,
                                vfs_userfs_path_tmp0, vfs_userfs_canon_tmp0,
                                sizeof(vfs_userfs_canon_tmp0))) {
            return false;
        }
        {
            bool rel_too_long = false;

            if (!ufs_match_mount(state, process_slot, vfs_userfs_canon_tmp0,
                                 &mid, &slot_id, ureq.path, sizeof(ureq.path), &rel_too_long)) {
                return false;
            }
            if (rel_too_long) {
                vfs_prepare_result(request, VFS_RESULT_RANGE, action);
                *err_out = VFS_CORE_OK;
                return true;
            }
        }
        {
            enum vfs_result ures = VFS_RESULT_OK;
            enum vfs_core_error uerr = ufs_check_unveil(
                state, process_slot, mid, vfs_userfs_canon_tmp0,
                SANDBOX_UNVEIL_WRITE | SANDBOX_UNVEIL_CREATE, io, &ures
            );
            if (uerr != VFS_CORE_OK || ures != VFS_RESULT_OK) {
                if (uerr == VFS_CORE_OK) {
                    vfs_prepare_result(request, ures, action);
                }
                *err_out = uerr;
                return true;
            }
        }
        if (vfs_mount_is_readonly(state, mid)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (ufs_str_len(vfs_userfs_path_tmp1, sizeof(vfs_userfs_path_tmp1)) >= sizeof(ureq.path2)) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        ufs_str_copy(ureq.path2, sizeof(ureq.path2), vfs_userfs_path_tmp1);
        *err_out = ufs_submit_req(
            state, process_slot, slot_id, mid, USERFS_OP_SYMLINK, 0U, 0U, 0U, 0U,
            &ureq, request, io, action
        );
        return true;
    }

    case VFS_MESSAGE_RENAME:
    case VFS_MESSAGE_LINK: {
        uint8_t mid2 = 0U, slot2 = 0U;
        bool m1 = false, m2 = false;
        bool use_df1 = (request->flags & VFS_PATH_AT_DIRFD) != 0U;
        bool use_df2 = (request->flags & VFS_PATH_AT_DIRFD2) != 0U;

        if (!ufs_copy_client_cstr(io, request->source, request->grant, request->grant_offset,
                                  request->path_length, vfs_userfs_path_tmp0,
                                  sizeof(vfs_userfs_path_tmp0), &perr)
            || !ufs_copy_client_cstr(io, request->source, request->grant,
                                     request->grant_offset + request->path_length,
                                     request->count, vfs_userfs_path_tmp1,
                                     sizeof(vfs_userfs_path_tmp1), &perr)) {
            return false;
        }
        bool tl1 = false, tl2 = false;

        if (ufs_build_abs_path(state, process_slot, use_df1, request->dirfd,
                               vfs_userfs_path_tmp0, vfs_userfs_canon_tmp0,
                               sizeof(vfs_userfs_canon_tmp0))) {
            m1 = ufs_match_mount(state, process_slot, vfs_userfs_canon_tmp0,
                                 &mid, &slot_id, ureq.path, sizeof(ureq.path), &tl1);
        }
        if (ufs_build_abs_path(state, process_slot, use_df2, request->dirfd2,
                               vfs_userfs_path_tmp1, vfs_userfs_canon_tmp1,
                               sizeof(vfs_userfs_canon_tmp1))) {
            m2 = ufs_match_mount(state, process_slot, vfs_userfs_canon_tmp1,
                                 &mid2, &slot2, ureq.path2, sizeof(ureq.path2), &tl2);
        }
        if (!m1 && !m2) {
            return false;
        }
        if (m1 != m2 || mid != mid2) {
            vfs_prepare_result(request, VFS_RESULT_EXDEV, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        if (tl1 || tl2) {
            vfs_prepare_result(request, VFS_RESULT_RANGE, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        {
            enum vfs_result ures = VFS_RESULT_OK;
            uint8_t req0 = request->type == VFS_MESSAGE_RENAME
                ? (SANDBOX_UNVEIL_WRITE | SANDBOX_UNVEIL_CREATE)
                : SANDBOX_UNVEIL_READ;
            enum vfs_core_error uerr = ufs_check_unveil(
                state, process_slot, mid, vfs_userfs_canon_tmp0, req0, io, &ures
            );
            if (uerr == VFS_CORE_OK && ures == VFS_RESULT_OK) {
                uerr = ufs_check_unveil(
                    state, process_slot, mid, vfs_userfs_canon_tmp1,
                    SANDBOX_UNVEIL_WRITE | SANDBOX_UNVEIL_CREATE, io, &ures
                );
            }
            if (uerr != VFS_CORE_OK || ures != VFS_RESULT_OK) {
                if (uerr == VFS_CORE_OK) {
                    vfs_prepare_result(request, ures, action);
                }
                *err_out = uerr;
                return true;
            }
        }
        if (vfs_mount_is_readonly(state, mid)) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            *err_out = VFS_CORE_OK;
            return true;
        }
        *err_out = ufs_submit_req(
            state, process_slot, slot_id, mid,
            request->type == VFS_MESSAGE_RENAME ? USERFS_OP_RENAME : USERFS_OP_LINK,
            0U, 0U, 0U, 0U, &ureq, request, io, action
        );
        return true;
    }

    default:
        return false;
    }
}
