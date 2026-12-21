#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "lib/runtime/memory.h"

static void sv_copy_str(char *dst, size_t dst_cap, const char *src, size_t len)
{
    size_t n = len < (dst_cap - 1U) ? len : (dst_cap - 1U);

    (void)micros_runtime_memcpy(dst, src, n);
    dst[n] = '\0';
}

static void sv_fill_statvfs(const struct vfs_statvfs *wire, struct statvfs *buf)
{
    (void)micros_runtime_memset(buf, 0, sizeof(*buf));
    buf->f_bsize = (unsigned long)wire->bsize;
    buf->f_frsize = (unsigned long)wire->frsize;
    buf->f_iosize = (unsigned long)wire->bsize;
    buf->f_blocks = (fsblkcnt_t)wire->blocks;
    buf->f_bfree = (fsblkcnt_t)wire->bfree;
    buf->f_bavail = (fsblkcnt_t)wire->bavail;
    buf->f_files = (fsfilcnt_t)wire->files;
    buf->f_ffree = (fsfilcnt_t)wire->ffree;
    buf->f_favail = (fsfilcnt_t)wire->favail;
    buf->f_fsid = (unsigned long)wire->fsid;
    buf->f_flag = ST_LOCAL;
    if ((wire->flag & VFS_STATVFS_RDONLY) != 0) {
        buf->f_flag |= ST_RDONLY;
    }
    if ((wire->flag & VFS_STATVFS_NOSUID) != 0) {
        buf->f_flag |= ST_NOSUID;
    }
    buf->f_namemax = (unsigned long)wire->namemax;
    sv_copy_str(buf->f_fstypename, sizeof(buf->f_fstypename), "mfs", 3U);
    sv_copy_str(buf->f_mntonname, sizeof(buf->f_mntonname), "/", 1U);
    sv_copy_str(buf->f_mntfromname, sizeof(buf->f_mntfromname), "rootfs", 6U);
}

static bool sv_prefix_matches(const char *path, const char *mp, size_t mp_len)
{
    if (mp_len == 1U && mp[0] == '/') {
        return path[0] == '/';
    }
    if (strncmp(path, mp, mp_len) != 0) {
        return false;
    }
    return path[mp_len] == '\0' || path[mp_len] == '/';
}

__attribute__((noinline))
static void sv_match_proc_mounts(const char *path, struct statvfs *buf)
{
    int saved_errno = errno;
    char line[192];
    char rbuf[64];
    char joined[192];
    int fd;
    size_t line_len = 0U;
    size_t best_len = 0U;
    bool skip_line = false;
    const char *match_path = path;

    if (path[0] != '/') {
        if (getcwd(joined, sizeof(joined)) != NULL) {
            const char *rel = path;
            size_t clen = strlen(joined);

            while (rel[0] == '.' && rel[1] == '/') {
                rel += 2;
            }
            if (rel[0] != '\0' && !(rel[0] == '.' && rel[1] == '\0')) {
                size_t rlen = strlen(rel);

                if (clen > 0U && joined[clen - 1U] != '/' && clen + 1U < sizeof(joined)) {
                    joined[clen++] = '/';
                }
                if (clen + 1U < sizeof(joined)) {
                    size_t copy = rlen < (sizeof(joined) - 1U - clen)
                        ? rlen
                        : (sizeof(joined) - 1U - clen);

                    (void)micros_runtime_memcpy(joined + clen, rel, copy);
                    clen += copy;
                }
                joined[clen] = '\0';
            }
            match_path = joined;
        } else {
            match_path = "/";
        }
    }
    fd = open("/proc/mounts", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        errno = saved_errno;
        return;
    }
    for (;;) {
        ssize_t n = read(fd, rbuf, sizeof(rbuf));

        if (n <= 0) {
            break;
        }
        for (ssize_t i = 0; i < n; ++i) {
            char ch = rbuf[i];

            if (skip_line) {
                if (ch == '\n') {
                    skip_line = false;
                }
                continue;
            }
            if (ch == '\n') {
                line[line_len] = '\0';
                if (line_len > 0U) {
                    const char *p = line;
                    const char *s1 = p;
                    size_t l1 = 0U;
                    const char *s2;
                    size_t l2 = 0U;
                    const char *s3;
                    size_t l3 = 0U;

                    while (*p != '\0' && *p != ' ' && *p != '\t') { ++p; ++l1; }
                    while (*p == ' ' || *p == '\t') { ++p; }
                    s2 = p;
                    while (*p != '\0' && *p != ' ' && *p != '\t') { ++p; ++l2; }
                    while (*p == ' ' || *p == '\t') { ++p; }
                    s3 = p;
                    while (*p != '\0' && *p != ' ' && *p != '\t') { ++p; ++l3; }
                    if (
                        l1 > 0U && l2 > 0U && l3 > 0U && l2 >= best_len
                        && sv_prefix_matches(match_path, s2, l2)
                    ) {
                        best_len = l2;
                        sv_copy_str(buf->f_mntfromname, sizeof(buf->f_mntfromname), s1, l1);
                        sv_copy_str(buf->f_mntonname, sizeof(buf->f_mntonname), s2, l2);
                        sv_copy_str(buf->f_fstypename, sizeof(buf->f_fstypename), s3, l3);
                    }
                }
                line_len = 0U;
            } else if (line_len + 1U < sizeof(line)) {
                line[line_len++] = ch;
            } else {
                line_len = 0U;
                skip_line = true;
            }
        }
    }
    (void)close(fd);
    errno = saved_errno;
}

int statvfs(const char *restrict path, struct statvfs *restrict buf)
{
    struct vfs_statvfs wire = {0};
    struct app_vfs_result res = {0};
    enum app_client_error err;
    struct app_client *client;
    int slot = -1;

    if (!plibc_check_path(path)) {
        return -1;
    }
    if (buf == NULL) {
        return plibc_set_errno(EINVAL);
    }
    client = plibc_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = app_statvfs(client, path, &wire, &res);
    plibc_release_client(slot);
    if (err != APP_CLIENT_OK || res.result != VFS_RESULT_OK) {
        return plibc_fail_vfs(err, res.result);
    }
    sv_fill_statvfs(&wire, buf);
    sv_match_proc_mounts(path, buf);
    return 0;
}

int fstatvfs(int fildes, struct statvfs *buf)
{
    struct vfs_statvfs wire = {0};
    struct app_vfs_result res = {0};
    enum app_client_error err;
    struct app_client *client;
    int slot = -1;

    if (fildes < 0 || fildes >= SPAWN_DESCRIPTOR_CAPACITY) {
        return plibc_set_errno(EBADF);
    }
    if (buf == NULL) {
        return plibc_set_errno(EINVAL);
    }
    client = plibc_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = app_fstatvfs(client, (uint32_t)fildes, &wire, &res);
    plibc_release_client(slot);
    if (err != APP_CLIENT_OK || res.result != VFS_RESULT_OK) {
        return plibc_fail_vfs(err, res.result);
    }
    sv_fill_statvfs(&wire, buf);
    return 0;
}
