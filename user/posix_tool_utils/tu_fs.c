#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Pure-POSIX Microsoft FAT32 and Linux ext2 (Rev 1, EXT2_DYNAMIC_REV) formatters
 * (zero project-private headers, interoperable with Linux e2fsck -fn and vfat). */

enum {
    TU_FAT_SEC_SIZE = 512,
    TU_FAT_MIN_SECS = 512,
    TU_EXT2_SUPER_OFF = 1024,
    TU_EXT2_SUPER_SIZE = 1024,
    TU_EXT2_MAGIC = 0xef53,
    TU_EXT2_ROOT_INO = 2,
    TU_EXT2_FIRST_INO = 11,
    TU_EXT2_INODE_SIZE = 128,
    TU_EXT2_BGD_SIZE = 32,
    TU_EXT2_MAX_BS = 4096,
    TU_EXT2_MAX_GROUPS = 64,
    TU_EXT2_MIN_BYTES = 262144,
};

static bool tu_fs_write_all_at(int fd, off_t off, const uint8_t *buf, size_t len)
{
    size_t done = 0U;

    while (done < len) {
        ssize_t w = pwrite(fd, buf + done, len - done, off + (off_t)done);

        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (w == 0) {
            return false;
        }
        done += (size_t)w;
    }
    return true;
}

static bool tu_fs_open_target(
    const char *path,
    uint64_t min_bytes,
    int *fd_out,
    uint64_t *size_out
)
{
    struct stat st;
    int fd = open(path, O_RDWR);

    if (fd < 0) {
        (void)fprintf(stderr, "mkfs: cannot open '%s': %s\n", path, strerror(errno));
        return false;
    }
    if (fstat(fd, &st) != 0) {
        (void)fprintf(stderr, "mkfs: cannot stat '%s': %s\n", path, strerror(errno));
        (void)close(fd);
        return false;
    }
    if (!S_ISREG(st.st_mode) && !S_ISBLK(st.st_mode)) {
        (void)fprintf(stderr, "mkfs: '%s' is neither a regular file nor a block device\n", path);
        (void)close(fd);
        return false;
    }
    uint64_t sz = st.st_size > 0 ? (uint64_t)st.st_size : 0U;
    if (sz == 0U) {
        off_t end = lseek(fd, 0, SEEK_END);
        if (end > 0) {
            sz = (uint64_t)end;
        }
    }
    if (sz < min_bytes) {
        (void)fprintf(
            stderr, "mkfs: '%s' too small (%llu bytes, minimum %llu)\n",
            path, (unsigned long long)sz, (unsigned long long)min_bytes
        );
        (void)close(fd);
        return false;
    }
    *fd_out = fd;
    *size_out = sz;
    return true;
}

static void tu_fs_random_bytes(uint8_t *dst, size_t len)
{
    int rfd = open("/dev/urandom", O_RDONLY);
    size_t got = 0U;

    if (rfd >= 0) {
        while (got < len) {
            ssize_t n = read(rfd, dst + got, len - got);
            if (n <= 0) {
                break;
            }
            got += (size_t)n;
        }
        (void)close(rfd);
    }
    if (got < len) {
        uint64_t s = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32) ^ UINT64_C(0x9e3779b97f4a7c15);
        for (size_t i = got; i < len; ++i) {
            s ^= s >> 12;
            s ^= s << 25;
            s ^= s >> 27;
            dst[i] = (uint8_t)((s * UINT64_C(0x2545f4914f6cdd1d)) >> 56);
        }
    }
}

static bool tu_fat_write_sec(int fd, uint64_t lba, const uint8_t sec[TU_FAT_SEC_SIZE])
{
    return tu_fs_write_all_at(fd, (off_t)(lba * TU_FAT_SEC_SIZE), sec, TU_FAT_SEC_SIZE);
}

int tu_cmd_mkfs_vfat(int argc, char **argv)
{
    const char *label = NULL;
    uint8_t spc = 0U;
    bool quiet = false;
    const char *target = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            label = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            const char *arg = argv[++i];
            char *end = NULL;
            long v = strtol(arg, &end, 10);
            if (arg[0] == '\0' || end == NULL || *end != '\0' || v <= 0 || v > 64 || (v & (v - 1)) != 0) {
                (void)fprintf(stderr, "mkfs.vfat: invalid sectors-per-cluster\n");
                return 1;
            }
            spc = (uint8_t)v;
        } else if (strcmp(argv[i], "-F") == 0 && i + 1 < argc) {
            if (strcmp(argv[++i], "32") != 0) {
                (void)fprintf(stderr, "mkfs.vfat: only FAT32 (-F 32) is supported\n");
                return 1;
            }
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "usage: mkfs.vfat [-F 32] [-n LABEL] [-s SPC] [-q] <device>\n");
            return 1;
        } else if (target == NULL) {
            target = argv[i];
        } else {
            (void)fprintf(stderr, "mkfs.vfat: unexpected argument '%s'\n", argv[i]);
            return 1;
        }
    }
    if (target == NULL) {
        (void)fprintf(stderr, "usage: mkfs.vfat [-F 32] [-n LABEL] [-s SPC] [-q] <device>\n");
        return 1;
    }

    int fd = -1;
    uint64_t sz = 0U;
    if (!tu_fs_open_target(target, (uint64_t)TU_FAT_MIN_SECS * TU_FAT_SEC_SIZE, &fd, &sz)) {
        return 1;
    }
    uint64_t total_sectors = sz / TU_FAT_SEC_SIZE;
    if (total_sectors > UINT32_MAX) {
        total_sectors = UINT32_MAX;
    }
    if (spc == 0U) {
        spc = total_sectors <= 131072U ? 1U : (total_sectors <= 524288U ? 4U : 8U);
    }
    const uint16_t rsvd = 32U;
    const uint8_t num_fats = 2U;
    uint64_t avail = total_sectors - rsvd;
    uint64_t denom = (uint64_t)spc * 128U + num_fats;
    uint64_t fat_sz = (avail + (uint64_t)spc * 2U + denom - 1U) / denom;
    if (fat_sz == 0U) {
        fat_sz = 1U;
    }
    while (rsvd + num_fats * fat_sz < total_sectors) {
        uint64_t dclus = (total_sectors - rsvd - num_fats * fat_sz) / spc;
        if (fat_sz * 128U >= dclus + 2U) {
            break;
        }
        ++fat_sz;
    }
    uint64_t first_data = (uint64_t)rsvd + (uint64_t)num_fats * fat_sz;
    uint64_t data_clus = first_data < total_sectors ? ((total_sectors - first_data) / spc) : 0U;
    if (data_clus < 2U || data_clus > UINT64_C(0x0ffffff4)) {
        (void)close(fd);
        (void)fprintf(stderr, "mkfs.vfat: invalid geometry for '%s'\n", target);
        return 1;
    }

    uint8_t vlab[11];
    memset(vlab, ' ', sizeof(vlab));
    if (label != NULL && label[0] != '\0') {
        size_t pos = 0U;
        for (size_t i = 0U; label[i] != '\0' && pos < 11U; ++i) {
            char c = label[i];
            if (c >= 'a' && c <= 'z') {
                c = (char)(c - ('a' - 'A'));
            }
            if (c >= 0x20 && c <= 0x7e) {
                vlab[pos++] = (uint8_t)c;
            }
        }
    } else {
        memcpy(vlab, "NO NAME    ", 11U);
    }

    uint8_t vid_bytes[4];
    tu_fs_random_bytes(vid_bytes, sizeof(vid_bytes));
    uint32_t vol_id = tu_r32(vid_bytes);
    if (vol_id == 0U) {
        vol_id = UINT32_C(0x4d494331);
    }

    uint8_t sec[TU_FAT_SEC_SIZE];
    bool ok = true;
    memset(sec, 0, sizeof(sec));
    for (uint16_t s = 0U; ok && s < rsvd; ++s) {
        ok = tu_fat_write_sec(fd, s, sec);
    }
    if (ok) {
        memset(sec, 0, sizeof(sec));
        sec[0] = 0xebU; sec[1] = 0x58U; sec[2] = 0x90U;
        memcpy(sec + 3U, "MICROS  ", 8U);
        tu_w16(sec + 11U, TU_FAT_SEC_SIZE);
        sec[13U] = spc;
        tu_w16(sec + 14U, rsvd);
        sec[16U] = num_fats;
        sec[21U] = 0xf8U;
        tu_w16(sec + 24U, 63U);
        tu_w16(sec + 26U, 255U);
        tu_w32(sec + 32U, (uint32_t)total_sectors);
        tu_w32(sec + 36U, (uint32_t)fat_sz);
        tu_w32(sec + 44U, 2U);
        tu_w16(sec + 48U, 1U);
        tu_w16(sec + 50U, 6U);
        sec[64U] = 0x80U;
        sec[66U] = 0x29U;
        tu_w32(sec + 67U, vol_id);
        memcpy(sec + 71U, vlab, 11U);
        memcpy(sec + 82U, "FAT32   ", 8U);
        sec[510U] = 0x55U; sec[511U] = 0xaaU;
        ok = tu_fat_write_sec(fd, 0U, sec) && tu_fat_write_sec(fd, 6U, sec);
    }
    if (ok) {
        memset(sec, 0, sizeof(sec));
        tu_w32(sec + 0U, UINT32_C(0x41615252));
        tu_w32(sec + 484U, UINT32_C(0x61417272));
        tu_w32(sec + 488U, (uint32_t)(data_clus - 1U));
        tu_w32(sec + 492U, 3U);
        tu_w32(sec + 508U, UINT32_C(0xaa550000));
        ok = tu_fat_write_sec(fd, 1U, sec) && tu_fat_write_sec(fd, 7U, sec);
    }
    for (uint8_t f = 0U; ok && f < num_fats; ++f) {
        uint64_t fbase = (uint64_t)rsvd + (uint64_t)f * fat_sz;
        memset(sec, 0, sizeof(sec));
        tu_w32(sec + 0U, UINT32_C(0x0ffffff8));
        tu_w32(sec + 4U, UINT32_C(0x0fffffff));
        tu_w32(sec + 8U, UINT32_C(0x0fffffff));
        ok = tu_fat_write_sec(fd, fbase, sec);
        memset(sec, 0, sizeof(sec));
        for (uint64_t s = 1U; ok && s < fat_sz; ++s) {
            ok = tu_fat_write_sec(fd, fbase + s, sec);
        }
    }
    if (ok) {
        memset(sec, 0, sizeof(sec));
        if (label != NULL && label[0] != '\0') {
            memcpy(sec, vlab, 11U);
            sec[11U] = 0x08U;
        }
        ok = tu_fat_write_sec(fd, first_data, sec);
        memset(sec, 0, sizeof(sec));
        for (uint8_t s = 1U; ok && s < spc; ++s) {
            ok = tu_fat_write_sec(fd, first_data + s, sec);
        }
    }
    if (ok) {
        (void)fsync(fd);
    }
    (void)close(fd);
    if (!ok) {
        (void)fprintf(stderr, "mkfs.vfat: write error formatting '%s'\n", target);
        return 1;
    }
    if (!quiet) {
        (void)printf(
            "mkfs.vfat: formatted %s: %u sectors (%u KiB), %u clusters (%u B/cluster)\n",
            target, (unsigned)total_sectors, (unsigned)(total_sectors / 2U),
            (unsigned)data_clus, (unsigned)(spc * TU_FAT_SEC_SIZE)
        );
    }
    return 0;
}

static bool tu_e2_is_pow(uint32_t n, uint32_t base)
{
    if (n == 0U) {
        return false;
    }
    while (n > 1U) {
        if ((n % base) != 0U) {
            return false;
        }
        n /= base;
    }
    return true;
}

static bool tu_e2_has_super(uint32_t g)
{
    return g == 0U || g == 1U || tu_e2_is_pow(g, 3U) || tu_e2_is_pow(g, 5U) || tu_e2_is_pow(g, 7U);
}

static void tu_e2_bm_set(uint8_t *bm, uint32_t bit)
{
    bm[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
}

int tu_cmd_mkfs_ext2(int argc, char **argv)
{
    const char *label = NULL;
    uint32_t bs = 0U;
    bool quiet = false;
    const char *target = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc) {
            label = argv[++i];
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            const char *arg = argv[++i];
            char *end = NULL;
            long v = strtol(arg, &end, 10);
            if (arg[0] == '\0' || end == NULL || *end != '\0'
                || (v != 1024 && v != 2048 && v != 4096)) {
                (void)fprintf(stderr, "mkfs.ext2: block size must be 1024, 2048, or 4096\n");
                return 1;
            }
            bs = (uint32_t)v;
        } else if (strcmp(argv[i], "-F") == 0) {
            /* Accepted */
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "usage: mkfs.ext2 [-b 1024|2048|4096] [-L LABEL] [-F] [-q] <device>\n");
            return 1;
        } else if (target == NULL) {
            target = argv[i];
        } else {
            (void)fprintf(stderr, "mkfs.ext2: unexpected argument '%s'\n", argv[i]);
            return 1;
        }
    }
    if (target == NULL) {
        (void)fprintf(stderr, "usage: mkfs.ext2 [-b 1024|2048|4096] [-L LABEL] [-F] [-q] <device>\n");
        return 1;
    }

    int fd = -1;
    uint64_t sz = 0U;
    if (!tu_fs_open_target(target, TU_EXT2_MIN_BYTES, &fd, &sz)) {
        return 1;
    }
    if (bs == 0U) {
        bs = sz <= UINT64_C(4194304) ? 1024U : 4096U;
    }
    uint32_t log_bs = bs == 1024U ? 0U : (bs == 2048U ? 1U : 2U);
    uint64_t total_blocks64 = sz / bs;
    if (total_blocks64 > UINT32_MAX || total_blocks64 < 64U) {
        (void)close(fd);
        (void)fprintf(stderr, "mkfs.ext2: invalid size for '%s'\n", target);
        return 1;
    }
    uint32_t first_data = bs == 1024U ? 1U : 0U;
    uint32_t blocks_cnt = (uint32_t)total_blocks64;
    uint32_t bpg = bs * 8U;
    uint64_t groups64 = ((uint64_t)(blocks_cnt - first_data) + (uint64_t)bpg - 1U) / (uint64_t)bpg;
    if (groups64 == 0U || groups64 > TU_EXT2_MAX_GROUPS) {
        (void)close(fd);
        (void)fprintf(stderr, "mkfs.ext2: unsupported group count for '%s'\n", target);
        return 1;
    }
    uint32_t groups = (uint32_t)groups64;

    uint32_t g0_blocks = (blocks_cnt - first_data) < bpg ? (blocks_cnt - first_data) : bpg;
    uint32_t ipb = bs / TU_EXT2_INODE_SIZE;
    uint32_t target_ipg = (g0_blocks * (bs / 1024U)) / 4U;
    if (target_ipg < 64U) target_ipg = 64U;
    if (target_ipg > bpg) target_ipg = bpg;
    uint32_t align_i = ipb > 8U ? ipb : 8U;
    uint32_t ipg = ((target_ipg + align_i - 1U) / align_i) * align_i;
    uint32_t itbl_blocks = ipg / ipb;
    uint32_t bgdt_blocks = (groups * TU_EXT2_BGD_SIZE + bs - 1U) / bs;

    while (itbl_blocks > 2U && (1U + bgdt_blocks + 2U + itbl_blocks + 8U) > (g0_blocks / 2U)) {
        ipg = (ipg / 2U / align_i) * align_i;
        if (ipg < align_i || ipg < 16U) {
            ipg = align_i < 16U ? 16U : align_i;
            itbl_blocks = ipg / ipb;
            break;
        }
        itbl_blocks = ipg / ipb;
    }
    if (groups > 1U) {
        uint32_t last_g = groups - 1U;
        uint32_t last_start = first_data + last_g * bpg;
        uint32_t last_len = blocks_cnt - last_start;
        uint32_t last_meta = (tu_e2_has_super(last_g) ? (1U + bgdt_blocks) : 0U) + 2U + itbl_blocks;
        if (last_len <= last_meta + 4U) {
            blocks_cnt = last_start;
            --groups;
            bgdt_blocks = (groups * TU_EXT2_BGD_SIZE + bs - 1U) / bs;
        }
    }

    uint8_t *blk = (uint8_t *)calloc(1U, TU_EXT2_MAX_BS);
    uint8_t *sb_raw = (uint8_t *)calloc(1U, TU_EXT2_SUPER_SIZE);
    uint8_t *bgdt = (uint8_t *)calloc(TU_EXT2_MAX_GROUPS, TU_EXT2_BGD_SIZE);
    uint32_t *g_bbm = (uint32_t *)calloc(TU_EXT2_MAX_GROUPS, sizeof(uint32_t));
    uint32_t *g_ibm = (uint32_t *)calloc(TU_EXT2_MAX_GROUPS, sizeof(uint32_t));
    uint32_t *g_itb = (uint32_t *)calloc(TU_EXT2_MAX_GROUPS, sizeof(uint32_t));
    uint16_t *g_fbl = (uint16_t *)calloc(TU_EXT2_MAX_GROUPS, sizeof(uint16_t));
    if (blk == NULL || sb_raw == NULL || bgdt == NULL || g_bbm == NULL || g_ibm == NULL || g_itb == NULL || g_fbl == NULL) {
        free(blk); free(sb_raw); free(bgdt); free(g_bbm); free(g_ibm); free(g_itb); free(g_fbl);
        (void)close(fd);
        return 1;
    }

    uint32_t total_free_blks = 0U;
    uint32_t total_free_inos = 0U;
    uint32_t root_data_blk = 0U;
    bool ok = true;

    for (uint32_t g = 0U; g < groups; ++g) {
        uint32_t g_start = first_data + g * bpg;
        uint32_t g_len = (g + 1U == groups) ? (blocks_cnt - g_start) : bpg;
        uint32_t cur = g_start + (tu_e2_has_super(g) ? (1U + bgdt_blocks) : 0U);
        g_bbm[g] = cur++;
        g_ibm[g] = cur++;
        g_itb[g] = cur;
        cur += itbl_blocks;
        uint32_t used = cur - g_start;
        if (g == 0U) {
            root_data_blk = cur++;
            ++used;
        }
        if (used >= g_len) {
            ok = false;
            break;
        }
        g_fbl[g] = (uint16_t)(g_len - used);
        uint16_t fino = (uint16_t)(g == 0U ? (ipg - 10U) : ipg);
        uint16_t udirs = (uint16_t)(g == 0U ? 1U : 0U);
        total_free_blks += g_fbl[g];
        total_free_inos += fino;

        uint8_t *be = bgdt + (size_t)g * TU_EXT2_BGD_SIZE;
        tu_w32(be + 0U, g_bbm[g]);
        tu_w32(be + 4U, g_ibm[g]);
        tu_w32(be + 8U, g_itb[g]);
        tu_w16(be + 12U, g_fbl[g]);
        tu_w16(be + 14U, fino);
        tu_w16(be + 16U, udirs);
    }

    uint8_t uuid[16];
    tu_fs_random_bytes(uuid, sizeof(uuid));
    uuid[6] = (uint8_t)((uuid[6] & 0x0fU) | 0x40U);
    uuid[8] = (uint8_t)((uuid[8] & 0x3fU) | 0x80U);
    time_t now_t = time(NULL);
    uint32_t now_u32 = now_t > 0 ? (uint32_t)now_t : UINT32_C(1700000000);

    tu_w32(sb_raw + 0U, groups * ipg);
    tu_w32(sb_raw + 4U, blocks_cnt);
    tu_w32(sb_raw + 12U, total_free_blks);
    tu_w32(sb_raw + 16U, total_free_inos);
    tu_w32(sb_raw + 20U, first_data);
    tu_w32(sb_raw + 24U, log_bs);
    tu_w32(sb_raw + 28U, log_bs);
    tu_w32(sb_raw + 32U, bpg);
    tu_w32(sb_raw + 36U, bpg);
    tu_w32(sb_raw + 40U, ipg);
    tu_w32(sb_raw + 48U, now_u32);
    tu_w16(sb_raw + 54U, UINT16_C(0xffff));
    tu_w16(sb_raw + 56U, TU_EXT2_MAGIC);
    tu_w16(sb_raw + 58U, 1U); /* VALID_FS */
    tu_w16(sb_raw + 60U, 1U); /* ERRORS_CONTINUE */
    tu_w32(sb_raw + 64U, now_u32);
    tu_w32(sb_raw + 76U, 1U); /* DYNAMIC_REV */
    tu_w32(sb_raw + 84U, TU_EXT2_FIRST_INO);
    tu_w16(sb_raw + 88U, TU_EXT2_INODE_SIZE);
    tu_w32(sb_raw + 96U, 0x0002U); /* INCOMPAT_FILETYPE */
    tu_w32(sb_raw + 100U, 0x0001U); /* RO_COMPAT_SPARSE_SUPER */
    memcpy(sb_raw + 104U, uuid, 16U);
    if (label != NULL) {
        for (size_t i = 0U; i < 16U && label[i] != '\0'; ++i) {
            sb_raw[120U + i] = (uint8_t)label[i];
        }
    }

    if (ok && bs == 1024U) {
        memset(blk, 0, bs);
        ok = tu_fs_write_all_at(fd, 0, blk, bs);
    }
    for (uint32_t g = 0U; ok && g < groups; ++g) {
        uint32_t g_start = first_data + g * bpg;
        uint32_t g_len = (g + 1U == groups) ? (blocks_cnt - g_start) : bpg;

        if (tu_e2_has_super(g)) {
            memset(blk, 0, bs);
            tu_w16(sb_raw + 90U, (uint16_t)g);
            size_t soff = (g == 0U && bs > 1024U) ? TU_EXT2_SUPER_OFF : 0U;
            memcpy(blk + soff, sb_raw, TU_EXT2_SUPER_SIZE);
            ok = tu_fs_write_all_at(fd, (off_t)((uint64_t)g_start * bs), blk, bs);
            for (uint32_t b = 0U; ok && b < bgdt_blocks; ++b) {
                memset(blk, 0, bs);
                size_t src_off = (size_t)b * bs;
                size_t tot = (size_t)groups * TU_EXT2_BGD_SIZE;
                size_t cn = src_off < tot ? (tot - src_off) : 0U;
                if (cn > bs) cn = bs;
                memcpy(blk, bgdt + src_off, cn);
                ok = tu_fs_write_all_at(fd, (off_t)((uint64_t)(g_start + 1U + b) * bs), blk, bs);
            }
        }
        /* Block bitmap */
        uint32_t used = g_len - g_fbl[g];
        memset(blk, 0, bs);
        for (uint32_t bit = 0U; bit < used; ++bit) tu_e2_bm_set(blk, bit);
        for (uint32_t bit = g_len; bit < bs * 8U; ++bit) tu_e2_bm_set(blk, bit);
        if (ok) ok = tu_fs_write_all_at(fd, (off_t)((uint64_t)g_bbm[g] * bs), blk, bs);
        /* Inode bitmap */
        memset(blk, 0, bs);
        if (g == 0U) {
            for (uint32_t bit = 0U; bit < 10U; ++bit) tu_e2_bm_set(blk, bit);
        }
        for (uint32_t bit = ipg; bit < bs * 8U; ++bit) tu_e2_bm_set(blk, bit);
        if (ok) ok = tu_fs_write_all_at(fd, (off_t)((uint64_t)g_ibm[g] * bs), blk, bs);
        /* Inode table */
        for (uint32_t tb = 0U; ok && tb < itbl_blocks; ++tb) {
            memset(blk, 0, bs);
            if (g == 0U && tb == 0U) {
                uint8_t *ri = blk + TU_EXT2_INODE_SIZE; /* inode 2 */
                tu_w16(ri + 0U, UINT16_C(0x41ed)); /* S_IFDIR | 0755 */
                tu_w32(ri + 4U, bs);
                tu_w32(ri + 8U, now_u32);
                tu_w32(ri + 12U, now_u32);
                tu_w32(ri + 16U, now_u32);
                tu_w16(ri + 26U, 2U);
                tu_w32(ri + 28U, bs / 512U);
                tu_w32(ri + 40U, root_data_blk);
            }
            ok = tu_fs_write_all_at(fd, (off_t)((uint64_t)(g_itb[g] + tb) * bs), blk, bs);
        }
    }
    if (ok) {
        memset(blk, 0, bs);
        tu_w32(blk + 0U, TU_EXT2_ROOT_INO);
        tu_w16(blk + 4U, 12U);
        blk[6U] = 1U; blk[7U] = 2U; blk[8U] = (uint8_t)'.';
        tu_w32(blk + 12U, TU_EXT2_ROOT_INO);
        tu_w16(blk + 16U, (uint16_t)(bs - 12U));
        blk[18U] = 2U; blk[19U] = 2U; blk[20U] = (uint8_t)'.'; blk[21U] = (uint8_t)'.';
        ok = tu_fs_write_all_at(fd, (off_t)((uint64_t)root_data_blk * bs), blk, bs);
    }
    if (ok) {
        (void)fsync(fd);
    }
    free(blk); free(sb_raw); free(bgdt); free(g_bbm); free(g_ibm); free(g_itb); free(g_fbl);
    (void)close(fd);
    if (!ok) {
        (void)fprintf(stderr, "mkfs.ext2: write error formatting '%s'\n", target);
        return 1;
    }
    if (!quiet) {
        (void)printf(
            "mkfs.ext2: formatted %s: %u blocks (%u B/block), %u inodes, %u groups\n",
            target, blocks_cnt, bs, groups * ipg, groups
        );
    }
    return 0;
}
