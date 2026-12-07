#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <sys/stat.h>

#include "lib/runtime/memory.h"

static void stt_fill_stat(const struct micros_application_vfs_result *res, struct stat *buf)
{
    (void)micros_runtime_memset(buf, 0, sizeof(*buf));
    buf->st_ino = res->position;
    buf->st_mode = (mode_t)res->mode;
    buf->st_nlink = S_ISDIR(res->mode) ? 2U : 1U;
    buf->st_uid = res->uid;
    buf->st_gid = res->gid;
    buf->st_size = (off_t)res->count;
    buf->st_blksize = 4096;
    buf->st_blocks = (blkcnt_t)((res->count + 511U) / 512U);
}

int stat(const char *restrict path, struct stat *restrict buf)
{
    struct micros_application_vfs_result res;
    enum micros_application_client_error err;

    if (path == NULL || buf == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_stat(&micros_posix_client, path, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    stt_fill_stat(&res, buf);
    return 0;
}

int lstat(const char *restrict path, struct stat *restrict buf)
{
    return stat(path, buf);
}

int fstat(int fd, struct stat *buf)
{
    struct micros_application_vfs_result res;
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (buf == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_fstat((uint32_t)fd, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    stt_fill_stat(&res, buf);
    return 0;
}

int chmod(const char *path, mode_t mode)
{
    struct micros_application_vfs_result res;
    enum micros_application_client_error err;

    if (path == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_chmod(&micros_posix_client, path, mode & UINT32_C(07777), &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int fchmod(int fd, mode_t mode)
{
    struct micros_application_vfs_result res;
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
    struct micros_application_vfs_result res;

    if (
        micros_application_umask(mask & UINT32_C(0777), &res) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VFS_RESULT_OK
    ) {
        return (mode_t)res.mode;
    }
    return 0022;
}

int mkdir(const char *path, mode_t mode)
{
    struct micros_application_vfs_result res;
    enum micros_application_client_error err;

    if (path == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_mkdir(&micros_posix_client, path, mode & UINT32_C(0777), &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int mkfifo(const char *path, mode_t mode)
{
    struct micros_application_vfs_result res;
    enum micros_application_client_error err;

    if (path == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_mkfifo(&micros_posix_client, path, mode & UINT32_C(0777), &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}
