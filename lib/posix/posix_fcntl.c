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
            | O_NONBLOCK | O_DSYNC | O_RSYNC | O_SYNC
            | O_DIRECTORY | O_CLOEXEC | O_CLOFORK
            | O_NOCTTY | O_NOFOLLOW | O_TTY_INIT
        )) != 0
    ) {
        return false;
    }
    if ((oflag & (O_SYNC & ~O_DSYNC)) != 0 && (oflag & O_DSYNC) == 0) {
        return false;
    }
    static const uint8_t acc_map[3] = {
        VFS_OPEN_READ,
        VFS_OPEN_WRITE,
        VFS_OPEN_READ | VFS_OPEN_WRITE,
    };
    static const uint8_t flag_bits[10][2] = {
        {6U, 2U},   /* O_CREAT -> MICROS_VFS_OPEN_CREATE */
        {7U, 3U},   /* O_EXCL -> MICROS_VFS_OPEN_EXCLUSIVE */
        {8U, 9U},   /* O_NOCTTY -> MICROS_VFS_OPEN_NOCTTY */
        {9U, 6U},   /* O_TRUNC -> MICROS_VFS_OPEN_TRUNC */
        {10U, 7U},  /* O_APPEND -> MICROS_VFS_OPEN_APPEND */
        {11U, 8U},  /* O_NONBLOCK -> MICROS_VFS_OPEN_NONBLOCK */
        {16U, 4U},  /* O_DIRECTORY -> MICROS_VFS_OPEN_DIRECTORY */
        {17U, 10U}, /* O_NOFOLLOW -> MICROS_VFS_OPEN_NOFOLLOW */
        {18U, 11U}, /* O_CLOFORK -> MICROS_VFS_OPEN_CLOFORK */
        {19U, 5U},  /* O_CLOEXEC -> MICROS_VFS_OPEN_CLOEXEC */
    };

    _Static_assert(
        O_CREAT == (1 << 6) && VFS_OPEN_CREATE == (1U << 2)
            && O_EXCL == (1 << 7) && VFS_OPEN_EXCLUSIVE == (1U << 3)
            && O_NOCTTY == (1 << 8) && VFS_OPEN_NOCTTY == (1U << 9)
            && O_TRUNC == (1 << 9) && VFS_OPEN_TRUNC == (1U << 6)
            && O_APPEND == (1 << 10) && VFS_OPEN_APPEND == (1U << 7)
            && O_NONBLOCK == (1 << 11) && VFS_OPEN_NONBLOCK == (1U << 8)
            && O_DIRECTORY == (1 << 16) && VFS_OPEN_DIRECTORY == (1U << 4)
            && O_NOFOLLOW == (1 << 17) && VFS_OPEN_NOFOLLOW == (1U << 10)
            && O_CLOFORK == (1 << 18) && VFS_OPEN_CLOFORK == (1U << 11)
            && O_CLOEXEC == (1 << 19) && VFS_OPEN_CLOEXEC == (1U << 5),
        "open flag bit map mismatch"
    );
    if (acc == O_EXEC) {
        out = VFS_OPEN_EXEC;
    } else if ((unsigned int)acc < 3U) {
        out = acc_map[acc];
    } else {
        return false;
    }
    for (size_t i = 0; i < sizeof(flag_bits) / sizeof(flag_bits[0]); ++i) {
        if ((oflag & (1 << flag_bits[i][0])) != 0) {
            out |= UINT32_C(1) << flag_bits[i][1];
        }
    }
    if ((oflag & O_SYNC) == O_SYNC) {
        out |= VFS_OPEN_SYNC | VFS_OPEN_DSYNC;
    } else if ((oflag & O_DSYNC) != 0) {
        out |= VFS_OPEN_DSYNC;
    }
    if ((oflag & O_RSYNC) != 0) {
        out |= VFS_OPEN_RSYNC;
    }
    *vfs_flags_out = out;
    return true;
}

static int fcn_reverse_fl(uint32_t vfs_flags)
{
    int out;

    _Static_assert(
        O_APPEND == (VFS_OPEN_APPEND << 3)
            && O_NONBLOCK == (VFS_OPEN_NONBLOCK << 3),
        "O_APPEND/O_NONBLOCK shift mismatch"
    );
    if ((vfs_flags & VFS_OPEN_EXEC) != 0) {
        out = O_EXEC;
    } else if ((vfs_flags & VFS_OPEN_WRITE) != 0) {
        out = (vfs_flags & VFS_OPEN_READ) != 0 ? O_RDWR : O_WRONLY;
    } else {
        out = O_RDONLY;
    }
    out |= (int)((vfs_flags & (VFS_OPEN_APPEND | VFS_OPEN_NONBLOCK)) << 3);
    if ((vfs_flags & VFS_OPEN_SYNC) != 0) {
        out |= O_SYNC;
    } else if ((vfs_flags & VFS_OPEN_DSYNC) != 0) {
        out |= O_DSYNC;
    }
    if ((vfs_flags & VFS_OPEN_RSYNC) != 0) {
        out |= O_RSYNC;
    }
    return out;
}

static int fcn_open_impl(int dirfd_arg, const char *path, int oflag, mode_t mode)
{
    uint32_t vfs_flags = 0;
    bool has_dirfd = false;
    uint32_t dirfd = 0;
    struct app_vfs_result res = {0};
    enum app_client_error err;
    struct app_client *client;
    int slot = -1;

    if (!plibc_check_path(path)) {
        return -1;
    }
    if (!plibc_resolve_dirfd(dirfd_arg, path, &has_dirfd, &dirfd)) {
        return -1;
    }
    if (!fcn_translate_open_flags(oflag, &vfs_flags)) {
        return plibc_set_errno(EINVAL);
    }
    client = plibc_acquire_client(&slot);
    if (client == NULL) {
        return -1;
    }
    err = app_openat(
        client, has_dirfd, dirfd, path, vfs_flags,
        (oflag & O_CREAT) != 0 ? (mode & UINT32_C(0777)) : 0U, &res
    );
    plibc_release_client(slot);
    if (err != APP_CLIENT_OK || res.result != VFS_RESULT_OK) {
        return plibc_fail_vfs(err, res.result);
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
    struct app_vfs_result res = {0};
    enum app_client_error err;
    int arg = 0;

    if (cmd == F_MAXFD) {
        int max_fd = -1;

        for (int i = SPAWN_DESCRIPTOR_CAPACITY - 1; i >= 0; --i) {
            struct app_vfs_result probe = {0};

            if (
                app_fcntl((uint32_t)i, VFS_FCNTL_GETFD, 0U, &probe)
                    == APP_CLIENT_OK
                && probe.result == VFS_RESULT_OK
            ) {
                max_fd = i;
                break;
            }
        }
        if (max_fd < 0) {
            return plibc_set_errno(EBADF);
        }
        return max_fd;
    }
    if (fd < 0 || fd >= SPAWN_DESCRIPTOR_CAPACITY) {
        return plibc_set_errno(EBADF);
    }
    if (cmd == F_SETFD || cmd == F_SETFL || cmd == F_DUPFD
        || cmd == F_DUPFD_CLOEXEC || cmd == F_DUPFD_CLOFORK) {
        va_list ap;

        va_start(ap, cmd);
        arg = va_arg(ap, int);
        va_end(ap);
    }
    if (cmd >= F_GETFD && cmd <= F_SETFL) {
        uint32_t vfs_arg = 0;

        _Static_assert(
            F_GETFD == VFS_FCNTL_GETFD && F_SETFD == VFS_FCNTL_SETFD
                && F_GETFL == VFS_FCNTL_GETFL && F_SETFL == VFS_FCNTL_SETFL
                && FD_CLOEXEC == VFS_FD_CLOEXEC && FD_CLOFORK == VFS_FD_CLOFORK,
            "fcntl/FD_CLO* mapping"
        );
        if (cmd == F_SETFD) {
            vfs_arg = (uint32_t)arg & (VFS_FD_CLOEXEC | VFS_FD_CLOFORK);
        } else if (cmd == F_SETFL) {
            vfs_arg = (uint32_t)(arg & (O_APPEND | O_NONBLOCK)) >> 3;
        }
        err = app_fcntl(
            (uint32_t)fd, (enum vfs_fcntl_command)cmd, vfs_arg, &res
        );
        if (err != APP_CLIENT_OK || res.result != VFS_RESULT_OK) {
            goto vfs_fail;
        }
        if (cmd == F_GETFD) {
            return (int)(res.descriptor & (VFS_FD_CLOEXEC | VFS_FD_CLOFORK));
        }
        return cmd == F_GETFL ? fcn_reverse_fl(res.descriptor) : 0;
    }
    if ((cmd >= F_GETLK && cmd <= F_SETLKW) || (cmd >= F_OFD_GETLK && cmd <= F_OFD_SETLKW)) {
        va_list ap;
        struct flock *fl;
        enum vfs_flock_command vcmd;
        bool is_ofd = cmd >= F_OFD_GETLK;

        _Static_assert(F_SETLK == F_GETLK + 1 && F_SETLKW == F_GETLK + 2, "F_*LK spacing");
        _Static_assert(
            F_OFD_SETLK == F_OFD_GETLK + 1 && F_OFD_SETLKW == F_OFD_GETLK + 2,
            "F_OFD_*LK spacing"
        );
        _Static_assert(
            VFS_FLOCK_SETLK == VFS_FLOCK_GETLK + 1
                && VFS_FLOCK_SETLKW == VFS_FLOCK_GETLK + 2
                && VFS_FLOCK_OFD_SETLK == VFS_FLOCK_OFD_GETLK + 1
                && VFS_FLOCK_OFD_SETLKW == VFS_FLOCK_OFD_GETLK + 2,
            "VFS FLOCK spacing"
        );
        _Static_assert(
            F_RDLCK == 0 && F_WRLCK == 1 && F_UNLCK == 2
                && VFS_LOCK_RD == 1 && VFS_LOCK_WR == 2 && VFS_LOCK_UN == 3,
            "lock type spacing"
        );
        _Static_assert(
            SEEK_SET == VFS_SEEK_SET && SEEK_CUR == VFS_SEEK_CUR
                && SEEK_END == VFS_SEEK_END,
            "seek whence spacing"
        );
        va_start(ap, cmd);
        fl = va_arg(ap, struct flock *);
        va_end(ap);
        if (fl == NULL) {
            return plibc_set_errno(EFAULT);
        }
        if ((is_ofd && fl->l_pid != 0)
            || fl->l_type < F_RDLCK || fl->l_type > F_UNLCK
            || fl->l_whence < SEEK_SET || fl->l_whence > SEEK_END) {
            goto einval;
        }
        vcmd = (enum vfs_flock_command)(is_ofd
            ? (VFS_FLOCK_OFD_GETLK + (cmd - F_OFD_GETLK))
            : (VFS_FLOCK_GETLK + (cmd - F_GETLK)));
        err = app_flock(
            (uint32_t)fd, vcmd, (enum vfs_lock_type)(fl->l_type + 1),
            (enum vfs_seek_whence)fl->l_whence, (int64_t)fl->l_start, (int64_t)fl->l_len,
            &res
        );
        if (err != APP_CLIENT_OK || res.result != VFS_RESULT_OK) {
            goto vfs_fail;
        }
        if (cmd == F_GETLK || cmd == F_OFD_GETLK) {
            if (res.descriptor == VFS_LOCK_UN) {
                fl->l_type = F_UNLCK;
            } else {
                fl->l_type = res.descriptor == VFS_LOCK_RD ? F_RDLCK : F_WRLCK;
                fl->l_whence = SEEK_SET;
                fl->l_start = (off_t)res.position;
                fl->l_len = (off_t)res.count;
                fl->l_pid = (pid_t)((uint64_t)res.uid | ((uint64_t)res.gid << 32));
            }
        }
        return 0;
    }
    if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC || cmd == F_DUPFD_CLOFORK) {
        uint32_t dup_flags = cmd == F_DUPFD ? 0U : (uint32_t)(cmd - F_DUPFD_CLOEXEC + 1);

        _Static_assert(
            F_DUPFD_CLOFORK == F_DUPFD_CLOEXEC + 1
                && VFS_FD_CLOEXEC == 1U && VFS_FD_CLOFORK == 2U,
            "F_DUPFD_CLO* mapping"
        );
        if (arg < 0 || arg >= SPAWN_DESCRIPTOR_CAPACITY) {
            goto einval;
        }
        err = app_dup((uint32_t)fd, (uint32_t)arg, dup_flags, &res);
        if (err != APP_CLIENT_OK) {
            goto vfs_fail;
        }
        if (res.result == VFS_RESULT_RANGE) {
            goto einval;
        }
        if (
            res.result == VFS_RESULT_NO_SPACE
            || res.result == VFS_RESULT_DESCRIPTOR_LIMIT
        ) {
            return plibc_set_errno(EMFILE);
        }
        if (res.result != VFS_RESULT_OK) {
            goto vfs_fail;
        }
        return (int)res.descriptor;
    }
einval:
    return plibc_set_errno(EINVAL);
vfs_fail:
    return plibc_fail_vfs(err, res.result);
}

int flock(int fd, int operation)
{
    int base = operation & ~LOCK_NB;
    enum vfs_lock_type lock_type;
    enum vfs_flock_command vcmd;
    struct app_vfs_result res = {0};
    enum app_client_error err;

    if (fd < 0 || fd >= SPAWN_DESCRIPTOR_CAPACITY) {
        return plibc_set_errno(EBADF);
    }
    if ((operation & ~(LOCK_SH | LOCK_EX | LOCK_NB | LOCK_UN)) != 0) {
        return plibc_set_errno(EINVAL);
    }
    if (base == LOCK_SH) {
        lock_type = VFS_LOCK_RD;
    } else if (base == LOCK_EX) {
        lock_type = VFS_LOCK_WR;
    } else if (base == LOCK_UN) {
        lock_type = VFS_LOCK_UN;
    } else {
        return plibc_set_errno(EINVAL);
    }
    vcmd = (operation & LOCK_NB) != 0 ? VFS_FLOCK_BSD_SETLK : VFS_FLOCK_BSD_SETLKW;
    err = app_flock((uint32_t)fd, vcmd, lock_type, VFS_SEEK_SET, 0, 0, &res);
    if (err != APP_CLIENT_OK || res.result != VFS_RESULT_OK) {
        return plibc_fail_vfs(err, res.result);
    }
    return 0;
}
