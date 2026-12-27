#include "servers/vfs/vfs_internal.h"

#if MICROS_VFS_BUILTIN_SECONDARY_FS

#include "lib/fs/ext2_fs.h"
#include "lib/fs/p9_fs.h"
#include "lib/fs/vfat_fs.h"

/*
 * Built-in synchronous USERFS bridge over the single-source-of-truth
 * lib/fs/{vfat_fs,ext2_fs,p9_fs}.c engines (ADR-0280 Phase P1).
 * Compiled ONLY when MICROS_VFS_BUILTIN_SECONDARY_FS == 1 (minimal RAMFS
 * QEMU/host test profiles without RS); zero bytes in FULL_OS builds where
 * /sbin/{vfatd,ext2fsd,p9fsd} run as independent RS-supervised daemons.
 */

struct bf_blk_ctx {
    struct vfs_state *state;
    const struct vfs_io *io;
    enum vfs_blk_dev_kind dev_kind;
    uint8_t dev_slot;
    uint64_t dev_bytes;
};

struct bf_p9_ctx {
    const struct vfs_io *io;
    uint32_t dev_index;
};

static struct vfat_fs_state bf_vfat_vols[VFS_VFAT_CAPACITY];
static struct ext2_fs_state bf_ext2_vols[VFS_EXT2_CAPACITY];
static struct p9_fs_state bf_p9_vols[VFS_9P_CAPACITY];
static uint32_t bf_p9_dev_indices[VFS_9P_CAPACITY];
static uint8_t bf_sec_buf[512];
static struct userfs_resp bf_sync_resp;

static bool bf_str_eq(const char *a, const char *b)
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

static void bf_str_copy(char *dst, size_t cap, const char *src)
{
    size_t i = 0U;

    if (cap == 0U) {
        return;
    }
    while (src != NULL && src[i] != '\0' && i + 1U < cap) {
        dst[i] = src[i];
        ++i;
    }
    while (i < cap) {
        dst[i++] = '\0';
    }
}

static bool bf_blk_read_bytes(void *vctx, uint64_t offset, uint8_t *dst, size_t len)
{
    struct bf_blk_ctx *c = (struct bf_blk_ctx *)vctx;
    size_t done = 0U;

    if (offset > c->dev_bytes || len > c->dev_bytes - offset) {
        return false;
    }
    while (done < len) {
        uint64_t pos = offset + (uint64_t)done;
        uint64_t lba = pos / 512U;
        size_t sec_off = (size_t)(pos % 512U);
        size_t rem = len - done;

        if (sec_off == 0U && rem >= 512U) {
            uint32_t nsec = (uint32_t)(rem / 512U);

            if (nsec > 8U) {
                nsec = 8U;
            }
            if (vfs_blk_read_sectors(
                    c->state, c->io, c->dev_kind, c->dev_slot, lba, nsec, dst + done
                ) != VFS_RESULT_OK) {
                return false;
            }
            done += (size_t)nsec * 512U;
        } else {
            size_t chunk = 512U - sec_off;

            if (chunk > rem) {
                chunk = rem;
            }
            if (vfs_blk_read_sectors(
                    c->state, c->io, c->dev_kind, c->dev_slot, lba, 1U, bf_sec_buf
                ) != VFS_RESULT_OK) {
                return false;
            }
            vfs_copy_bytes(dst + done, bf_sec_buf + sec_off, chunk);
            done += chunk;
        }
    }
    return true;
}

static bool bf_blk_write_bytes(void *vctx, uint64_t offset, const uint8_t *src, size_t len)
{
    struct bf_blk_ctx *c = (struct bf_blk_ctx *)vctx;
    size_t done = 0U;

    if (offset > c->dev_bytes || len > c->dev_bytes - offset) {
        return false;
    }
    while (done < len) {
        uint64_t pos = offset + (uint64_t)done;
        uint64_t lba = pos / 512U;
        size_t sec_off = (size_t)(pos % 512U);
        size_t rem = len - done;

        if (sec_off == 0U && rem >= 512U) {
            uint32_t nsec = (uint32_t)(rem / 512U);

            if (nsec > 8U) {
                nsec = 8U;
            }
            if (vfs_blk_write_sectors(
                    c->state, c->io, c->dev_kind, c->dev_slot, lba, nsec, src + done
                ) != VFS_RESULT_OK) {
                return false;
            }
            done += (size_t)nsec * 512U;
        } else {
            size_t chunk = 512U - sec_off;

            if (chunk > rem) {
                chunk = rem;
            }
            if (vfs_blk_read_sectors(
                    c->state, c->io, c->dev_kind, c->dev_slot, lba, 1U, bf_sec_buf
                ) != VFS_RESULT_OK) {
                return false;
            }
            vfs_copy_bytes(bf_sec_buf + sec_off, src + done, chunk);
            if (vfs_blk_write_sectors(
                    c->state, c->io, c->dev_kind, c->dev_slot, lba, 1U, bf_sec_buf
                ) != VFS_RESULT_OK) {
                return false;
            }
            done += chunk;
        }
    }
    return true;
}

static bool bf_blk_sync_all(void *vctx)
{
    struct bf_blk_ctx *c = (struct bf_blk_ctx *)vctx;

    return vfs_blk_sync_dev_ex(c->state, c->io, c->dev_kind, c->dev_slot) == VFS_RESULT_OK;
}

static bool bf_p9_transact(
    void *vctx,
    const uint8_t *tx,
    uint32_t tx_len,
    uint8_t *rx,
    uint32_t rx_cap,
    uint32_t *rx_len_out
)
{
    struct bf_p9_ctx *c = (struct bf_p9_ctx *)vctx;

    if (c->io == NULL || c->io->p9_transact == NULL) {
        return false;
    }
    return c->io->p9_transact(c->io->context, c->dev_index, tx, tx_len, rx, rx_cap, rx_len_out);
}

static bool bf_alloc_userfs_slot(const struct vfs_state *state, uint8_t *slot_out)
{
    for (uint8_t i = 0U; i < USERFS_SLOT_MAX; ++i) {
        if (state->userfs_slots[i].in_use == 0U) {
            *slot_out = i;
            return true;
        }
    }
    return false;
}

void vfs_builtin_fs_reset_all(void)
{
    vfs_zero_bytes(bf_vfat_vols, sizeof(bf_vfat_vols));
    vfs_zero_bytes(bf_ext2_vols, sizeof(bf_ext2_vols));
    vfs_zero_bytes(bf_p9_vols, sizeof(bf_p9_vols));
    vfs_zero_bytes(bf_p9_dev_indices, sizeof(bf_p9_dev_indices));
    vfs_zero_bytes(bf_sec_buf, sizeof(bf_sec_buf));
    vfs_zero_bytes(&bf_sync_resp, sizeof(bf_sync_resp));
}

struct userfs_resp *vfs_builtin_fs_sync_resp_buf(void)
{
    return &bf_sync_resp;
}

enum vfs_result vfs_builtin_fs_mount_blk(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t builtin_kind,
    enum vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    const char *source,
    bool readonly,
    uint8_t *ufs_slot_out
)
{
    uint8_t ufs_slot = 0U;
    uint64_t dev_bytes = vfs_blk_dev_size_bytes_ex(state, dev_kind, dev_slot);
    struct bf_blk_ctx bctx = {
        .state = state,
        .io = io,
        .dev_kind = dev_kind,
        .dev_slot = dev_slot,
        .dev_bytes = dev_bytes,
    };
    uint32_t vidx = UINT32_MAX;
    uint64_t root_nid = 0U;
    const char *fs_name = "";

    if (!bf_alloc_userfs_slot(state, &ufs_slot)) {
        return VFS_RESULT_NO_SPACE;
    }

    if (builtin_kind == VFS_BUILTIN_FS_VFAT) {
        struct vfat_fs_io fio = {
            .ctx = &bctx,
            .read_bytes = bf_blk_read_bytes,
            .write_bytes = readonly ? NULL : bf_blk_write_bytes,
            .sync_all = bf_blk_sync_all,
        };

        for (uint32_t i = 0U; i < VFS_VFAT_CAPACITY; ++i) {
            if (!bf_vfat_vols[i].initialized) {
                vidx = i;
                break;
            }
        }
        if (vidx == UINT32_MAX) {
            return VFS_RESULT_NO_SPACE;
        }
        if (!vfat_fs_mount(&bf_vfat_vols[vidx], &fio, dev_bytes, readonly)) {
            vfs_zero_bytes(&bf_vfat_vols[vidx], sizeof(bf_vfat_vols[vidx]));
            return VFS_RESULT_MALFORMED;
        }
        root_nid = vfat_fs_root_node_id(&bf_vfat_vols[vidx]);
        fs_name = "vfat";
    } else if (builtin_kind == VFS_BUILTIN_FS_EXT2) {
        struct ext2_fs_io eio = {
            .ctx = &bctx,
            .read_bytes = bf_blk_read_bytes,
            .write_bytes = readonly ? NULL : bf_blk_write_bytes,
            .sync_all = bf_blk_sync_all,
        };

        for (uint32_t i = 0U; i < VFS_EXT2_CAPACITY; ++i) {
            if (!bf_ext2_vols[i].initialized) {
                vidx = i;
                break;
            }
        }
        if (vidx == UINT32_MAX) {
            return VFS_RESULT_NO_SPACE;
        }
        if (!ext2_fs_mount(&bf_ext2_vols[vidx], &eio, dev_bytes, readonly)) {
            const uint8_t *raw = bf_ext2_vols[vidx].vol.raw_sb;
            uint16_t magic = (uint16_t)((uint16_t)raw[56U] | ((uint16_t)raw[57U] << 8));
            uint32_t rev = (uint32_t)raw[76U] | ((uint32_t)raw[77U] << 8)
                | ((uint32_t)raw[78U] << 16) | ((uint32_t)raw[79U] << 24);
            uint32_t incompat = (uint32_t)raw[96U] | ((uint32_t)raw[97U] << 8)
                | ((uint32_t)raw[98U] << 16) | ((uint32_t)raw[99U] << 24);
            enum vfs_result ferr = (magic == EXT2_MAGIC && rev == EXT2_DYNAMIC_REV
                && (incompat & ~EXT2_FEATURE_INCOMPAT_SUPPORTED) != 0U)
                ? VFS_RESULT_NOT_SUPPORTED : VFS_RESULT_MALFORMED;

            vfs_zero_bytes(&bf_ext2_vols[vidx], sizeof(bf_ext2_vols[vidx]));
            return ferr;
        }
        if (!readonly && bf_ext2_vols[vidx].vol.sb.has_unknown_ro_compat) {
            (void)ext2_fs_unmount(&bf_ext2_vols[vidx], &eio);
            return VFS_RESULT_READ_ONLY;
        }
        root_nid = (uint64_t)EXT2_ROOT_INO;
        fs_name = "ext2";
    } else {
        return VFS_RESULT_NOT_SUPPORTED;
    }

    vfs_blk_dev_set_mounted_ex(state, dev_kind, dev_slot, true);
    {
        struct vfs_userfs_slot *sl = &state->userfs_slots[ufs_slot];

        vfs_zero_bytes(sl, sizeof(*sl));
        sl->in_use = 1U;
        sl->connected = 1U;
        sl->readonly = readonly ? 1U : 0U;
        sl->max_inflight = 1U;
        sl->queue_head = USERFS_TXN_NONE;
        sl->queue_tail = USERFS_TXN_NONE;
        sl->builtin_kind = builtin_kind;
        sl->builtin_dev_kind = (uint8_t)dev_kind;
        sl->builtin_dev_slot = dev_slot;
        sl->builtin_vol_idx = vidx;
        sl->root_node_id = root_nid;
        bf_str_copy(sl->fs_type, sizeof(sl->fs_type), fs_name);
        bf_str_copy(sl->tag, sizeof(sl->tag), source);
    }
    *ufs_slot_out = ufs_slot;
    return VFS_RESULT_OK;
}

enum vfs_result vfs_builtin_fs_mount_9p(
    struct vfs_state *state,
    const struct vfs_io *io,
    const char *tag,
    bool readonly,
    uint8_t *ufs_slot_out
)
{
    uint32_t dev_index = UINT32_MAX;
    struct p9_device_info dev_info;
    uint32_t vidx = UINT32_MAX;
    uint8_t ufs_slot = 0U;
    struct bf_p9_ctx pctx;
    struct p9_fs_io pio;
    uint32_t msize;

    if (io == NULL || io->p9_info == NULL || io->p9_transact == NULL
        || tag == NULL || tag[0] == '\0') {
        return VFS_RESULT_NOT_SUPPORTED;
    }
    for (uint32_t d = 0U; d < PLATFORM_MAX_P9_DEVICES; ++d) {
        vfs_zero_bytes(&dev_info, sizeof(dev_info));
        if (!io->p9_info(io->context, d, &dev_info)) {
            continue;
        }
        if (bf_str_eq(dev_info.tag, tag)) {
            dev_index = d;
            break;
        }
    }
    if (dev_index == UINT32_MAX) {
        return VFS_RESULT_NO_DEVICE;
    }
    for (uint32_t i = 0U; i < VFS_9P_CAPACITY; ++i) {
        if (bf_p9_vols[i].initialized) {
            if (bf_p9_dev_indices[i] == dev_index) {
                return VFS_RESULT_BUSY;
            }
        } else if (vidx == UINT32_MAX) {
            vidx = i;
        }
    }
    if (vidx == UINT32_MAX || !bf_alloc_userfs_slot(state, &ufs_slot)) {
        return VFS_RESULT_NO_SPACE;
    }

    pctx.io = io;
    pctx.dev_index = dev_index;
    pio.ctx = &pctx;
    pio.transact = bf_p9_transact;
    msize = dev_info.max_message_size;
    if (msize == 0U || msize > P9_MAX_MESSAGE_SIZE) {
        msize = P9_MAX_MESSAGE_SIZE;
    }
    if (!p9_fs_mount(&bf_p9_vols[vidx], &pio, msize, readonly)) {
        vfs_zero_bytes(&bf_p9_vols[vidx], sizeof(bf_p9_vols[vidx]));
        return VFS_RESULT_IO;
    }
    bf_p9_dev_indices[vidx] = dev_index;
    {
        struct vfs_userfs_slot *sl = &state->userfs_slots[ufs_slot];

        vfs_zero_bytes(sl, sizeof(*sl));
        sl->in_use = 1U;
        sl->connected = 1U;
        sl->readonly = readonly ? 1U : 0U;
        sl->max_inflight = 1U;
        sl->queue_head = USERFS_TXN_NONE;
        sl->queue_tail = USERFS_TXN_NONE;
        sl->builtin_kind = VFS_BUILTIN_FS_9P;
        sl->builtin_vol_idx = vidx;
        sl->root_node_id = p9_fs_root_node_id(&bf_p9_vols[vidx]);
        bf_str_copy(sl->fs_type, sizeof(sl->fs_type), "9p");
        bf_str_copy(sl->tag, sizeof(sl->tag), tag);
    }
    *ufs_slot_out = ufs_slot;
    return VFS_RESULT_OK;
}

void vfs_builtin_fs_dispatch(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t slot_id,
    const struct userfs_req *req,
    struct userfs_resp *resp
)
{
    const struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];
    uint32_t vidx = sl->builtin_vol_idx;

    if (sl->builtin_kind == VFS_BUILTIN_FS_VFAT && vidx < VFS_VFAT_CAPACITY) {
        enum vfs_blk_dev_kind dk = (enum vfs_blk_dev_kind)sl->builtin_dev_kind;
        struct bf_blk_ctx bctx = {
            .state = state,
            .io = io,
            .dev_kind = dk,
            .dev_slot = sl->builtin_dev_slot,
            .dev_bytes = vfs_blk_dev_size_bytes_ex(state, dk, sl->builtin_dev_slot),
        };
        struct vfat_fs_io fio = {
            .ctx = &bctx,
            .read_bytes = bf_blk_read_bytes,
            .write_bytes = sl->readonly != 0U ? NULL : bf_blk_write_bytes,
            .sync_all = bf_blk_sync_all,
        };

        vfat_fs_handle_request(&bf_vfat_vols[vidx], &fio, req, resp);
        return;
    }
    if (sl->builtin_kind == VFS_BUILTIN_FS_EXT2 && vidx < VFS_EXT2_CAPACITY) {
        enum vfs_blk_dev_kind dk = (enum vfs_blk_dev_kind)sl->builtin_dev_kind;
        struct bf_blk_ctx bctx = {
            .state = state,
            .io = io,
            .dev_kind = dk,
            .dev_slot = sl->builtin_dev_slot,
            .dev_bytes = vfs_blk_dev_size_bytes_ex(state, dk, sl->builtin_dev_slot),
        };
        struct ext2_fs_io eio = {
            .ctx = &bctx,
            .read_bytes = bf_blk_read_bytes,
            .write_bytes = sl->readonly != 0U ? NULL : bf_blk_write_bytes,
            .sync_all = bf_blk_sync_all,
        };

        ext2_fs_handle_request(&bf_ext2_vols[vidx], &eio, req, resp);
        return;
    }
    if (sl->builtin_kind == VFS_BUILTIN_FS_9P && vidx < VFS_9P_CAPACITY) {
        struct bf_p9_ctx pctx = {
            .io = io,
            .dev_index = bf_p9_dev_indices[vidx],
        };
        struct p9_fs_io pio = {
            .ctx = &pctx,
            .transact = bf_p9_transact,
        };

        p9_fs_handle_request(&bf_p9_vols[vidx], &pio, req, resp);
        return;
    }
    vfs_zero_bytes(resp, sizeof(*resp));
    resp->status = USERFS_ERR_IO;
}

enum vfs_result vfs_builtin_fs_set_readonly(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t slot_id,
    bool readonly
)
{
    struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];
    uint32_t vidx = sl->builtin_vol_idx;

    if (sl->builtin_kind == VFS_BUILTIN_FS_VFAT && vidx < VFS_VFAT_CAPACITY) {
        enum vfs_blk_dev_kind dk = (enum vfs_blk_dev_kind)sl->builtin_dev_kind;
        struct bf_blk_ctx bctx = {
            .state = state,
            .io = io,
            .dev_kind = dk,
            .dev_slot = sl->builtin_dev_slot,
            .dev_bytes = vfs_blk_dev_size_bytes_ex(state, dk, sl->builtin_dev_slot),
        };
        struct vfat_fs_io fio = {
            .ctx = &bctx,
            .read_bytes = bf_blk_read_bytes,
            .write_bytes = vfs_blk_dev_is_readonly_ex(state, dk, sl->builtin_dev_slot)
                ? NULL : bf_blk_write_bytes,
            .sync_all = bf_blk_sync_all,
        };

        if (!readonly && vfs_blk_dev_is_readonly_ex(state, dk, sl->builtin_dev_slot)) {
            return VFS_RESULT_READ_ONLY;
        }
        if (!vfat_fs_set_readonly(&bf_vfat_vols[vidx], &fio, readonly)) {
            return VFS_RESULT_IO;
        }
        sl->readonly = readonly ? 1U : 0U;
        return VFS_RESULT_OK;
    }
    if (sl->builtin_kind == VFS_BUILTIN_FS_EXT2 && vidx < VFS_EXT2_CAPACITY) {
        enum vfs_blk_dev_kind dk = (enum vfs_blk_dev_kind)sl->builtin_dev_kind;
        struct bf_blk_ctx bctx = {
            .state = state,
            .io = io,
            .dev_kind = dk,
            .dev_slot = sl->builtin_dev_slot,
            .dev_bytes = vfs_blk_dev_size_bytes_ex(state, dk, sl->builtin_dev_slot),
        };
        struct ext2_fs_io eio = {
            .ctx = &bctx,
            .read_bytes = bf_blk_read_bytes,
            .write_bytes = vfs_blk_dev_is_readonly_ex(state, dk, sl->builtin_dev_slot)
                ? NULL : bf_blk_write_bytes,
            .sync_all = bf_blk_sync_all,
        };

        if (!readonly
            && (vfs_blk_dev_is_readonly_ex(state, dk, sl->builtin_dev_slot)
                || bf_ext2_vols[vidx].vol.sb.has_unknown_ro_compat)) {
            return VFS_RESULT_READ_ONLY;
        }
        if (!ext2_fs_set_readonly(&bf_ext2_vols[vidx], &eio, readonly)) {
            return VFS_RESULT_IO;
        }
        sl->readonly = readonly ? 1U : 0U;
        return VFS_RESULT_OK;
    }
    if (sl->builtin_kind == VFS_BUILTIN_FS_9P && vidx < VFS_9P_CAPACITY) {
        if (!p9_fs_set_readonly(&bf_p9_vols[vidx], readonly)) {
            return VFS_RESULT_IO;
        }
        sl->readonly = readonly ? 1U : 0U;
        return VFS_RESULT_OK;
    }
    return VFS_RESULT_IO;
}

void vfs_builtin_fs_unmount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t slot_id
)
{
    struct vfs_userfs_slot *sl = &state->userfs_slots[slot_id];
    uint32_t vidx = sl->builtin_vol_idx;

    if (sl->builtin_kind == VFS_BUILTIN_FS_VFAT && vidx < VFS_VFAT_CAPACITY) {
        enum vfs_blk_dev_kind dk = (enum vfs_blk_dev_kind)sl->builtin_dev_kind;
        struct bf_blk_ctx bctx = {
            .state = state,
            .io = io,
            .dev_kind = dk,
            .dev_slot = sl->builtin_dev_slot,
            .dev_bytes = vfs_blk_dev_size_bytes_ex(state, dk, sl->builtin_dev_slot),
        };
        struct vfat_fs_io fio = {
            .ctx = &bctx,
            .read_bytes = bf_blk_read_bytes,
            .write_bytes = bf_blk_write_bytes,
            .sync_all = bf_blk_sync_all,
        };

        (void)vfat_fs_unmount(&bf_vfat_vols[vidx], &fio);
        vfs_blk_dev_set_mounted_ex(state, dk, sl->builtin_dev_slot, false);
    } else if (sl->builtin_kind == VFS_BUILTIN_FS_EXT2 && vidx < VFS_EXT2_CAPACITY) {
        enum vfs_blk_dev_kind dk = (enum vfs_blk_dev_kind)sl->builtin_dev_kind;
        struct bf_blk_ctx bctx = {
            .state = state,
            .io = io,
            .dev_kind = dk,
            .dev_slot = sl->builtin_dev_slot,
            .dev_bytes = vfs_blk_dev_size_bytes_ex(state, dk, sl->builtin_dev_slot),
        };
        struct ext2_fs_io eio = {
            .ctx = &bctx,
            .read_bytes = bf_blk_read_bytes,
            .write_bytes = bf_blk_write_bytes,
            .sync_all = bf_blk_sync_all,
        };

        (void)ext2_fs_unmount(&bf_ext2_vols[vidx], &eio);
        vfs_blk_dev_set_mounted_ex(state, dk, sl->builtin_dev_slot, false);
    } else if (sl->builtin_kind == VFS_BUILTIN_FS_9P && vidx < VFS_9P_CAPACITY) {
        struct bf_p9_ctx pctx = {
            .io = io,
            .dev_index = bf_p9_dev_indices[vidx],
        };
        struct p9_fs_io pio = {
            .ctx = &pctx,
            .transact = bf_p9_transact,
        };

        p9_fs_unmount(&bf_p9_vols[vidx], &pio);
        bf_p9_dev_indices[vidx] = 0U;
    }
}

void vfs_builtin_fs_quiesce_all(
    struct vfs_state *state,
    const struct vfs_io *io
)
{
    for (uint8_t s = 0U; s < USERFS_SLOT_MAX; ++s) {
        if (state->userfs_slots[s].in_use != 0U
            && state->userfs_slots[s].builtin_kind != VFS_BUILTIN_FS_NONE) {
            vfs_builtin_fs_unmount(state, io, s);
            state->userfs_mount_mask &= (uint8_t)~(UINT8_C(1) << s);
            vfs_zero_bytes(&state->userfs_slots[s], sizeof(state->userfs_slots[s]));
        }
    }
}

#endif
