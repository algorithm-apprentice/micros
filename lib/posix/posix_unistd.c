#include "lib/posix/posix_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <sys/blkdev.h>
#include <sys/mount.h>
#include <sys/swap.h>
#include <unistd.h>

#include "lib/runtime/memory.h"
#include "micros/termios.h"

static ssize_t fail_transfer(enum micros_application_client_error error, enum micros_vfs_result result)
{
    if (error == MICROS_APPLICATION_CLIENT_OK && result == MICROS_VFS_RESULT_ACCESS) {
        return micros_posix_set_errno(EBADF);
    }
    return micros_posix_fail_vfs(error, result);
}

static __attribute__((noinline)) ssize_t read_timed(
    uint32_t fd, uint8_t *buffer, size_t count, size_t received, uint32_t timing, uint64_t deadline,
    sig_atomic_t signal_epoch
)
{
    const uint64_t poll_interval = UINT64_C(5000000);
    size_t minimum = timing >> 8;
    uint8_t interval = minimum == 0 ? 0 : (uint8_t)timing;

    if (minimum == 0) {
        minimum = 1;
    }
    if (minimum > count) {
        minimum = count;
    }
    while (received < minimum) {
        struct micros_application_vfs_result result;
        int slot;

        if (signal_epoch != micros_posix_signal_epoch) {
            return received == 0 ? micros_posix_set_errno(EINTR) : (ssize_t)received;
        }
        struct micros_application_client *client = micros_posix_acquire_client(&slot);

        if (client == NULL) {
            return received == 0 ? -1 : (ssize_t)received;
        }
        enum micros_application_client_error error = micros_application_read_before(
            client, fd, count - received, deadline, interval, &result
        );
        if (error == MICROS_APPLICATION_CLIENT_OK && result.result == MICROS_VFS_RESULT_OK && result.count != 0) {
            memcpy(buffer + received, client->page, result.count);
        }
        micros_posix_release_client(slot);

        if (error != MICROS_APPLICATION_CLIENT_OK
            || (result.result != MICROS_VFS_RESULT_OK && result.result != MICROS_VFS_RESULT_AGAIN)) {
            return received != 0 ? (ssize_t)received : fail_transfer(
                error, error == MICROS_APPLICATION_CLIENT_OK ? result.result : MICROS_VFS_RESULT_IO
            );
        }
        if (result.result == MICROS_VFS_RESULT_OK) {
            if (result.count == 0) {
                break;
            }
            received += (size_t)result.count;
            if (received >= minimum) {
                break;
            }
            deadline = result.position + interval * MICROS_TTY_TICKS_PER_DECISECOND;
        }
        if (signal_epoch != micros_posix_signal_epoch) {
            return received == 0 ? micros_posix_set_errno(EINTR) : (ssize_t)received;
        }
        struct micros_application_time_result wait;

        error = micros_application_clock_nanosleep(MICROS_CLOCK_MONOTONIC, 0, 0, poll_interval, &wait);
        if (error != MICROS_APPLICATION_CLIENT_OK || wait.result != MICROS_PM_RESULT_OK) {
            return received != 0 ? (ssize_t)received : micros_posix_fail_pm(
                error, error == MICROS_APPLICATION_CLIENT_OK ? wait.result : MICROS_PM_RESULT_STATE
            );
        }
    }
    return (ssize_t)received;
}

ssize_t read(int fd, void *buf, size_t count)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;
    sig_atomic_t signal_epoch = micros_posix_signal_epoch;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (count == 0) {
        return 0;
    }
    if (buf == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (count > MICROS_VFS_TRANSFER_MAX) {
        count = MICROS_VFS_TRANSFER_MAX;
    }
    if (micros_posix_pthread_hooks != NULL
        && micros_posix_pthread_hooks->io_wait_hook(fd, false) != 0) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_read(client, (uint32_t)fd, count, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK
        || (res.result != MICROS_VFS_RESULT_OK && res.result != MICROS_VFS_RESULT_TIMED_WAIT)) {
        micros_posix_release_client(slot);
        return fail_transfer(err, err == MICROS_APPLICATION_CLIENT_OK ? res.result : MICROS_VFS_RESULT_IO);
    }
    if (res.count > 0) {
        (void)micros_runtime_memcpy(buf, client->page, res.count);
    }
    size_t received = (size_t)res.count;
    uint32_t timing = res.mode;
    micros_posix_release_client(slot);
    if (timing != 0) {
        return read_timed((uint32_t)fd, buf, count, received, timing, res.position, signal_epoch);
    }
    return (ssize_t)received;
}

ssize_t micros_posix_write_chunk(
    int fd,
    const void *buf,
    size_t count,
    bool raise_sigxfsz
)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    uint32_t chunk;
    int slot = -1;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (count == 0) {
        return 0;
    }
    if (buf == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    chunk = count > MICROS_VFS_TRANSFER_MAX ? MICROS_VFS_TRANSFER_MAX : (uint32_t)count;
    if (micros_posix_pthread_hooks != NULL
        && micros_posix_pthread_hooks->io_wait_hook(fd, true) != 0) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_write(client, (uint32_t)fd, (const uint8_t *)buf, chunk, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_BROKEN_PIPE) {
            struct micros_application_pm_result pm_res = {0};

            (void)micros_application_kill((uint64_t)getpid(), SIGPIPE, &pm_res);
        } else if (
            raise_sigxfsz
            && err == MICROS_APPLICATION_CLIENT_OK
            && res.result == MICROS_VFS_RESULT_FILE_TOO_LARGE
        ) {
            struct micros_application_pm_result pm_res = {0};

            (void)micros_application_kill((uint64_t)getpid(), SIGXFSZ, &pm_res);
        }
        return fail_transfer(err, res.result);
    }
    return (ssize_t)res.count;
}

ssize_t write(int fd, const void *buf, size_t count)
{
    return micros_posix_write_chunk(fd, buf, count, true);
}

ssize_t pread(int fd, void *buf, size_t count, off_t offset)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client = NULL;
    size_t chunk;
    int slot = -1;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (offset < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (count > 0 && buf == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    chunk = count > MICROS_VFS_TRANSFER_MAX ? MICROS_VFS_TRANSFER_MAX : count;
    if (chunk > 0) {
        client = micros_posix_acquire_client(&slot);
        if (client == NULL) {
            return -1;
        }
    }
    err = micros_application_map_pread(
        client, (uint32_t)fd, MICROS_VFS_MAP_IO_USER_FD, offset, chunk, &res
    );
    if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_OK && res.count > 0) {
        (void)micros_runtime_memcpy(buf, client->page, res.count);
    }
    if (slot >= 0) {
        micros_posix_release_client(slot);
    }
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return fail_transfer(err, err == MICROS_APPLICATION_CLIENT_OK ? res.result : MICROS_VFS_RESULT_IO);
    }
    return (ssize_t)res.count;
}

ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client = NULL;
    size_t chunk;
    int slot = -1;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (offset < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (count > 0 && buf == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    chunk = count > MICROS_VFS_TRANSFER_MAX ? MICROS_VFS_TRANSFER_MAX : count;
    if (chunk > 0) {
        client = micros_posix_acquire_client(&slot);
        if (client == NULL) {
            return -1;
        }
    }
    err = micros_application_map_pwrite(
        client, (uint32_t)fd, MICROS_VFS_MAP_IO_USER_FD, offset, (const uint8_t *)buf, chunk, &res
    );
    if (slot >= 0) {
        micros_posix_release_client(slot);
    }
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK
            && res.result == MICROS_VFS_RESULT_FILE_TOO_LARGE) {
            struct micros_application_pm_result pm_res = {0};

            (void)micros_application_kill((uint64_t)getpid(), SIGXFSZ, &pm_res);
        }
        return fail_transfer(err, err == MICROS_APPLICATION_CLIENT_OK ? res.result : MICROS_VFS_RESULT_IO);
    }
    return (ssize_t)res.count;
}

int close(int fd)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    err = micros_application_close((uint32_t)fd, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int posix_close(int fildes, int flag)
{
    if (flag != 0 && flag != POSIX_CLOSE_RESTART) {
        return micros_posix_set_errno(EINVAL);
    }
    return close(fildes);
}

off_t lseek(int fd, off_t offset, int whence)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return (off_t)micros_posix_set_errno(EBADF);
    }
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) {
        return (off_t)micros_posix_set_errno(EINVAL);
    }
    err = micros_application_lseek((uint32_t)fd, offset, (uint32_t)whence, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return (off_t)micros_posix_fail_vfs(err, res.result);
    }
    if (res.result == MICROS_VFS_RESULT_RANGE) {
        return (off_t)micros_posix_set_errno(EINVAL);
    }
    if (res.result != MICROS_VFS_RESULT_OK) {
        return (off_t)micros_posix_fail_vfs(err, res.result);
    }
    return (off_t)res.position;
}

int dup(int oldfd)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (oldfd < 0 || oldfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    err = micros_application_dup((uint32_t)oldfd, 0, 0, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    if (
        res.result == MICROS_VFS_RESULT_NO_SPACE
        || res.result == MICROS_VFS_RESULT_DESCRIPTOR_LIMIT
        || res.result == MICROS_VFS_RESULT_RANGE
    ) {
        return micros_posix_set_errno(EMFILE);
    }
    if (res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return (int)res.descriptor;
}

int dup2(int oldfd, int newfd)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (
        oldfd < 0 || oldfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || newfd < 0 || newfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
    ) {
        return micros_posix_set_errno(EBADF);
    }
    err = micros_application_dup2((uint32_t)oldfd, (uint32_t)newfd, 0, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    if (res.result == MICROS_VFS_RESULT_NO_SPACE) {
        return micros_posix_set_errno(EMFILE);
    }
    if (res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return (int)res.descriptor;
}

int dup3(int oldfd, int newfd, int flags)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    uint32_t fd_flags = 0;

    if ((flags & ~(O_CLOEXEC | O_CLOFORK)) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (
        oldfd < 0
        || oldfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || newfd < 0
        || newfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
    ) {
        return micros_posix_set_errno(EBADF);
    }
    if ((flags & O_CLOEXEC) != 0) {
        fd_flags |= MICROS_VFS_FD_CLOEXEC;
    }
    if ((flags & O_CLOFORK) != 0) {
        fd_flags |= MICROS_VFS_FD_CLOFORK;
    }
    err = micros_application_dup3((uint32_t)oldfd, (uint32_t)newfd, fd_flags, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    if (res.result == MICROS_VFS_RESULT_NO_SPACE) {
        return micros_posix_set_errno(EMFILE);
    }
    if (res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return (int)res.descriptor;
}

int pipe2(int pipefd[2], int flags)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    uint32_t fd_flags = 0;
    uint32_t open_flags = 0;

    if (pipefd == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if ((flags & ~(O_CLOEXEC | O_CLOFORK | O_NONBLOCK)) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if ((flags & O_CLOEXEC) != 0) {
        fd_flags |= MICROS_VFS_FD_CLOEXEC;
    }
    if ((flags & O_CLOFORK) != 0) {
        fd_flags |= MICROS_VFS_FD_CLOFORK;
    }
    if ((flags & O_NONBLOCK) != 0) {
        open_flags |= MICROS_VFS_OPEN_NONBLOCK;
    }
    err = micros_application_pipe_flags(fd_flags, open_flags, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    if (
        res.result == MICROS_VFS_RESULT_NO_SPACE
        || res.result == MICROS_VFS_RESULT_DESCRIPTOR_LIMIT
    ) {
        return micros_posix_set_errno(EMFILE);
    }
    if (res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    pipefd[0] = (int)res.descriptor;
    pipefd[1] = (int)res.mode;
    return 0;
}

int pipe(int pipefd[2])
{
    return pipe2(pipefd, 0);
}

static int uni_sync_fd(int fd)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    err = micros_application_fsync((uint32_t)fd, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_NOT_SEEKABLE) {
            return micros_posix_set_errno(EINVAL);
        }
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int fsync(int fd)
{
    return uni_sync_fd(fd);
}

int fdatasync(int fd)
{
    return uni_sync_fd(fd);
}

int unlinkat(int fd, const char *path, int flag)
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
    if ((flag & ~AT_REMOVEDIR) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (!micros_posix_resolve_dirfd(fd, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_unlinkat(
        client, has_dirfd, dirfd, path, (flag & AT_REMOVEDIR) != 0, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int unlink(const char *pathname)
{
    return unlinkat(AT_FDCWD, pathname, 0);
}

int rmdir(const char *pathname)
{
    return unlinkat(AT_FDCWD, pathname, AT_REMOVEDIR);
}

int renameat(int oldfd, const char *oldpath, int newfd, const char *newpath)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_old = false;
    bool has_new = false;
    uint32_t old_dirfd = 0;
    uint32_t new_dirfd = 0;
    int slot = -1;

    if (!micros_posix_check_path(oldpath) || !micros_posix_check_path(newpath)) {
        return -1;
    }
    if (!micros_posix_resolve_dirfd(oldfd, oldpath, &has_old, &old_dirfd)
        || !micros_posix_resolve_dirfd(newfd, newpath, &has_new, &new_dirfd)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_renameat(
        client, has_old, old_dirfd, oldpath, has_new, new_dirfd, newpath, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int rename(const char *oldpath, const char *newpath)
{
    return renameat(AT_FDCWD, oldpath, AT_FDCWD, newpath);
}

int linkat(int fd1, const char *path1, int fd2, const char *path2, int flag)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_old = false;
    bool has_new = false;
    uint32_t old_dirfd = 0;
    uint32_t new_dirfd = 0;
    int slot = -1;

    if (!micros_posix_check_path(path1) || !micros_posix_check_path(path2)) {
        return -1;
    }
    if ((flag & ~AT_SYMLINK_FOLLOW) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (!micros_posix_resolve_dirfd(fd1, path1, &has_old, &old_dirfd)
        || !micros_posix_resolve_dirfd(fd2, path2, &has_new, &new_dirfd)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_linkat(
        client, has_old, old_dirfd, path1, has_new, new_dirfd, path2,
        (flag & AT_SYMLINK_FOLLOW) == 0, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int link(const char *oldpath, const char *newpath)
{
    return linkat(AT_FDCWD, oldpath, AT_FDCWD, newpath, AT_SYMLINK_FOLLOW);
}

int symlinkat(const char *target, int fd, const char *linkpath)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    int slot = -1;

    if (target == NULL || linkpath == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (target[0] == '\0' || linkpath[0] == '\0') {
        return micros_posix_set_errno(ENOENT);
    }
    if (!micros_posix_resolve_dirfd(fd, linkpath, &has_dirfd, &dirfd)) {
        return -1;
    }
    {
        size_t tlen = strlen(target);
        size_t llen = strlen(linkpath);

        if (tlen > MICROS_VFS_SYMLINK_MAX || llen >= MICROS_VFS_PATH_MAX
            || tlen + 1U + llen + 1U > MICROS_VFS_TRANSFER_MAX) {
            return micros_posix_set_errno(ENAMETOOLONG);
        }
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_symlinkat(client, target, has_dirfd, dirfd, linkpath, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int symlink(const char *target, const char *linkpath)
{
    return symlinkat(target, AT_FDCWD, linkpath);
}

ssize_t readlinkat(int fd, const char *restrict path, char *restrict buf, size_t bufsize)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    size_t path_len;
    size_t clear_len;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if (!micros_posix_resolve_dirfd(fd, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    path_len = strlen(path);
    if (path_len >= MICROS_VFS_PATH_MAX) {
        return micros_posix_set_errno(ENAMETOOLONG);
    }
    if (buf == NULL && bufsize != 0) {
        return micros_posix_set_errno(EFAULT);
    }
    if (bufsize == 0) {
        struct stat st;

        if (fstatat(fd, path, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            return -1;
        }
        return S_ISLNK(st.st_mode) ? 0 : micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_readlinkat(client, has_dirfd, dirfd, path, bufsize, &res);
    if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_OK && res.count > 0) {
        (void)micros_runtime_memcpy(buf, client->page, res.count);
    }
    clear_len = res.count > path_len + 1U ? (size_t)res.count : path_len + 1U;
    if (clear_len > sizeof(client->page)) {
        clear_len = sizeof(client->page);
    }
    (void)micros_runtime_memset(client->page, 0, clear_len);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return (ssize_t)res.count;
}

ssize_t readlink(const char *restrict path, char *restrict buf, size_t bufsize)
{
    return readlinkat(AT_FDCWD, path, buf, bufsize);
}

int truncate(const char *path, off_t length)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if (length < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_truncate(client, path, (uint64_t)length, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK
            && res.result == MICROS_VFS_RESULT_FILE_TOO_LARGE) {
            struct micros_application_pm_result pm_res = {0};

            (void)micros_application_kill((uint64_t)getpid(), SIGXFSZ, &pm_res);
        }
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int ftruncate(int fd, off_t length)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (length < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_ftruncate((uint32_t)fd, (uint64_t)length, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK
            && res.result == MICROS_VFS_RESULT_FILE_TOO_LARGE) {
            struct micros_application_pm_result pm_res = {0};

            (void)micros_application_kill((uint64_t)getpid(), SIGXFSZ, &pm_res);
        }
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int chdir(const char *path)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_chdir(client, path, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int chroot(const char *path)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_chroot(client, path, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int mount(
    const char *source,
    const char *target,
    const char *filesystemtype,
    unsigned long mountflags,
    const void *data
)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (target == NULL || target[0] == '\0') {
        return micros_posix_set_errno(target == NULL ? EFAULT : ENOENT);
    }
    if ((mountflags & ~(unsigned long)MICROS_VFS_MOUNT_DEFINED_MASK) != 0UL) {
        return micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_mount(
        client, source, target, filesystemtype, (uint32_t)mountflags,
        (const char *)data, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int umount2(const char *target, int flags)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (target == NULL || target[0] == '\0') {
        return micros_posix_set_errno(target == NULL ? EFAULT : ENOENT);
    }
    if (flags != 0) {
        return micros_posix_set_errno(
            (flags & ~(MNT_FORCE | MNT_DETACH)) != 0 ? EINVAL : ENOTSUP
        );
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_umount(client, target, 0U, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int umount(const char *target)
{
    return umount2(target, 0);
}

int swapon(const char *path, int swapflags)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    char resolved[PATH_MAX];
    const char *send_path = path;
    int slot = -1;

    if (path == NULL || path[0] == '\0') {
        return micros_posix_set_errno(path == NULL ? EFAULT : ENOENT);
    }
    if ((swapflags & ~(SWAP_FLAG_PREFER | SWAP_FLAG_PRIO_MASK)) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (path[0] != '/') {
        int saved_errno = errno;

        if (realpath(path, resolved) != NULL) {
            send_path = resolved;
        }
        errno = saved_errno;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_swapon(client, send_path, (uint32_t)swapflags, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int swapoff(const char *path)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (path == NULL || path[0] == '\0') {
        return micros_posix_set_errno(path == NULL ? EFAULT : ENOENT);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_swapoff(client, path, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

static void blkdev_zeroize(void *p, size_t n)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;

    for (size_t i = 0U; i < n; ++i) {
        vp[i] = 0U;
    }
}

static bool blkdev_copy_str(char *dst, size_t cap, const char *src, uint32_t *len_out)
{
    size_t n = 0U;

    if (src == NULL) {
        return false;
    }
    while (src[n] != '\0') {
        if (n + 1U >= cap) {
            return false;
        }
        dst[n] = src[n];
        ++n;
    }
    dst[n] = '\0';
    *len_out = (uint32_t)n;
    return true;
}

static void blkdev_fill_status(
    const struct micros_blkctl_wire *w,
    struct micros_blkdev_status *out
)
{
    if (out == NULL) {
        return;
    }
    micros_runtime_memset(out, 0, sizeof(*out));
    out->flags = w->flags;
    out->cipher_id = w->cipher_id;
    out->sector_size = w->sector_size;
    out->size_bytes = w->size_bytes;
    out->data_blocks = w->data_blocks;
    out->tag_blocks = w->tag_blocks;
    out->reads = w->reads;
    out->writes = w->writes;
    out->auth_failures = w->auth_failures;
    micros_runtime_memcpy(out->name, w->name, sizeof(out->name));
    out->name[sizeof(out->name) - 1U] = '\0';
    micros_runtime_memcpy(out->backing_path, w->path, sizeof(out->backing_path));
    out->backing_path[sizeof(out->backing_path) - 1U] = '\0';
}

static int blkdev_call(struct micros_blkctl_wire *w)
{
    struct micros_application_vfs_result res = {0};
    struct micros_application_client *client;
    enum micros_application_client_error err;
    int slot = -1;

    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_blkctl(client, w, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int micros_loop_find_free(void)
{
    struct micros_blkctl_wire w;

    micros_runtime_memset(&w, 0, sizeof(w));
    w.op = MICROS_BLKCTL_LOOP_FIND;
    if (blkdev_call(&w) != 0) {
        return -1;
    }
    return (int)w.index;
}

int micros_loop_attach(
    int loop_index,
    const char *backing_path,
    unsigned int flags,
    int *assigned_index_out
)
{
    struct micros_blkctl_wire w;
    char resolved[PATH_MAX];
    const char *send_path = backing_path;

    if (backing_path == NULL || backing_path[0] == '\0') {
        return micros_posix_set_errno(backing_path == NULL ? EFAULT : ENOENT);
    }
    if ((flags & ~MICROS_BLKDEV_RDONLY) != 0U) {
        return micros_posix_set_errno(EINVAL);
    }
    if (backing_path[0] != '/') {
        int saved = errno;

        if (realpath(backing_path, resolved) != NULL) {
            send_path = resolved;
        }
        errno = saved;
    }
    micros_runtime_memset(&w, 0, sizeof(w));
    w.op = MICROS_BLKCTL_LOOP_ATTACH;
    w.index = loop_index < 0 ? MICROS_BLKCTL_LOOP_AUTO : (uint32_t)loop_index;
    w.flags = flags;
    if (!blkdev_copy_str(w.path, sizeof(w.path), send_path, &w.path_len)) {
        return micros_posix_set_errno(ENAMETOOLONG);
    }
    if (blkdev_call(&w) != 0) {
        return -1;
    }
    if (assigned_index_out != NULL) {
        *assigned_index_out = (int)w.index;
    }
    return 0;
}

int micros_loop_detach(int loop_index)
{
    struct micros_blkctl_wire w;

    if (loop_index < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    micros_runtime_memset(&w, 0, sizeof(w));
    w.op = MICROS_BLKCTL_LOOP_DETACH;
    w.index = (uint32_t)loop_index;
    return blkdev_call(&w);
}

int micros_loop_status(int loop_index, struct micros_blkdev_status *status_out)
{
    struct micros_blkctl_wire w;

    if (loop_index < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    micros_runtime_memset(&w, 0, sizeof(w));
    w.op = MICROS_BLKCTL_LOOP_STATUS;
    w.index = (uint32_t)loop_index;
    if (blkdev_call(&w) != 0) {
        return -1;
    }
    blkdev_fill_status(&w, status_out);
    return 0;
}

int micros_crypt_open(
    const char *backing_path,
    const char *map_name,
    const void *passphrase,
    size_t passphrase_len,
    unsigned int flags
)
{
    struct micros_blkctl_wire w;
    char resolved[PATH_MAX];
    const char *send_path = backing_path;

    if (backing_path == NULL || map_name == NULL || passphrase == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (backing_path[0] == '\0' || map_name[0] == '\0'
        || passphrase_len == 0U || passphrase_len > MICROS_VFS_BLK_PASS_MAX
        || (flags & ~MICROS_BLKDEV_RDONLY) != 0U) {
        return micros_posix_set_errno(EINVAL);
    }
    if (backing_path[0] != '/') {
        int saved = errno;

        if (realpath(backing_path, resolved) != NULL) {
            send_path = resolved;
        }
        errno = saved;
    }
    micros_runtime_memset(&w, 0, sizeof(w));
    w.op = MICROS_BLKCTL_CRYPT_OPEN;
    w.flags = flags;
    if (!blkdev_copy_str(w.path, sizeof(w.path), send_path, &w.path_len)
        || !blkdev_copy_str(w.name, sizeof(w.name), map_name, &w.name_len)) {
        return micros_posix_set_errno(ENAMETOOLONG);
    }
    micros_runtime_memcpy(w.passphrase, passphrase, passphrase_len);
    w.pass_len = (uint32_t)passphrase_len;
    int rc = blkdev_call(&w);

    blkdev_zeroize(&w, sizeof(w));
    return rc;
}

int micros_crypt_close(const char *map_name)
{
    struct micros_blkctl_wire w;

    if (map_name == NULL || map_name[0] == '\0') {
        return micros_posix_set_errno(map_name == NULL ? EFAULT : EINVAL);
    }
    micros_runtime_memset(&w, 0, sizeof(w));
    w.op = MICROS_BLKCTL_CRYPT_CLOSE;
    if (!blkdev_copy_str(w.name, sizeof(w.name), map_name, &w.name_len)) {
        return micros_posix_set_errno(ENAMETOOLONG);
    }
    return blkdev_call(&w);
}

int micros_crypt_status(const char *map_name, struct micros_blkdev_status *status_out)
{
    struct micros_blkctl_wire w;

    if (map_name == NULL || map_name[0] == '\0') {
        return micros_posix_set_errno(map_name == NULL ? EFAULT : EINVAL);
    }
    micros_runtime_memset(&w, 0, sizeof(w));
    w.op = MICROS_BLKCTL_CRYPT_STATUS;
    if (!blkdev_copy_str(w.name, sizeof(w.name), map_name, &w.name_len)) {
        return micros_posix_set_errno(ENAMETOOLONG);
    }
    if (blkdev_call(&w) != 0) {
        return -1;
    }
    blkdev_fill_status(&w, status_out);
    return 0;
}

int fchdir(int fd)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    err = micros_application_fchdir((uint32_t)fd, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

char *getcwd(char *buf, size_t size)
{
    enum { GETCWD_HALF = 512 };
    struct stat cur;
    struct stat par;
    struct stat ent;
    char *tmp;
    char *probe;
    char *rev;
    size_t probe_len = 0;
    size_t rev_pos = GETCWD_HALF - 1U;
    size_t out_len;
    bool reached_root = false;
    int saved_errno = errno;

    if (buf != NULL && size == 0) {
        errno = EINVAL;
        return NULL;
    }
    if (stat(".", &cur) != 0) {
        return NULL;
    }
    tmp = (char *)malloc(2U * GETCWD_HALF);
    if (tmp == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    probe = tmp;
    rev = tmp + GETCWD_HALF;
    probe[0] = '\0';
    rev[rev_pos] = '\0';

    for (size_t depth = 0; depth < 128U; ++depth) {
        DIR *dir;
        struct dirent *entry;
        bool found = false;

        if (probe_len + 4U > GETCWD_HALF) {
            free(tmp);
            errno = ERANGE;
            return NULL;
        }
        if (probe_len != 0) {
            probe[probe_len++] = '/';
        }
        probe[probe_len++] = '.';
        probe[probe_len++] = '.';
        probe[probe_len] = '\0';
        if (stat(probe, &par) != 0) {
            int err = errno;

            free(tmp);
            errno = err;
            return NULL;
        }
        if (cur.st_ino == par.st_ino && cur.st_dev == par.st_dev) {
            reached_root = true;
            break;
        }
        dir = opendir(probe);
        if (dir == NULL) {
            int err = errno;

            free(tmp);
            errno = err;
            return NULL;
        }
        while ((entry = readdir(dir)) != NULL) {
            size_t nlen = strlen(entry->d_name);

            if ((nlen == 1U && entry->d_name[0] == '.')
                || (nlen == 2U && entry->d_name[0] == '.' && entry->d_name[1] == '.')) {
                continue;
            }
            if (probe_len + 1U + nlen + 1U > GETCWD_HALF) {
                (void)closedir(dir);
                free(tmp);
                errno = ERANGE;
                return NULL;
            }
            probe[probe_len] = '/';
            (void)micros_runtime_memcpy(probe + probe_len + 1U, entry->d_name, nlen + 1U);
            if (lstat(probe, &ent) == 0 && S_ISDIR(ent.st_mode)
                && ent.st_ino == cur.st_ino && ent.st_dev == cur.st_dev) {
                if (rev_pos < nlen + 1U) {
                    (void)closedir(dir);
                    free(tmp);
                    errno = ERANGE;
                    return NULL;
                }
                rev_pos -= nlen;
                (void)micros_runtime_memcpy(rev + rev_pos, entry->d_name, nlen);
                rev[--rev_pos] = '/';
                found = true;
                break;
            }
        }
        probe[probe_len] = '\0';
        (void)closedir(dir);
        if (!found) {
            free(tmp);
            errno = ENOENT;
            return NULL;
        }
        cur = par;
    }
    if (!reached_root) {
        free(tmp);
        errno = ELOOP;
        return NULL;
    }
    if (rev_pos == GETCWD_HALF - 1U) {
        rev[--rev_pos] = '/';
    }
    out_len = (GETCWD_HALF - 1U) - rev_pos;
    if (buf == NULL) {
        size_t alloc_sz = size != 0 ? size : (out_len + 1U);

        if (alloc_sz < out_len + 1U) {
            free(tmp);
            errno = ERANGE;
            return NULL;
        }
        buf = (char *)malloc(alloc_sz);
        if (buf == NULL) {
            free(tmp);
            errno = ENOMEM;
            return NULL;
        }
    } else if (size < out_len + 1U) {
        free(tmp);
        errno = ERANGE;
        return NULL;
    }
    (void)micros_runtime_memcpy(buf, rev + rev_pos, out_len + 1U);
    free(tmp);
    errno = saved_errno;
    return buf;
}

int faccessat(int fd, const char *path, int amode, int flag)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    uint32_t vfs_mode;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if ((amode & ~(R_OK | W_OK | X_OK)) != 0 || (flag & ~AT_EACCESS) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (!micros_posix_resolve_dirfd(fd, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    vfs_mode = (uint32_t)amode | ((flag & AT_EACCESS) != 0 ? MICROS_VFS_ACCESS_EACCESS : 0U);
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_faccessat(client, has_dirfd, dirfd, path, vfs_mode, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int access(const char *pathname, int mode)
{
    return faccessat(AT_FDCWD, pathname, mode, 0);
}

int fchownat(int fd, const char *path, uid_t owner, gid_t group, int flag)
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
    err = micros_application_fchownat(
        client, has_dirfd, dirfd, path, owner, group, (flag & AT_SYMLINK_NOFOLLOW) != 0, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int chown(const char *pathname, uid_t owner, gid_t group)
{
    return fchownat(AT_FDCWD, pathname, owner, group, 0);
}

int lchown(const char *pathname, uid_t owner, gid_t group)
{
    return fchownat(AT_FDCWD, pathname, owner, group, AT_SYMLINK_NOFOLLOW);
}

int fchown(int fd, uid_t owner, gid_t group)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    err = micros_application_fchown((uint32_t)fd, owner, group, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int isatty(int fd)
{
    struct stat st;

    if (fstat(fd, &st) != 0) {
        return 0;
    }
    if (!S_ISCHR(st.st_mode)) {
        errno = ENOTTY;
        return 0;
    }
    return 1;
}

static int posix_pid_synced = 0;

static void micros_posix_reset_pid_cache(void)
{
    __atomic_store_n(&posix_pid_synced, 0, __ATOMIC_RELEASE);
}

pid_t _Fork(void)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_posix_fork_call(&res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    if (res.pid == 0) {
        micros_posix_reset_pid_cache();
        micros_posix_crt_atfork_child();
        if (micros_posix_mman_atfork_child_hook != NULL) {
            micros_posix_mman_atfork_child_hook();
        }
        {
            void (*sysv_child)(void) =
                __atomic_load_n(&micros_posix_sysv_atfork_child_hook, __ATOMIC_ACQUIRE);
            void (*slog_child)(void) =
                __atomic_load_n(&micros_posix_syslog_atfork_child_hook, __ATOMIC_ACQUIRE);

            if (sysv_child != NULL) {
                sysv_child();
            }
            if (slog_child != NULL) {
                slog_child();
            }
        }
        if (micros_posix_time_atfork_child_hook != NULL) {
            micros_posix_time_atfork_child_hook();
        }
        if (micros_posix_mq_atfork_child_hook != NULL) {
            micros_posix_mq_atfork_child_hook();
        }
        if (micros_posix_aio_atfork_child_hook != NULL) {
            micros_posix_aio_atfork_child_hook();
        }
        if (micros_posix_stdio_atfork_child_hook != NULL) {
            micros_posix_stdio_atfork_child_hook();
        }
        if (micros_posix_pthread_hooks != NULL) {
            micros_posix_pthread_hooks->atfork_child(false);
        }
    }
    return (pid_t)res.pid;
}

pid_t fork(void)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;
    void (*sysv_prep)(void);
    void (*slog_prep)(void);
    bool locked_sysv = false;
    bool locked_syslog = false;

    if (micros_posix_pthread_hooks != NULL) {
        micros_posix_pthread_hooks->atfork_prepare();
        if (micros_posix_pthread_hooks->atfork_lock_internal != NULL) {
            micros_posix_pthread_hooks->atfork_lock_internal();
        }
    }
    sysv_prep = __atomic_load_n(&micros_posix_sysv_atfork_prepare_hook, __ATOMIC_ACQUIRE);
    if (sysv_prep != NULL) {
        sysv_prep();
        locked_sysv = true;
    }
    slog_prep = __atomic_load_n(&micros_posix_syslog_atfork_prepare_hook, __ATOMIC_ACQUIRE);
    if (slog_prep != NULL) {
        slog_prep();
        locked_syslog = true;
    }
    micros_posix_crt_atfork_prepare();
    err = micros_posix_fork_call(&res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        micros_posix_crt_atfork_parent();
        if (locked_syslog) {
            void (*slog_parent)(void) =
                __atomic_load_n(&micros_posix_syslog_atfork_parent_hook, __ATOMIC_ACQUIRE);

            if (slog_parent != NULL) {
                slog_parent();
            }
        }
        if (locked_sysv) {
            void (*sysv_parent)(void) =
                __atomic_load_n(&micros_posix_sysv_atfork_parent_hook, __ATOMIC_ACQUIRE);

            if (sysv_parent != NULL) {
                sysv_parent();
            }
        }
        if (micros_posix_pthread_hooks != NULL
            && micros_posix_pthread_hooks->atfork_unlock_internal != NULL) {
            micros_posix_pthread_hooks->atfork_unlock_internal();
        }
        (void)micros_posix_fail_pm(err, res.result);
        if (micros_posix_pthread_hooks != NULL) {
            int saved = errno;

            micros_posix_pthread_hooks->atfork_parent();
            errno = saved;
        }
        return -1;
    }
    if (res.pid == 0) {
        micros_posix_reset_pid_cache();
        micros_posix_crt_atfork_child();
        if (micros_posix_mman_atfork_child_hook != NULL) {
            micros_posix_mman_atfork_child_hook();
        }
        {
            void (*sysv_child)(void) =
                __atomic_load_n(&micros_posix_sysv_atfork_child_hook, __ATOMIC_ACQUIRE);
            void (*slog_child)(void) =
                __atomic_load_n(&micros_posix_syslog_atfork_child_hook, __ATOMIC_ACQUIRE);

            if (sysv_child != NULL) {
                sysv_child();
            }
            if (slog_child != NULL) {
                slog_child();
            }
        }
        if (micros_posix_time_atfork_child_hook != NULL) {
            micros_posix_time_atfork_child_hook();
        }
        if (micros_posix_mq_atfork_child_hook != NULL) {
            micros_posix_mq_atfork_child_hook();
        }
        if (micros_posix_aio_atfork_child_hook != NULL) {
            micros_posix_aio_atfork_child_hook();
        }
        if (micros_posix_stdio_atfork_child_hook != NULL) {
            micros_posix_stdio_atfork_child_hook();
        }
        if (micros_posix_pthread_hooks != NULL) {
            micros_posix_pthread_hooks->atfork_child(true);
        }
    } else {
        micros_posix_crt_atfork_parent();
        if (locked_syslog) {
            void (*slog_parent)(void) =
                __atomic_load_n(&micros_posix_syslog_atfork_parent_hook, __ATOMIC_ACQUIRE);

            if (slog_parent != NULL) {
                slog_parent();
            }
        }
        if (locked_sysv) {
            void (*sysv_parent)(void) =
                __atomic_load_n(&micros_posix_sysv_atfork_parent_hook, __ATOMIC_ACQUIRE);

            if (sysv_parent != NULL) {
                sysv_parent();
            }
        }
        if (micros_posix_pthread_hooks != NULL) {
            if (micros_posix_pthread_hooks->atfork_unlock_internal != NULL) {
                micros_posix_pthread_hooks->atfork_unlock_internal();
            }
            micros_posix_pthread_hooks->atfork_parent();
        }
    }
    return (pid_t)res.pid;
}

struct shebang_scratch {
    char line[128];
    char interp[128];
    char opt_arg[128];
    const char *new_av[MICROS_SPAWN_ARGUMENT_CAPACITY];
};

static __attribute__((noinline)) bool try_execve_shebang(
    const char *pathname,
    const char *const *av,
    size_t argc,
    const char *const *ev,
    size_t envc,
    struct micros_application_pm_result *res_out,
    enum micros_application_client_error *err_out,
    int *override_errno
)
{
    struct stat st;
    struct shebang_scratch *sb;
    int fd;
    ssize_t n;
    bool has_arg = false;
    size_t new_argc = 0U;
    void (*pre_exec)(void);
    bool prepared_sysv = false;
    struct micros_application_client *client;
    int slot = -1;

    *override_errno = 0;
    if (faccessat(AT_FDCWD, pathname, X_OK, AT_EACCESS) != 0) {
        return false;
    }
    fd = open(pathname, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        (void)close(fd);
        return false;
    }
    sb = (struct shebang_scratch *)malloc(sizeof(*sb));
    if (sb == NULL) {
        (void)close(fd);
        *override_errno = ENOMEM;
        return true;
    }
    do {
        n = read(fd, sb->line, sizeof(sb->line));
    } while (n < 0 && errno == EINTR);
    (void)close(fd);
    if (
        n < 3
        || !micros_posix_parse_shebang(
            sb->line,
            (size_t)n,
            n == (ssize_t)sizeof(sb->line),
            sb->interp,
            sizeof(sb->interp),
            sb->opt_arg,
            sizeof(sb->opt_arg),
            &has_arg
        )
    ) {
        free(sb);
        return false;
    }
    sb->new_av[new_argc++] = sb->interp;
    if (has_arg) {
        sb->new_av[new_argc++] = sb->opt_arg;
    }
    sb->new_av[new_argc++] = pathname;
    for (size_t i = 1U; i < argc; ++i) {
        if (new_argc >= MICROS_SPAWN_ARGUMENT_CAPACITY) {
            free(sb);
            *override_errno = E2BIG;
            return true;
        }
        sb->new_av[new_argc++] = av[i];
    }
    pre_exec = __atomic_load_n(&micros_posix_sysv_pre_exec_hook, __ATOMIC_ACQUIRE);
    if (pre_exec != NULL) {
        struct stat ist;

        if (
            stat(sb->interp, &ist) == 0
            && S_ISREG(ist.st_mode)
            && faccessat(AT_FDCWD, sb->interp, X_OK, AT_EACCESS) == 0
        ) {
            pre_exec();
            prepared_sysv = true;
        }
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        if (prepared_sysv) {
            void (*exec_failed)(void) =
                __atomic_load_n(&micros_posix_sysv_exec_failed_hook, __ATOMIC_ACQUIRE);

            if (exec_failed != NULL) {
                int save = errno;

                exec_failed();
                errno = save;
            }
        }
        *override_errno = errno != 0 ? errno : EAGAIN;
        free(sb);
        return true;
    }
    *err_out = micros_application_exec(
        client, sb->interp, sb->new_av, new_argc, ev, envc, res_out
    );
    micros_posix_release_client(slot);
    if (prepared_sysv) {
        void (*exec_failed)(void) =
            __atomic_load_n(&micros_posix_sysv_exec_failed_hook, __ATOMIC_ACQUIRE);

        if (exec_failed != NULL) {
            exec_failed();
        }
    }
    free(sb);
    return true;
}

int execve(const char *pathname, char *const argv[], char *const envp[])
{
    size_t argc = 0;
    size_t envc = 0;
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;
    bool prepared_sysv = false;
    void (*pre_exec)(void);
    static const char *const empty_vec[1] = {NULL};
    const char *const *av = argv != NULL ? (const char *const *)argv : empty_vec;
    const char *const *ev = envp != NULL ? (const char *const *)envp : empty_vec;

    if (!micros_posix_check_path(pathname)) {
        return -1;
    }
    while (av[argc] != NULL) {
        if (argc >= MICROS_SPAWN_ARGUMENT_CAPACITY) {
            return micros_posix_set_errno(E2BIG);
        }
        ++argc;
    }
    while (ev[envc] != NULL) {
        if (envc >= MICROS_SPAWN_ENVIRONMENT_CAPACITY) {
            return micros_posix_set_errno(E2BIG);
        }
        ++envc;
    }
    pre_exec = __atomic_load_n(&micros_posix_sysv_pre_exec_hook, __ATOMIC_ACQUIRE);
    if (pre_exec != NULL) {
        struct stat st;

        if (
            stat(pathname, &st) == 0
            && S_ISREG(st.st_mode)
            && faccessat(AT_FDCWD, pathname, X_OK, AT_EACCESS) == 0
        ) {
            pre_exec();
            prepared_sysv = true;
        }
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        if (prepared_sysv) {
            void (*exec_failed)(void) =
                __atomic_load_n(&micros_posix_sysv_exec_failed_hook, __ATOMIC_ACQUIRE);

            if (exec_failed != NULL) {
                int save = errno;

                exec_failed();
                errno = save;
            }
        }
        return -1;
    }
    err = micros_application_exec(client, pathname, av, argc, ev, envc, &res);
    micros_posix_release_client(slot);
    if (prepared_sysv) {
        void (*exec_failed)(void) =
            __atomic_load_n(&micros_posix_sysv_exec_failed_hook, __ATOMIC_ACQUIRE);

        if (exec_failed != NULL) {
            exec_failed();
        }
    }
    if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_PM_RESULT_EXECUTABLE) {
        int override_err = 0;

        if (try_execve_shebang(pathname, av, argc, ev, envc, &res, &err, &override_err)) {
            if (override_err != 0) {
                return micros_posix_set_errno(override_err);
            }
        }
    }
    if (err == MICROS_APPLICATION_CLIENT_OK) {
        if (res.result == MICROS_PM_RESULT_NOT_FOUND) {
            return micros_posix_set_errno(ENOENT);
        }
        if (res.result == MICROS_PM_RESULT_ACCESS) {
            return micros_posix_set_errno(EACCES);
        }
    }
    return micros_posix_fail_pm(err, res.result);
}

int fexecve(int fd, char *const argv[], char *const envp[])
{
    size_t argc = 0;
    size_t envc = 0;
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;
    bool prepared_sysv = false;
    void (*pre_exec)(void);
    static const char *const empty_vec[1] = {NULL};
    const char *const *av = argv != NULL ? (const char *const *)argv : empty_vec;
    const char *const *ev = envp != NULL ? (const char *const *)envp : empty_vec;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    while (av[argc] != NULL) {
        if (argc >= MICROS_SPAWN_ARGUMENT_CAPACITY) {
            return micros_posix_set_errno(E2BIG);
        }
        ++argc;
    }
    while (ev[envc] != NULL) {
        if (envc >= MICROS_SPAWN_ENVIRONMENT_CAPACITY) {
            return micros_posix_set_errno(E2BIG);
        }
        ++envc;
    }
    pre_exec = __atomic_load_n(&micros_posix_sysv_pre_exec_hook, __ATOMIC_ACQUIRE);
    if (pre_exec != NULL) {
        struct stat st;
        int fl = fcntl(fd, F_GETFL);
        int acc = fl >= 0 ? (fl & O_ACCMODE) : -1;

        if (
            fl >= 0
            && fstat(fd, &st) == 0
            && S_ISREG(st.st_mode)
            && (acc == O_EXEC
                || ((acc == O_RDONLY || acc == O_RDWR) && (st.st_mode & 0111U) != 0U))
        ) {
            pre_exec();
            prepared_sysv = true;
        }
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        if (prepared_sysv) {
            void (*exec_failed)(void) =
                __atomic_load_n(&micros_posix_sysv_exec_failed_hook, __ATOMIC_ACQUIRE);

            if (exec_failed != NULL) {
                int save = errno;

                exec_failed();
                errno = save;
            }
        }
        return -1;
    }
    err = micros_application_fexec(client, (uint32_t)fd, av, argc, ev, envc, &res);
    micros_posix_release_client(slot);
    if (prepared_sysv) {
        void (*exec_failed)(void) =
            __atomic_load_n(&micros_posix_sysv_exec_failed_hook, __ATOMIC_ACQUIRE);

        if (exec_failed != NULL) {
            exec_failed();
        }
    }
    if (err == MICROS_APPLICATION_CLIENT_OK) {
        if (res.result == MICROS_PM_RESULT_ACCESS) {
            return micros_posix_set_errno(EACCES);
        }
        if (res.result == MICROS_PM_RESULT_DESCRIPTOR) {
            return micros_posix_set_errno(EBADF);
        }
    }
    return micros_posix_fail_pm(err, res.result);
}

int execv(const char *pathname, char *const argv[])
{
    return execve(pathname, argv, environ);
}

static __attribute__((noinline)) int execvp_sh_fallback(const char *path, char *const argv[])
{
    size_t argc = 0U;
    bool need_dd = (path[0] == '-');
    char **sh_av;
    size_t k = 0U;
    int saved;

    if (argv != NULL) {
        while (argv[argc] != NULL) {
            ++argc;
        }
    }
    if (2U + (need_dd ? 1U : 0U) + (argc > 1U ? argc - 1U : 0U) > MICROS_SPAWN_ARGUMENT_CAPACITY) {
        return micros_posix_set_errno(E2BIG);
    }
    sh_av = (char **)malloc((MICROS_SPAWN_ARGUMENT_CAPACITY + 1U) * sizeof(char *));
    if (sh_av == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    sh_av[k++] = (char *)"sh";
    if (need_dd) {
        sh_av[k++] = (char *)"--";
    }
    sh_av[k++] = (char *)path;
    for (size_t i = 1U; i < argc; ++i) {
        sh_av[k++] = argv[i];
    }
    sh_av[k] = NULL;
    (void)execve("/bin/sh", sh_av, environ);
    saved = errno;
    free(sh_av);
    return micros_posix_set_errno(saved);
}

int execvp(const char *file, char *const argv[])
{
    const char *path_env;
    const char *p;
    int saved_err = ENOENT;
    char candidate[PATH_MAX];

    if (file == NULL || file[0] == '\0') {
        return micros_posix_set_errno(ENOENT);
    }
    if (strchr(file, '/') != NULL) {
        if (execv(file, argv) != 0 && errno == ENOEXEC) {
            return execvp_sh_fallback(file, argv);
        }
        return -1;
    }
    path_env = getenv("PATH");
    if (path_env == NULL || path_env[0] == '\0') {
        path_env = "/bin:/sbin";
    }
    p = path_env;
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t dir_len = colon != NULL ? (size_t)(colon - p) : strlen(p);
        size_t file_len = strlen(file);
        size_t pos = 0;

        if (dir_len == 0) {
            candidate[pos++] = '.';
        } else if (dir_len + 1U + file_len < sizeof(candidate)) {
            (void)micros_runtime_memcpy(candidate, p, dir_len);
            pos = dir_len;
        } else {
            goto next_dir;
        }
        if (pos > 0 && candidate[pos - 1] != '/') {
            if (pos + 1U >= sizeof(candidate)) {
                goto next_dir;
            }
            candidate[pos++] = '/';
        }
        if (pos + file_len < sizeof(candidate)) {
            (void)micros_runtime_memcpy(candidate + pos, file, file_len + 1U);
            (void)execv(candidate, argv);
            if (errno == ENOEXEC) {
                return execvp_sh_fallback(candidate, argv);
            }
            if (errno == EACCES || errno == EPERM) {
                saved_err = EACCES;
            } else if (errno != ENOENT && errno != ENOTDIR) {
                return -1;
            }
        }
next_dir:
        if (colon == NULL) {
            break;
        }
        p = colon + 1;
    }
    return micros_posix_set_errno(saved_err);
}

int execl(const char *pathname, const char *arg, ...)
{
    char *argv[48];
    size_t argc = 0;
    va_list ap;

    argv[argc++] = (char *)arg;
    if (arg != NULL) {
        bool terminated = false;

        va_start(ap, arg);
        while (argc < 48U) {
            char *next = va_arg(ap, char *);

            argv[argc++] = next;
            if (next == NULL) {
                terminated = true;
                break;
            }
        }
        va_end(ap);
        if (!terminated) {
            return micros_posix_set_errno(E2BIG);
        }
    }
    return execv(pathname, argv);
}

int execlp(const char *file, const char *arg, ...)
{
    char *argv[48];
    size_t argc = 0;
    va_list ap;

    argv[argc++] = (char *)arg;
    if (arg != NULL) {
        bool terminated = false;

        va_start(ap, arg);
        while (argc < 48U) {
            char *next = va_arg(ap, char *);

            argv[argc++] = next;
            if (next == NULL) {
                terminated = true;
                break;
            }
        }
        va_end(ap);
        if (!terminated) {
            return micros_posix_set_errno(E2BIG);
        }
    }
    return execvp(file, argv);
}

int execle(const char *pathname, const char *arg, ...)
{
    char *argv[48];
    char *const *envp = environ;
    size_t argc = 0;
    va_list ap;

    argv[argc++] = (char *)arg;
    va_start(ap, arg);
    if (arg != NULL) {
        bool terminated = false;

        while (argc < 48U) {
            char *next = va_arg(ap, char *);

            argv[argc++] = next;
            if (next == NULL) {
                terminated = true;
                break;
            }
        }
        if (!terminated) {
            va_end(ap);
            return micros_posix_set_errno(E2BIG);
        }
    }
    envp = va_arg(ap, char *const *);
    va_end(ap);
    return execve(pathname, argv, envp);
}

pid_t getpid(void)
{
    if (__atomic_load_n(&posix_pid_synced, __ATOMIC_ACQUIRE) == 0) {
        int saved_errno = errno;
        struct micros_application_container_info info = {0};
        struct micros_application_pm_result cres = {0};

        if (micros_application_container_get_info(&info, NULL, 0U, &cres)
                == MICROS_APPLICATION_CLIENT_OK
            && cres.result == MICROS_PM_RESULT_OK
            && info.ns_pid != 0U) {
            micros_application_pid = info.ns_pid;
        }
        __atomic_store_n(&posix_pid_synced, 1, __ATOMIC_RELEASE);
        errno = saved_errno;
    }
    return (pid_t)micros_application_pid;
}

pid_t getppid(void)
{
    int saved_errno = errno;
    struct micros_application_container_info info = {0};
    struct micros_application_pm_result cres = {0};

    if (micros_application_container_get_info(&info, NULL, 0U, &cres)
            == MICROS_APPLICATION_CLIENT_OK
        && cres.result == MICROS_PM_RESULT_OK) {
        errno = saved_errno;
        return (pid_t)info.ns_ppid;
    }

    struct micros_application_client *client;
    int slot = -1;
    uint64_t ppid = 1;
    enum micros_pm_result pm_res = MICROS_PM_RESULT_OK;

    client = micros_posix_acquire_client(&slot);
    if (client != NULL) {
        if (
            micros_application_getppid(client, &ppid, &pm_res)
                != MICROS_APPLICATION_CLIENT_OK
            || pm_res != MICROS_PM_RESULT_OK
        ) {
            ppid = 1;
        }
        micros_posix_release_client(slot);
    }
    errno = saved_errno;
    return (pid_t)ppid;
}

int setpgid(pid_t pid, pid_t pgid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (pid < 0 || pgid < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_setpgid((uint64_t)pid, (uint64_t)pgid, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    if (res.result == MICROS_PM_RESULT_ACCESS) {
        return micros_posix_set_errno(EACCES);
    }
    if (res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

pid_t getpgid(pid_t pid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (pid < 0) {
        return (pid_t)micros_posix_set_errno(EINVAL);
    }
    err = micros_application_getpgid((uint64_t)pid, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return (pid_t)micros_posix_fail_pm(err, res.result);
    }
    return (pid_t)res.pid;
}

pid_t getpgrp(void)
{
    return getpgid(0);
}

pid_t setsid(void)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_setsid(&res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return (pid_t)micros_posix_fail_pm(err, res.result);
    }
    return (pid_t)res.pid;
}

pid_t getsid(pid_t pid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (pid < 0) {
        return (pid_t)micros_posix_set_errno(EINVAL);
    }
    err = micros_application_getsid((uint64_t)pid, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return (pid_t)micros_posix_fail_pm(err, res.result);
    }
    return (pid_t)res.pid;
}

pid_t tcgetpgrp(int fd)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return (pid_t)micros_posix_set_errno(EBADF);
    }
    err = micros_application_tcgetpgrp((uint32_t)fd, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return (pid_t)micros_posix_fail_pm(err, res.result);
    }
    return (pid_t)res.pid;
}

int tcsetpgrp(int fd, pid_t pgrp)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (pgrp <= 0) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_tcsetpgrp((uint32_t)fd, (uint64_t)pgrp, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

static bool uni_getcred(struct micros_application_cred_result *out)
{
    return micros_application_getcred(out) == MICROS_APPLICATION_CLIENT_OK
        && out->result == MICROS_PM_RESULT_OK;
}

uid_t getuid(void)
{
    struct micros_application_cred_result c = {0};

    return uni_getcred(&c) ? c.ruid : 0;
}

uid_t geteuid(void)
{
    struct micros_application_cred_result c = {0};

    return uni_getcred(&c) ? c.euid : 0;
}

gid_t getgid(void)
{
    struct micros_application_cred_result c = {0};

    return uni_getcred(&c) ? c.rgid : 0;
}

gid_t getegid(void)
{
    struct micros_application_cred_result c = {0};

    return uni_getcred(&c) ? c.egid : 0;
}

int setuid(uid_t uid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_setuid(uid, &res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int seteuid(uid_t euid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_seteuid(euid, &res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int setreuid(uid_t ruid, uid_t euid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_setreuid(ruid, euid, &res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int getresuid(uid_t *ruid, uid_t *euid, uid_t *suid)
{
    struct micros_application_cred_result c = {0};
    enum micros_application_client_error err;

    if (ruid == NULL || euid == NULL || suid == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    err = micros_application_getcred(&c);
    if (err != MICROS_APPLICATION_CLIENT_OK || c.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, c.result);
    }
    *ruid = c.ruid;
    *euid = c.euid;
    *suid = c.suid;
    return 0;
}

int setresuid(uid_t ruid, uid_t euid, uid_t suid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_setresuid(ruid, euid, suid, &res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int setgid(gid_t gid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_setgid(gid, &res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int setegid(gid_t egid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_setegid(egid, &res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int setregid(gid_t rgid, gid_t egid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_setregid(rgid, egid, &res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int getresgid(gid_t *rgid, gid_t *egid, gid_t *sgid)
{
    struct micros_application_cred_result c = {0};
    enum micros_application_client_error err;

    if (rgid == NULL || egid == NULL || sgid == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    err = micros_application_getcred(&c);
    if (err != MICROS_APPLICATION_CLIENT_OK || c.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, c.result);
    }
    *rgid = c.rgid;
    *egid = c.egid;
    *sgid = c.sgid;
    return 0;
}

int setresgid(gid_t rgid, gid_t egid, gid_t sgid)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_setresgid(rgid, egid, sgid, &res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

int getgroups(int size, gid_t list[])
{
    struct micros_application_groups_result grps = {0};
    enum micros_application_client_error err = micros_application_getgroups(&grps);

    if (err != MICROS_APPLICATION_CLIENT_OK || grps.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, grps.result);
    }
    if (size < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (size == 0) {
        return (int)grps.ngroups;
    }
    if ((uint32_t)size < grps.ngroups) {
        return micros_posix_set_errno(EINVAL);
    }
    if (grps.ngroups > 0 && list == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    for (uint32_t i = 0; i < grps.ngroups; ++i) {
        list[i] = grps.groups[i];
    }
    return (int)grps.ngroups;
}

int setgroups(size_t size, const gid_t *list)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;

    if (size > MICROS_CRED_GROUPS_MAX) {
        return micros_posix_set_errno(EINVAL);
    }
    err = micros_application_setgroups((uint32_t)size, list, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(err, res.result);
    }
    return 0;
}

unsigned int sleep(unsigned int seconds)
{
    struct timespec req = {.tv_sec = (time_t)seconds, .tv_nsec = 0};
    struct timespec rem = {.tv_sec = 0, .tv_nsec = 0};

    if (nanosleep(&req, &rem) == 0) {
        return 0;
    }
    if (errno == EINTR) {
        unsigned int left = (unsigned int)rem.tv_sec;

        if (rem.tv_nsec > 0 && left < UINT_MAX) {
            ++left;
        }
        return left;
    }
    return seconds;
}

int usleep(useconds_t usec)
{
    struct timespec req = {
        .tv_sec = (time_t)(usec / 1000000U),
        .tv_nsec = (long)((usec % 1000000U) * 1000U),
    };

    return nanosleep(&req, NULL);
}

unsigned int alarm(unsigned int seconds)
{
    struct micros_application_time_result tr = {0};

    if (
        micros_application_alarm(seconds, &tr) == MICROS_APPLICATION_CLIENT_OK
        && tr.result == MICROS_PM_RESULT_OK
    ) {
        return tr.value_u32;
    }
    return 0;
}

int pause(void)
{
    sigset_t cur = 0;

    if (sigprocmask(SIG_SETMASK, NULL, &cur) != 0) {
        return -1;
    }
    return sigsuspend(&cur);
}
