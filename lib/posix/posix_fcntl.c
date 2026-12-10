#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <unistd.h>

static bool fcn_translate_open_flags(int oflag, uint32_t *vfs_flags_out)
{
    uint32_t out = 0;
    int acc = oflag & O_ACCMODE;

    if (
        (oflag & ~(
            O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND
            | O_NONBLOCK | O_DIRECTORY | O_CLOEXEC | O_CLOFORK
            | O_NOCTTY | O_NOFOLLOW | O_TTY_INIT
        )) != 0
    ) {
        return false;
    }
    if (acc == O_RDONLY) {
        out |= MICROS_VFS_OPEN_READ;
    } else if (acc == O_EXEC) {
        out |= MICROS_VFS_OPEN_EXEC;
    } else if (acc == O_WRONLY) {
        out |= MICROS_VFS_OPEN_WRITE;
    } else if (acc == O_RDWR) {
        out |= MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE;
    } else {
        return false;
    }
    if ((oflag & O_CREAT) != 0) {
        out |= MICROS_VFS_OPEN_CREATE;
    }
    if ((oflag & O_EXCL) != 0) {
        out |= MICROS_VFS_OPEN_EXCLUSIVE;
    }
    if ((oflag & O_TRUNC) != 0) {
        out |= MICROS_VFS_OPEN_TRUNC;
    }
    if ((oflag & O_APPEND) != 0) {
        out |= MICROS_VFS_OPEN_APPEND;
    }
    if ((oflag & O_NONBLOCK) != 0) {
        out |= MICROS_VFS_OPEN_NONBLOCK;
    }
    if ((oflag & O_DIRECTORY) != 0) {
        out |= MICROS_VFS_OPEN_DIRECTORY;
    }
    if ((oflag & O_CLOEXEC) != 0) {
        out |= MICROS_VFS_OPEN_CLOEXEC;
    }
    if ((oflag & O_CLOFORK) != 0) {
        out |= MICROS_VFS_OPEN_CLOFORK;
    }
    if ((oflag & O_NOCTTY) != 0) {
        out |= MICROS_VFS_OPEN_NOCTTY;
    }
    if ((oflag & O_NOFOLLOW) != 0) {
        out |= MICROS_VFS_OPEN_NOFOLLOW;
    }
    *vfs_flags_out = out;
    return true;
}

static int fcn_reverse_fl(uint32_t vfs_flags)
{
    int out = 0;
    bool r = (vfs_flags & MICROS_VFS_OPEN_READ) != 0;
    bool w = (vfs_flags & MICROS_VFS_OPEN_WRITE) != 0;
    bool x = (vfs_flags & MICROS_VFS_OPEN_EXEC) != 0;

    if (x) {
        out = O_EXEC;
    } else if (r && w) {
        out = O_RDWR;
    } else if (w) {
        out = O_WRONLY;
    } else {
        out = O_RDONLY;
    }
    if ((vfs_flags & MICROS_VFS_OPEN_APPEND) != 0) {
        out |= O_APPEND;
    }
    if ((vfs_flags & MICROS_VFS_OPEN_NONBLOCK) != 0) {
        out |= O_NONBLOCK;
    }
    return out;
}

static int fcn_open_impl(int dirfd_arg, const char *path, int oflag, mode_t mode)
{
    uint32_t vfs_flags = 0;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    struct micros_application_client *client;
    int slot = -1;

    if (!micros_posix_check_path(path)) {
        return -1;
    }
    if (!micros_posix_resolve_dirfd(dirfd_arg, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    if (!fcn_translate_open_flags(oflag, &vfs_flags)) {
        return micros_posix_set_errno(EINVAL);
    }
    client = micros_posix_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = micros_application_openat(
        client, has_dirfd, dirfd, path, vfs_flags,
        (oflag & O_CREAT) != 0 ? (mode & UINT32_C(0777)) : 0U, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return (int)res.descriptor;
}

int open(const char *path, int oflag, ...)
{
    mode_t mode = 0;

    if ((oflag & O_CREAT) != 0) {
        va_list ap;

        va_start(ap, oflag);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return fcn_open_impl(AT_FDCWD, path, oflag, mode);
}

int openat(int fd, const char *path, int oflag, ...)
{
    mode_t mode = 0;

    if ((oflag & O_CREAT) != 0) {
        va_list ap;

        va_start(ap, oflag);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return fcn_open_impl(fd, path, oflag, mode);
}

int creat(const char *path, mode_t mode)
{
    return open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
}

int fcntl(int fd, int cmd, ...)
{
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err;
    int arg = 0;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (cmd == F_SETFD || cmd == F_SETFL || cmd == F_DUPFD
        || cmd == F_DUPFD_CLOEXEC || cmd == F_DUPFD_CLOFORK) {
        va_list ap;

        va_start(ap, cmd);
        arg = va_arg(ap, int);
        va_end(ap);
    }
    if (cmd == F_GETFD) {
        err = micros_application_fcntl((uint32_t)fd, MICROS_VFS_FCNTL_GETFD, 0, &res);
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
            return micros_posix_fail_vfs(err, res.result);
        }
        return ((res.descriptor & MICROS_VFS_FD_CLOEXEC) != 0 ? FD_CLOEXEC : 0)
            | ((res.descriptor & MICROS_VFS_FD_CLOFORK) != 0 ? FD_CLOFORK : 0);
    }
    if (cmd == F_SETFD) {
        uint32_t vfs_arg = ((arg & FD_CLOEXEC) != 0 ? MICROS_VFS_FD_CLOEXEC : 0U)
            | ((arg & FD_CLOFORK) != 0 ? MICROS_VFS_FD_CLOFORK : 0U);

        err = micros_application_fcntl((uint32_t)fd, MICROS_VFS_FCNTL_SETFD, vfs_arg, &res);
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
            return micros_posix_fail_vfs(err, res.result);
        }
        return 0;
    }
    if (cmd == F_GETFL) {
        err = micros_application_fcntl((uint32_t)fd, MICROS_VFS_FCNTL_GETFL, 0, &res);
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
            return micros_posix_fail_vfs(err, res.result);
        }
        return fcn_reverse_fl(res.descriptor);
    }
    if (cmd == F_SETFL) {
        uint32_t vfs_arg = 0;

        if ((arg & O_APPEND) != 0) {
            vfs_arg |= MICROS_VFS_OPEN_APPEND;
        }
        if ((arg & O_NONBLOCK) != 0) {
            vfs_arg |= MICROS_VFS_OPEN_NONBLOCK;
        }
        err = micros_application_fcntl((uint32_t)fd, MICROS_VFS_FCNTL_SETFL, vfs_arg, &res);
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
            return micros_posix_fail_vfs(err, res.result);
        }
        return 0;
    }
    if (cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW
        || cmd == F_OFD_GETLK || cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW) {
        va_list ap;
        struct flock *fl;
        enum micros_vfs_flock_command vcmd;
        enum micros_vfs_lock_type vtype;
        enum micros_vfs_seek_whence vwhence;
        bool is_ofd = cmd == F_OFD_GETLK || cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW;
        bool is_get = cmd == F_GETLK || cmd == F_OFD_GETLK;

        va_start(ap, cmd);
        fl = va_arg(ap, struct flock *);
        va_end(ap);
        if (fl == NULL) {
            return micros_posix_set_errno(EFAULT);
        }
        if (is_ofd && fl->l_pid != 0) {
            return micros_posix_set_errno(EINVAL);
        }
        if (cmd == F_GETLK) {
            vcmd = MICROS_VFS_FLOCK_GETLK;
        } else if (cmd == F_SETLK) {
            vcmd = MICROS_VFS_FLOCK_SETLK;
        } else if (cmd == F_SETLKW) {
            vcmd = MICROS_VFS_FLOCK_SETLKW;
        } else if (cmd == F_OFD_GETLK) {
            vcmd = MICROS_VFS_FLOCK_OFD_GETLK;
        } else if (cmd == F_OFD_SETLK) {
            vcmd = MICROS_VFS_FLOCK_OFD_SETLK;
        } else {
            vcmd = MICROS_VFS_FLOCK_OFD_SETLKW;
        }
        if (fl->l_type == F_RDLCK) {
            vtype = MICROS_VFS_LOCK_RD;
        } else if (fl->l_type == F_WRLCK) {
            vtype = MICROS_VFS_LOCK_WR;
        } else if (fl->l_type == F_UNLCK) {
            vtype = MICROS_VFS_LOCK_UN;
        } else {
            return micros_posix_set_errno(EINVAL);
        }
        if (fl->l_whence == SEEK_SET) {
            vwhence = MICROS_VFS_SEEK_SET;
        } else if (fl->l_whence == SEEK_CUR) {
            vwhence = MICROS_VFS_SEEK_CUR;
        } else if (fl->l_whence == SEEK_END) {
            vwhence = MICROS_VFS_SEEK_END;
        } else {
            return micros_posix_set_errno(EINVAL);
        }
        err = micros_application_flock(
            (uint32_t)fd, vcmd, vtype, vwhence, (int64_t)fl->l_start, (int64_t)fl->l_len, &res
        );
        if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
            return micros_posix_fail_vfs(err, res.result);
        }
        if (is_get) {
            if (res.descriptor == MICROS_VFS_LOCK_UN) {
                fl->l_type = F_UNLCK;
            } else {
                uint64_t raw_pid = (uint64_t)res.uid | ((uint64_t)res.gid << 32);

                fl->l_type = res.descriptor == MICROS_VFS_LOCK_RD ? F_RDLCK : F_WRLCK;
                fl->l_whence = SEEK_SET;
                fl->l_start = (off_t)res.position;
                fl->l_len = (off_t)res.count;
                fl->l_pid = raw_pid == UINT64_MAX ? (pid_t)-1 : (pid_t)raw_pid;
            }
        }
        return 0;
    }
    if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC || cmd == F_DUPFD_CLOFORK) {
        uint32_t dup_flags = cmd == F_DUPFD_CLOEXEC ? MICROS_VFS_FD_CLOEXEC
            : (cmd == F_DUPFD_CLOFORK ? MICROS_VFS_FD_CLOFORK : 0U);

        if (arg < 0 || arg >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
            return micros_posix_set_errno(EINVAL);
        }
        err = micros_application_dup((uint32_t)fd, (uint32_t)arg, dup_flags, &res);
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
    return micros_posix_set_errno(EINVAL);
}
