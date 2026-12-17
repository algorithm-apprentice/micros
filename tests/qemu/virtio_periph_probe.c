#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(cond, code) \
    do { \
        if (!(cond)) { \
            printf("VIRTIO_PERIPH_FAIL code=%d errno=%d\n", (code), errno); \
            return (code); \
        } \
    } while (0)

static bool read_file_text(const char *path, char *buf, size_t cap, size_t *len_out)
{
    int fd = open(path, O_RDONLY);
    size_t total = 0U;

    if (fd < 0) {
        return false;
    }
    while (total + 1U < cap) {
        ssize_t n = read(fd, buf + total, cap - 1U - total);

        if (n < 0) {
            close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';
    if (len_out != NULL) {
        *len_out = total;
    }
    return true;
}

static bool parse_rng_bytes(const char *platform_text, uint64_t *bytes_out)
{
    const char *rng = strstr(platform_text, "virtio-rng ");
    const char *b;
    uint64_t val = 0U;

    if (rng == NULL) {
        return false;
    }
    b = strstr(rng, "bytes=");
    if (b == NULL) {
        return false;
    }
    b += 6;
    if (*b < '0' || *b > '9') {
        return false;
    }
    while (*b >= '0' && *b <= '9') {
        val = val * 10U + (uint64_t)(*b - '0');
        ++b;
    }
    *bytes_out = val;
    return true;
}

static char g_plat0[4096];
static char g_plat1[4096];
static char g_mounts[2048];

int main(void)
{
    uint64_t rng_bytes0 = 0U;
    uint64_t rng_bytes1 = 0U;

    /* 1. Verify /proc/platform FDT + VirtIO inventory */
    CHECK(read_file_text("/proc/platform", g_plat0, sizeof(g_plat0), NULL), 10);
    CHECK(strstr(g_plat0, "source\t\t: fdt") != NULL, 11);
    CHECK(strstr(g_plat0, "model\t\t: riscv-virtio,qemu") != NULL, 12);
    CHECK(strstr(g_plat0, "uart\t\t: ns16550a") != NULL, 13);
    CHECK(strstr(g_plat0, "rng\t\t: virtio-rng") != NULL, 14);
    CHECK(strstr(g_plat0, "(9p) tag=hostshare") != NULL, 15);
    CHECK(parse_rng_bytes(g_plat0, &rng_bytes0), 16);

    /* 2. Verify /dev/urandom and /dev/random pull live virtio-rng hardware entropy */
    {
        uint8_t u1[32], u2[32], r1[16];
        int ufd = open("/dev/urandom", O_RDONLY);
        int rfd = open("/dev/random", O_RDONLY);

        CHECK(ufd >= 0 && rfd >= 0, 20);
        CHECK(read(ufd, u1, sizeof(u1)) == (ssize_t)sizeof(u1), 21);
        CHECK(read(ufd, u2, sizeof(u2)) == (ssize_t)sizeof(u2), 22);
        CHECK(read(rfd, r1, sizeof(r1)) == (ssize_t)sizeof(r1), 23);
        CHECK(close(ufd) == 0 && close(rfd) == 0, 24);
        CHECK(memcmp(u1, u2, sizeof(u1)) != 0, 25);
        CHECK(read_file_text("/proc/platform", g_plat1, sizeof(g_plat1), NULL), 26);
        CHECK(parse_rng_bytes(g_plat1, &rng_bytes1), 27);
        CHECK(rng_bytes1 >= rng_bytes0 + 48U, 28);
    }

    /* 3. Create mountpoint & verify non-root mount rejection */
    CHECK(mkdir("/mnt9p", 0755) == 0, 30);
    {
        pid_t child = fork();

        CHECK(child >= 0, 31);
        if (child == 0) {
            if (setuid(1000) != 0) {
                _exit(32);
            }
            if (mount("hostshare", "/mnt9p", "9p", 0UL, NULL) == 0 || errno != EPERM) {
                _exit(33);
            }
            _exit(0);
        }
        int status = 0;
        CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, 34);
    }

    /* 4. Mount 9P share with standard Linux options & verify /proc/mounts */
    CHECK(mount("nosuchtag", "/mnt9p", "9p", 0UL, NULL) != 0 && (errno == ENXIO || errno == ENODEV), 40);
    CHECK(mount("hostshare", "/mnt9p", "9p", 0UL, "trans=virtio,version=9p2000.L") == 0, 41);
    {
        CHECK(read_file_text("/proc/mounts", g_mounts, sizeof(g_mounts), NULL), 42);
        CHECK(strstr(g_mounts, "hostshare /mnt9p 9p rw") != NULL, 43);
    }

    /* 5. Read host-authored seed file */
    {
        char seed[128];
        size_t slen = 0U;

        CHECK(read_file_text("/mnt9p/host_seed.txt", seed, sizeof(seed), &slen), 50);
        CHECK(slen == 19U && strcmp(seed, "hello-from-host-9p\n") == 0, 51);
    }

    /* 6. Guest create, write, fsync, readback, chmod, stat */
    {
        const char *payload = "guest-wrote-via-9p2000L\n";
        size_t plen = strlen(payload);
        int fd = open("/mnt9p/guest_write.txt", O_RDWR | O_CREAT | O_EXCL, 0644);
        char rb[64];
        struct stat st;

        CHECK(fd >= 0, 60);
        CHECK(write(fd, payload, plen) == (ssize_t)plen, 61);
        CHECK(fsync(fd) == 0, 62);
        CHECK(close(fd) == 0, 63);

        size_t rlen = 0U;
        CHECK(read_file_text("/mnt9p/guest_write.txt", rb, sizeof(rb), &rlen), 64);
        CHECK(rlen == plen && strcmp(rb, payload) == 0, 65);

        CHECK(chmod("/mnt9p/guest_write.txt", 0600) == 0, 66);
        CHECK(stat("/mnt9p/guest_write.txt", &st) == 0, 67);
        CHECK(S_ISREG(st.st_mode) && (st.st_mode & 0777U) == 0600U && (size_t)st.st_size == plen, 68);
    }

    /* 7. Subdirectory + nested file + symlink/readlink + truncate + rename + unlink */
    {
        CHECK(mkdir("/mnt9p/sub", 0755) == 0, 70);
        int nfd = open("/mnt9p/sub/nested.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        CHECK(nfd >= 0, 71);
        CHECK(write(nfd, "nested-ok\n", 10U) == 10, 72);
        CHECK(close(nfd) == 0, 73);

        CHECK(symlink("host_seed.txt", "/mnt9p/seed.lnk") == 0, 74);
        char lbuf[64];
        ssize_t llen = readlink("/mnt9p/seed.lnk", lbuf, sizeof(lbuf) - 1U);
        CHECK(llen == 13 && memcmp(lbuf, "host_seed.txt", 13U) == 0, 75);
        char through[64];
        CHECK(read_file_text("/mnt9p/seed.lnk", through, sizeof(through), NULL), 76);
        CHECK(strcmp(through, "hello-from-host-9p\n") == 0, 77);

        int tfd = open("/mnt9p/temp.txt", O_RDWR | O_CREAT | O_TRUNC, 0644);
        CHECK(tfd >= 0 && write(tfd, "0123456789", 10U) == 10 && close(tfd) == 0, 78);
        CHECK(truncate("/mnt9p/temp.txt", 5) == 0, 79);
        struct stat tst;
        CHECK(stat("/mnt9p/temp.txt", &tst) == 0 && tst.st_size == 5, 80);
        CHECK(rename("/mnt9p/temp.txt", "/mnt9p/temp2.txt") == 0, 81);
        CHECK(unlink("/mnt9p/temp2.txt") == 0, 82);
    }

    /* 8. Directory listing (opendir/readdir) + statvfs */
    {
        DIR *d = opendir("/mnt9p");
        struct dirent *de;
        bool saw_seed = false;
        bool saw_guest = false;
        bool saw_sub = false;
        bool saw_lnk = false;

        CHECK(d != NULL, 90);
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, "host_seed.txt") == 0) saw_seed = true;
            if (strcmp(de->d_name, "guest_write.txt") == 0) saw_guest = true;
            if (strcmp(de->d_name, "sub") == 0) saw_sub = true;
            if (strcmp(de->d_name, "seed.lnk") == 0) saw_lnk = true;
        }
        CHECK(closedir(d) == 0, 91);
        CHECK(saw_seed && saw_guest && saw_sub && saw_lnk, 92);

        struct statvfs sv;
        CHECK(statvfs("/mnt9p", &sv) == 0 && sv.f_bsize > 0U && sv.f_blocks > 0U, 93);
    }

    /* 9. Remount read-only -> mutation rejected with EROFS; then umount */
    CHECK(mount("hostshare", "/mnt9p", "9p", MS_REMOUNT | MS_RDONLY, NULL) == 0, 100);
    CHECK(mkdir("/mnt9p/ro_deny", 0755) != 0 && errno == EROFS, 101);
    CHECK(umount2("/mnt9p", 0) == 0, 102);
    CHECK(rmdir("/mnt9p") == 0, 103);

    {
        CHECK(read_file_text("/proc/mounts", g_mounts, sizeof(g_mounts), NULL), 104);
        CHECK(strstr(g_mounts, "/mnt9p") == NULL, 105);
    }

    printf("MICROS_VIRTIO_PERIPH_PROBE_PASS\n");
    fflush(stdout);
    return 0;
}
