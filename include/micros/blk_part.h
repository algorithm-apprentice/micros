#ifndef MICROS_BLK_PART_H
#define MICROS_BLK_PART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_BLK_PART_SECTOR_SIZE = 512,
    MICROS_BLK_PART_MAX = 4,
};

enum micros_blk_part_scheme {
    MICROS_BLK_PART_NONE = 0,
    MICROS_BLK_PART_MBR = 1,
    MICROS_BLK_PART_GPT = 2,
};

struct micros_blk_part_entry {
    uint8_t part_number; /* 1..MICROS_BLK_PART_MAX */
    uint8_t mbr_type;    /* MBR partition type byte, or 0xEE for GPT */
    uint8_t active;      /* 1 if MBR bootable (0x80), else 0 */
    uint8_t reserved0;
    uint64_t start_lba;
    uint64_t sector_count;
};

struct micros_blk_part_table {
    enum micros_blk_part_scheme scheme;
    uint32_t count;
    struct micros_blk_part_entry entries[MICROS_BLK_PART_MAX];
};

typedef bool (*micros_blk_part_read_sector_fn)(
    void *ctx,
    uint64_t lba,
    uint8_t out_sector[MICROS_BLK_PART_SECTOR_SIZE]
);

uint32_t micros_blk_crc32_update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t micros_blk_crc32(const uint8_t *data, size_t len);

/* Scans LBA 0 (and GPT LBA 1 + entry array when protective MBR 0xEE is present).
 * Returns true if the disk either has a valid MBR/GPT table or has no partition
 * table (scheme == MICROS_BLK_PART_NONE, e.g. raw superfloppy filesystem).
 * Returns false on I/O failure or structurally corrupt/overlapping/bad-CRC table
 * (leaving out zeroed with scheme == MICROS_BLK_PART_NONE). */
bool micros_blk_part_scan(
    uint64_t total_sectors,
    micros_blk_part_read_sector_fn read_sector,
    void *ctx,
    struct micros_blk_part_table *out
);

#endif
