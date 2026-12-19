#include "servers/vfs/vfs_internal.h"

/* Complete user-space Microsoft FAT32 + VFAT LFN backend (ADR-0262).
 * All scratch buffers live in static BSS to keep VFS's 4 KiB service stack bounded.
 * VFS is single-threaded and strictly non-reentrant. */

enum {
    VFS_VFAT_FILE_SIZE_MAX = MICROS_MFS_FILE_SIZE_MAX, /* 64 MiB bounded POSIX ceiling */
    VFS_VFAT_DIR_MAX_CLUSTERS = 1024,
};

static uint8_t vfat_sec0[MICROS_FAT32_SECTOR_SIZE];
static uint8_t vfat_sec1[MICROS_FAT32_SECTOR_SIZE];
static uint8_t vfat_fat_sec[MICROS_FAT32_SECTOR_SIZE];
static uint8_t vfat_lfn_entries[MICROS_FAT32_MAX_LFN_ENTRIES + 1U][MICROS_FAT32_DIRENT_SIZE];
static char vfat_scan_name[MICROS_RAMFS_NAME_MAX + 1U];
static char vfat_lfn_accum[264];

static uint16_t vf_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t vf_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static void vf_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void vf_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void vf_w64(uint8_t *p, uint64_t v)
{
    vf_w32(p, (uint32_t)v);
    vf_w32(p + 4U, (uint32_t)(v >> 32));
}

/* Stable on-disk FAT32 node handle (survives PUTNODE / cold-cache LOOKUP for st_ino & unveil):
 * - Directories (bit 47 == 0): unique immutable 28-bit starting cluster.
 * - Regular files (bit 47 == 1): (dir_cluster << 19) | (entry_index & 0x7ffff). */
static uint64_t vf_compute_handle(
    uint8_t mount_id,
    bool is_dir,
    uint32_t first_cluster,
    uint32_t dir_cluster,
    uint32_t entry_index
)
{
    uint64_t low48;

    if (is_dir) {
        low48 = (uint64_t)(first_cluster & MICROS_FAT32_CLUSTER_MASK);
    } else {
        low48 = (UINT64_C(1) << 47)
            | ((uint64_t)(dir_cluster & MICROS_FAT32_CLUSTER_MASK) << 19)
            | (uint64_t)(entry_index & UINT32_C(0x7ffff));
    }
    return MICROS_VFS_TMPFS_NODE_TAG
        | ((uint64_t)(mount_id & 0xfU) << 48)
        | low48;
}

static uint32_t vf_attr_to_mode(uint8_t attr)
{
    if ((attr & MICROS_FAT32_ATTR_DIRECTORY) != 0U) {
        return MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
    }
    if ((attr & MICROS_FAT32_ATTR_READ_ONLY) != 0U) {
        return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0444);
    }
    return MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644);
}

static void vf_fail(struct micros_vfs_ramfs_response *resp, enum micros_vfs_result vr)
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

static struct micros_vfs_vfat_vol *vf_vol_for_node(struct micros_vfs_state *state, uint64_t node)
{
    if (state == NULL || !vfs_node_is_tmpfs(node)) {
        return NULL;
    }
    uint8_t mid = vfs_tmpfs_node_mount_id(node);

    if (mid == 0U || mid >= MICROS_VFS_MOUNT_CAPACITY
        || state->mounts[mid].kind != MICROS_VFS_MOUNT_KIND_VFAT) {
        return NULL;
    }
    uint8_t slot = state->mounts[mid].tmpfs_slot;

    if (slot >= MICROS_VFS_VFAT_CAPACITY || state->vfat_vols[slot].in_use == 0U) {
        return NULL;
    }
    return &state->vfat_vols[slot];
}

static struct micros_vfs_vfat_node *vf_resolve_node_slot(
    struct micros_vfs_state *state,
    uint64_t node,
    struct micros_vfs_vfat_vol **vol_out,
    uint16_t *slot_out
)
{
    struct micros_vfs_vfat_vol *vol = vf_vol_for_node(state, node);

    if (vol == NULL) {
        return NULL;
    }
    for (size_t i = 0U; i < MICROS_VFS_VFAT_NODE_CAPACITY; ++i) {
        struct micros_vfs_vfat_node *n = &vol->nodes[i];

        if (n->in_use != 0U && n->node_handle == node) {
            if (vol_out != NULL) {
                *vol_out = vol;
            }
            if (slot_out != NULL) {
                *slot_out = (uint16_t)i;
            }
            return n;
        }
    }
    return NULL;
}

static struct micros_vfs_vfat_node *vf_resolve_node(
    struct micros_vfs_state *state,
    uint64_t node,
    struct micros_vfs_vfat_vol **vol_out
)
{
    return vf_resolve_node_slot(state, node, vol_out, NULL);
}

bool vfs_node_is_vfat(const struct micros_vfs_state *state, uint64_t node)
{
    if (state == NULL || !vfs_node_is_tmpfs(node)) {
        return false;
    }
    uint8_t mid = vfs_tmpfs_node_mount_id(node);

    return mid > 0U && mid < MICROS_VFS_MOUNT_CAPACITY
        && state->mounts[mid].kind == MICROS_VFS_MOUNT_KIND_VFAT;
}

bool vfs_vfat_node_is_valid(const struct micros_vfs_state *state, uint64_t node)
{
    return vf_resolve_node((struct micros_vfs_state *)state, node, NULL) != NULL;
}

/* ---------- Sector & FAT Table Helpers ---------- */

static enum micros_vfs_result vf_read_sec(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint64_t lba,
    uint8_t out[MICROS_FAT32_SECTOR_SIZE]
)
{
    if (lba >= vol->bpb.total_sectors) {
        return MICROS_VFS_RESULT_IO;
    }
    return vfs_blk_read_sectors(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot, lba, 1U, out
    );
}

static enum micros_vfs_result vf_write_sec(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint64_t lba,
    const uint8_t in[MICROS_FAT32_SECTOR_SIZE]
)
{
    if (vol->readonly != 0U) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    if (lba >= vol->bpb.total_sectors) {
        return MICROS_VFS_RESULT_IO;
    }
    return vfs_blk_write_sectors(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot, lba, 1U, in
    );
}

static enum micros_vfs_result vf_fat_get(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t clus,
    uint32_t *val_out
)
{
    if (!micros_fat32_cluster_is_valid(&vol->bpb, clus)) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t sec_off = clus / 128U;
    uint32_t ent_off = (clus % 128U) * 4U;

    if (sec_off >= vol->bpb.fat_sectors) {
        return MICROS_VFS_RESULT_IO;
    }
    enum micros_vfs_result r = vf_read_sec(
        state, io, vol, (uint64_t)vol->bpb.reserved_sectors + sec_off, vfat_fat_sec
    );
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    *val_out = vf_r32(vfat_fat_sec + ent_off) & MICROS_FAT32_CLUSTER_MASK;
    return MICROS_VFS_RESULT_OK;
}

/* Mirrors FAT update across ALL num_fats copies preserving top 4 reserved bits. */
static enum micros_vfs_result vf_fat_set(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t clus,
    uint32_t new_val
)
{
    if (!micros_fat32_cluster_is_valid(&vol->bpb, clus)) {
        return MICROS_VFS_RESULT_IO;
    }
    uint32_t sec_off = clus / 128U;
    uint32_t ent_off = (clus % 128U) * 4U;

    if (sec_off >= vol->bpb.fat_sectors) {
        return MICROS_VFS_RESULT_IO;
    }
    uint64_t base0 = (uint64_t)vol->bpb.reserved_sectors + sec_off;
    enum micros_vfs_result r = vf_read_sec(state, io, vol, base0, vfat_fat_sec);

    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    uint32_t old_raw = vf_r32(vfat_fat_sec + ent_off);
    uint32_t patched = (old_raw & ~MICROS_FAT32_CLUSTER_MASK)
        | (new_val & MICROS_FAT32_CLUSTER_MASK);

    vf_w32(vfat_fat_sec + ent_off, patched);
    for (uint8_t f = 0U; f < vol->bpb.num_fats; ++f) {
        uint64_t lba = (uint64_t)vol->bpb.reserved_sectors
            + (uint64_t)f * vol->bpb.fat_sectors + sec_off;

        r = vf_write_sec(state, io, vol, lba, vfat_fat_sec);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result vf_zero_cluster(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t clus
)
{
    uint64_t base = micros_fat32_cluster_to_lba(&vol->bpb, clus);

    vfs_zero_bytes(vfat_sec0, sizeof(vfat_sec0));
    for (uint8_t s = 0U; s < vol->bpb.sectors_per_cluster; ++s) {
        enum micros_vfs_result r = vf_write_sec(state, io, vol, base + s, vfat_sec0);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result vf_alloc_cluster(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_vfat_vol *vol,
    uint32_t prev_clus,
    bool zero_data,
    uint32_t *out_clus
)
{
    uint32_t total = vol->bpb.data_clusters;
    uint32_t start = vol->next_free_cluster;

    if (start < 2U || start >= total + 2U) {
        start = 2U;
    }
    uint32_t found = 0U;
    uint32_t cached_sec = UINT32_MAX;

    for (uint32_t step = 0U; step < total; ++step) {
        uint32_t c = 2U + ((start - 2U + step) % total);
        uint32_t sec_off = c / 128U;

        if (sec_off >= vol->bpb.fat_sectors) {
            continue;
        }
        if (sec_off != cached_sec) {
            enum micros_vfs_result r = vf_read_sec(
                state, io, vol, (uint64_t)vol->bpb.reserved_sectors + sec_off, vfat_fat_sec
            );
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            cached_sec = sec_off;
        }
        uint32_t val = vf_r32(vfat_fat_sec + (c % 128U) * 4U) & MICROS_FAT32_CLUSTER_MASK;
        if (val == MICROS_FAT32_CLUSTER_FREE) {
            found = c;
            break;
        }
    }
    if (found == 0U) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    enum micros_vfs_result r = vf_fat_set(state, io, vol, found, MICROS_FAT32_CLUSTER_EOC);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (zero_data) {
        r = vf_zero_cluster(state, io, vol, found);
        if (r != MICROS_VFS_RESULT_OK) {
            (void)vf_fat_set(state, io, vol, found, MICROS_FAT32_CLUSTER_FREE);
            return r;
        }
    }
    if (prev_clus >= 2U) {
        r = vf_fat_set(state, io, vol, prev_clus, found);
        if (r != MICROS_VFS_RESULT_OK) {
            (void)vf_fat_set(state, io, vol, found, MICROS_FAT32_CLUSTER_FREE);
            return r;
        }
    }
    if (vol->free_clusters > 0U) {
        --vol->free_clusters;
    }
    vol->next_free_cluster = (found + 1U < total + 2U) ? (found + 1U) : 2U;
    *out_clus = found;
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result vf_free_chain(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_vfat_vol *vol,
    uint32_t start_clus
)
{
    uint32_t cur = start_clus;
    uint32_t limit = vol->bpb.data_clusters + 1U;

    for (uint32_t hops = 0U; hops < limit && cur >= 2U; ++hops) {
        if (!micros_fat32_cluster_is_valid(&vol->bpb, cur)) {
            return MICROS_VFS_RESULT_IO;
        }
        uint32_t nxt = 0U;
        enum micros_vfs_result r = vf_fat_get(state, io, vol, cur, &nxt);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        r = vf_fat_set(state, io, vol, cur, MICROS_FAT32_CLUSTER_FREE);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (vol->free_clusters < vol->bpb.data_clusters) {
            ++vol->free_clusters;
        }
        if (cur < vol->next_free_cluster) {
            vol->next_free_cluster = cur;
        }
        if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN || nxt == MICROS_FAT32_CLUSTER_FREE) {
            return MICROS_VFS_RESULT_OK;
        }
        if (nxt == MICROS_FAT32_CLUSTER_BAD) {
            return MICROS_VFS_RESULT_IO;
        }
        cur = nxt;
    }
    return cur >= 2U ? MICROS_VFS_RESULT_IO : MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result vf_chain_nth(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t start_clus,
    uint32_t index,
    uint32_t *clus_out,
    uint32_t *last_out
)
{
    uint32_t cur = start_clus;
    uint32_t limit = vol->bpb.data_clusters + 1U;

    if (cur < 2U) {
        if (clus_out != NULL) {
            *clus_out = 0U;
        }
        if (last_out != NULL) {
            *last_out = 0U;
        }
        return MICROS_VFS_RESULT_OK;
    }
    for (uint32_t i = 0U; i < index; ++i) {
        if (i >= limit || !micros_fat32_cluster_is_valid(&vol->bpb, cur)) {
            return MICROS_VFS_RESULT_IO;
        }
        uint32_t nxt = 0U;
        enum micros_vfs_result r = vf_fat_get(state, io, vol, cur, &nxt);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN) {
            if (clus_out != NULL) {
                *clus_out = 0U;
            }
            if (last_out != NULL) {
                *last_out = cur;
            }
            return MICROS_VFS_RESULT_OK;
        }
        if (nxt < 2U || nxt == MICROS_FAT32_CLUSTER_BAD
            || !micros_fat32_cluster_is_valid(&vol->bpb, nxt)) {
            return MICROS_VFS_RESULT_IO;
        }
        cur = nxt;
    }
    if (clus_out != NULL) {
        *clus_out = cur;
    }
    if (last_out != NULL) {
        *last_out = cur;
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result vf_flush_fsinfo(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol
)
{
    if (vol->readonly != 0U || vol->bpb.fsinfo_sector == 0U) {
        return MICROS_VFS_RESULT_OK;
    }
    micros_fat32_build_fsinfo(vfat_sec0, vol->free_clusters, vol->next_free_cluster);
    return vf_write_sec(state, io, vol, vol->bpb.fsinfo_sector, vfat_sec0);
}

static void vf_now_dos(const struct micros_vfs_state *state, uint16_t *date_out, uint16_t *time_out)
{
    int64_t sec = state->realtime_offset_ns / INT64_C(1000000000);

    if (sec < INT64_C(315532800)) {
        sec = INT64_C(1767225600); /* 2026-01-01 default if RTC offset not set */
    }
    micros_fat32_unix_to_dos(sec, date_out, time_out);
}

/* ---------- Directory Entry Read / Write / Scan ---------- */

static enum micros_vfs_result vf_dir_read_raw_slot(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t dir_clus,
    uint32_t slot_idx,
    uint8_t out_entry[MICROS_FAT32_DIRENT_SIZE],
    bool *past_end_out
)
{
    uint32_t ents_per_clus = vol->bpb.cluster_bytes / MICROS_FAT32_DIRENT_SIZE;
    uint32_t clus_idx = slot_idx / ents_per_clus;
    uint32_t in_clus = slot_idx % ents_per_clus;
    uint32_t clus = 0U;

    enum micros_vfs_result r = vf_chain_nth(state, io, vol, dir_clus, clus_idx, &clus, NULL);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    if (clus == 0U) {
        *past_end_out = true;
        return MICROS_VFS_RESULT_OK;
    }
    uint32_t sec_in_clus = (in_clus * MICROS_FAT32_DIRENT_SIZE) / MICROS_FAT32_SECTOR_SIZE;
    uint32_t off_in_sec = (in_clus * MICROS_FAT32_DIRENT_SIZE) % MICROS_FAT32_SECTOR_SIZE;
    uint64_t lba = micros_fat32_cluster_to_lba(&vol->bpb, clus) + sec_in_clus;

    r = vf_read_sec(state, io, vol, lba, vfat_sec1);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    vfs_copy_bytes(out_entry, vfat_sec1 + off_in_sec, MICROS_FAT32_DIRENT_SIZE);
    *past_end_out = false;
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result vf_dir_write_raw_slot(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t dir_clus,
    uint32_t slot_idx,
    const uint8_t in_entry[MICROS_FAT32_DIRENT_SIZE]
)
{
    uint32_t ents_per_clus = vol->bpb.cluster_bytes / MICROS_FAT32_DIRENT_SIZE;
    uint32_t clus_idx = slot_idx / ents_per_clus;
    uint32_t in_clus = slot_idx % ents_per_clus;
    uint32_t clus = 0U;

    enum micros_vfs_result r = vf_chain_nth(state, io, vol, dir_clus, clus_idx, &clus, NULL);
    if (r != MICROS_VFS_RESULT_OK || clus == 0U) {
        return r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO;
    }
    uint32_t sec_in_clus = (in_clus * MICROS_FAT32_DIRENT_SIZE) / MICROS_FAT32_SECTOR_SIZE;
    uint32_t off_in_sec = (in_clus * MICROS_FAT32_DIRENT_SIZE) % MICROS_FAT32_SECTOR_SIZE;
    uint64_t lba = micros_fat32_cluster_to_lba(&vol->bpb, clus) + sec_in_clus;

    r = vf_read_sec(state, io, vol, lba, vfat_sec1);
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    vfs_copy_bytes(vfat_sec1 + off_in_sec, in_entry, MICROS_FAT32_DIRENT_SIZE);
    return vf_write_sec(state, io, vol, lba, vfat_sec1);
}

struct vf_dir_match {
    bool found;
    uint32_t entry_index;
    uint32_t lfn_start_index;
    uint32_t first_cluster;
    uint32_t size;
    uint8_t attr;
    uint16_t mtime_date;
    uint16_t mtime_time;
    uint8_t short11[11];
};

static uint32_t vf_dir_max_clusters(const struct micros_vfs_vfat_vol *vol)
{
    return vol->bpb.data_clusters < VFS_VFAT_DIR_MAX_CLUSTERS
        ? vol->bpb.data_clusters
        : VFS_VFAT_DIR_MAX_CLUSTERS;
}

static enum micros_vfs_result vf_zero_cluster_tail(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t clus,
    uint32_t tail_off
)
{
    if (clus < 2U || tail_off >= vol->bpb.cluster_bytes) {
        return MICROS_VFS_RESULT_OK;
    }
    uint32_t s_start = tail_off / MICROS_FAT32_SECTOR_SIZE;
    uint32_t b_off = tail_off % MICROS_FAT32_SECTOR_SIZE;
    uint64_t c_lba = micros_fat32_cluster_to_lba(&vol->bpb, clus);

    if (b_off != 0U) {
        enum micros_vfs_result r = vf_read_sec(state, io, vol, c_lba + s_start, vfat_sec0);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        vfs_zero_bytes(vfat_sec0 + b_off, MICROS_FAT32_SECTOR_SIZE - b_off);
        r = vf_write_sec(state, io, vol, c_lba + s_start, vfat_sec0);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        ++s_start;
    }
    if (s_start < vol->bpb.sectors_per_cluster) {
        vfs_zero_bytes(vfat_sec0, sizeof(vfat_sec0));
        for (uint32_t s = s_start; s < vol->bpb.sectors_per_cluster; ++s) {
            enum micros_vfs_result r = vf_write_sec(state, io, vol, c_lba + s, vfat_sec0);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
        }
    }
    return MICROS_VFS_RESULT_OK;
}

/* Finds an entry by case-insensitive name (or by exact 8.3 short11 when match_short != NULL). */
static enum micros_vfs_result vf_dir_find(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t dir_clus,
    const char *target_name,
    size_t target_len,
    const uint8_t *match_short11,
    struct vf_dir_match *out
)
{
    uint32_t max_clus = vf_dir_max_clusters(vol);
    uint32_t cur_clus = dir_clus;
    uint32_t slot_idx = 0U;
    bool lfn_active = false;
    uint8_t lfn_expect_seq = 0U;
    uint8_t lfn_cksum = 0U;
    uint32_t lfn_start = 0U;
    size_t lfn_max_len = 0U;
    bool reached_end = false;

    vfs_zero_bytes(out, sizeof(*out));
    for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U; ++ci) {
        uint64_t c_lba = micros_fat32_cluster_to_lba(&vol->bpb, cur_clus);

        for (uint8_t s = 0U; s < vol->bpb.sectors_per_cluster; ++s) {
            enum micros_vfs_result r = vf_read_sec(state, io, vol, c_lba + s, vfat_sec0);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            for (uint32_t e = 0U; e < MICROS_FAT32_SECTOR_SIZE / MICROS_FAT32_DIRENT_SIZE; ++e) {
                const uint8_t *de = vfat_sec0 + e * MICROS_FAT32_DIRENT_SIZE;
                uint32_t cur_slot = slot_idx++;
                uint8_t b0 = de[0U];
                uint8_t attr = de[11U];

                if (b0 == 0x00U) {
                    return MICROS_VFS_RESULT_OK; /* End of directory */
                }
                if (b0 == 0xe5U) {
                    lfn_active = false;
                    continue;
                }
                if ((attr & MICROS_FAT32_ATTR_LONG_NAME_MASK) == MICROS_FAT32_ATTR_LONG_NAME) {
                    uint8_t seq = (uint8_t)(b0 & 0x1fU);
                    bool is_last = (b0 & 0x40U) != 0U;

                    if (seq == 0U || seq > MICROS_FAT32_MAX_LFN_ENTRIES) {
                        lfn_active = false;
                        continue;
                    }
                    if (is_last) {
                        vfs_zero_bytes(vfat_lfn_accum, sizeof(vfat_lfn_accum));
                        lfn_active = true;
                        lfn_expect_seq = seq;
                        lfn_cksum = de[13U];
                        lfn_start = cur_slot;
                        lfn_max_len = 0U;
                    } else if (!lfn_active || seq != lfn_expect_seq || de[13U] != lfn_cksum) {
                        lfn_active = false;
                        continue;
                    }
                    char chunk[MICROS_FAT32_LFN_CHARS_PER_ENTRY];
                    int n = micros_fat32_decode_lfn_entry(de, chunk);

                    if (n < 0 || (!is_last && n != MICROS_FAT32_LFN_CHARS_PER_ENTRY)) {
                        lfn_active = false;
                        continue;
                    }
                    size_t off = (size_t)(seq - 1U) * MICROS_FAT32_LFN_CHARS_PER_ENTRY;
                    if (off + (size_t)n <= 260U) {
                        for (int k = 0; k < n; ++k) {
                            vfat_lfn_accum[off + (size_t)k] = chunk[k];
                        }
                        if (is_last) {
                            lfn_max_len = off + (size_t)n;
                        }
                    }
                    --lfn_expect_seq;
                    continue;
                }
                if ((attr & MICROS_FAT32_ATTR_VOLUME_ID) != 0U) {
                    lfn_active = false;
                    continue;
                }

                bool have_lfn = lfn_active && lfn_expect_seq == 0U
                    && micros_fat32_lfn_checksum(de) == lfn_cksum
                    && lfn_max_len > 0U && lfn_max_len <= MICROS_RAMFS_NAME_MAX;
                uint32_t ent_lfn_start = have_lfn ? lfn_start : cur_slot;
                lfn_active = false;

                bool matched = false;
                if (match_short11 != NULL) {
                    matched = true;
                    for (size_t k = 0U; k < 11U; ++k) {
                        if (de[k] != match_short11[k]) {
                            matched = false;
                            break;
                        }
                    }
                } else if (target_name != NULL) {
                    if (have_lfn) {
                        matched = micros_fat32_name_eq_ci(
                            vfat_lfn_accum, lfn_max_len, target_name, target_len
                        );
                    }
                    if (!matched) {
                        size_t slen = micros_fat32_decode_short_name(
                            de, de[12U], vfat_scan_name, sizeof(vfat_scan_name)
                        );
                        matched = micros_fat32_name_eq_ci(
                            vfat_scan_name, slen, target_name, target_len
                        );
                    }
                }
                if (matched) {
                    uint32_t fc = ((uint32_t)vf_r16(de + 20U) << 16) | (uint32_t)vf_r16(de + 26U);

                    out->found = true;
                    out->entry_index = cur_slot;
                    out->lfn_start_index = ent_lfn_start;
                    out->first_cluster = fc & MICROS_FAT32_CLUSTER_MASK;
                    out->size = vf_r32(de + 28U);
                    out->attr = attr;
                    out->mtime_time = vf_r16(de + 22U);
                    out->mtime_date = vf_r16(de + 24U);
                    vfs_copy_bytes(out->short11, de, 11U);
                    return MICROS_VFS_RESULT_OK;
                }
            }
        }
        uint32_t nxt = 0U;
        enum micros_vfs_result r = vf_fat_get(state, io, vol, cur_clus, &nxt);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN) {
            reached_end = true;
            break;
        }
        if (nxt < 2U || nxt == MICROS_FAT32_CLUSTER_BAD
            || !micros_fat32_cluster_is_valid(&vol->bpb, nxt)) {
            return MICROS_VFS_RESULT_IO;
        }
        cur_clus = nxt;
    }
    return reached_end ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_IO;
}

/* Finds a child directory entry inside parent_clus by its starting cluster (skipping . and ..). */
static enum micros_vfs_result vf_dir_find_by_cluster(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t parent_clus,
    uint32_t target_clus,
    struct vf_dir_match *out
)
{
    uint32_t max_clus = vf_dir_max_clusters(vol);
    uint32_t cur_clus = parent_clus;
    uint32_t slot_idx = 0U;
    bool lfn_active = false;
    uint8_t lfn_expect_seq = 0U;
    uint8_t lfn_cksum = 0U;
    uint32_t lfn_start = 0U;
    size_t lfn_max_len = 0U;
    bool reached_end = false;

    vfs_zero_bytes(out, sizeof(*out));
    for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U; ++ci) {
        uint64_t c_lba = micros_fat32_cluster_to_lba(&vol->bpb, cur_clus);

        for (uint8_t s = 0U; s < vol->bpb.sectors_per_cluster; ++s) {
            enum micros_vfs_result r = vf_read_sec(state, io, vol, c_lba + s, vfat_sec0);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            for (uint32_t e = 0U; e < MICROS_FAT32_SECTOR_SIZE / MICROS_FAT32_DIRENT_SIZE; ++e) {
                const uint8_t *de = vfat_sec0 + e * MICROS_FAT32_DIRENT_SIZE;
                uint32_t cur_slot = slot_idx++;
                uint8_t b0 = de[0U];
                uint8_t attr = de[11U];

                if (b0 == 0x00U) {
                    return MICROS_VFS_RESULT_OK;
                }
                if (b0 == 0xe5U) {
                    lfn_active = false;
                    continue;
                }
                if ((attr & MICROS_FAT32_ATTR_LONG_NAME_MASK) == MICROS_FAT32_ATTR_LONG_NAME) {
                    uint8_t seq = (uint8_t)(b0 & 0x1fU);
                    bool is_last = (b0 & 0x40U) != 0U;

                    if (seq == 0U || seq > MICROS_FAT32_MAX_LFN_ENTRIES) {
                        lfn_active = false;
                        continue;
                    }
                    if (is_last) {
                        lfn_active = true;
                        lfn_expect_seq = seq;
                        lfn_cksum = de[13U];
                        lfn_start = cur_slot;
                        lfn_max_len = 0U;
                    } else if (!lfn_active || seq != lfn_expect_seq || de[13U] != lfn_cksum) {
                        lfn_active = false;
                        continue;
                    }
                    char chunk[MICROS_FAT32_LFN_CHARS_PER_ENTRY];
                    int n = micros_fat32_decode_lfn_entry(de, chunk);
                    if (n < 0 || (!is_last && n != MICROS_FAT32_LFN_CHARS_PER_ENTRY)) {
                        lfn_active = false;
                        continue;
                    }
                    if (is_last) {
                        lfn_max_len = (size_t)(seq - 1U) * MICROS_FAT32_LFN_CHARS_PER_ENTRY + (size_t)n;
                    }
                    --lfn_expect_seq;
                    continue;
                }
                if ((attr & MICROS_FAT32_ATTR_VOLUME_ID) != 0U) {
                    lfn_active = false;
                    continue;
                }
                bool have_lfn = lfn_active && lfn_expect_seq == 0U
                    && micros_fat32_lfn_checksum(de) == lfn_cksum
                    && lfn_max_len > 0U && lfn_max_len <= MICROS_RAMFS_NAME_MAX;
                uint32_t ent_lfn_start = have_lfn ? lfn_start : cur_slot;
                lfn_active = false;

                if ((attr & MICROS_FAT32_ATTR_DIRECTORY) == 0U) {
                    continue;
                }
                size_t slen = micros_fat32_decode_short_name(
                    de, de[12U], vfat_scan_name, sizeof(vfat_scan_name)
                );
                if ((slen == 1U && vfat_scan_name[0] == '.')
                    || (slen == 2U && vfat_scan_name[0] == '.' && vfat_scan_name[1] == '.')) {
                    continue;
                }
                uint32_t fc = (((uint32_t)vf_r16(de + 20U) << 16)
                               | (uint32_t)vf_r16(de + 26U))
                    & MICROS_FAT32_CLUSTER_MASK;
                if (fc == target_clus) {
                    out->found = true;
                    out->entry_index = cur_slot;
                    out->lfn_start_index = ent_lfn_start;
                    out->first_cluster = fc;
                    out->size = vf_r32(de + 28U);
                    out->attr = attr;
                    out->mtime_time = vf_r16(de + 22U);
                    out->mtime_date = vf_r16(de + 24U);
                    vfs_copy_bytes(out->short11, de, 11U);
                    return MICROS_VFS_RESULT_OK;
                }
            }
        }
        uint32_t nxt = 0U;
        enum micros_vfs_result r = vf_fat_get(state, io, vol, cur_clus, &nxt);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN) {
            reached_end = true;
            break;
        }
        if (nxt < 2U || nxt == MICROS_FAT32_CLUSTER_BAD
            || !micros_fat32_cluster_is_valid(&vol->bpb, nxt)) {
            return MICROS_VFS_RESULT_IO;
        }
        cur_clus = nxt;
    }
    return reached_end ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_IO;
}

static enum micros_vfs_result vf_dir_is_empty(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t dir_clus,
    bool *empty_out
)
{
    uint32_t max_clus = vf_dir_max_clusters(vol);
    uint32_t cur_clus = dir_clus;
    bool reached_end = false;

    *empty_out = true;
    for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U; ++ci) {
        uint64_t c_lba = micros_fat32_cluster_to_lba(&vol->bpb, cur_clus);

        for (uint8_t s = 0U; s < vol->bpb.sectors_per_cluster; ++s) {
            enum micros_vfs_result r = vf_read_sec(state, io, vol, c_lba + s, vfat_sec0);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            for (uint32_t e = 0U; e < MICROS_FAT32_SECTOR_SIZE / MICROS_FAT32_DIRENT_SIZE; ++e) {
                const uint8_t *de = vfat_sec0 + e * MICROS_FAT32_DIRENT_SIZE;
                uint8_t b0 = de[0U];
                uint8_t attr = de[11U];

                if (b0 == 0x00U) {
                    return MICROS_VFS_RESULT_OK;
                }
                if (b0 == 0xe5U
                    || (attr & MICROS_FAT32_ATTR_LONG_NAME_MASK) == MICROS_FAT32_ATTR_LONG_NAME
                    || (attr & MICROS_FAT32_ATTR_VOLUME_ID) != 0U) {
                    continue;
                }
                size_t slen = micros_fat32_decode_short_name(
                    de, de[12U], vfat_scan_name, sizeof(vfat_scan_name)
                );
                if ((slen == 1U && vfat_scan_name[0] == '.')
                    || (slen == 2U && vfat_scan_name[0] == '.' && vfat_scan_name[1] == '.')) {
                    continue;
                }
                *empty_out = false;
                return MICROS_VFS_RESULT_OK;
            }
        }
        uint32_t nxt = 0U;
        enum micros_vfs_result r = vf_fat_get(state, io, vol, cur_clus, &nxt);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN) {
            reached_end = true;
            break;
        }
        if (nxt < 2U || nxt == MICROS_FAT32_CLUSTER_BAD
            || !micros_fat32_cluster_is_valid(&vol->bpb, nxt)) {
            return MICROS_VFS_RESULT_IO;
        }
        cur_clus = nxt;
    }
    return reached_end ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_IO;
}

static enum micros_vfs_result vf_dir_mark_deleted(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t dir_clus,
    uint32_t lfn_start,
    uint32_t entry_idx
)
{
    uint8_t ent[MICROS_FAT32_DIRENT_SIZE];

    for (uint32_t idx = lfn_start; idx <= entry_idx; ++idx) {
        bool past = false;
        enum micros_vfs_result r = vf_dir_read_raw_slot(state, io, vol, dir_clus, idx, ent, &past);
        if (r != MICROS_VFS_RESULT_OK || past) {
            return r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO;
        }
        ent[0U] = 0xe5U;
        r = vf_dir_write_raw_slot(state, io, vol, dir_clus, idx, ent);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
    }
    return MICROS_VFS_RESULT_OK;
}

/* Allocates `need` contiguous free/deleted slots in dir_clus (growing the directory by
 * allocating new cluster(s) if needed) and writes the LFN + 8.3 entry array. */
static enum micros_vfs_result vf_dir_insert_entry(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    struct micros_vfs_vfat_vol *vol,
    uint32_t dir_clus,
    const char *name,
    size_t name_len,
    uint8_t attr,
    uint32_t first_cluster,
    uint32_t file_size,
    uint16_t dos_date,
    uint16_t dos_time,
    uint32_t *lfn_start_out,
    uint32_t *entry_idx_out
)
{
    uint8_t short11[11];
    uint32_t lfn_count = 0U;

    if (!micros_fat32_try_exact_83(name, name_len, short11)) {
        lfn_count = (uint32_t)((name_len + MICROS_FAT32_LFN_CHARS_PER_ENTRY - 1U)
                               / MICROS_FAT32_LFN_CHARS_PER_ENTRY);
        if (lfn_count == 0U || lfn_count > MICROS_FAT32_MAX_LFN_ENTRIES) {
            return MICROS_VFS_RESULT_RANGE;
        }
        bool unique = false;
        for (uint32_t tail = 1U; tail <= 99999U; ++tail) {
            struct vf_dir_match dup;

            micros_fat32_make_short_alias(name, name_len, tail, short11);
            enum micros_vfs_result r = vf_dir_find(
                state, io, vol, dir_clus, NULL, 0U, short11, &dup
            );
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            if (!dup.found) {
                unique = true;
                break;
            }
        }
        if (!unique) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
    }

    uint32_t need = lfn_count + 1U;
    uint8_t cksum = micros_fat32_lfn_checksum(short11);

    for (uint32_t i = 0U; i < lfn_count; ++i) {
        uint8_t seq = (uint8_t)(lfn_count - i);
        micros_fat32_encode_lfn_entry(vfat_lfn_entries[i], seq, i == 0U, cksum, name, name_len);
    }
    uint8_t *sde = vfat_lfn_entries[lfn_count];
    vfs_zero_bytes(sde, MICROS_FAT32_DIRENT_SIZE);
    vfs_copy_bytes(sde, short11, 11U);
    sde[11U] = attr;
    sde[12U] = 0U;
    vf_w16(sde + 14U, dos_time);
    vf_w16(sde + 16U, dos_date);
    vf_w16(sde + 18U, dos_date);
    vf_w16(sde + 20U, (uint16_t)(first_cluster >> 16));
    vf_w16(sde + 22U, dos_time);
    vf_w16(sde + 24U, dos_date);
    vf_w16(sde + 26U, (uint16_t)(first_cluster & 0xffffU));
    vf_w32(sde + 28U, file_size);

    /* Find `need` contiguous free (0x00 or 0xE5) slots across directory clusters */
    uint32_t max_clus = vf_dir_max_clusters(vol);
    uint32_t ents_per_clus = vol->bpb.cluster_bytes / MICROS_FAT32_DIRENT_SIZE;
    uint32_t cur_clus = dir_clus;
    uint32_t last_clus = dir_clus;
    uint32_t total_slots = 0U;
    uint32_t run_start = 0U;
    uint32_t run_len = 0U;
    bool found_run = false;
    bool reached_eoc = false;

    for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U; ++ci) {
        uint64_t c_lba = micros_fat32_cluster_to_lba(&vol->bpb, cur_clus);
        last_clus = cur_clus;

        for (uint8_t s = 0U; s < vol->bpb.sectors_per_cluster && !found_run; ++s) {
            enum micros_vfs_result r = vf_read_sec(state, io, vol, c_lba + s, vfat_sec0);
            if (r != MICROS_VFS_RESULT_OK) {
                return r;
            }
            for (uint32_t e = 0U; e < MICROS_FAT32_SECTOR_SIZE / MICROS_FAT32_DIRENT_SIZE; ++e) {
                uint8_t b0 = vfat_sec0[e * MICROS_FAT32_DIRENT_SIZE];
                uint32_t idx = total_slots++;

                if (b0 == 0x00U || b0 == 0xe5U) {
                    if (run_len == 0U) {
                        run_start = idx;
                    }
                    ++run_len;
                    if (run_len >= need) {
                        found_run = true;
                        break;
                    }
                } else {
                    run_len = 0U;
                }
            }
        }
        if (found_run) {
            break;
        }
        uint32_t nxt = 0U;
        enum micros_vfs_result r = vf_fat_get(state, io, vol, cur_clus, &nxt);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN) {
            reached_eoc = true;
            break;
        }
        if (nxt < 2U || nxt == MICROS_FAT32_CLUSTER_BAD
            || !micros_fat32_cluster_is_valid(&vol->bpb, nxt)) {
            return MICROS_VFS_RESULT_IO;
        }
        cur_clus = nxt;
    }
    if (!found_run && !reached_eoc) {
        return MICROS_VFS_RESULT_IO;
    }

    while (!found_run) {
        if ((total_slots / ents_per_clus) >= VFS_VFAT_DIR_MAX_CLUSTERS) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        uint32_t new_clus = 0U;
        enum micros_vfs_result r = vf_alloc_cluster(state, io, vol, last_clus, true, &new_clus);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        if (run_len == 0U) {
            run_start = total_slots;
        }
        total_slots += ents_per_clus;
        run_len += ents_per_clus;
        last_clus = new_clus;
        if (run_len >= need) {
            found_run = true;
        }
    }

    for (uint32_t i = 0U; i < need; ++i) {
        enum micros_vfs_result r = vf_dir_write_raw_slot(
            state, io, vol, dir_clus, run_start + i, vfat_lfn_entries[i]
        );
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
    }
    *lfn_start_out = run_start;
    *entry_idx_out = run_start + lfn_count;
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result vf_sync_node_dirent(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    const struct micros_vfs_vfat_node *node
)
{
    if (node->is_root != 0U || node->unlinked != 0U) {
        return MICROS_VFS_RESULT_OK;
    }
    uint8_t ent[MICROS_FAT32_DIRENT_SIZE];
    bool past = false;
    enum micros_vfs_result r = vf_dir_read_raw_slot(
        state, io, vol, node->dir_cluster, node->dir_entry_index, ent, &past
    );
    if (r != MICROS_VFS_RESULT_OK || past) {
        return r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO;
    }
    ent[11U] = node->attr;
    vf_w16(ent + 20U, (uint16_t)(node->first_cluster >> 16));
    vf_w16(ent + 22U, node->mtime_time);
    vf_w16(ent + 24U, node->mtime_date);
    vf_w16(ent + 26U, (uint16_t)(node->first_cluster & 0xffffU));
    vf_w32(ent + 28U, node->is_dir != 0U ? 0U : node->size);
    return vf_dir_write_raw_slot(state, io, vol, node->dir_cluster, node->dir_entry_index, ent);
}

static bool vf_has_free_node_slot(const struct micros_vfs_vfat_vol *vol)
{
    for (size_t i = 0U; i < MICROS_VFS_VFAT_NODE_CAPACITY; ++i) {
        if (vol->nodes[i].in_use == 0U) {
            return true;
        }
    }
    return false;
}

static bool vf_handle_in_use(const struct micros_vfs_vfat_vol *vol, uint64_t handle)
{
    for (size_t i = 0U; i < MICROS_VFS_VFAT_NODE_CAPACITY; ++i) {
        if (vol->nodes[i].in_use != 0U && vol->nodes[i].node_handle == handle) {
            return true;
        }
    }
    return false;
}

static enum micros_vfs_result vf_register_or_dedup_node(
    struct micros_vfs_vfat_vol *vol,
    uint32_t dir_clus,
    uint32_t entry_idx,
    uint32_t lfn_start,
    uint32_t first_cluster,
    uint32_t size,
    uint8_t attr,
    uint16_t mtime_date,
    uint16_t mtime_time,
    uint16_t *slot_out
)
{
    size_t free_slot = MICROS_VFS_VFAT_NODE_CAPACITY;
    bool is_dir = (attr & MICROS_FAT32_ATTR_DIRECTORY) != 0U;

    for (size_t i = 0U; i < MICROS_VFS_VFAT_NODE_CAPACITY; ++i) {
        struct micros_vfs_vfat_node *n = &vol->nodes[i];

        if (n->in_use == 0U) {
            if (free_slot == MICROS_VFS_VFAT_NODE_CAPACITY) {
                free_slot = i;
            }
            continue;
        }
        if (n->unlinked != 0U) {
            continue;
        }
        bool same = (n->is_root != 0U && is_dir && first_cluster == vol->bpb.root_cluster)
            || (n->is_root == 0U && is_dir && n->is_dir != 0U && first_cluster >= 2U
                && n->first_cluster == first_cluster)
            || (n->is_root == 0U && n->dir_cluster == dir_clus && n->dir_entry_index == entry_idx);
        if (same) {
            if (n->refcount == UINT32_MAX) {
                return MICROS_VFS_RESULT_NO_SPACE;
            }
            ++n->refcount;
            *slot_out = (uint16_t)i;
            return MICROS_VFS_RESULT_OK;
        }
    }
    if (free_slot >= MICROS_VFS_VFAT_NODE_CAPACITY) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    uint64_t handle = vf_compute_handle(vol->mount_id, is_dir, first_cluster, dir_clus, entry_idx);
    while (vf_handle_in_use(vol, handle)) {
        ++vol->generation_counter;
        if (vol->generation_counter == 0U) {
            vol->generation_counter = 1U;
        }
        handle = MICROS_VFS_TMPFS_NODE_TAG
            | ((uint64_t)(vol->mount_id & 0xfU) << 48)
            | (UINT64_C(1) << 52)
            | (uint64_t)vol->generation_counter;
    }

    struct micros_vfs_vfat_node *n = &vol->nodes[free_slot];

    vfs_zero_bytes(n, sizeof(*n));
    n->in_use = 1U;
    n->is_dir = is_dir ? 1U : 0U;
    n->is_root = 0U;
    n->unlinked = 0U;
    n->attr = attr;
    n->node_handle = handle;
    n->refcount = 1U;
    n->first_cluster = first_cluster;
    n->dir_cluster = dir_clus;
    n->dir_entry_index = entry_idx;
    n->lfn_start_index = lfn_start;
    n->size = is_dir ? 0U : size;
    n->mode = vf_attr_to_mode(attr);
    n->mtime_date = mtime_date;
    n->mtime_time = mtime_time;
    *slot_out = (uint16_t)free_slot;
    return MICROS_VFS_RESULT_OK;
}

static void vf_fill_node_resp(
    const struct micros_vfs_vfat_vol *vol,
    uint16_t slot,
    struct micros_vfs_ramfs_response *resp
)
{
    const struct micros_vfs_vfat_node *n = &vol->nodes[slot];

    resp->result = MICROS_RAMFS_RESULT_OK;
    resp->node = n->node_handle;
    resp->mode = n->mode;
    resp->file_size = n->is_dir != 0U ? 0U : n->size;
    resp->position = 0U; /* root:root */
}

static bool vf_find_active_by_dirent(
    struct micros_vfs_vfat_vol *vol,
    uint32_t dir_clus,
    uint32_t entry_idx,
    size_t *slot_out
)
{
    for (size_t i = 0U; i < MICROS_VFS_VFAT_NODE_CAPACITY; ++i) {
        const struct micros_vfs_vfat_node *n = &vol->nodes[i];

        if (n->in_use != 0U && n->is_root == 0U && n->unlinked == 0U
            && n->dir_cluster == dir_clus && n->dir_entry_index == entry_idx) {
            if (slot_out != NULL) {
                *slot_out = i;
            }
            return true;
        }
    }
    return false;
}

/* ---------- Mount / Remount / Unmount / Fsync ---------- */

enum micros_vfs_result vfs_vfat_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t mount_id,
    enum micros_vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
)
{
    uint8_t vslot = MICROS_VFS_VFAT_CAPACITY;

    for (uint8_t i = 0U; i < MICROS_VFS_VFAT_CAPACITY; ++i) {
        if (state->vfat_vols[i].in_use == 0U) {
            vslot = i;
            break;
        }
    }
    if (vslot >= MICROS_VFS_VFAT_CAPACITY) {
        return MICROS_VFS_RESULT_NO_SPACE;
    }
    uint64_t dev_bytes = vfs_blk_dev_size_bytes_ex(state, dev_kind, dev_slot);
    uint64_t dev_secs = dev_bytes / MICROS_FAT32_SECTOR_SIZE;

    if (dev_secs < MICROS_FAT32_MIN_SECTORS) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    enum micros_vfs_result r = vfs_blk_read_sectors(
        state, io, dev_kind, dev_slot, 0U, 1U, vfat_sec0
    );
    if (r != MICROS_VFS_RESULT_OK) {
        return r;
    }
    struct micros_fat32_bpb bpb;

    if (!micros_fat32_parse_bpb(vfat_sec0, dev_secs, &bpb)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }

    struct micros_vfs_vfat_vol *vol = &state->vfat_vols[vslot];
    vfs_zero_bytes(vol, sizeof(*vol));
    vol->in_use = 1U;
    vol->readonly = readonly ? 1U : 0U;
    vol->mount_id = mount_id;
    vol->dev_kind = (uint8_t)dev_kind;
    vol->dev_slot = dev_slot;
    vol->generation_counter = 1U;
    vfs_copy_bytes(&vol->bpb, &bpb, sizeof(vol->bpb));

    /* Count actual free clusters cleanly (authoritative over stale FSInfo) */
    uint32_t free_cnt = 0U;
    uint32_t first_free = 2U;
    bool got_free = false;
    uint32_t total = bpb.data_clusters;
    uint32_t cached_sec = UINT32_MAX;

    for (uint32_t c = 2U; c < total + 2U; ++c) {
        uint32_t sec_off = c / 128U;

        if (sec_off >= bpb.fat_sectors) {
            break;
        }
        if (sec_off != cached_sec) {
            r = vf_read_sec(state, io, vol, (uint64_t)bpb.reserved_sectors + sec_off, vfat_fat_sec);
            if (r != MICROS_VFS_RESULT_OK) {
                vfs_zero_bytes(vol, sizeof(*vol));
                return r;
            }
            cached_sec = sec_off;
        }
        uint32_t v = vf_r32(vfat_fat_sec + (c % 128U) * 4U) & MICROS_FAT32_CLUSTER_MASK;
        if (v == MICROS_FAT32_CLUSTER_FREE) {
            ++free_cnt;
            if (!got_free) {
                first_free = c;
                got_free = true;
            }
        }
    }
    vol->free_clusters = free_cnt;
    vol->next_free_cluster = first_free;

    /* Initialize root directory node at slot 0 */
    struct micros_vfs_vfat_node *root = &vol->nodes[0];
    root->in_use = 1U;
    root->is_dir = 1U;
    root->is_root = 1U;
    root->attr = MICROS_FAT32_ATTR_DIRECTORY;
    root->node_handle = vf_compute_handle(mount_id, true, bpb.root_cluster, 0U, 0U);
    root->refcount = 1U;
    root->first_cluster = bpb.root_cluster;
    root->mode = MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755);
    vf_now_dos(state, &root->mtime_date, &root->mtime_time);

    vfs_blk_dev_set_mounted_ex(state, dev_kind, dev_slot, true);
    *vol_slot_out = vslot;
    *root_node_out = root->node_handle;
    *root_mode_out = root->mode;
    *root_owner_out = 0U;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_vfat_set_readonly(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot,
    bool readonly
)
{
    if (vol_slot >= MICROS_VFS_VFAT_CAPACITY || state->vfat_vols[vol_slot].in_use == 0U) {
        return MICROS_VFS_RESULT_STATE;
    }
    struct micros_vfs_vfat_vol *vol = &state->vfat_vols[vol_slot];

    if ((vol->readonly != 0U) == readonly) {
        return MICROS_VFS_RESULT_OK;
    }
    if (readonly) {
        (void)vf_flush_fsinfo(state, io, vol);
        enum micros_vfs_result r = vfs_blk_sync_dev_ex(
            state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
        );
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
        vol->readonly = 1U;
        return MICROS_VFS_RESULT_OK;
    }
    if (vfs_blk_dev_is_readonly_ex(
            state, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
        )) {
        return MICROS_VFS_RESULT_READ_ONLY;
    }
    vol->readonly = 0U;
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_vfat_unmount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot
)
{
    if (vol_slot >= MICROS_VFS_VFAT_CAPACITY || state->vfat_vols[vol_slot].in_use == 0U) {
        return MICROS_VFS_RESULT_STATE;
    }
    struct micros_vfs_vfat_vol *vol = &state->vfat_vols[vol_slot];

    if (vol->readonly == 0U) {
        (void)vf_flush_fsinfo(state, io, vol);
        (void)vfs_blk_sync_dev_ex(
            state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
        );
    }
    vfs_blk_dev_set_mounted_ex(
        state, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot, false
    );
    vfs_zero_bytes(vol, sizeof(*vol));
    return MICROS_VFS_RESULT_OK;
}

enum micros_vfs_result vfs_vfat_fsync(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node
)
{
    struct micros_vfs_vfat_vol *vol = vf_vol_for_node(state, node);

    if (vol == NULL) {
        return MICROS_VFS_RESULT_NO_DEVICE;
    }
    if (vol->readonly == 0U) {
        enum micros_vfs_result r = vf_flush_fsinfo(state, io, vol);
        if (r != MICROS_VFS_RESULT_OK) {
            return r;
        }
    }
    return vfs_blk_sync_dev_ex(
        state, io, (enum micros_vfs_blk_dev_kind)vol->dev_kind, vol->dev_slot
    );
}

/* ---------- Main VFS Backend Dispatch ---------- */

static enum micros_vfs_result vf_check_descendant(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_vfat_vol *vol,
    uint32_t candidate_clus,
    uint32_t ancestor_clus,
    bool *is_desc_out
)
{
    uint32_t cur = candidate_clus;

    *is_desc_out = false;
    for (uint32_t depth = 0U; depth < 64U; ++depth) {
        if (cur == ancestor_clus) {
            *is_desc_out = true;
            return MICROS_VFS_RESULT_OK;
        }
        if (cur == vol->bpb.root_cluster || cur < 2U) {
            return MICROS_VFS_RESULT_OK;
        }
        struct vf_dir_match dotdot;
        enum micros_vfs_result r = vf_dir_find(state, io, vol, cur, "..", 2U, NULL, &dotdot);
        if (r != MICROS_VFS_RESULT_OK || !dotdot.found) {
            return r;
        }
        cur = dotdot.first_cluster == 0U ? vol->bpb.root_cluster : dotdot.first_cluster;
    }
    return MICROS_VFS_RESULT_IO;
}

enum micros_vfs_backend_status vfs_vfat_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
)
{
    struct micros_vfs_vfat_vol *vol = NULL;
    struct micros_vfs_vfat_node *node = NULL;
    enum micros_vfs_result r;

    vfs_zero_bytes(resp, sizeof(*resp));
    if (state == NULL || req == NULL || resp == NULL) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }

    switch (req->operation) {
    case MICROS_VFS_RAMFS_LOOKUP: {
        uint16_t start_slot = 0U;
        node = vf_resolve_node_slot(state, req->start, &vol, &start_slot);
        if (node == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (node->is_dir == 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *path = (const char *)(req->path != NULL ? req->path : state->client_page);
        size_t plen = req->length;
        if (plen > 0U && path[plen - 1U] == '\0') {
            --plen;
        }
        while (plen > 0U && path[0] == '/') {
            ++path;
            --plen;
        }
        if (plen == 0U || (plen == 1U && path[0] == '.')) {
            if (node->refcount == UINT32_MAX) {
                vf_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
                return MICROS_VFS_BACKEND_OK;
            }
            ++node->refcount;
            vf_fill_node_resp(vol, start_slot, resp);
            return MICROS_VFS_BACKEND_OK;
        }
        /* Walk single or multi-component relative path */
        uint32_t cur_dir_clus = node->first_cluster;
        uint32_t last_parent_clus = cur_dir_clus;
        struct vf_dir_match m;
        bool is_root_res = false;
        bool stayed_on_start = true;
        bool resolved_via_dotdot = false;
        size_t pos = 0U;

        vfs_zero_bytes(&m, sizeof(m));
        while (pos < plen) {
            while (pos < plen && path[pos] == '/') {
                ++pos;
            }
            if (pos >= plen) {
                break;
            }
            size_t cs = pos;
            while (pos < plen && path[pos] != '/') {
                ++pos;
            }
            size_t clen = pos - cs;
            const char *comp = path + cs;

            if (clen == 1U && comp[0] == '.') {
                continue;
            }
            if (clen == 2U && comp[0] == '.' && comp[1] == '.') {
                stayed_on_start = false;
                resolved_via_dotdot = true;
                if (cur_dir_clus == vol->bpb.root_cluster) {
                    is_root_res = true;
                    continue;
                }
                r = vf_dir_find(state, io, vol, cur_dir_clus, "..", 2U, NULL, &m);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (!m.found) {
                    vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
                    return MICROS_VFS_BACKEND_OK;
                }
                cur_dir_clus = m.first_cluster == 0U ? vol->bpb.root_cluster : m.first_cluster;
                is_root_res = (cur_dir_clus == vol->bpb.root_cluster);
                continue;
            }
            stayed_on_start = false;
            resolved_via_dotdot = false;
            last_parent_clus = cur_dir_clus;
            r = vf_dir_find(state, io, vol, cur_dir_clus, comp, clen, NULL, &m);
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!m.found) {
                vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
                return MICROS_VFS_BACKEND_OK;
            }
            is_root_res = false;
            if (pos < plen) {
                if ((m.attr & MICROS_FAT32_ATTR_DIRECTORY) == 0U) {
                    vf_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
                    return MICROS_VFS_BACKEND_OK;
                }
                cur_dir_clus = m.first_cluster == 0U ? vol->bpb.root_cluster : m.first_cluster;
            }
        }
        if (stayed_on_start) {
            if (node->refcount == UINT32_MAX) {
                vf_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
                return MICROS_VFS_BACKEND_OK;
            }
            ++node->refcount;
            vf_fill_node_resp(vol, start_slot, resp);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_root_res) {
            if (vol->nodes[0].refcount == UINT32_MAX) {
                vf_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
                return MICROS_VFS_BACKEND_OK;
            }
            ++vol->nodes[0].refcount;
            vf_fill_node_resp(vol, 0U, resp);
            return MICROS_VFS_BACKEND_OK;
        }
        if (resolved_via_dotdot) {
            /* Match any active directory node for cur_dir_clus first, else locate its
             * canonical dirent in its grandparent directory so st_ino/unveil/SETATTR stay exact. */
            for (size_t i = 0U; i < MICROS_VFS_VFAT_NODE_CAPACITY; ++i) {
                struct micros_vfs_vfat_node *cn = &vol->nodes[i];
                if (cn->in_use != 0U && cn->unlinked == 0U && cn->is_dir != 0U
                    && cn->first_cluster == cur_dir_clus) {
                    if (cn->refcount == UINT32_MAX) {
                        vf_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    ++cn->refcount;
                    vf_fill_node_resp(vol, (uint16_t)i, resp);
                    return MICROS_VFS_BACKEND_OK;
                }
            }
            struct vf_dir_match dd;
            r = vf_dir_find(state, io, vol, cur_dir_clus, "..", 2U, NULL, &dd);
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!dd.found) {
                vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
                return MICROS_VFS_BACKEND_OK;
            }
            uint32_t gp_clus = dd.first_cluster == 0U ? vol->bpb.root_cluster : dd.first_cluster;
            r = vf_dir_find_by_cluster(state, io, vol, gp_clus, cur_dir_clus, &m);
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!m.found) {
                vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
                return MICROS_VFS_BACKEND_OK;
            }
            last_parent_clus = gp_clus;
        }
        uint16_t out_slot = 0U;
        r = vf_register_or_dedup_node(
            vol, last_parent_clus, m.entry_index, m.lfn_start_index,
            m.first_cluster, m.size, m.attr, m.mtime_date, m.mtime_time, &out_slot
        );
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        vf_fill_node_resp(vol, out_slot, resp);
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_CREATE:
    case MICROS_VFS_RAMFS_MKDIR: {
        bool is_dir = req->operation == MICROS_VFS_RAMFS_MKDIR;
        node = vf_resolve_node(state, req->node, &vol);
        if (node == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (node->is_dir == 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (node->unlinked != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *name = (const char *)(req->path != NULL ? req->path : state->client_page);
        size_t nlen = req->length;
        if (nlen > 0U && name[nlen - 1U] == '\0') {
            --nlen;
        }
        if (!micros_fat32_name_is_valid(name, nlen)) {
            vf_fail(resp, MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        struct vf_dir_match existing;
        r = vf_dir_find(state, io, vol, node->first_cluster, name, nlen, NULL, &existing);
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (existing.found) {
            vf_fail(resp, MICROS_VFS_RESULT_EXISTS);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!is_dir && !vf_has_free_node_slot(vol)) {
            vf_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
            return MICROS_VFS_BACKEND_OK;
        }

        uint16_t ddate = 0U;
        uint16_t dtime = 0U;
        vf_now_dos(state, &ddate, &dtime);

        uint32_t new_clus = 0U;
        uint8_t attr = is_dir
            ? MICROS_FAT32_ATTR_DIRECTORY
            : (uint8_t)(MICROS_FAT32_ATTR_ARCHIVE
                        | ((req->mode & UINT32_C(0222)) == 0U ? MICROS_FAT32_ATTR_READ_ONLY : 0U));

        if (is_dir) {
            r = vf_alloc_cluster(state, io, vol, 0U, true, &new_clus);
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            /* Write "." and ".." into new directory cluster */
            uint8_t dot[MICROS_FAT32_DIRENT_SIZE];
            vfs_zero_bytes(dot, sizeof(dot));
            for (size_t i = 0U; i < 11U; ++i) {
                dot[i] = (uint8_t)' ';
            }
            dot[0U] = (uint8_t)'.';
            dot[11U] = MICROS_FAT32_ATTR_DIRECTORY;
            vf_w16(dot + 14U, dtime);
            vf_w16(dot + 16U, ddate);
            vf_w16(dot + 18U, ddate);
            vf_w16(dot + 20U, (uint16_t)(new_clus >> 16));
            vf_w16(dot + 22U, dtime);
            vf_w16(dot + 24U, ddate);
            vf_w16(dot + 26U, (uint16_t)(new_clus & 0xffffU));
            r = vf_dir_write_raw_slot(state, io, vol, new_clus, 0U, dot);
            if (r == MICROS_VFS_RESULT_OK) {
                uint32_t parent_ref = node->is_root != 0U ? 0U : node->first_cluster;
                dot[1U] = (uint8_t)'.';
                vf_w16(dot + 20U, (uint16_t)(parent_ref >> 16));
                vf_w16(dot + 26U, (uint16_t)(parent_ref & 0xffffU));
                r = vf_dir_write_raw_slot(state, io, vol, new_clus, 1U, dot);
            }
            if (r != MICROS_VFS_RESULT_OK) {
                (void)vf_free_chain(state, io, vol, new_clus);
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
        }

        uint32_t lfn_start = 0U;
        uint32_t ent_idx = 0U;
        r = vf_dir_insert_entry(
            state, io, vol, node->first_cluster, name, nlen, attr,
            new_clus, 0U, ddate, dtime, &lfn_start, &ent_idx
        );
        if (r != MICROS_VFS_RESULT_OK) {
            if (new_clus >= 2U) {
                (void)vf_free_chain(state, io, vol, new_clus);
            }
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_dir) {
            resp->result = MICROS_RAMFS_RESULT_OK;
            return MICROS_VFS_BACKEND_OK;
        }
        uint16_t out_slot = 0U;
        r = vf_register_or_dedup_node(
            vol, node->first_cluster, ent_idx, lfn_start,
            new_clus, 0U, attr, ddate, dtime, &out_slot
        );
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        vf_fill_node_resp(vol, out_slot, resp);
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_READ:
    case MICROS_VFS_RAMFS_WRITE: {
        bool is_write = req->operation == MICROS_VFS_RAMFS_WRITE;
        uint8_t *buf = req->direct_buf != NULL ? req->direct_buf : state->backend_page;

        node = vf_resolve_node(state, req->node, &vol);
        if (node == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (node->is_dir != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (req->count > MICROS_VFS_TRANSFER_MAX) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        if (is_write) {
            if (vol->readonly != 0U) {
                vf_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
                return MICROS_VFS_BACKEND_OK;
            }
            if (req->file_offset > VFS_VFAT_FILE_SIZE_MAX
                || req->count > VFS_VFAT_FILE_SIZE_MAX - req->file_offset) {
                vf_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
                return MICROS_VFS_BACKEND_OK;
            }
            uint64_t end_off = req->file_offset + req->count;
            uint32_t orig_size = node->size;
            uint32_t orig_first = node->first_cluster;
            uint32_t cbytes = vol->bpb.cluster_bytes;
            uint32_t need_clus = end_off == 0U ? 0U : (uint32_t)((end_off + cbytes - 1U) / cbytes);

            /* Grow cluster chain up to need_clus, zeroing any newly allocated clusters */
            uint32_t cur_cnt = 0U;
            uint32_t last_clus = 0U;
            if (node->first_cluster >= 2U) {
                uint32_t c = node->first_cluster;
                bool reached_eoc = false;

                while (cur_cnt < vol->bpb.data_clusters) {
                    last_clus = c;
                    ++cur_cnt;
                    uint32_t nxt = 0U;
                    r = vf_fat_get(state, io, vol, c, &nxt);
                    if (r != MICROS_VFS_RESULT_OK) {
                        vf_fail(resp, r);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN) {
                        reached_eoc = true;
                        break;
                    }
                    if (nxt < 2U || nxt == MICROS_FAT32_CLUSTER_BAD
                        || !micros_fat32_cluster_is_valid(&vol->bpb, nxt)) {
                        vf_fail(resp, MICROS_VFS_RESULT_IO);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    c = nxt;
                }
                if (!reached_eoc) {
                    vf_fail(resp, MICROS_VFS_RESULT_IO);
                    return MICROS_VFS_BACKEND_OK;
                }
            }
            uint32_t added_head_prev = last_clus;
            uint32_t first_added = 0U;
            while (cur_cnt < need_clus) {
                uint32_t nc = 0U;
                r = vf_alloc_cluster(state, io, vol, last_clus, true, &nc);
                if (r != MICROS_VFS_RESULT_OK) {
                    if (first_added >= 2U) {
                        if (added_head_prev >= 2U) {
                            (void)vf_fat_set(state, io, vol, added_head_prev, MICROS_FAT32_CLUSTER_EOC);
                        }
                        (void)vf_free_chain(state, io, vol, first_added);
                    }
                    node->first_cluster = orig_first;
                    node->size = orig_size;
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (node->first_cluster < 2U) {
                    node->first_cluster = nc;
                }
                if (first_added == 0U) {
                    first_added = nc;
                }
                last_clus = nc;
                ++cur_cnt;
            }
            /* Zero any intra-cluster gap after old EOF on sparse writes */
            if (req->file_offset > orig_size && orig_size > 0U
                && (orig_size % cbytes) != 0U && orig_first >= 2U) {
                uint32_t old_last_idx = (orig_size - 1U) / cbytes;
                uint32_t old_last_clus = 0U;
                r = vf_chain_nth(state, io, vol, node->first_cluster, old_last_idx, &old_last_clus, NULL);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                r = vf_zero_cluster_tail(state, io, vol, old_last_clus, orig_size % cbytes);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
            }

            size_t done = 0U;
            while (done < req->count) {
                uint64_t pos = req->file_offset + done;
                uint32_t cidx = (uint32_t)(pos / cbytes);
                uint32_t coff = (uint32_t)(pos % cbytes);
                uint32_t sec_in_c = coff / MICROS_FAT32_SECTOR_SIZE;
                uint32_t off_in_s = coff % MICROS_FAT32_SECTOR_SIZE;
                size_t chunk = MICROS_FAT32_SECTOR_SIZE - off_in_s;

                if (chunk > req->count - done) {
                    chunk = req->count - done;
                }
                uint32_t clus = 0U;
                r = vf_chain_nth(state, io, vol, node->first_cluster, cidx, &clus, NULL);
                if (r != MICROS_VFS_RESULT_OK || clus < 2U) {
                    vf_fail(resp, r != MICROS_VFS_RESULT_OK ? r : MICROS_VFS_RESULT_IO);
                    return MICROS_VFS_BACKEND_OK;
                }
                uint64_t lba = micros_fat32_cluster_to_lba(&vol->bpb, clus) + sec_in_c;
                if (off_in_s != 0U || chunk != MICROS_FAT32_SECTOR_SIZE) {
                    r = vf_read_sec(state, io, vol, lba, vfat_sec0);
                    if (r != MICROS_VFS_RESULT_OK) {
                        vf_fail(resp, r);
                        return MICROS_VFS_BACKEND_OK;
                    }
                }
                vfs_copy_bytes(vfat_sec0 + off_in_s, buf + done, chunk);
                r = vf_write_sec(state, io, vol, lba, vfat_sec0);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                done += chunk;
            }
            if (end_off > node->size) {
                node->size = (uint32_t)end_off;
            }
            vf_now_dos(state, &node->mtime_date, &node->mtime_time);
            r = vf_sync_node_dirent(state, io, vol, node);
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            resp->result = MICROS_RAMFS_RESULT_OK;
            resp->count = (uint32_t)done;
            resp->file_size = node->size;
            resp->position = req->file_offset + done;
            return MICROS_VFS_BACKEND_OK;
        }

        /* READ */
        uint64_t avail = req->file_offset < node->size ? (node->size - req->file_offset) : 0U;
        size_t want = avail < req->count ? (size_t)avail : (size_t)req->count;
        uint32_t cbytes = vol->bpb.cluster_bytes;
        size_t done = 0U;

        while (done < want) {
            uint64_t pos = req->file_offset + done;
            uint32_t cidx = (uint32_t)(pos / cbytes);
            uint32_t coff = (uint32_t)(pos % cbytes);
            uint32_t sec_in_c = coff / MICROS_FAT32_SECTOR_SIZE;
            uint32_t off_in_s = coff % MICROS_FAT32_SECTOR_SIZE;
            size_t chunk = MICROS_FAT32_SECTOR_SIZE - off_in_s;

            if (chunk > want - done) {
                chunk = want - done;
            }
            uint32_t clus = 0U;
            r = vf_chain_nth(state, io, vol, node->first_cluster, cidx, &clus, NULL);
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (clus < 2U) {
                vfs_zero_bytes(buf + done, chunk);
            } else {
                uint64_t lba = micros_fat32_cluster_to_lba(&vol->bpb, clus) + sec_in_c;
                r = vf_read_sec(state, io, vol, lba, vfat_sec0);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                vfs_copy_bytes(buf + done, vfat_sec0 + off_in_s, chunk);
            }
            done += chunk;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)done;
        resp->file_size = node->size;
        resp->position = req->file_offset + done;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_GETDENTS: {
        uint8_t *out = req->direct_buf != NULL ? req->direct_buf : state->backend_page;
        size_t rec_size = MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
        uint64_t dir_end = vfs_node_directory_end(state, req->node);

        node = vf_resolve_node(state, req->node, &vol);
        if (node == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (node->is_dir == 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }

        uint64_t target_idx = req->cursor;
        uint64_t cur_idx = 0U;
        size_t written = 0U;
        bool reached_eof = true;

        /* Synthesize "." and ".." for root directory (which omits them on FAT32) */
        if (node->is_root != 0U) {
            const char *dots[2] = {".", ".."};
            for (uint32_t di = 0U; di < 2U; ++di) {
                if (cur_idx >= target_idx) {
                    if (written + rec_size > req->count) {
                        reached_eof = false;
                        break;
                    }
                    uint8_t *rec = out + written;
                    size_t dlen = di + 1U;
                    vfs_zero_bytes(rec, rec_size);
                    vf_w64(rec + 0U, node->node_handle);
                    vf_w32(rec + 8U, node->mode);
                    vf_w32(rec + 12U, (uint32_t)dlen);
                    vfs_copy_bytes(rec + 16U, dots[di], dlen);
                    written += rec_size;
                }
                ++cur_idx;
            }
        }

        if (reached_eof) {
            uint32_t cur_clus = node->first_cluster;
            uint32_t max_clus = vf_dir_max_clusters(vol);
            bool lfn_active = false;
            uint8_t lfn_expect_seq = 0U;
            uint8_t lfn_cksum = 0U;
            size_t lfn_max_len = 0U;
            uint32_t raw_slot = 0U;
            bool chain_terminated = false;

            for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U; ++ci) {
                uint64_t c_lba = micros_fat32_cluster_to_lba(&vol->bpb, cur_clus);
                bool hit_end = false;

                for (uint8_t s = 0U; s < vol->bpb.sectors_per_cluster && !hit_end; ++s) {
                    r = vf_read_sec(state, io, vol, c_lba + s, vfat_sec0);
                    if (r != MICROS_VFS_RESULT_OK) {
                        vf_fail(resp, r);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    for (uint32_t e = 0U; e < MICROS_FAT32_SECTOR_SIZE / MICROS_FAT32_DIRENT_SIZE; ++e) {
                        const uint8_t *de = vfat_sec0 + e * MICROS_FAT32_DIRENT_SIZE;
                        uint8_t b0 = de[0U];
                        uint8_t attr = de[11U];
                        ++raw_slot;

                        if (b0 == 0x00U) {
                            hit_end = true;
                            break;
                        }
                        if (b0 == 0xe5U) {
                            lfn_active = false;
                            continue;
                        }
                        if ((attr & MICROS_FAT32_ATTR_LONG_NAME_MASK) == MICROS_FAT32_ATTR_LONG_NAME) {
                            uint8_t seq = (uint8_t)(b0 & 0x1fU);
                            bool is_last = (b0 & 0x40U) != 0U;

                            if (seq == 0U || seq > MICROS_FAT32_MAX_LFN_ENTRIES) {
                                lfn_active = false;
                                continue;
                            }
                            if (is_last) {
                                vfs_zero_bytes(vfat_lfn_accum, sizeof(vfat_lfn_accum));
                                lfn_active = true;
                                lfn_expect_seq = seq;
                                lfn_cksum = de[13U];
                                lfn_max_len = 0U;
                            } else if (!lfn_active || seq != lfn_expect_seq || de[13U] != lfn_cksum) {
                                lfn_active = false;
                                continue;
                            }
                            char chunk[MICROS_FAT32_LFN_CHARS_PER_ENTRY];
                            int n = micros_fat32_decode_lfn_entry(de, chunk);
                            if (n < 0 || (!is_last && n != MICROS_FAT32_LFN_CHARS_PER_ENTRY)) {
                                lfn_active = false;
                                continue;
                            }
                            size_t off = (size_t)(seq - 1U) * MICROS_FAT32_LFN_CHARS_PER_ENTRY;
                            if (off + (size_t)n <= 260U) {
                                for (int k = 0; k < n; ++k) {
                                    vfat_lfn_accum[off + (size_t)k] = chunk[k];
                                }
                                if (is_last) {
                                    lfn_max_len = off + (size_t)n;
                                }
                            }
                            --lfn_expect_seq;
                            continue;
                        }
                        if ((attr & MICROS_FAT32_ATTR_VOLUME_ID) != 0U) {
                            lfn_active = false;
                            continue;
                        }
                        bool have_lfn = lfn_active && lfn_expect_seq == 0U
                            && micros_fat32_lfn_checksum(de) == lfn_cksum
                            && lfn_max_len > 0U && lfn_max_len <= MICROS_RAMFS_NAME_MAX;
                        lfn_active = false;

                        const char *ename = NULL;
                        size_t elen = 0U;
                        if (have_lfn) {
                            ename = vfat_lfn_accum;
                            elen = lfn_max_len;
                        } else {
                            elen = micros_fat32_decode_short_name(
                                de, de[12U], vfat_scan_name, sizeof(vfat_scan_name)
                            );
                            ename = vfat_scan_name;
                        }
                        if (elen == 0U || elen > MICROS_RAMFS_NAME_MAX) {
                            continue;
                        }
                        if (cur_idx < target_idx) {
                            ++cur_idx;
                            continue;
                        }
                        if (written + rec_size > req->count) {
                            reached_eof = false;
                            hit_end = true;
                            break;
                        }
                        uint32_t fc = (((uint32_t)vf_r16(de + 20U) << 16)
                                       | (uint32_t)vf_r16(de + 26U))
                            & MICROS_FAT32_CLUSTER_MASK;
                        bool ent_is_dir = (attr & MICROS_FAT32_ATTR_DIRECTORY) != 0U;
                        uint32_t dir_fc = fc != 0U ? fc : vol->bpb.root_cluster;
                        uint64_t dh = vf_compute_handle(
                            vol->mount_id, ent_is_dir, dir_fc, node->first_cluster, raw_slot - 1U
                        );
                        uint8_t *rec = out + written;

                        vfs_zero_bytes(rec, rec_size);
                        vf_w64(rec + 0U, dh);
                        vf_w32(rec + 8U, vf_attr_to_mode(attr));
                        vf_w32(rec + 12U, (uint32_t)elen);
                        vfs_copy_bytes(rec + 16U, ename, elen);
                        written += rec_size;
                        ++cur_idx;
                    }
                }
                if (hit_end || !reached_eof) {
                    chain_terminated = true;
                    break;
                }
                uint32_t nxt = 0U;
                r = vf_fat_get(state, io, vol, cur_clus, &nxt);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN) {
                    chain_terminated = true;
                    break;
                }
                if (nxt < 2U || nxt == MICROS_FAT32_CLUSTER_BAD
                    || !micros_fat32_cluster_is_valid(&vol->bpb, nxt)) {
                    vf_fail(resp, MICROS_VFS_RESULT_IO);
                    return MICROS_VFS_BACKEND_OK;
                }
                cur_clus = nxt;
            }
            if (!chain_terminated) {
                vf_fail(resp, MICROS_VFS_RESULT_IO);
                return MICROS_VFS_BACKEND_OK;
            }
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->count = (uint32_t)written;
        resp->position = reached_eof ? dir_end : cur_idx;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_PUTNODE: {
        node = vf_resolve_node(state, req->node, &vol);
        if (node != NULL) {
            if (node->is_root != 0U) {
                if (node->refcount > req->count + 1U) {
                    node->refcount -= req->count;
                } else {
                    node->refcount = 1U;
                }
            } else if (node->refcount > req->count) {
                node->refcount -= req->count;
            } else {
                uint32_t fc = node->first_cluster;
                bool free_data = (node->unlinked != 0U && fc >= 2U && vol->readonly == 0U);

                vfs_zero_bytes(node, sizeof(*node));
                if (free_data) {
                    (void)vf_free_chain(state, io, vol, fc);
                }
            }
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR: {
        bool is_rmdir = req->operation == MICROS_VFS_RAMFS_RMDIR;

        node = vf_resolve_node(state, req->node, &vol);
        if (node == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (node->is_dir == 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *name = (const char *)(req->path != NULL ? req->path : state->client_page);
        size_t nlen = req->length;
        if (nlen > 0U && name[nlen - 1U] == '\0') {
            --nlen;
        }
        struct vf_dir_match m;
        r = vf_dir_find(state, io, vol, node->first_cluster, name, nlen, NULL, &m);
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!m.found) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        bool target_is_dir = (m.attr & MICROS_FAT32_ATTR_DIRECTORY) != 0U;
        if (is_rmdir && !target_is_dir) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!is_rmdir && target_is_dir) {
            vf_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (is_rmdir) {
            bool empty = false;
            r = vf_dir_is_empty(state, io, vol, m.first_cluster, &empty);
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!empty) {
                vf_fail(resp, MICROS_VFS_RESULT_NOT_EMPTY);
                return MICROS_VFS_BACKEND_OK;
            }
        }
        r = vf_dir_mark_deleted(
            state, io, vol, node->first_cluster, m.lfn_start_index, m.entry_index
        );
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        size_t active_slot = 0U;
        if (vf_find_active_by_dirent(vol, node->first_cluster, m.entry_index, &active_slot)) {
            vol->nodes[active_slot].unlinked = 1U;
        } else if (m.first_cluster >= 2U) {
            (void)vf_free_chain(state, io, vol, m.first_cluster);
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_RENAME: {
        struct micros_vfs_vfat_vol *vol2 = NULL;
        struct micros_vfs_vfat_node *old_p = vf_resolve_node(state, req->start, &vol);
        struct micros_vfs_vfat_node *new_p = vf_resolve_node(state, req->root, &vol2);

        if (old_p == NULL || new_p == NULL || vol != vol2) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (old_p->is_dir == 0U || new_p->is_dir == 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (old_p->unlinked != 0U || new_p->unlinked != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        const uint8_t *rbuf = req->path != NULL ? req->path : state->client_page;
        if (req->length < 2U || req->count < 2U) {
            vf_fail(resp, MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        const char *old_name = (const char *)rbuf;
        size_t old_len = (size_t)(req->length - 1U);
        const char *new_name = (const char *)(rbuf + req->length);
        size_t new_len = (size_t)(req->count - 1U);
        if (!micros_fat32_name_is_valid(new_name, new_len)) {
            vf_fail(resp, MICROS_VFS_RESULT_MALFORMED);
            return MICROS_VFS_BACKEND_OK;
        }
        struct vf_dir_match src;
        r = vf_dir_find(state, io, vol, old_p->first_cluster, old_name, old_len, NULL, &src);
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (!src.found) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        bool src_is_dir = (src.attr & MICROS_FAT32_ATTR_DIRECTORY) != 0U;
        if (src_is_dir && new_p->first_cluster != old_p->first_cluster) {
            bool is_desc = false;
            r = vf_check_descendant(
                state, io, vol, new_p->first_cluster, src.first_cluster, &is_desc
            );
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            if (is_desc) {
                vf_fail(resp, MICROS_VFS_RESULT_MALFORMED);
                return MICROS_VFS_BACKEND_OK;
            }
        }

        struct vf_dir_match dst;
        r = vf_dir_find(state, io, vol, new_p->first_cluster, new_name, new_len, NULL, &dst);
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        bool same_entry = dst.found
            && old_p->first_cluster == new_p->first_cluster
            && dst.entry_index == src.entry_index;

        if (dst.found && !same_entry) {
            bool dst_is_dir = (dst.attr & MICROS_FAT32_ATTR_DIRECTORY) != 0U;
            if (src_is_dir && !dst_is_dir) {
                vf_fail(resp, MICROS_VFS_RESULT_NOT_DIRECTORY);
                return MICROS_VFS_BACKEND_OK;
            }
            if (!src_is_dir && dst_is_dir) {
                vf_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
                return MICROS_VFS_BACKEND_OK;
            }
            if (dst_is_dir) {
                bool empty = false;
                r = vf_dir_is_empty(state, io, vol, dst.first_cluster, &empty);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (!empty) {
                    vf_fail(resp, MICROS_VFS_RESULT_NOT_EMPTY);
                    return MICROS_VFS_BACKEND_OK;
                }
            }
            r = vf_dir_mark_deleted(
                state, io, vol, new_p->first_cluster, dst.lfn_start_index, dst.entry_index
            );
            if (r != MICROS_VFS_RESULT_OK) {
                vf_fail(resp, r);
                return MICROS_VFS_BACKEND_OK;
            }
            size_t dst_active = 0U;
            if (vf_find_active_by_dirent(vol, new_p->first_cluster, dst.entry_index, &dst_active)) {
                vol->nodes[dst_active].unlinked = 1U;
            } else if (dst.first_cluster >= 2U) {
                (void)vf_free_chain(state, io, vol, dst.first_cluster);
            }
        }

        if (same_entry && old_len == new_len) {
            bool identical = true;
            for (size_t k = 0U; k < old_len; ++k) {
                if (old_name[k] != new_name[k]) {
                    identical = false;
                    break;
                }
            }
            if (identical) {
                resp->result = MICROS_RAMFS_RESULT_OK;
                return MICROS_VFS_BACKEND_OK;
            }
        }

        /* Always insert the new entry before deleting src so ENOSPC never loses src. */
        size_t src_active = 0U;
        bool had_src_active = vf_find_active_by_dirent(
            vol, old_p->first_cluster, src.entry_index, &src_active
        );
        uint32_t new_lfn_start = 0U;
        uint32_t new_ent_idx = 0U;
        r = vf_dir_insert_entry(
            state, io, vol, new_p->first_cluster, new_name, new_len, src.attr,
            src.first_cluster, src_is_dir ? 0U : src.size,
            src.mtime_date, src.mtime_time, &new_lfn_start, &new_ent_idx
        );
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        r = vf_dir_mark_deleted(
            state, io, vol, old_p->first_cluster, src.lfn_start_index, src.entry_index
        );
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        if (had_src_active) {
            vol->nodes[src_active].dir_cluster = new_p->first_cluster;
            vol->nodes[src_active].dir_entry_index = new_ent_idx;
            vol->nodes[src_active].lfn_start_index = new_lfn_start;
        }
        if (src_is_dir && new_p->first_cluster != old_p->first_cluster && src.first_cluster >= 2U) {
            uint8_t dd[MICROS_FAT32_DIRENT_SIZE];
            bool past = false;
            if (vf_dir_read_raw_slot(state, io, vol, src.first_cluster, 1U, dd, &past)
                    == MICROS_VFS_RESULT_OK
                && !past && dd[0] == (uint8_t)'.' && dd[1] == (uint8_t)'.') {
                uint32_t pref = new_p->is_root != 0U ? 0U : new_p->first_cluster;
                vf_w16(dd + 20U, (uint16_t)(pref >> 16));
                vf_w16(dd + 26U, (uint16_t)(pref & 0xffffU));
                (void)vf_dir_write_raw_slot(state, io, vol, src.first_cluster, 1U, dd);
            }
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_TRUNCATE: {
        node = vf_resolve_node(state, req->node, &vol);
        if (node == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (node->is_dir != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_IS_DIRECTORY);
            return MICROS_VFS_BACKEND_OK;
        }
        uint64_t new_size = req->file_offset;
        if (new_size > VFS_VFAT_FILE_SIZE_MAX) {
            vf_fail(resp, MICROS_VFS_RESULT_NO_SPACE);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t cbytes = vol->bpb.cluster_bytes;
        uint32_t keep = new_size == 0U ? 0U : (uint32_t)((new_size + cbytes - 1U) / cbytes);

        if (new_size < node->size) {
            if (keep == 0U) {
                if (node->first_cluster >= 2U) {
                    r = vf_free_chain(state, io, vol, node->first_cluster);
                    if (r != MICROS_VFS_RESULT_OK) {
                        vf_fail(resp, r);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    node->first_cluster = 0U;
                }
            } else {
                uint32_t last_keep = 0U;
                r = vf_chain_nth(state, io, vol, node->first_cluster, keep - 1U, &last_keep, NULL);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (last_keep >= 2U) {
                    uint32_t tail = 0U;
                    r = vf_fat_get(state, io, vol, last_keep, &tail);
                    if (r != MICROS_VFS_RESULT_OK) {
                        vf_fail(resp, r);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    r = vf_fat_set(state, io, vol, last_keep, MICROS_FAT32_CLUSTER_EOC);
                    if (r != MICROS_VFS_RESULT_OK) {
                        vf_fail(resp, r);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    if (tail >= 2U && tail < MICROS_FAT32_CLUSTER_EOC_MIN) {
                        (void)vf_free_chain(state, io, vol, tail);
                    }
                    if ((new_size % cbytes) != 0U) {
                        r = vf_zero_cluster_tail(
                            state, io, vol, last_keep, (uint32_t)(new_size % cbytes)
                        );
                        if (r != MICROS_VFS_RESULT_OK) {
                            vf_fail(resp, r);
                            return MICROS_VFS_BACKEND_OK;
                        }
                    }
                }
            }
        } else if (new_size > node->size) {
            /* Zero-extend via cluster growth with circular-chain EIO and ENOSPC rollback */
            uint32_t orig_first = node->first_cluster;
            uint32_t cur_cnt = 0U;
            uint32_t last_c = 0U;
            if (node->first_cluster >= 2U) {
                uint32_t c = node->first_cluster;
                bool reached_eoc = false;

                while (cur_cnt < vol->bpb.data_clusters) {
                    last_c = c;
                    ++cur_cnt;
                    uint32_t nxt = 0U;
                    r = vf_fat_get(state, io, vol, c, &nxt);
                    if (r != MICROS_VFS_RESULT_OK) {
                        vf_fail(resp, r);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    if (nxt >= MICROS_FAT32_CLUSTER_EOC_MIN) {
                        reached_eoc = true;
                        break;
                    }
                    if (nxt < 2U || nxt == MICROS_FAT32_CLUSTER_BAD
                        || !micros_fat32_cluster_is_valid(&vol->bpb, nxt)) {
                        vf_fail(resp, MICROS_VFS_RESULT_IO);
                        return MICROS_VFS_BACKEND_OK;
                    }
                    c = nxt;
                }
                if (!reached_eoc) {
                    vf_fail(resp, MICROS_VFS_RESULT_IO);
                    return MICROS_VFS_BACKEND_OK;
                }
            }
            /* Zero trailing bytes in previous last partial cluster */
            if (node->size > 0U && (node->size % cbytes) != 0U && last_c >= 2U) {
                r = vf_zero_cluster_tail(state, io, vol, last_c, node->size % cbytes);
                if (r != MICROS_VFS_RESULT_OK) {
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
            }
            uint32_t added_head_prev = last_c;
            uint32_t first_added = 0U;
            while (cur_cnt < keep) {
                uint32_t nc = 0U;
                r = vf_alloc_cluster(state, io, vol, last_c, true, &nc);
                if (r != MICROS_VFS_RESULT_OK) {
                    if (first_added >= 2U) {
                        if (added_head_prev >= 2U) {
                            (void)vf_fat_set(
                                state, io, vol, added_head_prev, MICROS_FAT32_CLUSTER_EOC
                            );
                        }
                        (void)vf_free_chain(state, io, vol, first_added);
                    }
                    node->first_cluster = orig_first;
                    vf_fail(resp, r);
                    return MICROS_VFS_BACKEND_OK;
                }
                if (node->first_cluster < 2U) {
                    node->first_cluster = nc;
                }
                if (first_added == 0U) {
                    first_added = nc;
                }
                last_c = nc;
                ++cur_cnt;
            }
        }
        node->size = (uint32_t)new_size;
        vf_now_dos(state, &node->mtime_date, &node->mtime_time);
        r = vf_sync_node_dirent(state, io, vol, node);
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->file_size = node->size;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_SETATTR: {
        node = vf_resolve_node(state, req->node, &vol);
        if (node == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        if (vol->readonly != 0U) {
            vf_fail(resp, MICROS_VFS_RESULT_READ_ONLY);
            return MICROS_VFS_BACKEND_OK;
        }
        if (((req->attr_mask & MICROS_RAMFS_SETATTR_UID) != 0U && req->uid != 0U)
            || ((req->attr_mask & MICROS_RAMFS_SETATTR_GID) != 0U && req->gid != 0U)) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_SUPPORTED);
            return MICROS_VFS_BACKEND_OK;
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0U && node->is_dir == 0U) {
            if ((req->mode & UINT32_C(0222)) == 0U) {
                node->attr |= MICROS_FAT32_ATTR_READ_ONLY;
            } else {
                node->attr &= (uint8_t)~MICROS_FAT32_ATTR_READ_ONLY;
            }
            node->mode = vf_attr_to_mode(node->attr);
        }
        if ((req->attr_mask & MICROS_RAMFS_SETATTR_MTIME) != 0U) {
            micros_fat32_unix_to_dos(
                (int64_t)(req->mtime_ns / UINT64_C(1000000000)),
                &node->mtime_date, &node->mtime_time
            );
        }
        r = vf_sync_node_dirent(state, io, vol, node);
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
            return MICROS_VFS_BACKEND_OK;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->mode = node->mode;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_FSYNC: {
        r = vfs_vfat_fsync(state, io, req->node);
        if (r != MICROS_VFS_RESULT_OK) {
            vf_fail(resp, r);
        } else {
            resp->result = MICROS_RAMFS_RESULT_OK;
        }
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_STAT_META: {
        node = vf_resolve_node(state, req->node, &vol);
        if (node == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NOT_FOUND);
            return MICROS_VFS_BACKEND_OK;
        }
        uint64_t mtime_ns = (uint64_t)micros_fat32_dos_to_unix(node->mtime_date, node->mtime_time)
            * UINT64_C(1000000000);

        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->node = mtime_ns;
        resp->file_size = mtime_ns;
        resp->position = mtime_ns;
        resp->count = node->is_dir != 0U ? 2U : 1U;
        resp->mode = node->mode;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_STATVFS: {
        vol = vf_vol_for_node(state, req->node);
        if (vol == NULL) {
            vf_fail(resp, MICROS_VFS_RESULT_NO_DEVICE);
            return MICROS_VFS_BACKEND_OK;
        }
        uint32_t bfree = vol->free_clusters;
        if (bfree > vol->bpb.data_clusters) {
            bfree = vol->bpb.data_clusters;
        }
        resp->result = MICROS_RAMFS_RESULT_OK;
        resp->mode = vol->bpb.cluster_bytes;
        resp->count = MICROS_VFS_NAME_MAX;
        resp->node = ((uint64_t)vol->bpb.data_clusters << 32) | (uint64_t)bfree;
        resp->file_size = ((uint64_t)vol->bpb.data_clusters << 32) | (uint64_t)bfree;
        resp->position = (uint64_t)bfree;
        return MICROS_VFS_BACKEND_OK;
    }

    case MICROS_VFS_RAMFS_SYMLINK:
    case MICROS_VFS_RAMFS_READLINK:
    case MICROS_VFS_RAMFS_LINK:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK:
        vf_fail(resp, MICROS_VFS_RESULT_NOT_SUPPORTED);
        return MICROS_VFS_BACKEND_OK;

    case MICROS_VFS_RAMFS_MOUNT:
    case MICROS_VFS_RAMFS_UNMOUNT:
    default:
        return MICROS_VFS_BACKEND_INVARIANT;
    }
}
