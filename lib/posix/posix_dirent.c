#include "lib/posix/posix_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lib/runtime/memory.h"

enum {
    DIR_RECORD_BATCH_MAX = MICROS_VFS_TRANSFER_MAX / MICROS_VFS_DIRECTORY_RECORD_SIZE,
};

struct __micros_dir {
    int fd;
    size_t count;
    size_t index;
    uint64_t next_ino;
    struct micros_vfs_directory_record records[DIR_RECORD_BATCH_MAX];
    struct dirent current;
};

static unsigned char dir_mode_to_dtype(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFREG: return DT_REG;
    case S_IFDIR: return DT_DIR;
    case S_IFIFO: return DT_FIFO;
    case S_IFCHR: return DT_CHR;
    case S_IFBLK: return DT_BLK;
    case S_IFLNK: return DT_LNK;
    case S_IFSOCK: return DT_SOCK;
    default: return DT_UNKNOWN;
    }
}

_Static_assert(
    offsetof(struct posix_dent, d_ino) == 0
        && offsetof(struct posix_dent, d_reclen) == 8
        && offsetof(struct posix_dent, d_type) == 10
        && offsetof(struct posix_dent, d_name) == MICROS_VFS_POSIX_DENT_HEADER_SIZE
        && _Alignof(struct posix_dent) == MICROS_VFS_POSIX_DENT_ALIGN,
    "struct posix_dent layout must match VFS POSIX getdents wire packing"
);

DIR *fdopendir(int fd)
{
    struct stat st;
    int fl;
    DIR *dir;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        errno = EBADF;
        return NULL;
    }
    fl = fcntl(fd, F_GETFL);
    if (fl < 0) {
        return NULL;
    }
    if ((fl & O_ACCMODE) != O_RDONLY && (fl & O_ACCMODE) != O_RDWR) {
        errno = EBADF;
        return NULL;
    }
    if (fstat(fd, &st) != 0) {
        return NULL;
    }
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return NULL;
    }
    dir = (DIR *)calloc(1, sizeof(*dir));
    if (dir == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    dir->fd = fd;
    return dir;
}

DIR *opendir(const char *name)
{
    int fd;
    DIR *dir;

    if (!micros_posix_check_path(name)) {
        return NULL;
    }
    fd = open(name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return NULL;
    }
    dir = fdopendir(fd);
    if (dir == NULL) {
        int saved = errno;

        (void)close(fd);
        errno = saved;
    }
    return dir;
}

struct dirent *readdir(DIR *dirp)
{
    const struct micros_vfs_directory_record *rec;

    if (dirp == NULL) {
        errno = EBADF;
        return NULL;
    }
    if (dirp->index >= dirp->count) {
        struct micros_application_vfs_result res = {0};
        struct micros_application_client *client;
        enum micros_application_client_error err;
        int slot = -1;

        client = micros_posix_acquire_client(&slot);
        if (client == NULL) {
            return NULL;
        }
        err = micros_application_getdents(
            client, (uint32_t)dirp->fd,
            DIR_RECORD_BATCH_MAX * MICROS_VFS_DIRECTORY_RECORD_SIZE, &res
        );
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
            micros_posix_release_client(slot);
            (void)micros_posix_fail_vfs(err, res.result);
            return NULL;
        }
        if (res.count == 0) {
            micros_posix_release_client(slot);
            return NULL;
        }
        dirp->count = res.count / MICROS_VFS_DIRECTORY_RECORD_SIZE;
        if (dirp->count > DIR_RECORD_BATCH_MAX) {
            dirp->count = DIR_RECORD_BATCH_MAX;
        }
        (void)micros_runtime_memcpy(
            dirp->records,
            client->page,
            dirp->count * sizeof(dirp->records[0])
        );
        micros_posix_release_client(slot);
        dirp->index = 0;
        if (dirp->count == 0) {
            return NULL;
        }
    }
    rec = &dirp->records[dirp->index++];
    dirp->current.d_ino = ++dirp->next_ino;
    dirp->current.d_type = dir_mode_to_dtype(rec->mode);
    {
        size_t len = rec->name_length < sizeof(dirp->current.d_name) - 1U
            ? rec->name_length : sizeof(dirp->current.d_name) - 1U;

        (void)micros_runtime_memcpy(dirp->current.d_name, rec->name, len);
        dirp->current.d_name[len] = '\0';
    }
    return &dirp->current;
}

void rewinddir(DIR *dirp)
{
    int saved_errno;

    if (dirp == NULL) {
        return;
    }
    saved_errno = errno;
    if (lseek(dirp->fd, 0, SEEK_SET) == 0) {
        dirp->count = 0;
        dirp->index = 0;
        dirp->next_ino = 0;
    }
    errno = saved_errno;
}

int closedir(DIR *dirp)
{
    int fd;

    if (dirp == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    fd = dirp->fd;
    free(dirp);
    return close(fd);
}

int dirfd(DIR *dirp)
{
    if (dirp == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    return dirp->fd;
}

ssize_t posix_getdents(int fildes, void *buf, size_t nbyte, int flags)
{
    struct micros_application_vfs_result res = {0};
    struct micros_application_client *client = NULL;
    enum micros_application_client_error err;
    size_t chunk;
    int slot = -1;

    if (flags != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (fildes < 0 || fildes >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (nbyte > 0 && buf == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    chunk = nbyte > MICROS_VFS_TRANSFER_MAX ? MICROS_VFS_TRANSFER_MAX : nbyte;
    if (chunk > 0) {
        client = micros_posix_acquire_client(&slot);
        if (client == NULL) {
            return -1;
        }
    }
    err = micros_application_getdents_posix(client, (uint32_t)fildes, chunk, &res);
    if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_OK && res.count > 0) {
        (void)micros_runtime_memcpy(buf, client->page, res.count);
    }
    if (slot >= 0) {
        micros_posix_release_client(slot);
    }
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK) {
            if (res.result == MICROS_VFS_RESULT_ACCESS) {
                return micros_posix_set_errno(EBADF);
            }
            if (res.result == MICROS_VFS_RESULT_RANGE) {
                return micros_posix_set_errno(EINVAL);
            }
        }
        return micros_posix_fail_vfs(err, res.result);
    }
    return (ssize_t)res.count;
}
