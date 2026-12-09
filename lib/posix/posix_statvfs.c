#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <sys/statvfs.h>

#include "lib/runtime/memory.h"

static void sv_fill_statvfs(const struct micros_vfs_statvfs *wire, struct statvfs *buf)
{
    (void)micros_runtime_memset(buf, 0, sizeof(*buf));
    buf->f_bsize = (unsigned long)wire->bsize;
    buf->f_frsize = (unsigned long)wire->frsize;
    buf->f_blocks = (fsblkcnt_t)wire->blocks;
    buf->f_bfree = (fsblkcnt_t)wire->bfree;
    buf->f_bavail = (fsblkcnt_t)wire->bavail;
    buf->f_files = (fsfilcnt_t)wire->files;
    buf->f_ffree = (fsfilcnt_t)wire->ffree;
    buf->f_favail = (fsfilcnt_t)wire->favail;
    buf->f_fsid = (unsigned long)wire->fsid;
    buf->f_flag = 0;
    if ((wire->flag & MICROS_VFS_STATVFS_RDONLY) != 0) {
        buf->f_flag |= ST_RDONLY;
    }
    if ((wire->flag & MICROS_VFS_STATVFS_NOSUID) != 0) {
        buf->f_flag |= ST_NOSUID;
    }
    buf->f_namemax = (unsigned long)wire->namemax;
}

int statvfs(const char *restrict path, struct statvfs *restrict buf)
{
    struct micros_vfs_statvfs wire = {0};
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if (buf == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_statvfs(client, path, &wire, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    sv_fill_statvfs(&wire, buf);
    return 0;
}

int fstatvfs(int fildes, struct statvfs *buf)
{
    struct micros_vfs_statvfs wire = {0};
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (fildes < 0 || fildes >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (buf == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_fstatvfs(client, (uint32_t)fildes, &wire, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    sv_fill_statvfs(&wire, buf);
    return 0;
}
