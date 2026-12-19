#ifndef FAT32_H
#define FAT32_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    FAT32_SECTOR_SIZE = 512,
    FAT32_DIRENT_SIZE = 32,
    FAT32_LFN_CHARS_PER_ENTRY = 13,
    FAT32_MAX_LFN_ENTRIES = 20, /* 260 UTF-16 chars > 255 VFS name max */
    FAT32_MIN_SECTORS = 512,    /* 256 KiB */
};

#define FAT32_ATTR_READ_ONLY UINT8_C(0x01)
#define FAT32_ATTR_HIDDEN UINT8_C(0x02)
#define FAT32_ATTR_SYSTEM UINT8_C(0x04)
#define FAT32_ATTR_VOLUME_ID UINT8_C(0x08)
#define FAT32_ATTR_DIRECTORY UINT8_C(0x10)
#define FAT32_ATTR_ARCHIVE UINT8_C(0x20)
#define FAT32_ATTR_LONG_NAME UINT8_C(0x0f)
#define FAT32_ATTR_LONG_NAME_MASK UINT8_C(0x3f)

#define FAT32_CLUSTER_MASK UINT32_C(0x0fffffff)
#define FAT32_CLUSTER_FREE UINT32_C(0x00000000)
#define FAT32_CLUSTER_BAD UINT32_C(0x0ffffff7)
#define FAT32_CLUSTER_EOC_MIN UINT32_C(0x0ffffff8)
#define FAT32_CLUSTER_EOC UINT32_C(0x0fffffff)

#define FAT32_FSI_LEAD_SIG UINT32_C(0x41615252)
#define FAT32_FSI_STRUC_SIG UINT32_C(0x61417272)
#define FAT32_FSI_TRAIL_SIG UINT32_C(0xaa550000)
#define FAT32_FSI_UNKNOWN UINT32_C(0xffffffff)

struct fat32_bpb {
    uint16_t bytes_per_sector;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t num_fats;
    uint32_t total_sectors;
    uint32_t fat_sectors;
    uint32_t root_cluster;
    uint16_t fsinfo_sector;
    uint16_t backup_boot_sector;
    uint32_t first_data_sector;
    uint32_t data_clusters;
    uint32_t cluster_bytes;
    uint32_t volume_id;
    char volume_label[12];
};

struct fat32_fsinfo {
    uint32_t free_count;
    uint32_t next_free;
};

typedef bool (*fat32_write_sector_fn)(
    void *ctx,
    uint64_t lba,
    const uint8_t sector[FAT32_SECTOR_SIZE]
);

bool fat32_parse_bpb(
    const uint8_t sec0[FAT32_SECTOR_SIZE],
    uint64_t device_sectors,
    struct fat32_bpb *out
);

bool fat32_parse_fsinfo(
    const uint8_t sec[FAT32_SECTOR_SIZE],
    struct fat32_fsinfo *out
);

void fat32_build_fsinfo(
    uint8_t sec[FAT32_SECTOR_SIZE],
    uint32_t free_count,
    uint32_t next_free
);

uint64_t fat32_cluster_to_lba(const struct fat32_bpb *bpb, uint32_t cluster);
bool fat32_cluster_is_valid(const struct fat32_bpb *bpb, uint32_t cluster);

uint8_t fat32_lfn_checksum(const uint8_t short11[11]);
bool fat32_name_is_valid(const char *name, size_t len);
bool fat32_name_eq_ci(const char *a, size_t alen, const char *b, size_t blen);

/* Returns true if name is an exact canonical uppercase 8.3 name requiring no LFN entries.
 * Populates short11[11] with space-padded 8.3 representation when true. */
bool fat32_try_exact_83(const char *name, size_t len, uint8_t short11[11]);

/* Generates a canonical 8.3 short alias with numeric tail (tail >= 1 -> "~1", etc.). */
void fat32_make_short_alias(
    const char *name,
    size_t len,
    uint32_t tail,
    uint8_t short11[11]
);

/* Formats a classic 8.3 directory entry into a NUL-terminated ASCII name (honoring NT lowercase). */
size_t fat32_decode_short_name(
    const uint8_t short11[11],
    uint8_t nt_res,
    char *out,
    size_t out_cap
);

/* Encodes one VFAT LFN entry (1-based seq, is_last for highest sequence entry). */
void fat32_encode_lfn_entry(
    uint8_t entry[FAT32_DIRENT_SIZE],
    uint8_t seq,
    bool is_last,
    uint8_t checksum,
    const char *name,
    size_t name_len
);

/* Decodes 13 ASCII-compatible UTF-16LE characters from one VFAT LFN entry into out[0..12].
 * Returns number of characters before NUL terminator (0..13), or -1 on non-ASCII/invalid. */
int fat32_decode_lfn_entry(
    const uint8_t entry[FAT32_DIRENT_SIZE],
    char out_chunk[FAT32_LFN_CHARS_PER_ENTRY]
);

void fat32_unix_to_dos(int64_t epoch_sec, uint16_t *date_out, uint16_t *time_out);
int64_t fat32_dos_to_unix(uint16_t dos_date, uint16_t dos_time);

/* Formats a standard Microsoft FAT32 volume onto a block target via write_sector.
 * sectors_per_cluster == 0 selects an appropriate power-of-2 default. */
bool fat32_format(
    uint64_t total_sectors,
    uint8_t sectors_per_cluster,
    const char *label,
    uint32_t volume_id,
    fat32_write_sector_fn write_sector,
    void *ctx,
    struct fat32_bpb *bpb_out
);

#endif
