#include "micros/blk_part.h"

static void bp_zero(void *dst, size_t len)
{
    uint8_t *b = dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
    }
}

static uint16_t bp_r16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t bp_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t bp_r64(const uint8_t *p)
{
    return (uint64_t)bp_r32(p) | ((uint64_t)bp_r32(p + 4U) << 32);
}

static bool bp_bytes_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static bool bp_bytes_all_zero(const uint8_t *p, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        if (p[i] != 0U) {
            return false;
        }
    }
    return true;
}

uint32_t micros_blk_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    uint32_t c = crc ^ UINT32_C(0xffffffff);

    for (size_t i = 0U; i < len; ++i) {
        c ^= (uint32_t)data[i];
        for (uint32_t bit = 0U; bit < 8U; ++bit) {
            if ((c & 1U) != 0U) {
                c = (c >> 1) ^ UINT32_C(0xedb88320);
            } else {
                c >>= 1;
            }
        }
    }
    return c ^ UINT32_C(0xffffffff);
}

uint32_t micros_blk_crc32(const uint8_t *data, size_t len)
{
    return micros_blk_crc32_update(0U, data, len);
}

static bool bp_is_pow2_u8(uint8_t v)
{
    return v != 0U && (v & (uint8_t)(v - 1U)) == 0U;
}

/* Distinguish a superfloppy FAT12/16/32 boot sector (which also ends with 0x55AA)
 * from a real MBR partition table. */
static bool bp_looks_like_fat_bpb(const uint8_t sec0[MICROS_BLK_PART_SECTOR_SIZE])
{
    static const uint8_t fat32_sig[8] = {'F', 'A', 'T', '3', '2', ' ', ' ', ' '};
    static const uint8_t fat16_sig[8] = {'F', 'A', 'T', '1', '6', ' ', ' ', ' '};
    static const uint8_t fat12_sig[8] = {'F', 'A', 'T', '1', '2', ' ', ' ', ' '};
    static const uint8_t fat_sig[8] = {'F', 'A', 'T', ' ', ' ', ' ', ' ', ' '};
    uint16_t byts_per_sec = bp_r16(sec0 + 11U);
    uint8_t sec_per_clus = sec0[13U];
    uint16_t rsvd_sec = bp_r16(sec0 + 14U);
    uint8_t num_fats = sec0[16U];

    if ((sec0[0] != 0xebU && sec0[0] != 0xe9U)
        || byts_per_sec != MICROS_BLK_PART_SECTOR_SIZE
        || !bp_is_pow2_u8(sec_per_clus)
        || rsvd_sec == 0U
        || num_fats == 0U || num_fats > 2U) {
        return false;
    }
    if (bp_bytes_eq(sec0 + 82U, fat32_sig, 8U)
        || bp_bytes_eq(sec0 + 54U, fat16_sig, 8U)
        || bp_bytes_eq(sec0 + 54U, fat12_sig, 8U)
        || bp_bytes_eq(sec0 + 54U, fat_sig, 8U)) {
        return true;
    }
    return false;
}

static bool bp_ranges_overlap(uint64_t s1, uint64_t c1, uint64_t s2, uint64_t c2)
{
    uint64_t e1 = s1 + c1;
    uint64_t e2 = s2 + c2;

    return s1 < e2 && s2 < e1;
}

static bool bp_parse_gpt(
    uint64_t total_sectors,
    micros_blk_part_read_sector_fn read_sector,
    void *ctx,
    struct micros_blk_part_table *out
)
{
    static const uint8_t gpt_sig[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
    uint8_t hdr_sec[MICROS_BLK_PART_SECTOR_SIZE];
    uint8_t hdr_crc_copy[MICROS_BLK_PART_SECTOR_SIZE];
    uint8_t ent_sec[MICROS_BLK_PART_SECTOR_SIZE];

    if (total_sectors < 6U || !read_sector(ctx, 1U, hdr_sec)) {
        return false;
    }
    if (!bp_bytes_eq(hdr_sec, gpt_sig, 8U)) {
        return false;
    }
    uint32_t rev = bp_r32(hdr_sec + 8U);
    uint32_t hdr_size = bp_r32(hdr_sec + 12U);
    uint32_t hdr_crc = bp_r32(hdr_sec + 16U);
    uint64_t my_lba = bp_r64(hdr_sec + 24U);
    uint64_t first_usable = bp_r64(hdr_sec + 40U);
    uint64_t last_usable = bp_r64(hdr_sec + 48U);
    uint64_t entries_lba = bp_r64(hdr_sec + 72U);
    uint32_t num_entries = bp_r32(hdr_sec + 80U);
    uint32_t entry_size = bp_r32(hdr_sec + 84U);
    uint32_t entries_crc = bp_r32(hdr_sec + 88U);

    if (
        rev != UINT32_C(0x00010000)
        || hdr_size < 92U || hdr_size > MICROS_BLK_PART_SECTOR_SIZE
        || my_lba != 1U
        || first_usable < 2U
        || last_usable >= total_sectors
        || first_usable > last_usable
        || entries_lba < 2U
        || num_entries == 0U || num_entries > 128U
        || entry_size < 128U || entry_size > MICROS_BLK_PART_SECTOR_SIZE
        || (MICROS_BLK_PART_SECTOR_SIZE % entry_size) != 0U
    ) {
        return false;
    }

    for (uint32_t i = 0U; i < hdr_size; ++i) {
        hdr_crc_copy[i] = hdr_sec[i];
    }
    hdr_crc_copy[16U] = 0U;
    hdr_crc_copy[17U] = 0U;
    hdr_crc_copy[18U] = 0U;
    hdr_crc_copy[19U] = 0U;
    if (micros_blk_crc32(hdr_crc_copy, hdr_size) != hdr_crc) {
        return false;
    }

    uint64_t total_entry_bytes = (uint64_t)num_entries * (uint64_t)entry_size;
    uint64_t entry_sectors = (total_entry_bytes + MICROS_BLK_PART_SECTOR_SIZE - 1U)
        / MICROS_BLK_PART_SECTOR_SIZE;
    if (entry_sectors == 0U || entries_lba > total_sectors || entry_sectors > total_sectors - entries_lba) {
        return false;
    }

    uint32_t computed_crc = 0U;
    uint32_t entries_per_sec = MICROS_BLK_PART_SECTOR_SIZE / entry_size;
    uint32_t parsed_idx = 0U;
    uint64_t rem_bytes = total_entry_bytes;

    for (uint64_t s = 0U; s < entry_sectors; ++s) {
        if (!read_sector(ctx, entries_lba + s, ent_sec)) {
            return false;
        }
        size_t chunk_bytes = rem_bytes > MICROS_BLK_PART_SECTOR_SIZE
            ? MICROS_BLK_PART_SECTOR_SIZE
            : (size_t)rem_bytes;
        computed_crc = micros_blk_crc32_update(computed_crc, ent_sec, chunk_bytes);
        rem_bytes -= chunk_bytes;

        for (uint32_t e = 0U; e < entries_per_sec && parsed_idx < num_entries; ++e, ++parsed_idx) {
            const uint8_t *ep = ent_sec + (size_t)e * entry_size;

            if (bp_bytes_all_zero(ep, 16U)) {
                continue;
            }
            uint64_t first_lba = bp_r64(ep + 32U);
            uint64_t last_lba = bp_r64(ep + 40U);

            if (first_lba < first_usable || last_lba > last_usable || first_lba > last_lba) {
                return false;
            }
            uint64_t scount = (last_lba - first_lba) + 1U;
            if (parsed_idx < MICROS_BLK_PART_MAX && out->count < MICROS_BLK_PART_MAX) {
                for (uint32_t k = 0U; k < out->count; ++k) {
                    if (bp_ranges_overlap(
                            out->entries[k].start_lba, out->entries[k].sector_count,
                            first_lba, scount
                        )) {
                        return false;
                    }
                }
                struct micros_blk_part_entry *dst = &out->entries[out->count++];
                dst->part_number = (uint8_t)(parsed_idx + 1U);
                dst->mbr_type = 0xeeU;
                dst->active = 0U;
                dst->reserved0 = 0U;
                dst->start_lba = first_lba;
                dst->sector_count = scount;
            }
        }
    }
    if (computed_crc != entries_crc) {
        return false;
    }
    out->scheme = MICROS_BLK_PART_GPT;
    return true;
}

bool micros_blk_part_scan(
    uint64_t total_sectors,
    micros_blk_part_read_sector_fn read_sector,
    void *ctx,
    struct micros_blk_part_table *out
)
{
    uint8_t sec0[MICROS_BLK_PART_SECTOR_SIZE];
    bool has_gpt_protective = false;

    if (out == NULL) {
        return false;
    }
    bp_zero(out, sizeof(*out));
    if (read_sector == NULL || total_sectors < 2U) {
        return false;
    }
    if (!read_sector(ctx, 0U, sec0)) {
        return false;
    }
    if (sec0[510U] != 0x55U || sec0[511U] != 0xaaU) {
        return true; /* Unpartitioned disk */
    }
    if (bp_looks_like_fat_bpb(sec0)) {
        return true; /* Superfloppy FAT volume */
    }

    for (uint32_t i = 0U; i < 4U; ++i) {
        const uint8_t *pe = sec0 + 446U + i * 16U;
        uint8_t boot_ind = pe[0];
        uint8_t ptype = pe[4];
        uint32_t start = bp_r32(pe + 8U);
        uint32_t scount = bp_r32(pe + 12U);

        if (boot_ind != 0x00U && boot_ind != 0x80U) {
            bp_zero(out, sizeof(*out));
            return true; /* Boot sector code, not a valid MBR partition table */
        }
        if (ptype == 0x00U) {
            continue;
        }
        if (ptype == 0xeeU && start == 1U) {
            has_gpt_protective = true;
            continue;
        }
        if (ptype == 0x05U || ptype == 0x0fU || ptype == 0x85U) {
            continue; /* Extended containers skipped in v1 */
        }
        if (start == 0U || scount == 0U || (uint64_t)start >= total_sectors
            || (uint64_t)scount > total_sectors - (uint64_t)start) {
            bp_zero(out, sizeof(*out));
            return false;
        }
        for (uint32_t k = 0U; k < out->count; ++k) {
            if (bp_ranges_overlap(
                    out->entries[k].start_lba, out->entries[k].sector_count,
                    (uint64_t)start, (uint64_t)scount
                )) {
                bp_zero(out, sizeof(*out));
                return false;
            }
        }
        struct micros_blk_part_entry *dst = &out->entries[out->count++];
        dst->part_number = (uint8_t)(i + 1U);
        dst->mbr_type = ptype;
        dst->active = boot_ind == 0x80U ? 1U : 0U;
        dst->reserved0 = 0U;
        dst->start_lba = (uint64_t)start;
        dst->sector_count = (uint64_t)scount;
    }

    if (has_gpt_protective) {
        bp_zero(out, sizeof(*out));
        if (!bp_parse_gpt(total_sectors, read_sector, ctx, out)) {
            bp_zero(out, sizeof(*out));
            return false;
        }
        return true;
    }
    if (out->count > 0U) {
        out->scheme = MICROS_BLK_PART_MBR;
    }
    return true;
}
