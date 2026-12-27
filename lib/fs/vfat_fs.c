#include "lib/fs/vfat_fs.h"

#include "micros/ramfs.h"

enum {
    VFAT_FS_FILE_SIZE_MAX = 64U * 1024U * 1024U,
    VFAT_FS_DIR_MAX_ENTRIES = 65536U, /* Microsoft FAT32 spec limit (< 0x7ffff 19-bit nid field) */
};

#define VFAT_NODE_FILE_BIT (UINT64_C(1) << 47)

static void vf_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void vf_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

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

static size_t vf_strnlen(const char *s, size_t cap)
{
    size_t n = 0U;

    while (n < cap && s[n] != '\0') {
        ++n;
    }
    return n;
}

static bool vf_name_eq_exact(const char *a, size_t alen, const char *b, size_t blen)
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

static uint64_t vf_make_dir_nid(uint32_t first_cluster)
{
    return (uint64_t)(first_cluster & FAT32_CLUSTER_MASK);
}

static uint64_t vf_make_file_nid(uint32_t dir_cluster, uint32_t entry_index)
{
    return VFAT_NODE_FILE_BIT
        | ((uint64_t)(dir_cluster & FAT32_CLUSTER_MASK) << 19)
        | (uint64_t)(entry_index & UINT32_C(0x7ffff));
}

static bool vf_nid_is_file(uint64_t nid)
{
    return (nid & VFAT_NODE_FILE_BIT) != 0U;
}

static uint32_t vf_attr_to_mode(uint8_t attr)
{
    if ((attr & FAT32_ATTR_DIRECTORY) != 0U) {
        return RAMFS_MODE_DIRECTORY | UINT32_C(0755);
    }
    if ((attr & FAT32_ATTR_READ_ONLY) != 0U) {
        return RAMFS_MODE_REGULAR | UINT32_C(0444);
    }
    return RAMFS_MODE_REGULAR | UINT32_C(0644);
}

static uint32_t vf_dir_max_clusters(const struct vfat_fs_state *fs)
{
    uint32_t ents_per_clus = fs->bpb.cluster_bytes / FAT32_DIRENT_SIZE;
    uint32_t cap = VFAT_FS_DIR_MAX_CLUSTERS;
    uint32_t by_ents = ents_per_clus != 0U ? (VFAT_FS_DIR_MAX_ENTRIES / ents_per_clus) : 1U;

    if (by_ents == 0U) {
        by_ents = 1U;
    }
    if (by_ents < cap) {
        cap = by_ents;
    }
    return fs->bpb.data_clusters < cap ? fs->bpb.data_clusters : cap;
}

/* ---------- Sector & FAT Table Helpers ---------- */

static int32_t vf_read_sec(
    const struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint64_t lba,
    uint8_t out[FAT32_SECTOR_SIZE]
)
{
    if (lba >= fs->bpb.total_sectors || io == NULL || io->read_bytes == NULL) {
        return USERFS_ERR_IO;
    }
    return io->read_bytes(io->ctx, lba * (uint64_t)FAT32_SECTOR_SIZE, out, FAT32_SECTOR_SIZE)
        ? USERFS_OK : USERFS_ERR_IO;
}

static int32_t vf_write_sec(
    const struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint64_t lba,
    const uint8_t in[FAT32_SECTOR_SIZE]
)
{
    if (fs->readonly) {
        return USERFS_ERR_ROFS;
    }
    if (lba >= fs->bpb.total_sectors || io == NULL || io->write_bytes == NULL) {
        return USERFS_ERR_IO;
    }
    return io->write_bytes(io->ctx, lba * (uint64_t)FAT32_SECTOR_SIZE, in, FAT32_SECTOR_SIZE)
        ? USERFS_OK : USERFS_ERR_IO;
}

static int32_t vf_fat_get(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t clus,
    uint32_t *val_out
)
{
    uint32_t sec_off;
    uint32_t ent_off;
    int32_t r;

    if (!fat32_cluster_is_valid(&fs->bpb, clus)) {
        return USERFS_ERR_IO;
    }
    sec_off = clus / 128U;
    ent_off = (clus % 128U) * 4U;
    if (sec_off >= fs->bpb.fat_sectors) {
        return USERFS_ERR_IO;
    }
    r = vf_read_sec(fs, io, (uint64_t)fs->bpb.reserved_sectors + sec_off, fs->fat_sec);
    if (r != USERFS_OK) {
        return r;
    }
    *val_out = vf_r32(fs->fat_sec + ent_off) & FAT32_CLUSTER_MASK;
    return USERFS_OK;
}

static int32_t vf_fat_set(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t clus,
    uint32_t new_val
)
{
    uint32_t sec_off;
    uint32_t ent_off;
    uint64_t base0;
    uint32_t old_raw;
    uint32_t patched;
    int32_t r;

    if (!fat32_cluster_is_valid(&fs->bpb, clus)) {
        return USERFS_ERR_IO;
    }
    sec_off = clus / 128U;
    ent_off = (clus % 128U) * 4U;
    if (sec_off >= fs->bpb.fat_sectors) {
        return USERFS_ERR_IO;
    }
    base0 = (uint64_t)fs->bpb.reserved_sectors + sec_off;
    r = vf_read_sec(fs, io, base0, fs->fat_sec);
    if (r != USERFS_OK) {
        return r;
    }
    old_raw = vf_r32(fs->fat_sec + ent_off);
    patched = (old_raw & ~FAT32_CLUSTER_MASK) | (new_val & FAT32_CLUSTER_MASK);
    vf_w32(fs->fat_sec + ent_off, patched);
    for (uint8_t f = 0U; f < fs->bpb.num_fats; ++f) {
        uint64_t lba = (uint64_t)fs->bpb.reserved_sectors
            + (uint64_t)f * fs->bpb.fat_sectors + sec_off;

        r = vf_write_sec(fs, io, lba, fs->fat_sec);
        if (r != USERFS_OK) {
            return r;
        }
    }
    return USERFS_OK;
}

static int32_t vf_zero_cluster(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t clus
)
{
    uint64_t base = fat32_cluster_to_lba(&fs->bpb, clus);

    vf_zero(fs->sec0, sizeof(fs->sec0));
    for (uint8_t s = 0U; s < fs->bpb.sectors_per_cluster; ++s) {
        int32_t r = vf_write_sec(fs, io, base + s, fs->sec0);
        if (r != USERFS_OK) {
            return r;
        }
    }
    return USERFS_OK;
}

static int32_t vf_zero_cluster_tail(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t clus,
    uint32_t tail_off
)
{
    uint32_t s_start;
    uint32_t b_off;
    uint64_t c_lba;

    if (clus < 2U || tail_off >= fs->bpb.cluster_bytes) {
        return USERFS_OK;
    }
    s_start = tail_off / FAT32_SECTOR_SIZE;
    b_off = tail_off % FAT32_SECTOR_SIZE;
    c_lba = fat32_cluster_to_lba(&fs->bpb, clus);
    if (b_off != 0U) {
        int32_t r = vf_read_sec(fs, io, c_lba + s_start, fs->sec0);
        if (r != USERFS_OK) {
            return r;
        }
        vf_zero(fs->sec0 + b_off, FAT32_SECTOR_SIZE - b_off);
        r = vf_write_sec(fs, io, c_lba + s_start, fs->sec0);
        if (r != USERFS_OK) {
            return r;
        }
        ++s_start;
    }
    if (s_start < fs->bpb.sectors_per_cluster) {
        vf_zero(fs->sec0, sizeof(fs->sec0));
        for (uint32_t s = s_start; s < fs->bpb.sectors_per_cluster; ++s) {
            int32_t r = vf_write_sec(fs, io, c_lba + s, fs->sec0);
            if (r != USERFS_OK) {
                return r;
            }
        }
    }
    return USERFS_OK;
}

static int32_t vf_alloc_cluster(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t prev_clus,
    bool zero_data,
    uint32_t *out_clus
)
{
    uint32_t total = fs->bpb.data_clusters;
    uint32_t start = fs->next_free_cluster;
    uint32_t found = 0U;
    uint32_t cached_sec = UINT32_MAX;
    int32_t r;

    if (start < 2U || start >= total + 2U) {
        start = 2U;
    }
    for (uint32_t step = 0U; step < total; ++step) {
        uint32_t c = 2U + ((start - 2U + step) % total);
        uint32_t sec_off = c / 128U;
        uint32_t val;

        if (sec_off >= fs->bpb.fat_sectors) {
            continue;
        }
        if (sec_off != cached_sec) {
            r = vf_read_sec(fs, io, (uint64_t)fs->bpb.reserved_sectors + sec_off, fs->fat_sec);
            if (r != USERFS_OK) {
                return r;
            }
            cached_sec = sec_off;
        }
        val = vf_r32(fs->fat_sec + (c % 128U) * 4U) & FAT32_CLUSTER_MASK;
        if (val == FAT32_CLUSTER_FREE) {
            found = c;
            break;
        }
    }
    if (found == 0U) {
        return USERFS_ERR_NOSPC;
    }
    r = vf_fat_set(fs, io, found, FAT32_CLUSTER_EOC);
    if (r != USERFS_OK) {
        return r;
    }
    if (zero_data) {
        r = vf_zero_cluster(fs, io, found);
        if (r != USERFS_OK) {
            (void)vf_fat_set(fs, io, found, FAT32_CLUSTER_FREE);
            return r;
        }
    }
    if (prev_clus >= 2U) {
        r = vf_fat_set(fs, io, prev_clus, found);
        if (r != USERFS_OK) {
            (void)vf_fat_set(fs, io, found, FAT32_CLUSTER_FREE);
            return r;
        }
    }
    if (fs->free_clusters > 0U) {
        --fs->free_clusters;
    }
    fs->next_free_cluster = (found + 1U < total + 2U) ? (found + 1U) : 2U;
    *out_clus = found;
    return USERFS_OK;
}

static int32_t vf_free_chain(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t start_clus
)
{
    uint32_t cur = start_clus;
    uint32_t limit = fs->bpb.data_clusters + 1U;

    for (uint32_t hops = 0U; hops < limit && cur >= 2U; ++hops) {
        uint32_t nxt = 0U;
        int32_t r;

        if (!fat32_cluster_is_valid(&fs->bpb, cur)) {
            return USERFS_ERR_IO;
        }
        r = vf_fat_get(fs, io, cur, &nxt);
        if (r != USERFS_OK) {
            return r;
        }
        r = vf_fat_set(fs, io, cur, FAT32_CLUSTER_FREE);
        if (r != USERFS_OK) {
            return r;
        }
        if (fs->free_clusters < fs->bpb.data_clusters) {
            ++fs->free_clusters;
        }
        if (cur < fs->next_free_cluster) {
            fs->next_free_cluster = cur;
        }
        if (nxt >= FAT32_CLUSTER_EOC_MIN || nxt == FAT32_CLUSTER_FREE) {
            return USERFS_OK;
        }
        if (nxt == FAT32_CLUSTER_BAD) {
            return USERFS_ERR_IO;
        }
        cur = nxt;
    }
    return cur >= 2U ? USERFS_ERR_IO : USERFS_OK;
}

static int32_t vf_chain_nth(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t start_clus,
    uint32_t index,
    uint32_t *clus_out,
    uint32_t *last_out
)
{
    uint32_t cur = start_clus;
    uint32_t limit = fs->bpb.data_clusters + 1U;

    if (cur < 2U) {
        if (clus_out != NULL) {
            *clus_out = 0U;
        }
        if (last_out != NULL) {
            *last_out = 0U;
        }
        return USERFS_OK;
    }
    for (uint32_t i = 0U; i < index; ++i) {
        uint32_t nxt = 0U;
        int32_t r;

        if (i >= limit || !fat32_cluster_is_valid(&fs->bpb, cur)) {
            return USERFS_ERR_IO;
        }
        r = vf_fat_get(fs, io, cur, &nxt);
        if (r != USERFS_OK) {
            return r;
        }
        if (nxt >= FAT32_CLUSTER_EOC_MIN) {
            if (clus_out != NULL) {
                *clus_out = 0U;
            }
            if (last_out != NULL) {
                *last_out = cur;
            }
            return USERFS_OK;
        }
        if (nxt < 2U || nxt == FAT32_CLUSTER_BAD || !fat32_cluster_is_valid(&fs->bpb, nxt)) {
            return USERFS_ERR_IO;
        }
        cur = nxt;
    }
    if (clus_out != NULL) {
        *clus_out = cur;
    }
    if (last_out != NULL) {
        *last_out = cur;
    }
    return USERFS_OK;
}

static int32_t vf_flush_fsinfo(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io
)
{
    if (fs->readonly || fs->bpb.fsinfo_sector == 0U) {
        return USERFS_OK;
    }
    fat32_build_fsinfo(fs->sec0, fs->free_clusters, fs->next_free_cluster);
    return vf_write_sec(fs, io, fs->bpb.fsinfo_sector, fs->sec0);
}

static void vf_default_dos_time(int64_t hint_sec, uint16_t *date_out, uint16_t *time_out)
{
    int64_t sec = hint_sec >= INT64_C(315532800) ? hint_sec : INT64_C(1767225600);

    fat32_unix_to_dos(sec, date_out, time_out);
}

/* ---------- Directory Entry Operations ---------- */

static int32_t vf_dir_read_raw_slot(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t dir_clus,
    uint32_t slot_idx,
    uint8_t out_entry[FAT32_DIRENT_SIZE],
    bool *past_end_out
)
{
    uint32_t ents_per_clus = fs->bpb.cluster_bytes / FAT32_DIRENT_SIZE;
    uint32_t clus_idx = slot_idx / ents_per_clus;
    uint32_t in_clus = slot_idx % ents_per_clus;
    uint32_t clus = 0U;
    uint32_t sec_in_clus;
    uint32_t off_in_sec;
    uint64_t lba;
    int32_t r;

    r = vf_chain_nth(fs, io, dir_clus, clus_idx, &clus, NULL);
    if (r != USERFS_OK) {
        return r;
    }
    if (clus == 0U) {
        *past_end_out = true;
        return USERFS_OK;
    }
    sec_in_clus = (in_clus * FAT32_DIRENT_SIZE) / FAT32_SECTOR_SIZE;
    off_in_sec = (in_clus * FAT32_DIRENT_SIZE) % FAT32_SECTOR_SIZE;
    lba = fat32_cluster_to_lba(&fs->bpb, clus) + sec_in_clus;
    r = vf_read_sec(fs, io, lba, fs->sec1);
    if (r != USERFS_OK) {
        return r;
    }
    vf_copy(out_entry, fs->sec1 + off_in_sec, FAT32_DIRENT_SIZE);
    *past_end_out = false;
    return USERFS_OK;
}

static int32_t vf_dir_write_raw_slot(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t dir_clus,
    uint32_t slot_idx,
    const uint8_t in_entry[FAT32_DIRENT_SIZE]
)
{
    uint32_t ents_per_clus = fs->bpb.cluster_bytes / FAT32_DIRENT_SIZE;
    uint32_t clus_idx = slot_idx / ents_per_clus;
    uint32_t in_clus = slot_idx % ents_per_clus;
    uint32_t clus = 0U;
    uint32_t sec_in_clus;
    uint32_t off_in_sec;
    uint64_t lba;
    int32_t r;

    r = vf_chain_nth(fs, io, dir_clus, clus_idx, &clus, NULL);
    if (r != USERFS_OK || clus == 0U) {
        return r != USERFS_OK ? r : USERFS_ERR_IO;
    }
    sec_in_clus = (in_clus * FAT32_DIRENT_SIZE) / FAT32_SECTOR_SIZE;
    off_in_sec = (in_clus * FAT32_DIRENT_SIZE) % FAT32_SECTOR_SIZE;
    lba = fat32_cluster_to_lba(&fs->bpb, clus) + sec_in_clus;
    r = vf_read_sec(fs, io, lba, fs->sec1);
    if (r != USERFS_OK) {
        return r;
    }
    vf_copy(fs->sec1 + off_in_sec, in_entry, FAT32_DIRENT_SIZE);
    return vf_write_sec(fs, io, lba, fs->sec1);
}

struct vf_dir_match {
    bool found;
    uint32_t dir_cluster;
    uint32_t entry_index;
    uint32_t lfn_start_index;
    uint32_t first_cluster;
    uint32_t size;
    uint8_t attr;
    uint16_t mtime_date;
    uint16_t mtime_time;
    uint8_t short11[11];
};

static int32_t vf_dir_find(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t dir_clus,
    const char *target_name,
    size_t target_len,
    const uint8_t *match_short11,
    struct vf_dir_match *out
)
{
    uint32_t max_clus = vf_dir_max_clusters(fs);
    uint32_t cur_clus = dir_clus;
    uint32_t slot_idx = 0U;
    bool lfn_active = false;
    uint8_t lfn_expect_seq = 0U;
    uint8_t lfn_cksum = 0U;
    uint32_t lfn_start = 0U;
    size_t lfn_max_len = 0U;
    bool reached_end = false;

    vf_zero(out, sizeof(*out));
    for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U; ++ci) {
        uint64_t c_lba = fat32_cluster_to_lba(&fs->bpb, cur_clus);
        uint32_t nxt = 0U;
        int32_t r;

        for (uint8_t s = 0U; s < fs->bpb.sectors_per_cluster; ++s) {
            r = vf_read_sec(fs, io, c_lba + s, fs->sec0);
            if (r != USERFS_OK) {
                return r;
            }
            for (uint32_t e = 0U; e < FAT32_SECTOR_SIZE / FAT32_DIRENT_SIZE; ++e) {
                const uint8_t *de = fs->sec0 + e * FAT32_DIRENT_SIZE;
                uint32_t cur_slot = slot_idx++;
                uint8_t b0 = de[0U];
                uint8_t attr = de[11U];
                bool have_lfn;
                uint32_t ent_lfn_start;
                bool matched = false;

                if (b0 == 0x00U) {
                    return USERFS_OK;
                }
                if (b0 == 0xe5U) {
                    lfn_active = false;
                    continue;
                }
                if ((attr & FAT32_ATTR_LONG_NAME_MASK) == FAT32_ATTR_LONG_NAME) {
                    uint8_t seq = (uint8_t)(b0 & 0x1fU);
                    bool is_last = (b0 & 0x40U) != 0U;
                    char chunk[FAT32_LFN_CHARS_PER_ENTRY];
                    int n;
                    size_t off;

                    if (seq == 0U || seq > FAT32_MAX_LFN_ENTRIES) {
                        lfn_active = false;
                        continue;
                    }
                    if (is_last) {
                        vf_zero(fs->lfn_accum, sizeof(fs->lfn_accum));
                        lfn_active = true;
                        lfn_expect_seq = seq;
                        lfn_cksum = de[13U];
                        lfn_start = cur_slot;
                        lfn_max_len = 0U;
                    } else if (!lfn_active || seq != lfn_expect_seq || de[13U] != lfn_cksum) {
                        lfn_active = false;
                        continue;
                    }
                    n = fat32_decode_lfn_entry(de, chunk);
                    if (n < 0 || (!is_last && n != FAT32_LFN_CHARS_PER_ENTRY)) {
                        lfn_active = false;
                        continue;
                    }
                    off = (size_t)(seq - 1U) * FAT32_LFN_CHARS_PER_ENTRY;
                    if (off + (size_t)n <= 260U) {
                        for (int k = 0; k < n; ++k) {
                            fs->lfn_accum[off + (size_t)k] = chunk[k];
                        }
                        if (is_last) {
                            lfn_max_len = off + (size_t)n;
                        }
                    }
                    --lfn_expect_seq;
                    continue;
                }
                if ((attr & FAT32_ATTR_VOLUME_ID) != 0U) {
                    lfn_active = false;
                    continue;
                }

                have_lfn = lfn_active && lfn_expect_seq == 0U
                    && fat32_lfn_checksum(de) == lfn_cksum
                    && lfn_max_len > 0U && lfn_max_len <= VFAT_FS_NAME_MAX;
                ent_lfn_start = have_lfn ? lfn_start : cur_slot;
                lfn_active = false;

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
                        matched = fat32_name_eq_ci(
                            fs->lfn_accum, lfn_max_len, target_name, target_len
                        );
                    }
                    if (!matched) {
                        size_t slen = fat32_decode_short_name(
                            de, de[12U], fs->scan_name, sizeof(fs->scan_name)
                        );
                        matched = fat32_name_eq_ci(
                            fs->scan_name, slen, target_name, target_len
                        );
                    }
                }
                if (matched) {
                    uint32_t fc = ((uint32_t)vf_r16(de + 20U) << 16) | (uint32_t)vf_r16(de + 26U);

                    out->found = true;
                    out->dir_cluster = dir_clus;
                    out->entry_index = cur_slot;
                    out->lfn_start_index = ent_lfn_start;
                    out->first_cluster = fc & FAT32_CLUSTER_MASK;
                    out->size = vf_r32(de + 28U);
                    out->attr = attr;
                    out->mtime_time = vf_r16(de + 22U);
                    out->mtime_date = vf_r16(de + 24U);
                    vf_copy(out->short11, de, 11U);
                    return USERFS_OK;
                }
            }
        }
        r = vf_fat_get(fs, io, cur_clus, &nxt);
        if (r != USERFS_OK) {
            return r;
        }
        if (nxt >= FAT32_CLUSTER_EOC_MIN) {
            reached_end = true;
            break;
        }
        if (nxt < 2U || nxt == FAT32_CLUSTER_BAD || !fat32_cluster_is_valid(&fs->bpb, nxt)) {
            return USERFS_ERR_IO;
        }
        cur_clus = nxt;
    }
    return reached_end ? USERFS_OK : USERFS_ERR_IO;
}

static int32_t vf_dir_is_empty(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t dir_clus,
    bool *empty_out
)
{
    uint32_t max_clus = vf_dir_max_clusters(fs);
    uint32_t cur_clus = dir_clus;
    bool reached_end = false;

    *empty_out = true;
    for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U; ++ci) {
        uint64_t c_lba = fat32_cluster_to_lba(&fs->bpb, cur_clus);
        uint32_t nxt = 0U;
        int32_t r;

        for (uint8_t s = 0U; s < fs->bpb.sectors_per_cluster; ++s) {
            r = vf_read_sec(fs, io, c_lba + s, fs->sec0);
            if (r != USERFS_OK) {
                return r;
            }
            for (uint32_t e = 0U; e < FAT32_SECTOR_SIZE / FAT32_DIRENT_SIZE; ++e) {
                const uint8_t *de = fs->sec0 + e * FAT32_DIRENT_SIZE;
                uint8_t b0 = de[0U];
                uint8_t attr = de[11U];
                size_t slen;

                if (b0 == 0x00U) {
                    return USERFS_OK;
                }
                if (b0 == 0xe5U
                    || (attr & FAT32_ATTR_LONG_NAME_MASK) == FAT32_ATTR_LONG_NAME
                    || (attr & FAT32_ATTR_VOLUME_ID) != 0U) {
                    continue;
                }
                slen = fat32_decode_short_name(
                    de, de[12U], fs->scan_name, sizeof(fs->scan_name)
                );
                if ((slen == 1U && fs->scan_name[0] == '.')
                    || (slen == 2U && fs->scan_name[0] == '.' && fs->scan_name[1] == '.')) {
                    continue;
                }
                *empty_out = false;
                return USERFS_OK;
            }
        }
        r = vf_fat_get(fs, io, cur_clus, &nxt);
        if (r != USERFS_OK) {
            return r;
        }
        if (nxt >= FAT32_CLUSTER_EOC_MIN) {
            reached_end = true;
            break;
        }
        if (nxt < 2U || nxt == FAT32_CLUSTER_BAD || !fat32_cluster_is_valid(&fs->bpb, nxt)) {
            return USERFS_ERR_IO;
        }
        cur_clus = nxt;
    }
    return reached_end ? USERFS_OK : USERFS_ERR_IO;
}

static int32_t vf_dir_mark_deleted(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t dir_clus,
    uint32_t lfn_start,
    uint32_t entry_idx
)
{
    uint8_t ent[FAT32_DIRENT_SIZE];

    for (uint32_t idx = lfn_start; idx <= entry_idx; ++idx) {
        bool past = false;
        int32_t r = vf_dir_read_raw_slot(fs, io, dir_clus, idx, ent, &past);

        if (r != USERFS_OK || past) {
            return r != USERFS_OK ? r : USERFS_ERR_IO;
        }
        ent[0U] = 0xe5U;
        r = vf_dir_write_raw_slot(fs, io, dir_clus, idx, ent);
        if (r != USERFS_OK) {
            return r;
        }
    }
    return USERFS_OK;
}

static int32_t vf_dir_insert_entry(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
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
    uint32_t need;
    uint8_t cksum;
    uint8_t *sde;
    uint32_t max_clus = vf_dir_max_clusters(fs);
    uint32_t ents_per_clus = fs->bpb.cluster_bytes / FAT32_DIRENT_SIZE;
    uint32_t cur_clus = dir_clus;
    uint32_t last_clus = dir_clus;
    uint32_t total_slots = 0U;
    uint32_t run_start = 0U;
    uint32_t run_len = 0U;
    bool found_run = false;
    bool reached_eoc = false;

    if (!fat32_try_exact_83(name, name_len, short11)) {
        bool unique = false;

        lfn_count = (uint32_t)((name_len + FAT32_LFN_CHARS_PER_ENTRY - 1U)
                               / FAT32_LFN_CHARS_PER_ENTRY);
        if (lfn_count == 0U || lfn_count > FAT32_MAX_LFN_ENTRIES) {
            return USERFS_ERR_RANGE;
        }
        for (uint32_t tail = 1U; tail <= 99999U; ++tail) {
            struct vf_dir_match dup;
            int32_t r;

            fat32_make_short_alias(name, name_len, tail, short11);
            r = vf_dir_find(fs, io, dir_clus, NULL, 0U, short11, &dup);
            if (r != USERFS_OK) {
                return r;
            }
            if (!dup.found) {
                unique = true;
                break;
            }
        }
        if (!unique) {
            return USERFS_ERR_NOSPC;
        }
    }

    need = lfn_count + 1U;
    cksum = fat32_lfn_checksum(short11);
    for (uint32_t i = 0U; i < lfn_count; ++i) {
        uint8_t seq = (uint8_t)(lfn_count - i);
        fat32_encode_lfn_entry(fs->lfn_entries[i], seq, i == 0U, cksum, name, name_len);
    }
    sde = fs->lfn_entries[lfn_count];
    vf_zero(sde, FAT32_DIRENT_SIZE);
    vf_copy(sde, short11, 11U);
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

    for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U; ++ci) {
        uint64_t c_lba = fat32_cluster_to_lba(&fs->bpb, cur_clus);
        uint32_t nxt = 0U;
        int32_t r;

        last_clus = cur_clus;
        for (uint8_t s = 0U; s < fs->bpb.sectors_per_cluster && !found_run; ++s) {
            r = vf_read_sec(fs, io, c_lba + s, fs->sec0);
            if (r != USERFS_OK) {
                return r;
            }
            for (uint32_t e = 0U; e < FAT32_SECTOR_SIZE / FAT32_DIRENT_SIZE; ++e) {
                uint8_t b0 = fs->sec0[e * FAT32_DIRENT_SIZE];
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
        r = vf_fat_get(fs, io, cur_clus, &nxt);
        if (r != USERFS_OK) {
            return r;
        }
        if (nxt >= FAT32_CLUSTER_EOC_MIN) {
            reached_eoc = true;
            break;
        }
        if (nxt < 2U || nxt == FAT32_CLUSTER_BAD || !fat32_cluster_is_valid(&fs->bpb, nxt)) {
            return USERFS_ERR_IO;
        }
        cur_clus = nxt;
    }
    if (!found_run && !reached_eoc) {
        return USERFS_ERR_IO;
    }

    while (!found_run) {
        uint32_t new_clus = 0U;
        int32_t r;

        if ((total_slots / ents_per_clus) >= max_clus
            || total_slots + ents_per_clus > VFAT_FS_DIR_MAX_ENTRIES) {
            return USERFS_ERR_NOSPC;
        }
        r = vf_alloc_cluster(fs, io, last_clus, true, &new_clus);
        if (r != USERFS_OK) {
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
        int32_t r = vf_dir_write_raw_slot(fs, io, dir_clus, run_start + i, fs->lfn_entries[i]);
        if (r != USERFS_OK) {
            return r;
        }
    }
    if (lfn_start_out != NULL) {
        *lfn_start_out = run_start;
    }
    if (entry_idx_out != NULL) {
        *entry_idx_out = run_start + lfn_count;
    }
    return USERFS_OK;
}

/* ---------- Path Resolution ---------- */

static int32_t vf_resolve_path(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    const char *path,
    bool *is_root_out,
    struct vf_dir_match *match_out
)
{
    uint32_t cur_dir = fs->bpb.root_cluster;
    size_t pos = 0U;
    size_t plen = vf_strnlen(path, USERFS_PATH_MAX);
    struct vf_dir_match last;
    bool have_last = false;

    vf_zero(&last, sizeof(last));
    if (plen == 0U || path[0] != '/') {
        return USERFS_ERR_INVAL;
    }
    while (pos < plen) {
        size_t start;
        size_t clen;
        int32_t r;

        while (pos < plen && path[pos] == '/') {
            ++pos;
        }
        if (pos >= plen) {
            break;
        }
        start = pos;
        while (pos < plen && path[pos] != '/') {
            ++pos;
        }
        clen = pos - start;
        if (have_last && (last.attr & FAT32_ATTR_DIRECTORY) == 0U) {
            return USERFS_ERR_NOTDIR;
        }
        if (clen == 1U && path[start] == '.') {
            continue;
        }
        if (clen == 2U && path[start] == '.' && path[start + 1U] == '.') {
            if (cur_dir != fs->bpb.root_cluster) {
                uint8_t de[FAT32_DIRENT_SIZE];
                bool past = false;

                r = vf_dir_read_raw_slot(fs, io, cur_dir, 1U, de, &past);
                if (r != USERFS_OK || past) {
                    return r != USERFS_OK ? r : USERFS_ERR_IO;
                }
                {
                    uint32_t pclus = (((uint32_t)vf_r16(de + 20U) << 16)
                                      | (uint32_t)vf_r16(de + 26U))
                        & FAT32_CLUSTER_MASK;
                    if (pclus != 0U && !fat32_cluster_is_valid(&fs->bpb, pclus)) {
                        return USERFS_ERR_IO;
                    }
                    cur_dir = pclus >= 2U ? pclus : fs->bpb.root_cluster;
                }
            }
            have_last = false;
            continue;
        }
        r = vf_dir_find(fs, io, cur_dir, path + start, clen, NULL, &last);
        if (r != USERFS_OK) {
            return r;
        }
        if (!last.found) {
            return USERFS_ERR_NOENT;
        }
        have_last = true;
        if ((last.attr & FAT32_ATTR_DIRECTORY) != 0U) {
            cur_dir = last.first_cluster >= 2U ? last.first_cluster : fs->bpb.root_cluster;
        }
    }
    if (!have_last) {
        *is_root_out = (cur_dir == fs->bpb.root_cluster);
        vf_zero(match_out, sizeof(*match_out));
        match_out->found = true;
        match_out->first_cluster = cur_dir;
        match_out->attr = FAT32_ATTR_DIRECTORY;
        return USERFS_OK;
    }
    *is_root_out = false;
    vf_copy(match_out, &last, sizeof(last));
    return USERFS_OK;
}

static int32_t vf_resolve_parent(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    const char *path,
    uint32_t *parent_clus_out,
    const char **leaf_out,
    size_t *leaf_len_out
)
{
    size_t plen = vf_strnlen(path, USERFS_PATH_MAX);
    size_t end = plen;
    size_t slash;
    char parent_buf[USERFS_PATH_MAX];
    bool is_root = false;
    struct vf_dir_match pm;
    int32_t r;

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
    if (*leaf_len_out == 0U || *leaf_len_out > VFAT_FS_NAME_MAX) {
        return USERFS_ERR_RANGE;
    }
    if ((*leaf_len_out == 1U && (*leaf_out)[0] == '.')
        || (*leaf_len_out == 2U && (*leaf_out)[0] == '.' && (*leaf_out)[1] == '.')) {
        return USERFS_ERR_INVAL;
    }
    if (slash == 0U) {
        *parent_clus_out = fs->bpb.root_cluster;
        return USERFS_OK;
    }
    if (slash >= sizeof(parent_buf)) {
        return USERFS_ERR_RANGE;
    }
    vf_copy(parent_buf, path, slash);
    parent_buf[slash] = '\0';
    r = vf_resolve_path(fs, io, parent_buf, &is_root, &pm);
    if (r != USERFS_OK) {
        return r;
    }
    if (!is_root && (pm.attr & FAT32_ATTR_DIRECTORY) == 0U) {
        return USERFS_ERR_NOTDIR;
    }
    *parent_clus_out = is_root ? fs->bpb.root_cluster
        : (pm.first_cluster >= 2U ? pm.first_cluster : fs->bpb.root_cluster);
    return USERFS_OK;
}

/* ---------- Open Node Lookup by Stable On-Disk node_id ---------- */

static int32_t vf_read_file_node(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint64_t nid,
    uint32_t *dir_clus_out,
    uint32_t *entry_idx_out,
    uint8_t de_out[FAT32_DIRENT_SIZE]
)
{
    uint32_t dir_clus;
    uint32_t entry_idx;
    bool past = false;
    int32_t r;

    if (!vf_nid_is_file(nid)) {
        return USERFS_ERR_ISDIR;
    }
    dir_clus = (uint32_t)((nid >> 19) & FAT32_CLUSTER_MASK);
    entry_idx = (uint32_t)(nid & UINT32_C(0x7ffff));
    if (!fat32_cluster_is_valid(&fs->bpb, dir_clus)) {
        return USERFS_ERR_NOENT;
    }
    r = vf_dir_read_raw_slot(fs, io, dir_clus, entry_idx, de_out, &past);
    if (r != USERFS_OK) {
        return r;
    }
    if (past || de_out[0U] == 0x00U || de_out[0U] == 0xe5U
        || (de_out[11U] & (FAT32_ATTR_DIRECTORY | FAT32_ATTR_VOLUME_ID)) != 0U
        || (de_out[11U] & FAT32_ATTR_LONG_NAME_MASK) == FAT32_ATTR_LONG_NAME) {
        return USERFS_ERR_NOENT;
    }
    if (dir_clus_out != NULL) {
        *dir_clus_out = dir_clus;
    }
    if (entry_idx_out != NULL) {
        *entry_idx_out = entry_idx;
    }
    return USERFS_OK;
}

static int32_t vf_validate_dir_nid(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint64_t nid,
    uint32_t *dir_clus_out
)
{
    uint32_t dc;
    uint32_t fat_val = 0U;
    int32_t r;

    if (vf_nid_is_file(nid)) {
        return USERFS_ERR_NOTDIR;
    }
    if ((nid & ~UINT64_C(0x0fffffff)) != 0U) {
        return USERFS_ERR_NOENT;
    }
    dc = (uint32_t)nid;
    if (!fat32_cluster_is_valid(&fs->bpb, dc)) {
        return USERFS_ERR_NOENT;
    }
    r = vf_fat_get(fs, io, dc, &fat_val);
    if (r != USERFS_OK) {
        return r;
    }
    if (fat_val == FAT32_CLUSTER_FREE || fat_val == FAT32_CLUSTER_BAD) {
        return USERFS_ERR_NOENT;
    }
    if (dir_clus_out != NULL) {
        *dir_clus_out = dc;
    }
    return USERFS_OK;
}

static void vf_rollback_alloc(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t orig_tail,
    uint32_t alloc_head
)
{
    if (alloc_head < 2U) {
        return;
    }
    if (orig_tail >= 2U) {
        (void)vf_fat_set(fs, io, orig_tail, FAT32_CLUSTER_EOC);
    }
    (void)vf_free_chain(fs, io, alloc_head);
    (void)vf_flush_fsinfo(fs, io);
}

/* Zeroes every existing byte in [old_size, have_cnt * cluster_bytes) across existing clusters. */
static int32_t vf_zero_existing_gap(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t first_clus,
    uint32_t old_size,
    uint32_t have_cnt
)
{
    uint32_t csz = fs->bpb.cluster_bytes;
    uint32_t start_cidx = old_size / csz;
    uint32_t start_off = old_size % csz;
    uint32_t cur = 0U;
    int32_t r;

    if (first_clus < 2U || start_cidx >= have_cnt) {
        return USERFS_OK;
    }
    r = vf_chain_nth(fs, io, first_clus, start_cidx, &cur, NULL);
    if (r != USERFS_OK || cur < 2U) {
        return r != USERFS_OK ? r : USERFS_ERR_IO;
    }
    for (uint32_t idx = start_cidx; idx < have_cnt; ++idx) {
        uint32_t off = (idx == start_cidx) ? start_off : 0U;

        if (off == 0U) {
            r = vf_zero_cluster(fs, io, cur);
        } else {
            r = vf_zero_cluster_tail(fs, io, cur, off);
        }
        if (r != USERFS_OK) {
            return r;
        }
        if (idx + 1U < have_cnt) {
            uint32_t nxt = 0U;

            r = vf_fat_get(fs, io, cur, &nxt);
            if (r != USERFS_OK || nxt < 2U || nxt >= FAT32_CLUSTER_EOC_MIN) {
                return r != USERFS_OK ? r : USERFS_ERR_IO;
            }
            cur = nxt;
        }
    }
    return USERFS_OK;
}

static void vf_fill_stat_from_match(
    struct userfs_resp *resp,
    uint64_t nid,
    uint8_t attr,
    uint32_t size,
    uint16_t mtime_date,
    uint16_t mtime_time
)
{
    int64_t t = fat32_dos_to_unix(mtime_date, mtime_time);

    resp->node_id = nid;
    resp->mode = vf_attr_to_mode(attr);
    resp->size = (attr & FAT32_ATTR_DIRECTORY) != 0U ? 0U : (uint64_t)size;
    resp->nlink = (attr & FAT32_ATTR_DIRECTORY) != 0U ? 2U : 1U;
    resp->uid = 0U;
    resp->gid = 0U;
    resp->atime_sec = t;
    resp->mtime_sec = t;
    resp->ctime_sec = t;
}

/* ---------- Truncate Helper ---------- */

static int32_t vf_truncate_file_dirent(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t dir_clus,
    uint32_t entry_idx,
    uint8_t de[FAT32_DIRENT_SIZE],
    uint64_t new_size64,
    int64_t mtime_hint,
    uint64_t *final_size_out
)
{
    uint32_t first_clus = (((uint32_t)vf_r16(de + 20U) << 16) | (uint32_t)vf_r16(de + 26U))
        & FAT32_CLUSTER_MASK;
    uint32_t old_size = vf_r32(de + 28U);
    uint32_t new_size;
    uint32_t csz = fs->bpb.cluster_bytes;
    uint16_t ddate = 0U;
    uint16_t dtime = 0U;
    uint32_t orig_tail = 0U;
    uint32_t alloc_head = 0U;
    int32_t r;

    if (fs->readonly) {
        return USERFS_ERR_ROFS;
    }
    if (new_size64 > VFAT_FS_FILE_SIZE_MAX) {
        return USERFS_ERR_RANGE;
    }
    new_size = (uint32_t)new_size64;

    if (new_size == 0U) {
        if (first_clus >= 2U) {
            r = vf_free_chain(fs, io, first_clus);
            if (r != USERFS_OK) {
                return r;
            }
            first_clus = 0U;
        }
    } else if (new_size < old_size) {
        uint32_t keep_cnt = (new_size + csz - 1U) / csz;
        uint32_t last_keep = 0U;
        uint32_t nxt = 0U;

        r = vf_chain_nth(fs, io, first_clus, keep_cnt - 1U, &last_keep, NULL);
        if (r != USERFS_OK || last_keep < 2U) {
            return r != USERFS_OK ? r : USERFS_ERR_IO;
        }
        r = vf_fat_get(fs, io, last_keep, &nxt);
        if (r != USERFS_OK) {
            return r;
        }
        r = vf_fat_set(fs, io, last_keep, FAT32_CLUSTER_EOC);
        if (r != USERFS_OK) {
            return r;
        }
        if (nxt >= 2U && nxt < FAT32_CLUSTER_EOC_MIN) {
            r = vf_free_chain(fs, io, nxt);
            if (r != USERFS_OK) {
                return r;
            }
        }
        if ((new_size % csz) != 0U) {
            r = vf_zero_cluster_tail(fs, io, last_keep, new_size % csz);
            if (r != USERFS_OK) {
                return r;
            }
        }
    } else if (new_size > old_size) {
        uint32_t need_cnt = (new_size + csz - 1U) / csz;
        uint32_t have_cnt = 0U;
        uint32_t tail_clus = 0U;

        if (first_clus >= 2U) {
            uint32_t cur = first_clus;

            for (;;) {
                uint32_t nxt = 0U;

                ++have_cnt;
                tail_clus = cur;
                r = vf_fat_get(fs, io, cur, &nxt);
                if (r != USERFS_OK) {
                    return r;
                }
                if (nxt >= FAT32_CLUSTER_EOC_MIN) {
                    break;
                }
                if (nxt < 2U || nxt == FAT32_CLUSTER_BAD || !fat32_cluster_is_valid(&fs->bpb, nxt)
                    || have_cnt > fs->bpb.data_clusters) {
                    return USERFS_ERR_IO;
                }
                cur = nxt;
            }
            r = vf_zero_existing_gap(fs, io, first_clus, old_size, have_cnt);
            if (r != USERFS_OK) {
                return r;
            }
        }
        orig_tail = tail_clus;
        while (have_cnt < need_cnt) {
            uint32_t nc = 0U;

            r = vf_alloc_cluster(fs, io, tail_clus, true, &nc);
            if (r != USERFS_OK) {
                vf_rollback_alloc(fs, io, orig_tail, alloc_head);
                return r;
            }
            if (alloc_head < 2U) {
                alloc_head = nc;
            }
            if (first_clus < 2U) {
                first_clus = nc;
            }
            tail_clus = nc;
            ++have_cnt;
        }
    }

    vf_default_dos_time(mtime_hint, &ddate, &dtime);
    vf_w16(de + 20U, (uint16_t)(first_clus >> 16));
    vf_w16(de + 22U, dtime);
    vf_w16(de + 24U, ddate);
    vf_w16(de + 26U, (uint16_t)(first_clus & 0xffffU));
    vf_w32(de + 28U, new_size);
    r = vf_dir_write_raw_slot(fs, io, dir_clus, entry_idx, de);
    if (r != USERFS_OK) {
        vf_rollback_alloc(fs, io, orig_tail, alloc_head);
        return r;
    }
    r = vf_flush_fsinfo(fs, io);
    if (r != USERFS_OK) {
        return r;
    }
    if (final_size_out != NULL) {
        *final_size_out = (uint64_t)new_size;
    }
    return USERFS_OK;
}

/* ---------- Public API ---------- */

bool vfat_fs_mount(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint64_t image_bytes,
    bool readonly
)
{
    uint64_t total_sectors;
    struct fat32_fsinfo fsi;
    bool have_fsi = false;

    if (fs == NULL || io == NULL || io->read_bytes == NULL
        || image_bytes < (uint64_t)FAT32_MIN_SECTORS * FAT32_SECTOR_SIZE) {
        return false;
    }
    vf_zero(fs, sizeof(*fs));
    fs->image_bytes = image_bytes;
    fs->readonly = readonly || io->write_bytes == NULL;
    total_sectors = image_bytes / FAT32_SECTOR_SIZE;

    if (!io->read_bytes(io->ctx, 0U, fs->sec0, FAT32_SECTOR_SIZE)) {
        return false;
    }
    if (!fat32_parse_bpb(fs->sec0, total_sectors, &fs->bpb)) {
        return false;
    }
    if (fs->bpb.fsinfo_sector != 0U && fs->bpb.fsinfo_sector < fs->bpb.reserved_sectors) {
        if (io->read_bytes(
                io->ctx,
                (uint64_t)fs->bpb.fsinfo_sector * FAT32_SECTOR_SIZE,
                fs->sec0,
                FAT32_SECTOR_SIZE
            )
            && fat32_parse_fsinfo(fs->sec0, &fsi)
            && fsi.free_count != FAT32_FSI_UNKNOWN
            && fsi.free_count <= fs->bpb.data_clusters) {
            fs->free_clusters = fsi.free_count;
            fs->next_free_cluster = (fsi.next_free >= 2U
                && fsi.next_free < fs->bpb.data_clusters + 2U)
                ? fsi.next_free : 2U;
            have_fsi = true;
        }
    }
    if (!have_fsi) {
        uint32_t free_cnt = 0U;
        uint32_t first_free = 2U;
        bool saw_free = false;
        uint32_t cached_sec = UINT32_MAX;

        for (uint32_t c = 2U; c < fs->bpb.data_clusters + 2U; ++c) {
            uint32_t sec_off = c / 128U;
            uint32_t val;

            if (sec_off >= fs->bpb.fat_sectors) {
                break;
            }
            if (sec_off != cached_sec) {
                if (vf_read_sec(fs, io, (uint64_t)fs->bpb.reserved_sectors + sec_off, fs->fat_sec)
                    != USERFS_OK) {
                    return false;
                }
                cached_sec = sec_off;
            }
            val = vf_r32(fs->fat_sec + (c % 128U) * 4U) & FAT32_CLUSTER_MASK;
            if (val == FAT32_CLUSTER_FREE) {
                ++free_cnt;
                if (!saw_free) {
                    first_free = c;
                    saw_free = true;
                }
            }
        }
        fs->free_clusters = free_cnt;
        fs->next_free_cluster = first_free;
    }
    fs->initialized = true;
    return true;
}

uint64_t vfat_fs_root_node_id(const struct vfat_fs_state *fs)
{
    if (fs == NULL || !fs->initialized) {
        return 2U;
    }
    return vf_make_dir_nid(fs->bpb.root_cluster);
}

static bool vf_dir_is_ancestor(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    uint32_t candidate_anc,
    uint32_t start_dir
)
{
    uint32_t cur = start_dir;

    for (uint32_t hops = 0U; hops < VFAT_FS_DIR_MAX_CLUSTERS; ++hops) {
        uint8_t de[FAT32_DIRENT_SIZE];
        bool past = false;
        uint32_t parent;

        if (cur == candidate_anc) {
            return true;
        }
        if (cur == fs->bpb.root_cluster || cur < 2U) {
            return false;
        }
        if (vf_dir_read_raw_slot(fs, io, cur, 1U, de, &past) != USERFS_OK || past) {
            return true; /* Fail closed against cycle */
        }
        parent = (((uint32_t)vf_r16(de + 20U) << 16) | (uint32_t)vf_r16(de + 26U))
            & FAT32_CLUSTER_MASK;
        cur = parent >= 2U ? parent : fs->bpb.root_cluster;
    }
    return true;
}

void vfat_fs_handle_request(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
)
{
    vf_zero(resp, sizeof(*resp));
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
        bool is_root = false;
        struct vf_dir_match m;
        int32_t r = vf_resolve_path(fs, io, req->path, &is_root, &m);

        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (is_root) {
            vf_fill_stat_from_match(
                resp, vf_make_dir_nid(fs->bpb.root_cluster),
                FAT32_ATTR_DIRECTORY, 0U, 0U, 0U
            );
        } else {
            bool is_dir = (m.attr & FAT32_ATTR_DIRECTORY) != 0U;
            uint64_t nid = is_dir
                ? vf_make_dir_nid(m.first_cluster >= 2U ? m.first_cluster : fs->bpb.root_cluster)
                : vf_make_file_nid(m.dir_cluster, m.entry_index);
            vf_fill_stat_from_match(resp, nid, m.attr, m.size, m.mtime_date, m.mtime_time);
        }
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_FSTAT: {
        if (!vf_nid_is_file(req->node_id)) {
            uint32_t dc = 0U;
            int32_t r = vf_validate_dir_nid(fs, io, req->node_id, &dc);

            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            vf_fill_stat_from_match(resp, vf_make_dir_nid(dc), FAT32_ATTR_DIRECTORY, 0U, 0U, 0U);
            resp->status = USERFS_OK;
            return;
        }
        {
            uint8_t de[FAT32_DIRENT_SIZE];
            int32_t r = vf_read_file_node(fs, io, req->node_id, NULL, NULL, de);

            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            vf_fill_stat_from_match(
                resp, req->node_id, de[11U], vf_r32(de + 28U),
                vf_r16(de + 24U), vf_r16(de + 22U)
            );
            resp->status = USERFS_OK;
            return;
        }
    }

    case USERFS_OP_OPEN: {
        bool is_root = false;
        struct vf_dir_match m;
        int32_t r = vf_resolve_path(fs, io, req->path, &is_root, &m);
        bool want_create = (req->open_flags & USERFS_OPEN_CREATE) != 0U;
        bool want_excl = (req->open_flags & USERFS_OPEN_EXCLUSIVE) != 0U;
        bool want_dir = (req->open_flags & USERFS_OPEN_DIRECTORY) != 0U;
        bool want_write = (req->open_flags & USERFS_OPEN_WRITE) != 0U;
        bool want_trunc = (req->open_flags & USERFS_OPEN_TRUNC) != 0U;

        if (r == USERFS_OK) {
            bool is_dir = is_root || ((m.attr & FAT32_ATTR_DIRECTORY) != 0U);
            uint64_t nid;

            if (want_create && want_excl) {
                resp->status = USERFS_ERR_EXIST;
                return;
            }
            if (want_dir && !is_dir) {
                resp->status = USERFS_ERR_NOTDIR;
                return;
            }
            if (is_dir && (want_write || want_trunc)) {
                resp->status = USERFS_ERR_ISDIR;
                return;
            }
            if ((want_write || want_trunc) && fs->readonly) {
                resp->status = USERFS_ERR_ROFS;
                return;
            }
            /* FAT32 entries are owned by root:root (0755 dirs, 0644/0444 files);
             * enforce write DAC before any O_TRUNC mutation. */
            if ((want_write || want_trunc) && req->uid != 0U) {
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
            if (is_dir) {
                nid = vf_make_dir_nid(
                    is_root ? fs->bpb.root_cluster
                            : (m.first_cluster >= 2U ? m.first_cluster : fs->bpb.root_cluster)
                );
                vf_fill_stat_from_match(resp, nid, FAT32_ATTR_DIRECTORY, 0U, m.mtime_date, m.mtime_time);
                resp->status = USERFS_OK;
                return;
            }
            nid = vf_make_file_nid(m.dir_cluster, m.entry_index);
            if (want_trunc && m.size > 0U) {
                uint8_t de[FAT32_DIRENT_SIZE];
                uint64_t final_sz = 0U;

                r = vf_read_file_node(fs, io, nid, NULL, NULL, de);
                if (r != USERFS_OK) {
                    resp->status = r;
                    return;
                }
                r = vf_truncate_file_dirent(
                    fs, io, m.dir_cluster, m.entry_index, de, 0U, req->mtime_sec, &final_sz
                );
                if (r != USERFS_OK) {
                    resp->status = r;
                    return;
                }
                m.size = (uint32_t)final_sz;
                m.mtime_date = vf_r16(de + 24U);
                m.mtime_time = vf_r16(de + 22U);
            }
            vf_fill_stat_from_match(resp, nid, m.attr, m.size, m.mtime_date, m.mtime_time);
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
        if (req->uid != 0U) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        {
            uint32_t parent_clus = 0U;
            const char *leaf = NULL;
            size_t leaf_len = 0U;
            uint16_t ddate = 0U;
            uint16_t dtime = 0U;
            uint32_t eidx = 0U;
            uint8_t attr = ((req->mode & UINT32_C(0222)) == 0U)
                ? (FAT32_ATTR_ARCHIVE | FAT32_ATTR_READ_ONLY)
                : FAT32_ATTR_ARCHIVE;

            r = vf_resolve_parent(fs, io, req->path, &parent_clus, &leaf, &leaf_len);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            if (!fat32_name_is_valid(leaf, leaf_len)) {
                resp->status = USERFS_ERR_INVAL;
                return;
            }
            vf_default_dos_time(req->mtime_sec, &ddate, &dtime);
            r = vf_dir_insert_entry(
                fs, io, parent_clus, leaf, leaf_len, attr, 0U, 0U,
                ddate, dtime, NULL, &eidx
            );
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            (void)vf_flush_fsinfo(fs, io);
            vf_fill_stat_from_match(
                resp, vf_make_file_nid(parent_clus, eidx), attr, 0U, ddate, dtime
            );
            resp->flags = USERFS_FLAG_CREATED;
            resp->status = USERFS_OK;
            return;
        }
    }

    case USERFS_OP_READ: {
        uint8_t de[FAT32_DIRENT_SIZE];
        uint32_t first_clus;
        uint32_t file_size;
        uint32_t want;
        uint32_t done = 0U;
        uint32_t csz = fs->bpb.cluster_bytes;
        uint32_t cur_clus = 0U;
        uint32_t cur_cidx;
        int32_t r;

        r = vf_read_file_node(fs, io, req->node_id, NULL, NULL, de);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        first_clus = (((uint32_t)vf_r16(de + 20U) << 16) | (uint32_t)vf_r16(de + 26U))
            & FAT32_CLUSTER_MASK;
        file_size = vf_r32(de + 28U);
        if (req->offset >= (uint64_t)file_size || req->length == 0U) {
            resp->length = 0U;
            resp->size = file_size;
            resp->status = USERFS_OK;
            return;
        }
        want = req->length <= USERFS_DATA_MAX ? req->length : USERFS_DATA_MAX;
        if ((uint64_t)want > (uint64_t)file_size - req->offset) {
            want = (uint32_t)((uint64_t)file_size - req->offset);
        }
        cur_cidx = (uint32_t)(req->offset / (uint64_t)csz);
        r = vf_chain_nth(fs, io, first_clus, cur_cidx, &cur_clus, NULL);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        while (done < want) {
            uint64_t pos = req->offset + (uint64_t)done;
            uint32_t in_clus = (uint32_t)(pos % (uint64_t)csz);
            uint32_t sec_in_clus = in_clus / FAT32_SECTOR_SIZE;
            uint32_t off_in_sec = in_clus % FAT32_SECTOR_SIZE;
            uint32_t chunk = FAT32_SECTOR_SIZE - off_in_sec;

            if (chunk > want - done) {
                chunk = want - done;
            }
            if (cur_clus < 2U) {
                vf_zero(resp->data + done, chunk);
            } else {
                uint64_t lba = fat32_cluster_to_lba(&fs->bpb, cur_clus) + sec_in_clus;

                r = vf_read_sec(fs, io, lba, fs->sec0);
                if (r != USERFS_OK) {
                    resp->status = r;
                    return;
                }
                vf_copy(resp->data + done, fs->sec0 + off_in_sec, chunk);
            }
            done += chunk;
            if (done < want && ((pos + chunk) % (uint64_t)csz) == 0U && cur_clus >= 2U) {
                uint32_t nxt = 0U;

                r = vf_fat_get(fs, io, cur_clus, &nxt);
                if (r != USERFS_OK) {
                    resp->status = r;
                    return;
                }
                cur_clus = (nxt >= 2U && nxt < FAT32_CLUSTER_EOC_MIN) ? nxt : 0U;
            }
        }
        resp->length = done;
        resp->size = file_size;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_WRITE: {
        uint32_t dir_clus = 0U;
        uint32_t entry_idx = 0U;
        uint8_t de[FAT32_DIRENT_SIZE];
        uint32_t first_clus;
        uint32_t old_size;
        uint32_t write_len;
        uint64_t end_off;
        uint32_t csz = fs->bpb.cluster_bytes;
        uint32_t need_clus;
        uint32_t have_clus = 0U;
        uint32_t tail_clus = 0U;
        uint32_t cur_clus = 0U;
        uint32_t done = 0U;
        uint16_t ddate = 0U;
        uint16_t dtime = 0U;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (req->length > USERFS_DATA_MAX) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        r = vf_read_file_node(fs, io, req->node_id, &dir_clus, &entry_idx, de);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        first_clus = (((uint32_t)vf_r16(de + 20U) << 16) | (uint32_t)vf_r16(de + 26U))
            & FAT32_CLUSTER_MASK;
        old_size = vf_r32(de + 28U);
        write_len = req->length;
        if (write_len == 0U) {
            resp->length = 0U;
            resp->size = old_size;
            resp->status = USERFS_OK;
            return;
        }
        if (req->offset > VFAT_FS_FILE_SIZE_MAX
            || (uint64_t)write_len > VFAT_FS_FILE_SIZE_MAX - req->offset) {
            resp->status = USERFS_ERR_NOSPC;
            return;
        }
        end_off = req->offset + (uint64_t)write_len;
        need_clus = (uint32_t)((end_off + (uint64_t)csz - 1U) / (uint64_t)csz);

        if (first_clus >= 2U) {
            uint32_t cur = first_clus;

            for (;;) {
                uint32_t nxt = 0U;

                ++have_clus;
                tail_clus = cur;
                r = vf_fat_get(fs, io, cur, &nxt);
                if (r != USERFS_OK) {
                    resp->status = r;
                    return;
                }
                if (nxt >= FAT32_CLUSTER_EOC_MIN) {
                    break;
                }
                if (nxt < 2U || nxt == FAT32_CLUSTER_BAD || !fat32_cluster_is_valid(&fs->bpb, nxt)
                    || have_clus > fs->bpb.data_clusters) {
                    resp->status = USERFS_ERR_IO;
                    return;
                }
                cur = nxt;
            }
            if (req->offset > (uint64_t)old_size) {
                r = vf_zero_existing_gap(fs, io, first_clus, old_size, have_clus);
                if (r != USERFS_OK) {
                    resp->status = r;
                    return;
                }
            }
        }
        {
            uint32_t orig_tail = tail_clus;
            uint32_t alloc_head = 0U;

            while (have_clus < need_clus) {
                uint32_t nc = 0U;

                r = vf_alloc_cluster(fs, io, tail_clus, true, &nc);
                if (r != USERFS_OK) {
                    vf_rollback_alloc(fs, io, orig_tail, alloc_head);
                    resp->status = r;
                    return;
                }
                if (alloc_head < 2U) {
                    alloc_head = nc;
                }
                if (first_clus < 2U) {
                    first_clus = nc;
                }
                tail_clus = nc;
                ++have_clus;
            }

            r = vf_chain_nth(fs, io, first_clus, (uint32_t)(req->offset / (uint64_t)csz), &cur_clus, NULL);
            if (r != USERFS_OK || cur_clus < 2U) {
                vf_rollback_alloc(fs, io, orig_tail, alloc_head);
                resp->status = r != USERFS_OK ? r : USERFS_ERR_IO;
                return;
            }
            while (done < write_len) {
                uint64_t pos = req->offset + (uint64_t)done;
                uint32_t in_clus = (uint32_t)(pos % (uint64_t)csz);
                uint32_t sec_in_clus = in_clus / FAT32_SECTOR_SIZE;
                uint32_t off_in_sec = in_clus % FAT32_SECTOR_SIZE;
                uint32_t chunk = FAT32_SECTOR_SIZE - off_in_sec;
                uint64_t lba = fat32_cluster_to_lba(&fs->bpb, cur_clus) + sec_in_clus;

                if (chunk > write_len - done) {
                    chunk = write_len - done;
                }
                if (off_in_sec != 0U || chunk < FAT32_SECTOR_SIZE) {
                    r = vf_read_sec(fs, io, lba, fs->sec0);
                    if (r != USERFS_OK) {
                        vf_rollback_alloc(fs, io, orig_tail, alloc_head);
                        resp->status = r;
                        return;
                    }
                }
                vf_copy(fs->sec0 + off_in_sec, req->data + done, chunk);
                r = vf_write_sec(fs, io, lba, fs->sec0);
                if (r != USERFS_OK) {
                    vf_rollback_alloc(fs, io, orig_tail, alloc_head);
                    resp->status = r;
                    return;
                }
                done += chunk;
                if (done < write_len && ((pos + chunk) % (uint64_t)csz) == 0U) {
                    uint32_t nxt = 0U;

                    r = vf_fat_get(fs, io, cur_clus, &nxt);
                    if (r != USERFS_OK || nxt < 2U || nxt >= FAT32_CLUSTER_EOC_MIN) {
                        vf_rollback_alloc(fs, io, orig_tail, alloc_head);
                        resp->status = r != USERFS_OK ? r : USERFS_ERR_IO;
                        return;
                    }
                    cur_clus = nxt;
                }
            }

            if (end_off > (uint64_t)old_size) {
                old_size = (uint32_t)end_off;
            }
            vf_default_dos_time(req->mtime_sec, &ddate, &dtime);
            vf_w16(de + 20U, (uint16_t)(first_clus >> 16));
            vf_w16(de + 22U, dtime);
            vf_w16(de + 24U, ddate);
            vf_w16(de + 26U, (uint16_t)(first_clus & 0xffffU));
            vf_w32(de + 28U, old_size);
            r = vf_dir_write_raw_slot(fs, io, dir_clus, entry_idx, de);
            if (r != USERFS_OK) {
                vf_rollback_alloc(fs, io, orig_tail, alloc_head);
                resp->status = r;
                return;
            }
        }
        r = vf_flush_fsinfo(fs, io);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        resp->length = done;
        resp->size = old_size;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_GETDENTS: {
        uint32_t dir_clus;
        uint64_t cursor = req->offset;
        size_t max_ents = USERFS_DATA_MAX / sizeof(struct userfs_dirent);
        size_t out_cnt = 0U;
        uint32_t max_clus = vf_dir_max_clusters(fs);
        uint32_t cur_clus;
        uint32_t slot_idx = 0U;
        bool lfn_active = false;
        uint8_t lfn_expect_seq = 0U;
        uint8_t lfn_cksum = 0U;
        size_t lfn_max_len = 0U;
        uint32_t parent_clus;
        bool reached_end = false;
        int32_t vr;

        vr = vf_validate_dir_nid(fs, io, req->node_id, &dir_clus);
        if (vr != USERFS_OK) {
            resp->status = vr;
            return;
        }
        parent_clus = fs->bpb.root_cluster;
        if (dir_clus != fs->bpb.root_cluster) {
            uint8_t dd[FAT32_DIRENT_SIZE];
            bool past = false;

            if (vf_dir_read_raw_slot(fs, io, dir_clus, 1U, dd, &past) == USERFS_OK && !past) {
                uint32_t pc = (((uint32_t)vf_r16(dd + 20U) << 16) | (uint32_t)vf_r16(dd + 26U))
                    & FAT32_CLUSTER_MASK;
                if (pc >= 2U && fat32_cluster_is_valid(&fs->bpb, pc)) {
                    parent_clus = pc;
                }
            }
        }
        if (cursor == 0U && out_cnt < max_ents) {
            struct userfs_dirent de;

            vf_zero(&de, sizeof(de));
            de.node_id = vf_make_dir_nid(dir_clus);
            de.mode = RAMFS_MODE_DIRECTORY | UINT32_C(0755);
            de.name_len = 1U;
            de.next_cursor = 1U;
            de.name[0] = '.';
            vf_copy(resp->data + out_cnt * sizeof(de), &de, sizeof(de));
            ++out_cnt;
            cursor = 1U;
        }
        if (cursor == 1U && out_cnt < max_ents) {
            struct userfs_dirent de;

            vf_zero(&de, sizeof(de));
            de.node_id = vf_make_dir_nid(parent_clus);
            de.mode = RAMFS_MODE_DIRECTORY | UINT32_C(0755);
            de.name_len = 2U;
            de.next_cursor = 2U;
            de.name[0] = '.';
            de.name[1] = '.';
            vf_copy(resp->data + out_cnt * sizeof(de), &de, sizeof(de));
            ++out_cnt;
            cursor = 2U;
        }

        cur_clus = dir_clus;
        for (uint32_t ci = 0U; ci < max_clus && cur_clus >= 2U && out_cnt < max_ents; ++ci) {
            uint64_t c_lba = fat32_cluster_to_lba(&fs->bpb, cur_clus);
            uint32_t nxt = 0U;
            bool stop_eod = false;
            int32_t r;

            for (uint8_t s = 0U; s < fs->bpb.sectors_per_cluster && out_cnt < max_ents; ++s) {
                r = vf_read_sec(fs, io, c_lba + s, fs->sec0);
                if (r != USERFS_OK) {
                    resp->status = r;
                    return;
                }
                for (uint32_t e = 0U; e < FAT32_SECTOR_SIZE / FAT32_DIRENT_SIZE
                                     && out_cnt < max_ents; ++e) {
                    const uint8_t *raw = fs->sec0 + e * FAT32_DIRENT_SIZE;
                    uint32_t cur_slot = slot_idx++;
                    uint8_t b0 = raw[0U];
                    uint8_t attr = raw[11U];
                    bool have_lfn;
                    const char *ename;
                    size_t elen;

                    if (b0 == 0x00U) {
                        stop_eod = true;
                        break;
                    }
                    if (b0 == 0xe5U) {
                        lfn_active = false;
                        continue;
                    }
                    if ((attr & FAT32_ATTR_LONG_NAME_MASK) == FAT32_ATTR_LONG_NAME) {
                        uint8_t seq = (uint8_t)(b0 & 0x1fU);
                        bool is_last = (b0 & 0x40U) != 0U;
                        char chunk[FAT32_LFN_CHARS_PER_ENTRY];
                        int n;
                        size_t off;

                        if (seq == 0U || seq > FAT32_MAX_LFN_ENTRIES) {
                            lfn_active = false;
                            continue;
                        }
                        if (is_last) {
                            vf_zero(fs->lfn_accum, sizeof(fs->lfn_accum));
                            lfn_active = true;
                            lfn_expect_seq = seq;
                            lfn_cksum = raw[13U];
                            lfn_max_len = 0U;
                        } else if (!lfn_active || seq != lfn_expect_seq || raw[13U] != lfn_cksum) {
                            lfn_active = false;
                            continue;
                        }
                        n = fat32_decode_lfn_entry(raw, chunk);
                        if (n < 0 || (!is_last && n != FAT32_LFN_CHARS_PER_ENTRY)) {
                            lfn_active = false;
                            continue;
                        }
                        off = (size_t)(seq - 1U) * FAT32_LFN_CHARS_PER_ENTRY;
                        if (off + (size_t)n <= 260U) {
                            for (int k = 0; k < n; ++k) {
                                fs->lfn_accum[off + (size_t)k] = chunk[k];
                            }
                            if (is_last) {
                                lfn_max_len = off + (size_t)n;
                            }
                        }
                        --lfn_expect_seq;
                        continue;
                    }
                    if ((attr & FAT32_ATTR_VOLUME_ID) != 0U) {
                        lfn_active = false;
                        continue;
                    }
                    have_lfn = lfn_active && lfn_expect_seq == 0U
                        && fat32_lfn_checksum(raw) == lfn_cksum
                        && lfn_max_len > 0U && lfn_max_len <= VFAT_FS_NAME_MAX;
                    lfn_active = false;

                    if (have_lfn) {
                        ename = fs->lfn_accum;
                        elen = lfn_max_len;
                    } else {
                        elen = fat32_decode_short_name(
                            raw, raw[12U], fs->scan_name, sizeof(fs->scan_name)
                        );
                        ename = fs->scan_name;
                    }
                    if ((elen == 1U && ename[0] == '.')
                        || (elen == 2U && ename[0] == '.' && ename[1] == '.')) {
                        continue;
                    }
                    if ((uint64_t)(2U + cur_slot) < cursor) {
                        continue;
                    }
                    if (elen == 0U || elen >= USERFS_DIRENT_NAME_MAX) {
                        cursor = (uint64_t)(2U + cur_slot + 1U);
                        continue;
                    }
                    {
                        struct userfs_dirent de;
                        bool is_dir = (attr & FAT32_ATTR_DIRECTORY) != 0U;
                        uint32_t fc = (((uint32_t)vf_r16(raw + 20U) << 16)
                                       | (uint32_t)vf_r16(raw + 26U))
                            & FAT32_CLUSTER_MASK;

                        vf_zero(&de, sizeof(de));
                        de.node_id = is_dir
                            ? vf_make_dir_nid(fc >= 2U ? fc : fs->bpb.root_cluster)
                            : vf_make_file_nid(dir_clus, cur_slot);
                        de.mode = vf_attr_to_mode(attr);
                        de.name_len = (uint32_t)elen;
                        de.next_cursor = 2U + cur_slot + 1U;
                        vf_copy(de.name, ename, elen);
                        vf_copy(resp->data + out_cnt * sizeof(de), &de, sizeof(de));
                        ++out_cnt;
                        cursor = (uint64_t)(2U + cur_slot + 1U);
                    }
                }
                if (stop_eod) {
                    break;
                }
            }
            if (stop_eod) {
                reached_end = true;
                break;
            }
            if (out_cnt >= max_ents) {
                break;
            }
            r = vf_fat_get(fs, io, cur_clus, &nxt);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            if (nxt >= FAT32_CLUSTER_EOC_MIN) {
                reached_end = true;
                break;
            }
            if (nxt < 2U || nxt == cur_clus || nxt == FAT32_CLUSTER_BAD
                || !fat32_cluster_is_valid(&fs->bpb, nxt)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
            cur_clus = nxt;
        }
        if (out_cnt < max_ents && !reached_end) {
            resp->status = USERFS_ERR_IO;
            return;
        }
        resp->length = (uint32_t)(out_cnt * sizeof(struct userfs_dirent));
        resp->next_cursor = (uint32_t)cursor;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_MKDIR: {
        uint32_t parent_clus = 0U;
        const char *leaf = NULL;
        size_t leaf_len = 0U;
        struct vf_dir_match dup;
        uint32_t new_clus = 0U;
        uint16_t ddate = 0U;
        uint16_t dtime = 0U;
        uint8_t dot[FAT32_DIRENT_SIZE];
        uint32_t dotdot_clus;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (req->uid != 0U) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        r = vf_resolve_parent(fs, io, req->path, &parent_clus, &leaf, &leaf_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (!fat32_name_is_valid(leaf, leaf_len)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        r = vf_dir_find(fs, io, parent_clus, leaf, leaf_len, NULL, &dup);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (dup.found) {
            resp->status = USERFS_ERR_EXIST;
            return;
        }
        r = vf_alloc_cluster(fs, io, 0U, true, &new_clus);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        vf_default_dos_time(req->mtime_sec, &ddate, &dtime);
        vf_zero(dot, sizeof(dot));
        vf_copy(dot, ".          ", 11U);
        dot[11U] = FAT32_ATTR_DIRECTORY;
        vf_w16(dot + 14U, dtime);
        vf_w16(dot + 16U, ddate);
        vf_w16(dot + 18U, ddate);
        vf_w16(dot + 20U, (uint16_t)(new_clus >> 16));
        vf_w16(dot + 22U, dtime);
        vf_w16(dot + 24U, ddate);
        vf_w16(dot + 26U, (uint16_t)(new_clus & 0xffffU));
        r = vf_dir_write_raw_slot(fs, io, new_clus, 0U, dot);
        if (r != USERFS_OK) {
            (void)vf_free_chain(fs, io, new_clus);
            resp->status = r;
            return;
        }
        dotdot_clus = parent_clus == fs->bpb.root_cluster ? 0U : parent_clus;
        vf_zero(dot, sizeof(dot));
        vf_copy(dot, "..         ", 11U);
        dot[11U] = FAT32_ATTR_DIRECTORY;
        vf_w16(dot + 14U, dtime);
        vf_w16(dot + 16U, ddate);
        vf_w16(dot + 18U, ddate);
        vf_w16(dot + 20U, (uint16_t)(dotdot_clus >> 16));
        vf_w16(dot + 22U, dtime);
        vf_w16(dot + 24U, ddate);
        vf_w16(dot + 26U, (uint16_t)(dotdot_clus & 0xffffU));
        r = vf_dir_write_raw_slot(fs, io, new_clus, 1U, dot);
        if (r != USERFS_OK) {
            (void)vf_free_chain(fs, io, new_clus);
            resp->status = r;
            return;
        }
        r = vf_dir_insert_entry(
            fs, io, parent_clus, leaf, leaf_len, FAT32_ATTR_DIRECTORY,
            new_clus, 0U, ddate, dtime, NULL, NULL
        );
        if (r != USERFS_OK) {
            (void)vf_free_chain(fs, io, new_clus);
            resp->status = r;
            return;
        }
        (void)vf_flush_fsinfo(fs, io);
        vf_fill_stat_from_match(
            resp, vf_make_dir_nid(new_clus), FAT32_ATTR_DIRECTORY, 0U, ddate, dtime
        );
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_UNLINK: {
        uint32_t parent_clus = 0U;
        const char *leaf = NULL;
        size_t leaf_len = 0U;
        struct vf_dir_match m;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (req->uid != 0U) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        r = vf_resolve_parent(fs, io, req->path, &parent_clus, &leaf, &leaf_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = vf_dir_find(fs, io, parent_clus, leaf, leaf_len, NULL, &m);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (!m.found) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if ((m.attr & FAT32_ATTR_DIRECTORY) != 0U) {
            resp->status = USERFS_ERR_ISDIR;
            return;
        }
        r = vf_dir_mark_deleted(fs, io, parent_clus, m.lfn_start_index, m.entry_index);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (m.first_cluster >= 2U) {
            r = vf_free_chain(fs, io, m.first_cluster);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
        }
        (void)vf_flush_fsinfo(fs, io);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_RMDIR: {
        uint32_t parent_clus = 0U;
        const char *leaf = NULL;
        size_t leaf_len = 0U;
        struct vf_dir_match m;
        bool empty = false;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (req->uid != 0U) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        r = vf_resolve_parent(fs, io, req->path, &parent_clus, &leaf, &leaf_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = vf_dir_find(fs, io, parent_clus, leaf, leaf_len, NULL, &m);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (!m.found) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        if ((m.attr & FAT32_ATTR_DIRECTORY) == 0U) {
            resp->status = USERFS_ERR_NOTDIR;
            return;
        }
        if (m.first_cluster < 2U || m.first_cluster == fs->bpb.root_cluster) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        r = vf_dir_is_empty(fs, io, m.first_cluster, &empty);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (!empty) {
            resp->status = USERFS_ERR_NOTEMPTY;
            return;
        }
        r = vf_dir_mark_deleted(fs, io, parent_clus, m.lfn_start_index, m.entry_index);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = vf_free_chain(fs, io, m.first_cluster);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        (void)vf_flush_fsinfo(fs, io);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_RENAME: {
        uint32_t old_parent = 0U;
        uint32_t new_parent = 0U;
        const char *old_leaf = NULL;
        const char *new_leaf = NULL;
        size_t old_len = 0U;
        size_t new_len = 0U;
        struct vf_dir_match om;
        struct vf_dir_match nm;
        uint32_t free_target_clus = 0U;
        bool old_is_dir;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (req->uid != 0U) {
            resp->status = USERFS_ERR_ACCESS;
            return;
        }
        r = vf_resolve_parent(fs, io, req->path, &old_parent, &old_leaf, &old_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = vf_resolve_parent(fs, io, req->path2, &new_parent, &new_leaf, &new_len);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (!fat32_name_is_valid(new_leaf, new_len)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        r = vf_dir_find(fs, io, old_parent, old_leaf, old_len, NULL, &om);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (!om.found) {
            resp->status = USERFS_ERR_NOENT;
            return;
        }
        old_is_dir = (om.attr & FAT32_ATTR_DIRECTORY) != 0U;
        if (old_parent == new_parent && fat32_name_eq_ci(old_leaf, old_len, new_leaf, new_len)) {
            if (vf_name_eq_exact(old_leaf, old_len, new_leaf, new_len)) {
                resp->status = USERFS_OK;
                return;
            }
            /* Case-only rename in same directory. */
            r = vf_dir_mark_deleted(fs, io, old_parent, om.lfn_start_index, om.entry_index);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            r = vf_dir_insert_entry(
                fs, io, new_parent, new_leaf, new_len, om.attr,
                om.first_cluster, om.size, om.mtime_date, om.mtime_time, NULL, NULL
            );
            if (r != USERFS_OK) {
                (void)vf_dir_insert_entry(
                    fs, io, old_parent, old_leaf, old_len, om.attr,
                    om.first_cluster, om.size, om.mtime_date, om.mtime_time, NULL, NULL
                );
                resp->status = r;
                return;
            }
            (void)vf_flush_fsinfo(fs, io);
            resp->status = USERFS_OK;
            return;
        }
        if (old_is_dir && om.first_cluster >= 2U
            && vf_dir_is_ancestor(fs, io, om.first_cluster, new_parent)) {
            resp->status = USERFS_ERR_INVAL;
            return;
        }
        r = vf_dir_find(fs, io, new_parent, new_leaf, new_len, NULL, &nm);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (nm.found && old_parent == new_parent && nm.entry_index == om.entry_index) {
            /* Renaming an entry to/from its own 8.3 short alias in the same directory:
             * replace directory entry in-place without freeing its own cluster chain. */
            r = vf_dir_mark_deleted(fs, io, old_parent, om.lfn_start_index, om.entry_index);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            r = vf_dir_insert_entry(
                fs, io, new_parent, new_leaf, new_len, om.attr,
                om.first_cluster, om.size, om.mtime_date, om.mtime_time, NULL, NULL
            );
            if (r != USERFS_OK) {
                (void)vf_dir_insert_entry(
                    fs, io, old_parent, old_leaf, old_len, om.attr,
                    om.first_cluster, om.size, om.mtime_date, om.mtime_time, NULL, NULL
                );
                resp->status = r;
                return;
            }
            (void)vf_flush_fsinfo(fs, io);
            resp->status = USERFS_OK;
            return;
        }
        if (nm.found) {
            bool new_is_dir = (nm.attr & FAT32_ATTR_DIRECTORY) != 0U;

            if (old_is_dir && !new_is_dir) {
                resp->status = USERFS_ERR_NOTDIR;
                return;
            }
            if (!old_is_dir && new_is_dir) {
                resp->status = USERFS_ERR_ISDIR;
                return;
            }
            if (new_is_dir) {
                bool empty = false;

                if (nm.first_cluster < 2U || nm.first_cluster == fs->bpb.root_cluster) {
                    resp->status = USERFS_ERR_INVAL;
                    return;
                }
                r = vf_dir_is_empty(fs, io, nm.first_cluster, &empty);
                if (r != USERFS_OK) {
                    resp->status = r;
                    return;
                }
                if (!empty) {
                    resp->status = USERFS_ERR_NOTEMPTY;
                    return;
                }
            }
            free_target_clus = nm.first_cluster;
        }
        r = vf_dir_insert_entry(
            fs, io, new_parent, new_leaf, new_len, om.attr,
            om.first_cluster, om.size, om.mtime_date, om.mtime_time, NULL, NULL
        );
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (nm.found) {
            r = vf_dir_mark_deleted(fs, io, new_parent, nm.lfn_start_index, nm.entry_index);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
        }
        r = vf_dir_mark_deleted(fs, io, old_parent, om.lfn_start_index, om.entry_index);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if (old_is_dir && old_parent != new_parent && om.first_cluster >= 2U) {
            uint8_t dd[FAT32_DIRENT_SIZE];
            bool past = false;

            if (vf_dir_read_raw_slot(fs, io, om.first_cluster, 1U, dd, &past) == USERFS_OK
                && !past) {
                uint32_t pc = new_parent == fs->bpb.root_cluster ? 0U : new_parent;

                vf_w16(dd + 20U, (uint16_t)(pc >> 16));
                vf_w16(dd + 26U, (uint16_t)(pc & 0xffffU));
                (void)vf_dir_write_raw_slot(fs, io, om.first_cluster, 1U, dd);
            }
        }
        if (free_target_clus >= 2U) {
            (void)vf_free_chain(fs, io, free_target_clus);
        }
        (void)vf_flush_fsinfo(fs, io);
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_TRUNCATE: {
        uint32_t dir_clus = 0U;
        uint32_t entry_idx = 0U;
        uint8_t de[FAT32_DIRENT_SIZE];
        uint64_t final_sz = 0U;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if (req->node_id != 0U) {
            r = vf_read_file_node(fs, io, req->node_id, &dir_clus, &entry_idx, de);
        } else {
            bool is_root = false;
            struct vf_dir_match m;

            if (req->uid != 0U) {
                resp->status = USERFS_ERR_ACCESS;
                return;
            }
            r = vf_resolve_path(fs, io, req->path, &is_root, &m);
            if (r == USERFS_OK) {
                if (is_root || (m.attr & FAT32_ATTR_DIRECTORY) != 0U) {
                    r = USERFS_ERR_ISDIR;
                } else {
                    dir_clus = m.dir_cluster;
                    entry_idx = m.entry_index;
                    r = vf_read_file_node(
                        fs, io, vf_make_file_nid(dir_clus, entry_idx), NULL, NULL, de
                    );
                }
            }
        }
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        r = vf_truncate_file_dirent(
            fs, io, dir_clus, entry_idx, de, req->offset, req->mtime_sec, &final_sz
        );
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        resp->node_id = vf_make_file_nid(dir_clus, entry_idx);
        resp->size = final_sz;
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_SETATTR: {
        uint32_t dir_clus = 0U;
        uint32_t entry_idx = 0U;
        uint8_t de[FAT32_DIRENT_SIZE];
        uint64_t nid = req->node_id;
        int32_t r;

        if (fs->readonly) {
            resp->status = USERFS_ERR_ROFS;
            return;
        }
        if ((req->flags & (USERFS_SETATTR_UID | USERFS_SETATTR_GID)) == 0U && req->uid != 0U) {
            resp->status = USERFS_ERR_PERM;
            return;
        }
        if (nid == 0U) {
            bool is_root = false;
            struct vf_dir_match m;

            r = vf_resolve_path(fs, io, req->path, &is_root, &m);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            if (is_root || (m.attr & FAT32_ATTR_DIRECTORY) != 0U) {
                uint32_t dc = is_root ? fs->bpb.root_cluster
                    : (m.first_cluster >= 2U ? m.first_cluster : fs->bpb.root_cluster);
                vf_fill_stat_from_match(
                    resp, vf_make_dir_nid(dc), FAT32_ATTR_DIRECTORY, 0U,
                    m.mtime_date, m.mtime_time
                );
                resp->status = USERFS_OK;
                return;
            }
            nid = vf_make_file_nid(m.dir_cluster, m.entry_index);
        }
        if (!vf_nid_is_file(nid)) {
            uint32_t dc = 0U;

            r = vf_validate_dir_nid(fs, io, nid, &dc);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            vf_fill_stat_from_match(resp, vf_make_dir_nid(dc), FAT32_ATTR_DIRECTORY, 0U, 0U, 0U);
            resp->status = USERFS_OK;
            return;
        }
        r = vf_read_file_node(fs, io, nid, &dir_clus, &entry_idx, de);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        if ((req->flags & USERFS_SETATTR_MODE) != 0U) {
            if ((req->mode & UINT32_C(0222)) == 0U) {
                de[11U] |= FAT32_ATTR_READ_ONLY;
            } else {
                de[11U] &= (uint8_t)~FAT32_ATTR_READ_ONLY;
            }
        }
        if ((req->flags & USERFS_SETATTR_MTIME) != 0U) {
            uint16_t ddate = 0U;
            uint16_t dtime = 0U;

            vf_default_dos_time(req->mtime_sec, &ddate, &dtime);
            vf_w16(de + 22U, dtime);
            vf_w16(de + 24U, ddate);
        }
        r = vf_dir_write_raw_slot(fs, io, dir_clus, entry_idx, de);
        if (r != USERFS_OK) {
            resp->status = r;
            return;
        }
        vf_fill_stat_from_match(
            resp, nid, de[11U], vf_r32(de + 28U), vf_r16(de + 24U), vf_r16(de + 22U)
        );
        resp->status = USERFS_OK;
        return;
    }

    case USERFS_OP_STATVFS:
        resp->f_bsize = (uint64_t)fs->bpb.cluster_bytes;
        resp->f_blocks = (uint64_t)fs->bpb.data_clusters;
        resp->f_bfree = (uint64_t)fs->free_clusters;
        resp->f_bavail = (uint64_t)fs->free_clusters;
        resp->f_files = 0U;
        resp->f_ffree = 0U;
        resp->f_namemax = VFAT_FS_NAME_MAX;
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_FSYNC:
        if (!fs->readonly) {
            int32_t r = vf_flush_fsinfo(fs, io);
            if (r != USERFS_OK) {
                resp->status = r;
                return;
            }
            if (io->sync_all != NULL && !io->sync_all(io->ctx)) {
                resp->status = USERFS_ERR_IO;
                return;
            }
        }
        resp->status = USERFS_OK;
        return;

    case USERFS_OP_SYMLINK:
    case USERFS_OP_READLINK:
    case USERFS_OP_LINK:
    case USERFS_OP_MKFIFO:
        resp->status = USERFS_ERR_NOSYS;
        return;

    case USERFS_OP_NONE:
    case USERFS_DRV_OP_REGISTER:
    case USERFS_DRV_OP_DETACH_LU:
    default:
        resp->status = USERFS_ERR_NOSYS;
        return;
    }
}

bool vfat_fs_set_readonly(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io,
    bool readonly
)
{
    if (fs == NULL || !fs->initialized || io == NULL) {
        return false;
    }
    if (!readonly && io->write_bytes == NULL) {
        return false;
    }
    if (readonly && !fs->readonly) {
        if (vf_flush_fsinfo(fs, io) != USERFS_OK) {
            return false;
        }
        if (io->sync_all != NULL && !io->sync_all(io->ctx)) {
            return false;
        }
    }
    fs->readonly = readonly;
    return true;
}

bool vfat_fs_unmount(
    struct vfat_fs_state *fs,
    const struct vfat_fs_io *io
)
{
    bool ok = true;

    if (fs == NULL || !fs->initialized) {
        return true;
    }
    if (!fs->readonly && io != NULL) {
        if (vf_flush_fsinfo(fs, io) != USERFS_OK) {
            ok = false;
        }
        if (io->sync_all != NULL && !io->sync_all(io->ctx)) {
            ok = false;
        }
    }
    vf_zero(fs, sizeof(*fs));
    return ok;
}
