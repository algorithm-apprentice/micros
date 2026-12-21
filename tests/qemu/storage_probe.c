#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/blkdev.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include "user/posix_tool_utils/tu_core.h"

/* Minimal little-endian helpers required by user/posix_tool_utils/tu_fs.c */
uint32_t tu_r32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

void tu_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

void tu_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

#define CHECK(cond, code) \
    do { \
        if (!(cond)) { \
            printf("STORAGE_PROBE_FAIL code=%d errno=%d\n", (code), errno); \
            return (code); \
        } \
    } while (0)

static bool read_all_file(const char *path, uint8_t *buf, size_t cap, size_t *out_len)
{
    int fd = open(path, O_RDONLY);
    size_t got = 0U;

    if (fd < 0) {
        return false;
    }
    while (got < cap) {
        ssize_t n = read(fd, buf + got, cap - got);
        if (n < 0) {
            close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    close(fd);
    *out_len = got;
    return true;
}

static bool write_all_file(const char *path, const uint8_t *buf, size_t len, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    size_t done = 0U;

    if (fd < 0) {
        return false;
    }
    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n <= 0) {
            close(fd);
            return false;
        }
        done += (size_t)n;
    }
    if (fsync(fd) != 0) {
        close(fd);
        return false;
    }
    return close(fd) == 0;
}

static int verify_nonroot_denials(const char *mnt_dir)
{
    pid_t child = fork();
    CHECK(child >= 0, 15);
    if (child == 0) {
        if (setuid(1000) != 0) {
            _exit(16);
        }
        if (mount("/dev/vda1", mnt_dir, "vfat", 0, NULL) == 0 || errno != EPERM) {
            _exit(17);
        }
        if (mount("/dev/vda2", mnt_dir, "ext2", 0, NULL) == 0 || errno != EPERM) {
            _exit(18);
        }
        if (open("/dev/vda1", O_RDONLY) >= 0 || errno != EACCES) {
            _exit(19);
        }
        _exit(0);
    }
    int st = 0;
    CHECK(waitpid(child, &st, 0) == child && WIFEXITED(st) && WEXITSTATUS(st) == 0, 20);
    return 0;
}

static uint8_t g_fat_big[9000];
static uint8_t g_e2_big[20000];
static uint8_t g_rd_buf[20480];
static char g_text_buf[4096];

static void fill_patterns(void)
{
    for (size_t i = 0U; i < sizeof(g_fat_big); ++i) {
        g_fat_big[i] = (uint8_t)((i * 29U + 13U) & 0xffU);
    }
    for (size_t i = 0U; i < sizeof(g_e2_big); ++i) {
        g_e2_big[i] = (uint8_t)(((i * 19U) ^ 0x6bU) & 0xffU);
    }
}

static const char *k_slow_sym_target =
    "sub/./././././././././././././././././././././././././././././././././hard_indirect.bin";

static __attribute__((noinline)) int run_boot1(void)
{
    size_t n = 0U;
    struct stat st;
    static struct statvfs sv;

    /* 1. Verify /proc/blk & /dev devices (vda GPT + vdb MBR) */
    CHECK(read_all_file("/proc/blk", (uint8_t *)g_text_buf, sizeof(g_text_buf) - 1U, &n), 10);
    g_text_buf[n] = '\0';
    CHECK(strstr(g_text_buf, "vdisk\tvda\tonline") != NULL, 11);
    CHECK(strstr(g_text_buf, "vdisk\tvdb\tonline") != NULL, 12);
    CHECK(strstr(g_text_buf, "part\tvda1\tgpt") != NULL, 13);
    CHECK(strstr(g_text_buf, "part\tvdb2\tmbr") != NULL, 14);
    CHECK(stat("/dev/vda1", &st) == 0 && S_ISBLK(st.st_mode) && st.st_size == 512 * 1024, 21);
    CHECK(stat("/dev/vda2", &st) == 0 && S_ISBLK(st.st_mode) && st.st_size == 1024 * 1024, 22);
    CHECK(stat("/dev/vdb1", &st) == 0 && S_ISBLK(st.st_mode) && st.st_size == 512 * 1024, 23);
    CHECK(stat("/dev/vdb2", &st) == 0 && S_ISBLK(st.st_mode) && st.st_size == 1024 * 1024, 24);

    CHECK(mkdir("/m_fat", 0755) == 0, 25);
    CHECK(mkdir("/m_e2", 0755) == 0, 26);
    CHECK(mkdir("/m_busy", 0755) == 0, 27);
    if (verify_nonroot_denials("/m_fat") != 0) {
        return 28;
    }

    /* 2. Host-seeded GPT /dev/vda1 (FAT32 + VFAT LFN) */
    CHECK(mount("/dev/vda1", "/m_fat", "vfat", 0, NULL) == 0, 30);
    /* Whole-disk mount MUST fail EBUSY while partition is mounted */
    CHECK(mount("/dev/vda", "/m_busy", "vfat", 0, NULL) != 0 && errno == EBUSY, 31);
    CHECK(read_all_file("/m_fat/Host_Seed_LFN.txt", g_rd_buf, sizeof(g_rd_buf) - 1U, &n), 32);
    g_rd_buf[n] = '\0';
    CHECK(strcmp((char *)g_rd_buf, "hello-from-host-fat32\n") == 0, 33);
    /* Case-insensitive lookup works */
    CHECK(stat("/m_fat/host_seed_lfn.txt", &st) == 0 && st.st_size == 22, 34);
    /* Guest LFN writes + nested dir + 9000-byte multi-cluster payload + chmod RO */
    CHECK(write_all_file(
        "/m_fat/Guest_Boot1_Report.txt", (const uint8_t *)"guest-fat32-persisted\n", 22U, 0644
    ), 35);
    CHECK(mkdir("/m_fat/Sub_Dir", 0755) == 0, 36);
    CHECK(write_all_file("/m_fat/Sub_Dir/Temp_Name.bin", g_fat_big, sizeof(g_fat_big), 0644), 37);
    CHECK(rename("/m_fat/Sub_Dir/Temp_Name.bin", "/m_fat/Sub_Dir/Nested_Payload.bin") == 0, 38);
    CHECK(chmod("/m_fat/Guest_Boot1_Report.txt", 0444) == 0, 39);
    CHECK(stat("/m_fat/Guest_Boot1_Report.txt", &st) == 0 && (st.st_mode & 0777U) == 0444U, 40);
    CHECK(symlink("Host_Seed_LFN.txt", "/m_fat/nope.lnk") != 0 && errno == ENOTSUP, 41);
    CHECK(statvfs("/m_fat", &sv) == 0 && sv.f_blocks > 0 && sv.f_bfree <= sv.f_blocks, 42);
    /* Remount RO -> EROFS */
    CHECK(mount("/dev/vda1", "/m_fat", "vfat", MS_REMOUNT | MS_RDONLY, NULL) == 0, 43);
    CHECK(open("/m_fat/ro_fail.txt", O_WRONLY | O_CREAT, 0644) < 0 && errno == EROFS, 44);
    CHECK(umount("/m_fat") == 0, 45);

    /* 3. Host-seeded GPT /dev/vda2 (Linux mkfs.ext2) */
    CHECK(mount("/dev/vda2", "/m_e2", "ext2", 0, NULL) == 0, 50);
    CHECK(read_all_file("/m_e2/host_seed.txt", g_rd_buf, sizeof(g_rd_buf) - 1U, &n), 51);
    g_rd_buf[n] = '\0';
    CHECK(strcmp((char *)g_rd_buf, "hello-from-host-ext2\n") == 0, 52);
    CHECK(read_all_file("/m_e2/sub/nested.txt", g_rd_buf, sizeof(g_rd_buf) - 1U, &n), 53);
    g_rd_buf[n] = '\0';
    CHECK(strcmp((char *)g_rd_buf, "host-nested-ext2\n") == 0, 54);
    /* Write 20 KiB indirect-block file, hardlink, fast + slow symlinks, FIFO, open-unlink */
    CHECK(write_all_file("/m_e2/guest_indirect.bin", g_e2_big, sizeof(g_e2_big), 0640), 55);
    CHECK(link("/m_e2/guest_indirect.bin", "/m_e2/sub/hard_indirect.bin") == 0, 56);
    CHECK(symlink("sub/hard_indirect.bin", "/m_e2/fast.lnk") == 0, 57);
    CHECK(symlink(k_slow_sym_target, "/m_e2/slow.lnk") == 0, 58);
    CHECK(mkfifo("/m_e2/test.fifo", 0644) == 0, 59);
    {
        int efd = open("/m_e2/ephem.tmp", O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(efd >= 0, 60);
        CHECK(write(efd, "ephemeral", 9U) == 9, 61);
        CHECK(unlink("/m_e2/ephem.tmp") == 0, 62);
        CHECK(close(efd) == 0, 63);
    }
    CHECK(statvfs("/m_e2", &sv) == 0 && sv.f_blocks > 0 && sv.f_bfree <= sv.f_blocks, 64);
    CHECK(mount("/dev/vda2", "/m_e2", "ext2", MS_REMOUNT | MS_RDONLY, NULL) == 0, 65);
    CHECK(open("/m_e2/ro_fail.txt", O_WRONLY | O_CREAT, 0644) < 0 && errno == EROFS, 66);
    CHECK(umount("/m_e2") == 0, 67);

    /* 4. Format MBR /dev/vdb1 (mkfs.vfat) & /dev/vdb2 (mkfs.ext2) ON-GUEST and populate! */
    {
        char *av_fat[] = {"mkfs.vfat", "-F", "32", "-n", "GUESTFAT", "-s", "1", "-q", "/dev/vdb1", NULL};
        char *av_e2[] = {"mkfs.ext2", "-b", "1024", "-L", "GUESTE2", "-F", "-q", "/dev/vdb2", NULL};
        CHECK(tu_cmd_mkfs_vfat(9, av_fat) == 0, 70);
        CHECK(tu_cmd_mkfs_ext2(8, av_e2) == 0, 71);
    }
    CHECK(mount("/dev/vdb1", "/m_fat", "vfat", 0, NULL) == 0, 72);
    CHECK(write_all_file(
        "/m_fat/Guest_Created_FAT32.txt", (const uint8_t *)"mkfs-vfat-on-guest-ok\n", 22U, 0644
    ), 73);
    CHECK(umount("/m_fat") == 0, 74);

    CHECK(mount("/dev/vdb2", "/m_e2", "ext2", 0, NULL) == 0, 75);
    CHECK(write_all_file(
        "/m_e2/guest_ext2.txt", (const uint8_t *)"mkfs-ext2-on-guest-ok\n", 22U, 0644
    ), 76);
    CHECK(link("/m_e2/guest_ext2.txt", "/m_e2/guest_ext2_hard.txt") == 0, 77);
    CHECK(symlink("guest_ext2.txt", "/m_e2/e2.lnk") == 0, 78);
    CHECK(umount("/m_e2") == 0, 79);

    /* 5. Loopback MBR-partitioned image -> /dev/loop0 + /dev/loop0p1 over tmpfs */
    CHECK(mkdir("/m_tmplp", 0755) == 0, 80);
    CHECK(mount("tmpfs", "/m_tmplp", "tmpfs", 0, "size=64k") == 0, 81);
    {
        int lfd = open("/m_tmplp/loop.img", O_RDWR | O_CREAT | O_TRUNC, 0600);
        static uint8_t zblk[4096];
        CHECK(lfd >= 0, 82);
        memset(zblk, 0, sizeof(zblk));
        /* Sector 0: valid MBR with 1 partition (LBA 16..63, 48 sectors = 24 KiB) */
        zblk[446U + 4U] = 0x83U;
        tu_w32(zblk + 446U + 8U, 16U);
        tu_w32(zblk + 446U + 12U, 48U);
        zblk[510U] = 0x55U;
        zblk[511U] = 0xaaU;
        CHECK(write(lfd, zblk, sizeof(zblk)) == (ssize_t)sizeof(zblk), 83);
        memset(zblk, 0, sizeof(zblk));
        for (int b = 1; b < 8; ++b) {
            CHECK(write(lfd, zblk, sizeof(zblk)) == (ssize_t)sizeof(zblk), 83);
        }
        CHECK(close(lfd) == 0, 84);
    }
    int lslot = -1;
    CHECK(micros_loop_attach(-1, "/m_tmplp/loop.img", 0U, &lslot) == 0 && lslot == 0, 85);
    {
        struct stat pst;
        CHECK(stat("/dev/loop0p1", &pst) == 0 && S_ISBLK(pst.st_mode) && pst.st_size == 48 * 512, 86);
        int pfd = open("/dev/loop0p1", O_RDWR);
        CHECK(pfd >= 0, 87);
        CHECK(pwrite(pfd, "LOOP-PART-QEMU-OK", 17U, 0) == 17, 88);
        CHECK(fsync(pfd) == 0, 89);
        memset(g_rd_buf, 0, 32U);
        CHECK(pread(pfd, g_rd_buf, 17U, 0) == 17 && memcmp(g_rd_buf, "LOOP-PART-QEMU-OK", 17U) == 0, 90);
        /* Detach MUST fail EBUSY while /dev/loop0p1 is open */
        CHECK(micros_loop_detach(0) != 0 && errno == EBUSY, 91);
        CHECK(close(pfd) == 0, 92);
    }
    CHECK(micros_loop_detach(0) == 0, 96);
    CHECK(stat("/dev/loop0p1", &st) != 0 && errno == ENOENT, 97);
    CHECK(unlink("/m_tmplp/loop.img") == 0, 97);
    CHECK(umount("/m_tmplp") == 0, 98);

    CHECK(rmdir("/m_tmplp") == 0 && rmdir("/m_busy") == 0 && rmdir("/m_e2") == 0 && rmdir("/m_fat") == 0, 99);
    printf("MICROS_STORAGE_BOOT1_PASS\n");
    return 0;
}

static __attribute__((noinline)) int run_boot2(void)
{
    size_t n = 0U;
    struct stat st;
    char lbuf[256];
    ssize_t ln;

    CHECK(mkdir("/m_fat", 0755) == 0 && mkdir("/m_e2", 0755) == 0, 100);
    if (verify_nonroot_denials("/m_fat") != 0) {
        return 101;
    }

    /* 1. Verify GPT /dev/vda1 FAT32 persisted across cold reboot */
    CHECK(mount("/dev/vda1", "/m_fat", "vfat", 0, NULL) == 0, 110);
    CHECK(read_all_file("/m_fat/Host_Seed_LFN.txt", g_rd_buf, 64U, &n) && n == 22U
          && memcmp(g_rd_buf, "hello-from-host-fat32\n", 22U) == 0, 111);
    CHECK(read_all_file("/m_fat/Guest_Boot1_Report.txt", g_rd_buf, 64U, &n) && n == 22U
          && memcmp(g_rd_buf, "guest-fat32-persisted\n", 22U) == 0, 112);
    CHECK(stat("/m_fat/Guest_Boot1_Report.txt", &st) == 0 && (st.st_mode & 0777U) == 0444U, 113);
    CHECK(read_all_file("/m_fat/Sub_Dir/Nested_Payload.bin", g_rd_buf, sizeof(g_fat_big), &n)
          && n == sizeof(g_fat_big) && memcmp(g_rd_buf, g_fat_big, sizeof(g_fat_big)) == 0, 114);
    CHECK(umount("/m_fat") == 0, 115);

    /* 2. Verify GPT /dev/vda2 ext2 persisted across cold reboot */
    CHECK(mount("/dev/vda2", "/m_e2", "ext2", 0, NULL) == 0, 120);
    CHECK(read_all_file("/m_e2/host_seed.txt", g_rd_buf, 64U, &n) && n == 21U
          && memcmp(g_rd_buf, "hello-from-host-ext2\n", 21U) == 0, 121);
    CHECK(stat("/m_e2/guest_indirect.bin", &st) == 0 && (st.st_mode & 0777U) == 0640U
          && st.st_nlink == 2 && st.st_size == (off_t)sizeof(g_e2_big), 122);
    CHECK(read_all_file("/m_e2/slow.lnk", g_rd_buf, sizeof(g_e2_big), &n)
          && n == sizeof(g_e2_big) && memcmp(g_rd_buf, g_e2_big, sizeof(g_e2_big)) == 0, 123);
    ln = readlink("/m_e2/fast.lnk", lbuf, sizeof(lbuf) - 1U);
    CHECK(ln == 21 && memcmp(lbuf, "sub/hard_indirect.bin", 21U) == 0, 124);
    ln = readlink("/m_e2/slow.lnk", lbuf, sizeof(lbuf) - 1U);
    CHECK(ln == (ssize_t)strlen(k_slow_sym_target)
          && memcmp(lbuf, k_slow_sym_target, (size_t)ln) == 0, 125);
    CHECK(stat("/m_e2/test.fifo", &st) == 0 && S_ISFIFO(st.st_mode), 126);
    CHECK(stat("/m_e2/ephem.tmp", &st) != 0 && errno == ENOENT, 127);
    CHECK(umount("/m_e2") == 0, 128);

    /* 3. Verify guest-formatted MBR /dev/vdb1 (FAT32) & /dev/vdb2 (ext2) persisted! */
    CHECK(mount("/dev/vdb1", "/m_fat", "vfat", 0, NULL) == 0, 130);
    CHECK(read_all_file("/m_fat/Guest_Created_FAT32.txt", g_rd_buf, 64U, &n) && n == 22U
          && memcmp(g_rd_buf, "mkfs-vfat-on-guest-ok\n", 22U) == 0, 131);
    CHECK(umount("/m_fat") == 0, 132);

    CHECK(mount("/dev/vdb2", "/m_e2", "ext2", 0, NULL) == 0, 135);
    CHECK(read_all_file("/m_e2/e2.lnk", g_rd_buf, 64U, &n) && n == 22U
          && memcmp(g_rd_buf, "mkfs-ext2-on-guest-ok\n", 22U) == 0, 136);
    CHECK(stat("/m_e2/guest_ext2_hard.txt", &st) == 0 && st.st_nlink == 2, 137);
    CHECK(umount("/m_e2") == 0, 138);

    CHECK(rmdir("/m_e2") == 0 && rmdir("/m_fat") == 0, 140);
    printf("MICROS_STORAGE_BOOT2_PASS\n");
    return 0;
}

int main(int argc, char **argv)
{
    fill_patterns();
    if (argc >= 2 && strcmp(argv[1], "boot2") == 0) {
        return run_boot2();
    }
    return run_boot1();
}
