#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "micros/ext2.h"
#include "micros/fat32.h"

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

struct mem_vol {
    uint8_t *buf;
    size_t len;
};

static bool vol_write_sector(void *ctx, uint64_t lba, const uint8_t sec[512])
{
    struct mem_vol *v = ctx;

    if ((lba + 1U) * 512U > v->len) {
        return false;
    }
    memcpy(v->buf + lba * 512U, sec, 512U);
    return true;
}

static bool vol_write_block(void *ctx, uint32_t blk, const uint8_t *data, uint32_t bs)
{
    struct mem_vol *v = ctx;
    size_t off = (size_t)blk * (size_t)bs;

    if (off + bs > v->len) {
        return false;
    }
    memcpy(v->buf + off, data, bs);
    return true;
}

static bool test_fat32_format_and_lfn(void)
{
    static uint8_t img[2048 * 512]; /* 1 MiB */
    struct mem_vol v = {.buf = img, .len = sizeof(img)};
    struct micros_fat32_bpb bpb;
    struct micros_fat32_bpb reparsed;
    struct micros_fat32_fsinfo fsi;

    memset(img, 0xcc, sizeof(img));
    CHECK(micros_fat32_format(2048U, 1U, "MICROS_VOL", 0xdeadbeefU, vol_write_sector, &v, &bpb));
    CHECK(micros_fat32_parse_bpb(img, 2048U, &reparsed));
    CHECK(reparsed.bytes_per_sector == 512U && reparsed.sectors_per_cluster == 1U
          && reparsed.num_fats == 2U && reparsed.root_cluster == 2U
          && reparsed.data_clusters == bpb.data_clusters);

    /* Backup boot sector at sector 6 matches sector 0 byte-for-byte */
    CHECK(memcmp(img, img + 6U * 512U, 512U) == 0);
    /* FAT1 == FAT2 byte-for-byte */
    CHECK(memcmp(
        img + (size_t)bpb.reserved_sectors * 512U,
        img + (size_t)(bpb.reserved_sectors + bpb.fat_sectors) * 512U,
        (size_t)bpb.fat_sectors * 512U
    ) == 0);
    /* FSInfo valid and free_count == data_clusters - 1 */
    CHECK(micros_fat32_parse_fsinfo(img + 512U, &fsi));
    CHECK(fsi.free_count == bpb.data_clusters - 1U && fsi.next_free == 3U);

    /* Corrupt boot sig -> parse rejects */
    img[511U] = 0x00U;
    CHECK(!micros_fat32_parse_bpb(img, 2048U, &reparsed));

    /* 8.3 & VFAT LFN round-trip */
    uint8_t s11[11];
    CHECK(micros_fat32_try_exact_83("README.TXT", 10U, s11));
    CHECK(memcmp(s11, "README  TXT", 11U) == 0);
    CHECK(!micros_fat32_try_exact_83("readme.txt", 10U, s11)); /* lowercase -> LFN */
    CHECK(!micros_fat32_try_exact_83("long_mixed_file_name.tar.gz", 27U, s11));
    CHECK(!micros_fat32_name_is_valid("bad:name", 8U));
    CHECK(!micros_fat32_name_is_valid("trail.", 6U));
    CHECK(!micros_fat32_name_is_valid("..", 2U));

    micros_fat32_make_short_alias("Hello_World_2026.txt", 20U, 1U, s11);
    CHECK(memcmp(s11, "HELLO_~1TXT", 11U) == 0);
    uint8_t cksum = micros_fat32_lfn_checksum(s11);

    uint8_t lfn2[32];
    uint8_t lfn1[32];
    char c1[13];
    char c2[13];
    const char *long_name = "Hello_World_2026.txt";
    micros_fat32_encode_lfn_entry(lfn2, 2U, true, cksum, long_name, strlen(long_name));
    micros_fat32_encode_lfn_entry(lfn1, 1U, false, cksum, long_name, strlen(long_name));
    CHECK(lfn2[0] == 0x42U && lfn1[0] == 0x01U && lfn1[13] == cksum && lfn2[13] == cksum);
    int n1 = micros_fat32_decode_lfn_entry(lfn1, c1);
    int n2 = micros_fat32_decode_lfn_entry(lfn2, c2);
    CHECK(n1 == 13 && n2 == 7);
    char rebuilt[32];
    memcpy(rebuilt, c1, 13U);
    memcpy(rebuilt + 13U, c2, 7U);
    rebuilt[20U] = '\0';
    CHECK(strcmp(rebuilt, long_name) == 0);
    CHECK(micros_fat32_name_eq_ci("Hello_World_2026.TXT", 20U, long_name, 20U));

    /* DOS timestamp round-trip (2026-12-17 14:30:20 UTC = 1797517820) */
    uint16_t ddate = 0U;
    uint16_t dtime = 0U;
    int64_t epoch = INT64_C(1797517820);
    micros_fat32_unix_to_dos(epoch, &ddate, &dtime);
    CHECK(micros_fat32_dos_to_unix(ddate, dtime) == epoch);
    return true;
}

static bool run_e2fsck_if_present(const uint8_t *img, size_t len)
{
    if (access("/usr/sbin/e2fsck", X_OK) != 0) {
        return true;
    }
    char path[] = "/tmp/micros-ext2-test-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) {
        return false;
    }
    size_t off = 0U;
    while (off < len) {
        ssize_t w = write(fd, img + off, len - off);
        if (w <= 0) {
            close(fd);
            unlink(path);
            return false;
        }
        off += (size_t)w;
    }
    close(fd);

    char cmd[256];
    snprintf(cmd, sizeof(cmd), "/usr/sbin/e2fsck -fn %s", path);
    int rc = system(cmd);
    unlink(path);
    if (rc != 0) {
        fprintf(stderr, "e2fsck -fn failed (rc=%d) for len=%zu\n", rc, len);
        return false;
    }
    return true;
}

static bool test_ext2_format_all_block_sizes_and_multigroup(void)
{
    const uint32_t sizes[3] = {1024U, 2048U, 4096U};
    const size_t img_lens[3] = {512U * 1024U, 1024U * 1024U, 2048U * 1024U};

    for (size_t i = 0U; i < 3U; ++i) {
        uint8_t *img = calloc(1U, img_lens[i]);
        struct mem_vol v = {.buf = img, .len = img_lens[i]};
        struct micros_ext2_super sb;
        struct micros_ext2_super reparsed;

        CHECK(img != NULL);
        CHECK(micros_ext2_format(
            img_lens[i], sizes[i], "MICROS_E2", NULL, 1700000000U, vol_write_block, &v, &sb
        ));
        CHECK(sb.block_size == sizes[i] && sb.group_count == 1U);
        CHECK(micros_ext2_parse_super(img + MICROS_EXT2_SUPER_OFFSET, img_lens[i], &reparsed));
        CHECK(reparsed.blocks_count == sb.blocks_count && reparsed.free_blocks_count == sb.free_blocks_count);

        /* Validate BGD 0 */
        struct micros_ext2_bgd bgd;
        micros_ext2_decode_bgd(img + (size_t)reparsed.bgdt_first_block * reparsed.block_size, &bgd);
        CHECK(micros_ext2_validate_bgd(&reparsed, 0U, &bgd));
        CHECK(bgd.used_dirs_count == 1U);

        /* Real Linux e2fsck -fn zero-error check! */
        CHECK(run_e2fsck_if_present(img, img_lens[i]));
        free(img);
    }

    /* Multi-group 10 MiB ext2 with 1024-byte blocks (2 block groups, sparse-super backup in group 1) */
    size_t mg_len = 10U * 1024U * 1024U;
    uint8_t *mg = calloc(1U, mg_len);
    struct mem_vol mv = {.buf = mg, .len = mg_len};
    struct micros_ext2_super msb;
    CHECK(mg != NULL);
    CHECK(micros_ext2_format(mg_len, 1024U, "MULTI_E2", NULL, 1700000000U, vol_write_block, &mv, &msb));
    CHECK(msb.group_count == 2U);
    CHECK(run_e2fsck_if_present(mg, mg_len));

    /* Incompatible feature flag MUST fail closed on parse */
    mg[MICROS_EXT2_SUPER_OFFSET + 96U] |= 0x40U; /* EXT4_FEATURE_INCOMPAT_EXTENTS */
    CHECK(!micros_ext2_parse_super(mg + MICROS_EXT2_SUPER_OFFSET, mg_len, &msb));
    /* Unknown RO-compat feature parses with has_unknown_ro_compat == true */
    mg[MICROS_EXT2_SUPER_OFFSET + 96U] &= (uint8_t)~0x40U;
    mg[MICROS_EXT2_SUPER_OFFSET + 100U] |= 0x80U;
    CHECK(micros_ext2_parse_super(mg + MICROS_EXT2_SUPER_OFFSET, mg_len, &msb));
    CHECK(msb.has_unknown_ro_compat);
    /* Out-of-bounds s_first_ino > s_inodes_count MUST fail closed */
    mg[MICROS_EXT2_SUPER_OFFSET + 84U] = 0xffU;
    mg[MICROS_EXT2_SUPER_OFFSET + 85U] = 0xffU;
    mg[MICROS_EXT2_SUPER_OFFSET + 86U] = 0xffU;
    mg[MICROS_EXT2_SUPER_OFFSET + 87U] = 0x7fU;
    CHECK(!micros_ext2_parse_super(mg + MICROS_EXT2_SUPER_OFFSET, mg_len, &msb));
    free(mg);

    /* Crafted FAT32 LFN containing '/' MUST be rejected by decode */
    {
        uint8_t bad_lfn[MICROS_FAT32_DIRENT_SIZE];
        char dec[MICROS_FAT32_LFN_CHARS_PER_ENTRY];
        micros_fat32_encode_lfn_entry(bad_lfn, 1U, true, 0x42U, "evil/name.txt", 13U);
        CHECK(micros_fat32_decode_lfn_entry(bad_lfn, dec) < 0);
    }

    /* 256-byte ext2 inode encoding MUST preserve extended bytes [128..255] */
    {
        uint8_t raw_ino[256];
        struct micros_ext2_inode in;
        memset(raw_ino, 0x5a, sizeof(raw_ino));
        memset(&in, 0, sizeof(in));
        in.mode = UINT16_C(0x81a4);
        in.links_count = 1U;
        in.size = 42U;
        micros_ext2_encode_inode(raw_ino, 256U, &in);
        for (size_t k = 128U; k < 256U; ++k) {
            CHECK(raw_ino[k] == 0x5aU);
        }
    }
    return true;
}

int main(void)
{
    if (!test_fat32_format_and_lfn() || !test_ext2_format_all_block_sizes_and_multigroup()) {
        return 1;
    }
    printf("fat32-ext2: all tests passed\n");
    return 0;
}
