#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "lib/runtime/memory.h"

static int tty_clock_ticks(uint64_t *ticks)
{
    struct micros_application_time_result time;
    enum micros_application_client_error error = micros_application_clock_gettime(MICROS_CLOCK_MONOTONIC, &time);

    if (error != MICROS_APPLICATION_CLIENT_OK || time.result != MICROS_PM_RESULT_OK) {
        return micros_posix_fail_pm(error, error == MICROS_APPLICATION_CLIENT_OK ? time.result : MICROS_PM_RESULT_STATE);
    }
    *ticks = time.sec * MICROS_CLOCK_NS_PER_SEC + time.nsec;
    return 0;
}

static __attribute__((noinline)) ssize_t read_timed(
    uint32_t fd, uint8_t *buffer, size_t count, size_t received, uint32_t timing, sig_atomic_t signal_epoch
)
{
    const uint64_t poll_interval = UINT64_C(5000000);
    uint64_t duration = (timing & 0xffU) * UINT64_C(100000000);
    size_t minimum = timing >> 8;
    uint64_t time;

    if (minimum == 0) {
        minimum = 1;
    }
    if (minimum > count) {
        minimum = count;
    }
    if (tty_clock_ticks(&time) != 0) {
        return received == 0 ? -1 : (ssize_t)received;
    }
    uint64_t deadline = time + duration;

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
        enum micros_application_client_error error = micros_application_read_nonblocking(
            client, fd, count - received, &result
        );
        if (error == MICROS_APPLICATION_CLIENT_OK && result.result == MICROS_VFS_RESULT_OK && result.count != 0) {
            memcpy(buffer + received, client->page, result.count);
        }
        micros_posix_release_client(slot);

        if (error != MICROS_APPLICATION_CLIENT_OK
            || (result.result != MICROS_VFS_RESULT_OK && result.result != MICROS_VFS_RESULT_AGAIN)) {
            return received != 0 ? (ssize_t)received : micros_posix_fail_vfs(
                error, error == MICROS_APPLICATION_CLIENT_OK ? result.result : MICROS_VFS_RESULT_IO
            );
        }
        bool progress = result.result == MICROS_VFS_RESULT_OK && result.count != 0;

        if (result.result == MICROS_VFS_RESULT_OK) {
            if (!progress) {
                break;
            }
            received += (size_t)result.count;
            if (received >= minimum) {
                break;
            }
        }
        if (tty_clock_ticks(&time) != 0) {
            return received == 0 ? -1 : (ssize_t)received;
        }
        if (progress) {
            deadline = time + duration;
        } else if (signal_epoch != micros_posix_signal_epoch) {
            return received == 0 ? micros_posix_set_errno(EINTR) : (ssize_t)received;
        } else if (time >= deadline) {
            break;
        }
        uint64_t remaining = deadline - time;
        struct micros_application_time_result wait;

        error = micros_application_clock_nanosleep(MICROS_CLOCK_MONOTONIC, 0, 0,
                                                    remaining < poll_interval ? remaining : poll_interval, &wait);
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
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_read(client, (uint32_t)fd, count, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK
        || (res.result != MICROS_VFS_RESULT_OK && res.result != MICROS_VFS_RESULT_TIMED_WAIT)) {
        micros_posix_release_client(slot);
        return micros_posix_fail_vfs(err, res.result);
    }
    if (res.count > 0) {
        (void)micros_runtime_memcpy(buf, client->page, res.count);
    }
    size_t received = (size_t)res.count;
    uint32_t timing = res.mode;
    micros_posix_release_client(slot);
    if (timing != 0) {
        return read_timed((uint32_t)fd, buf, count, received, timing, signal_epoch);
    }
    return (ssize_t)received;
}

ssize_t write(int fd, const void *buf, size_t count)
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
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_write(client, (uint32_t)fd, (const uint8_t *)buf, chunk, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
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
    if (res.result == MICROS_VFS_RESULT_NO_SPACE) {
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

int pipe(int pipefd[2])
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (pipefd == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    err = micros_application_pipe(0, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    if (res.result == MICROS_VFS_RESULT_NO_SPACE) {
        return micros_posix_set_errno(EMFILE);
    }
    if (res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    pipefd[0] = (int)res.descriptor;
    pipefd[1] = (int)res.mode;
    return 0;
}

int fsync(int fd)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    err = micros_application_fsync((uint32_t)fd, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int unlink(const char *pathname)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(pathname)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_unlink(client, pathname, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int rmdir(const char *pathname)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(pathname)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_rmdir(client, pathname, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int rename(const char *oldpath, const char *newpath)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(oldpath) || !micros_posix_check_path(newpath)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_rename(client, oldpath, newpath, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int link(const char *oldpath, const char *newpath)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(oldpath) || !micros_posix_check_path(newpath)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_link(client, oldpath, newpath, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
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
    char next_cwd[256];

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
    if (micros_posix_normalize_path(micros_posix_cwd, path, next_cwd, sizeof(next_cwd))) {
        (void)strcpy(micros_posix_cwd, next_cwd);
    }
    return 0;
}

char *getcwd(char *buf, size_t size)
{
    size_t len = strlen(micros_posix_cwd);

    if (buf == NULL) {
        size_t alloc_sz = size != 0 ? size : (len + 1U);

        if (alloc_sz < len + 1U) {
            errno = ERANGE;
            return NULL;
        }
        buf = (char *)malloc(alloc_sz);
        if (buf == NULL) {
            errno = ENOMEM;
            return NULL;
        }
    } else if (size == 0) {
        errno = EINVAL;
        return NULL;
    } else if (size < len + 1U) {
        errno = ERANGE;
        return NULL;
    }
    (void)micros_runtime_memcpy(buf, micros_posix_cwd, len + 1U);
    return buf;
}

int access(const char *pathname, int mode)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(pathname)) {
        return -1;
    }
    if ((mode & ~(R_OK | W_OK | X_OK)) != 0) {
        return micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_access(client, pathname, (uint32_t)mode, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int chown(const char *pathname, uid_t owner, gid_t group)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(pathname)) {
        return -1;
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_chown(client, pathname, owner, group, &res);
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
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

pid_t fork(void)
{
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err = micros_application_fork(&res);

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return (pid_t)micros_posix_fail_pm(err, res.result);
    }
    return (pid_t)res.pid;
}

int execve(const char *pathname, char *const argv[], char *const envp[])
{
    size_t argc = 0;
    size_t envc = 0;
    struct micros_application_pm_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;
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
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_exec(client, pathname, av, argc, ev, envc, &res);
    micros_posix_release_client(slot);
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

int execv(const char *pathname, char *const argv[])
{
    return execve(pathname, argv, environ);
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
        return execv(file, argv);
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
    return (pid_t)micros_application_pid;
}

pid_t getppid(void)
{
    int saved_errno = errno;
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
