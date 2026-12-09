#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>

#include "lib/runtime/memory.h"

static void stt_fill_stat_info(const struct micros_vfs_stat_info *info, struct stat *buf)
{
    (void)micros_runtime_memset(buf, 0, sizeof(*buf));
    buf->st_ino = info->ino;
    buf->st_mode = (mode_t)info->mode;
    buf->st_nlink = (nlink_t)info->nlink;
    buf->st_uid = info->uid;
    buf->st_gid = info->gid;
    buf->st_size = (off_t)info->size;
    buf->st_blksize = (blksize_t)info->blksize;
    buf->st_blocks = (blkcnt_t)info->blocks;
    buf->st_atim.tv_sec = (time_t)(info->atime_ns / MICROS_CLOCK_NS_PER_SEC);
    buf->st_atim.tv_nsec = (long)(info->atime_ns % MICROS_CLOCK_NS_PER_SEC);
    buf->st_mtim.tv_sec = (time_t)(info->mtime_ns / MICROS_CLOCK_NS_PER_SEC);
    buf->st_mtim.tv_nsec = (long)(info->mtime_ns % MICROS_CLOCK_NS_PER_SEC);
    buf->st_ctim.tv_sec = (time_t)(info->ctime_ns / MICROS_CLOCK_NS_PER_SEC);
    buf->st_ctim.tv_nsec = (long)(info->ctime_ns % MICROS_CLOCK_NS_PER_SEC);
}

int fstatat(int fd, const char *restrict path, struct stat *restrict buf, int flag)
{
    struct micros_application_vfs_result res = {0};
    struct micros_vfs_stat_info info = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if (buf == NULL || (flag & ~AT_SYMLINK_NOFOLLOW) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (!micros_posix_resolve_dirfd(fd, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_statat_info(
        client, has_dirfd, dirfd, path, (flag & AT_SYMLINK_NOFOLLOW) != 0, &info, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    stt_fill_stat_info(&info, buf);
    return 0;
}

int stat(const char *restrict path, struct stat *restrict buf)
{
    return fstatat(AT_FDCWD, path, buf, 0);
}

int lstat(const char *restrict path, struct stat *restrict buf)
{
    return fstatat(AT_FDCWD, path, buf, AT_SYMLINK_NOFOLLOW);
}

int fstat(int fd, struct stat *buf)
{
    struct micros_application_vfs_result res = {0};
    struct micros_vfs_stat_info info = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (buf == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_fstat_info(client, (uint32_t)fd, &info, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    stt_fill_stat_info(&info, buf);
    return 0;
}

int fchmodat(int fd, const char *path, mode_t mode, int flag)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if ((flag & ~AT_SYMLINK_NOFOLLOW) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (!micros_posix_resolve_dirfd(fd, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_fchmodat(
        client, has_dirfd, dirfd, path, mode & UINT32_C(07777),
        (flag & AT_SYMLINK_NOFOLLOW) != 0, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int chmod(const char *path, mode_t mode)
{
    return fchmodat(AT_FDCWD, path, mode, 0);
}

int fchmod(int fd, mode_t mode)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    err = micros_application_fchmod((uint32_t)fd, mode & UINT32_C(07777), &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

mode_t umask(mode_t mask)
{
    struct micros_application_vfs_result res = {0};

    if (
        micros_application_umask(mask & UINT32_C(0777), &res) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VFS_RESULT_OK
    ) {
        return (mode_t)res.mode;
    }
    return 0022;
}

int mkdirat(int fd, const char *path, mode_t mode)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if (!micros_posix_resolve_dirfd(fd, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_mkdirat(client, has_dirfd, dirfd, path, mode & UINT32_C(0777), &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int mkdir(const char *path, mode_t mode)
{
    return mkdirat(AT_FDCWD, path, mode);
}

int mkfifoat(int fd, const char *path, mode_t mode)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if (!micros_posix_resolve_dirfd(fd, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_mkfifoat(client, has_dirfd, dirfd, path, mode & UINT32_C(0777), &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int mkfifo(const char *path, mode_t mode)
{
    return mkfifoat(AT_FDCWD, path, mode);
}

static bool stt_prepare_utimens(const struct timespec times[2], struct micros_vfs_utimens *out)
{
    struct timespec now = {0};
    uint64_t now_ns = 0;

    (void)micros_runtime_memset(out, 0, sizeof(*out));
    if (times == NULL) {
        if (clock_gettime(CLOCK_REALTIME, &now) == 0 && now.tv_sec >= 0 && now.tv_nsec >= 0) {
            now_ns = (uint64_t)now.tv_sec * MICROS_CLOCK_NS_PER_SEC + (uint64_t)now.tv_nsec;
        }
        out->flags = MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_MTIME_SET
            | MICROS_VFS_UTIME_BOTH_NOW;
        out->atime_ns = now_ns;
        out->mtime_ns = now_ns;
        out->ctime_ns = now_ns;
        return true;
    }
    for (int i = 0; i < 2; ++i) {
        if (times[i].tv_nsec != UTIME_NOW && times[i].tv_nsec != UTIME_OMIT) {
            if (times[i].tv_nsec < 0 || times[i].tv_nsec >= (long)MICROS_CLOCK_NS_PER_SEC
                || times[i].tv_sec < 0
                || (uint64_t)times[i].tv_sec
                    > (UINT64_MAX - (uint64_t)times[i].tv_nsec) / MICROS_CLOCK_NS_PER_SEC) {
                errno = EINVAL;
                return false;
            }
        }
    }
    if (times[0].tv_nsec != UTIME_OMIT || times[1].tv_nsec != UTIME_OMIT) {
        if (clock_gettime(CLOCK_REALTIME, &now) == 0 && now.tv_sec >= 0 && now.tv_nsec >= 0) {
            now_ns = (uint64_t)now.tv_sec * MICROS_CLOCK_NS_PER_SEC + (uint64_t)now.tv_nsec;
        }
        out->ctime_ns = now_ns;
    }
    if (times[0].tv_nsec != UTIME_OMIT) {
        out->flags |= MICROS_VFS_UTIME_ATIME_SET;
        out->atime_ns = times[0].tv_nsec == UTIME_NOW
            ? now_ns
            : ((uint64_t)times[0].tv_sec * MICROS_CLOCK_NS_PER_SEC + (uint64_t)times[0].tv_nsec);
    }
    if (times[1].tv_nsec != UTIME_OMIT) {
        out->flags |= MICROS_VFS_UTIME_MTIME_SET;
        out->mtime_ns = times[1].tv_nsec == UTIME_NOW
            ? now_ns
            : ((uint64_t)times[1].tv_sec * MICROS_CLOCK_NS_PER_SEC + (uint64_t)times[1].tv_nsec);
    }
    if (times[0].tv_nsec == UTIME_NOW && times[1].tv_nsec == UTIME_NOW) {
        out->flags |= MICROS_VFS_UTIME_BOTH_NOW;
    }
    return true;
}

int utimensat(int fd, const char *path, const struct timespec times[2], int flag)
{
    struct micros_application_vfs_result res = {0};
    struct micros_vfs_utimens ut = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if ((flag & ~AT_SYMLINK_NOFOLLOW) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (!micros_posix_resolve_dirfd(fd, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    if (!stt_prepare_utimens(times, &ut)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_utimensat(
        client, has_dirfd, dirfd, path, (flag & AT_SYMLINK_NOFOLLOW) != 0, &ut, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int futimens(int fd, const struct timespec times[2])
{
    struct micros_application_vfs_result res = {0};
    struct micros_vfs_utimens ut = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (!stt_prepare_utimens(times, &ut)) {
        return -1;
    }
    err = micros_application_futimens((uint32_t)fd, &ut, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}
