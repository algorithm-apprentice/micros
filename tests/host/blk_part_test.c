#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/blk_part.h"
#include "micros/fat32.h"

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

struct mem_disk {
    uint8_t *data;
    uint64_t sectors;
};

static bool mem_read_sector(void *ctx, uint64_t lba, uint8_t out[512])
{
    struct mem_disk *d = ctx;

    if (lba >= d->sectors) {
        return false;
    }
    memcpy(out, d->data + lba * 512U, 512U);
    return true;
}

static bool mem_write_sector(void *ctx, uint64_t lba, const uint8_t in[512])
{
    struct mem_disk *d = ctx;

    if (lba >= d->sectors) {
        return false;
    }
    memcpy(d->data + lba * 512U, in, 512U);
    return true;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4U, (uint32_t)(v >> 32));
}

static bool test_crc32_known_vector(void)
{
    const uint8_t msg[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    uint32_t c = micros_blk_crc32(msg, sizeof(msg));
    uint32_t s = micros_blk_crc32_update(micros_blk_crc32_update(0U, msg, 4U), msg + 4U, 5U);

    CHECK(c == UINT32_C(0xcbf43926));
    CHECK(s == UINT32_C(0xcbf43926));
    return true;
}

static bool test_mbr_and_superfloppy(void)
{
    static uint8_t raw[1024 * 512];
    struct mem_disk d = {.data = raw, .sectors = 1024U};
    struct micros_blk_part_table tbl;

    /* Zeroed disk -> NONE */
    memset(raw, 0, sizeof(raw));
    CHECK(micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    CHECK(tbl.scheme == MICROS_BLK_PART_NONE && tbl.count == 0U);

    /* Superfloppy FAT32 (ends in 0x55AA) -> MUST be NONE, not MBR! */
    CHECK(micros_fat32_format(d.sectors, 1U, "RAWFAT", 0x12345678U, mem_write_sector, &d, NULL));
    CHECK(micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    CHECK(tbl.scheme == MICROS_BLK_PART_NONE && tbl.count == 0U);

    /* Valid 2-partition MBR */
    memset(raw, 0, sizeof(raw));
    raw[446U + 0U] = 0x80U;
    raw[446U + 4U] = 0x0cU; /* FAT32 LBA */
    put32(raw + 446U + 8U, 64U);
    put32(raw + 446U + 12U, 400U);
    raw[446U + 16U + 0U] = 0x00U;
    raw[446U + 16U + 4U] = 0x83U; /* Linux ext2 */
    put32(raw + 446U + 16U + 8U, 464U);
    put32(raw + 446U + 16U + 12U, 500U);
    raw[510U] = 0x55U;
    raw[511U] = 0xaaU;

    CHECK(micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    CHECK(tbl.scheme == MICROS_BLK_PART_MBR && tbl.count == 2U);
    CHECK(tbl.entries[0].part_number == 1U && tbl.entries[0].start_lba == 64U
          && tbl.entries[0].sector_count == 400U && tbl.entries[0].active == 1U);
    CHECK(tbl.entries[1].part_number == 2U && tbl.entries[1].start_lba == 464U
          && tbl.entries[1].sector_count == 500U && tbl.entries[1].mbr_type == 0x83U);

    /* Overlapping MBR entries -> fail closed */
    put32(raw + 446U + 16U + 8U, 400U);
    CHECK(!micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    CHECK(tbl.scheme == MICROS_BLK_PART_NONE && tbl.count == 0U);

    /* Out-of-bounds MBR entry -> fail closed */
    put32(raw + 446U + 16U + 8U, 800U);
    put32(raw + 446U + 16U + 12U, 300U);
    CHECK(!micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    return true;
}

static void build_valid_gpt(uint8_t *raw, uint64_t total_sectors)
{
    memset(raw, 0, (size_t)total_sectors * 512U);
    /* Protective MBR at LBA 0 */
    raw[446U + 4U] = 0xeeU;
    put32(raw + 446U + 8U, 1U);
    put32(raw + 446U + 12U, (uint32_t)(total_sectors - 1U));
    raw[510U] = 0x55U;
    raw[511U] = 0xaaU;

    /* Partition entries at LBA 2..33 (128 entries * 128 B = 16384 B = 32 sectors) */
    uint8_t *ents = raw + 2U * 512U;
    /* Entry 0: LBA 64..511 */
    ents[0] = 0xebU; ents[1] = 0xd0U; /* non-zero type GUID */
    put64(ents + 32U, 64U);
    put64(ents + 40U, 511U);
    /* Entry 1: LBA 512..989 */
    ents[128U + 0U] = 0xafU; ents[128U + 1U] = 0x3dU;
    put64(ents + 128U + 32U, 512U);
    put64(ents + 128U + 40U, 989U);

    uint32_t entries_crc = micros_blk_crc32(ents, 128U * 128U);

    /* GPT header at LBA 1 */
    uint8_t *hdr = raw + 512U;
    memcpy(hdr, "EFI PART", 8U);
    put32(hdr + 8U, UINT32_C(0x00010000));
    put32(hdr + 12U, 92U);
    put64(hdr + 24U, 1U);
    put64(hdr + 32U, total_sectors - 1U);
    put64(hdr + 40U, 34U);
    put64(hdr + 48U, total_sectors - 34U);
    put64(hdr + 72U, 2U);
    put32(hdr + 80U, 128U);
    put32(hdr + 84U, 128U);
    put32(hdr + 88U, entries_crc);
    uint32_t hcrc = micros_blk_crc32(hdr, 92U);
    put32(hdr + 16U, hcrc);
}

static bool test_gpt_crc_and_bounds(void)
{
    static uint8_t raw[1024 * 512];
    struct mem_disk d = {.data = raw, .sectors = 1024U};
    struct micros_blk_part_table tbl;

    build_valid_gpt(raw, d.sectors);
    CHECK(micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    CHECK(tbl.scheme == MICROS_BLK_PART_GPT && tbl.count == 2U);
    CHECK(tbl.entries[0].part_number == 1U && tbl.entries[0].start_lba == 64U
          && tbl.entries[0].sector_count == 448U);
    CHECK(tbl.entries[1].part_number == 2U && tbl.entries[1].start_lba == 512U
          && tbl.entries[1].sector_count == 478U);

    /* Corrupt 1 bit in GPT header -> fail closed */
    raw[512U + 40U] ^= 1U;
    CHECK(!micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    CHECK(tbl.scheme == MICROS_BLK_PART_NONE && tbl.count == 0U);

    /* Corrupt 1 bit in partition entries array -> entries CRC mismatch -> fail closed */
    build_valid_gpt(raw, d.sectors);
    raw[2U * 512U + 60U] ^= 0x80U;
    CHECK(!micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    CHECK(tbl.scheme == MICROS_BLK_PART_NONE && tbl.count == 0U);

    /* Overlapping GPT partitions (with recomputed valid CRCs!) -> fail closed */
    build_valid_gpt(raw, d.sectors);
    put64(raw + 2U * 512U + 128U + 32U, 400U); /* overlaps entry 0 (64..511) */
    uint32_t ecrc = micros_blk_crc32(raw + 2U * 512U, 128U * 128U);
    put32(raw + 512U + 88U, ecrc);
    put32(raw + 512U + 16U, 0U);
    put32(raw + 512U + 16U, micros_blk_crc32(raw + 512U, 92U));
    CHECK(!micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));

    /* GPT entry #5 (index 4 >= MICROS_BLK_PART_MAX) overlapping exposed entry 0 -> fail closed */
    build_valid_gpt(raw, d.sectors);
    uint8_t *e4 = raw + 2U * 512U + 4U * 128U;
    e4[0] = 0xafU; e4[1] = 0x3dU;
    put64(e4 + 32U, 100U);
    put64(e4 + 40U, 200U);
    ecrc = micros_blk_crc32(raw + 2U * 512U, 128U * 128U);
    put32(raw + 512U + 88U, ecrc);
    put32(raw + 512U + 16U, 0U);
    put32(raw + 512U + 16U, micros_blk_crc32(raw + 512U, 92U));
    CHECK(!micros_blk_part_scan(d.sectors, mem_read_sector, &d, &tbl));
    return true;
}

int main(void)
{
    if (!test_crc32_known_vector() || !test_mbr_and_superfloppy() || !test_gpt_crc_and_bounds()) {
        return 1;
    }
    printf("blk-part: all tests passed\n");
    return 0;
}
