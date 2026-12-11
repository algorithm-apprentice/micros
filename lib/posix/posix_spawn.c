#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_spawn_core.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

_Static_assert(
    POSIX_SPAWN_RESETIDS == MICROS_SPAWN_FLAG_RESETIDS
        && POSIX_SPAWN_SETPGROUP == MICROS_SPAWN_FLAG_SETPGROUP
        && POSIX_SPAWN_SETSIGDEF == MICROS_SPAWN_FLAG_SETSIGDEF
        && POSIX_SPAWN_SETSIGMASK == MICROS_SPAWN_FLAG_SETSIGMASK
        && POSIX_SPAWN_SETSID == MICROS_SPAWN_FLAG_SETSID,
    "POSIX_SPAWN_* flags mismatch core constants"
);
_Static_assert(
    sizeof(posix_spawnattr_t) == sizeof(struct micros_spawn_attr_core)
        && offsetof(posix_spawnattr_t, __flags) == offsetof(struct micros_spawn_attr_core, flags)
        && offsetof(posix_spawnattr_t, __pgroup) == offsetof(struct micros_spawn_attr_core, pgroup)
        && offsetof(posix_spawnattr_t, __sigdefault)
            == offsetof(struct micros_spawn_attr_core, sigdefault)
        && offsetof(posix_spawnattr_t, __sigmask)
            == offsetof(struct micros_spawn_attr_core, sigmask),
    "posix_spawnattr_t layout must match micros_spawn_attr_core"
);
_Static_assert(
    sizeof(posix_spawn_file_actions_t) == sizeof(struct micros_spawn_actions_core)
        && offsetof(posix_spawn_file_actions_t, __count)
            == offsetof(struct micros_spawn_actions_core, count)
        && offsetof(posix_spawn_file_actions_t, __capacity)
            == offsetof(struct micros_spawn_actions_core, capacity)
        && offsetof(posix_spawn_file_actions_t, __actions)
            == offsetof(struct micros_spawn_actions_core, actions),
    "posix_spawn_file_actions_t layout must match micros_spawn_actions_core"
);

static inline struct micros_spawn_attr_core *spn_attr(posix_spawnattr_t *a)
{
    return (struct micros_spawn_attr_core *)a;
}

static inline const struct micros_spawn_attr_core *spn_attr_const(const posix_spawnattr_t *a)
{
    return (const struct micros_spawn_attr_core *)a;
}

static inline struct micros_spawn_actions_core *spn_fa(posix_spawn_file_actions_t *fa)
{
    return (struct micros_spawn_actions_core *)fa;
}

static inline const struct micros_spawn_actions_core *spn_fa_const(
    const posix_spawn_file_actions_t *fa
)
{
    return (const struct micros_spawn_actions_core *)fa;
}

int posix_spawnattr_init(posix_spawnattr_t *attr)
{
    return micros_spawn_attr_init(spn_attr(attr));
}

int posix_spawnattr_destroy(posix_spawnattr_t *attr)
{
    return micros_spawn_attr_destroy(spn_attr(attr));
}

int posix_spawnattr_getflags(
    const posix_spawnattr_t *restrict attr,
    short *restrict flags
)
{
    return micros_spawn_attr_getflags(spn_attr_const(attr), flags);
}

int posix_spawnattr_setflags(posix_spawnattr_t *attr, short flags)
{
    return micros_spawn_attr_setflags(spn_attr(attr), flags);
}

int posix_spawnattr_getpgroup(
    const posix_spawnattr_t *restrict attr,
    pid_t *restrict pgroup
)
{
    int64_t v = 0;
    int rc = micros_spawn_attr_getpgroup(spn_attr_const(attr), pgroup != NULL ? &v : NULL);

    if (rc == 0) {
        *pgroup = (pid_t)v;
    }
    return rc;
}

int posix_spawnattr_setpgroup(posix_spawnattr_t *attr, pid_t pgroup)
{
    return micros_spawn_attr_setpgroup(spn_attr(attr), (int64_t)pgroup);
}

int posix_spawnattr_getsigdefault(
    const posix_spawnattr_t *restrict attr,
    sigset_t *restrict sigdefault
)
{
    uint64_t v = 0;
    int rc = micros_spawn_attr_getsigdefault(
        spn_attr_const(attr), sigdefault != NULL ? &v : NULL
    );

    if (rc == 0) {
        *sigdefault = (sigset_t)v;
    }
    return rc;
}

int posix_spawnattr_setsigdefault(
    posix_spawnattr_t *restrict attr,
    const sigset_t *restrict sigdefault
)
{
    if (sigdefault == NULL) {
        return EINVAL;
    }
    return micros_spawn_attr_setsigdefault(spn_attr(attr), (uint64_t)*sigdefault);
}

int posix_spawnattr_getsigmask(
    const posix_spawnattr_t *restrict attr,
    sigset_t *restrict sigmask
)
{
    uint64_t v = 0;
    int rc = micros_spawn_attr_getsigmask(
        spn_attr_const(attr), sigmask != NULL ? &v : NULL
    );

    if (rc == 0) {
        *sigmask = (sigset_t)v;
    }
    return rc;
}

int posix_spawnattr_setsigmask(
    posix_spawnattr_t *restrict attr,
    const sigset_t *restrict sigmask
)
{
    if (sigmask == NULL) {
        return EINVAL;
    }
    return micros_spawn_attr_setsigmask(spn_attr(attr), (uint64_t)*sigmask);
}

int posix_spawn_file_actions_init(posix_spawn_file_actions_t *file_actions)
{
    return micros_spawn_actions_init(spn_fa(file_actions));
}

int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *file_actions)
{
    return micros_spawn_actions_destroy(spn_fa(file_actions));
}

int posix_spawn_file_actions_addclose(
    posix_spawn_file_actions_t *file_actions,
    int fildes
)
{
    return micros_spawn_actions_addclose(
        spn_fa(file_actions), fildes, MICROS_SPAWN_DESCRIPTOR_CAPACITY
    );
}

int posix_spawn_file_actions_adddup2(
    posix_spawn_file_actions_t *file_actions,
    int fildes,
    int newfildes
)
{
    return micros_spawn_actions_adddup2(
        spn_fa(file_actions), fildes, newfildes, MICROS_SPAWN_DESCRIPTOR_CAPACITY
    );
}

int posix_spawn_file_actions_addopen(
    posix_spawn_file_actions_t *restrict file_actions,
    int fildes,
    const char *restrict path,
    int oflag,
    mode_t mode
)
{
    return micros_spawn_actions_addopen(
        spn_fa(file_actions), fildes, path, oflag, (uint32_t)mode,
        MICROS_SPAWN_DESCRIPTOR_CAPACITY
    );
}

int posix_spawn_file_actions_addchdir(
    posix_spawn_file_actions_t *restrict file_actions,
    const char *restrict path
)
{
    return micros_spawn_actions_addchdir(spn_fa(file_actions), path);
}

int posix_spawn_file_actions_addfchdir(
    posix_spawn_file_actions_t *file_actions,
    int fildes
)
{
    return micros_spawn_actions_addfchdir(
        spn_fa(file_actions), fildes, MICROS_SPAWN_DESCRIPTOR_CAPACITY
    );
}

static void spn_child_fail(int err_wfd, int err_no)
{
    int code = err_no != 0 ? err_no : EIO;
    const uint8_t *p = (const uint8_t *)&code;
    size_t off = 0U;

    while (off < sizeof(code)) {
        ssize_t n = write(err_wfd, p + off, sizeof(code) - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        off += (size_t)n;
    }
    (void)close(err_wfd);
    _exit(127);
}

static bool spn_relocate_errfd(
    int *err_wfd,
    const struct micros_spawn_actions_core *fa,
    int avoid_fd
)
{
    int cur = *err_wfd;

    for (int cand = MICROS_SPAWN_DESCRIPTOR_CAPACITY - 1; cand >= 0; --cand) {
        if (cand == cur || cand == avoid_fd) {
            continue;
        }
        if (fa != NULL && micros_spawn_actions_references_fd(fa, cand)) {
            continue;
        }
        if (fcntl(cand, F_GETFD) == -1 && errno == EBADF) {
            if (dup3(cur, cand, O_CLOEXEC) >= 0) {
                (void)close(cur);
                *err_wfd = cand;
                return true;
            }
        }
    }
    /* Fallback: pick any free descriptor not equal to avoid_fd. */
    for (int cand = MICROS_SPAWN_DESCRIPTOR_CAPACITY - 1; cand >= 0; --cand) {
        if (cand == cur || cand == avoid_fd) {
            continue;
        }
        if (fcntl(cand, F_GETFD) == -1 && errno == EBADF) {
            if (dup3(cur, cand, O_CLOEXEC) >= 0) {
                (void)close(cur);
                *err_wfd = cand;
                return true;
            }
        }
    }
    return false;
}

static void spn_child_exec(
    int err_wfd,
    const char *path,
    const char *path_env,
    char *path_buf,
    char *const argv[],
    char *const envp[],
    bool search_path
)
{
    char *const *use_env = envp != NULL ? envp : environ;

    if (path[0] == '\0') {
        spn_child_fail(err_wfd, ENOENT);
    }
    if (!search_path || strchr(path, '/') != NULL) {
        (void)execve(path, argv, use_env);
        spn_child_fail(err_wfd, errno);
    }
    {
        const char *p = (path_env != NULL && path_env[0] != '\0') ? path_env : "/bin:/sbin";
        int saved_err = ENOENT;

        for (;;) {
            const char *colon = strchr(p, ':');
            size_t dir_len = colon != NULL ? (size_t)(colon - p) : strlen(p);

            if (micros_spawn_format_path_candidate(p, dir_len, path, path_buf, PATH_MAX)) {
                (void)execve(path_buf, argv, use_env);
                if (errno == EACCES || errno == EPERM) {
                    saved_err = EACCES;
                } else if (errno != ENOENT && errno != ENOTDIR) {
                    spn_child_fail(err_wfd, errno);
                }
            }
            if (colon == NULL) {
                break;
            }
            p = colon + 1;
        }
        spn_child_fail(err_wfd, saved_err);
    }
}

static void spn_child_run(
    int err_wfd,
    const char *path,
    const char *path_env,
    char *path_buf,
    const struct micros_spawn_actions_core *fa,
    const struct micros_spawn_attr_core *attr,
    sigset_t saved_mask,
    char *const argv[],
    char *const envp[],
    bool search_path
)
{
    sigset_t child_block_all;

    /* Ensure PM's process signal mask is genuinely all-blocked in the single-threaded child,
     * even when the parent was multi-threaded and had signals unblocked on sibling threads. */
    (void)sigfillset(&child_block_all);
    (void)sigprocmask(SIG_SETMASK, &child_block_all, NULL);

    /* Move err_wfd away from any descriptor referenced by file_actions upfront. */
    if (fa != NULL && micros_spawn_actions_references_fd(fa, err_wfd)) {
        if (!spn_relocate_errfd(&err_wfd, fa, -1)) {
            spn_child_fail(err_wfd, EMFILE);
        }
    }
    /* 1. Apply spawn attributes in POSIX.1-2024 order.
     * Always reset caught parent handlers to SIG_DFL (and honor POSIX_SPAWN_SETSIGDEF)
     * before signals can be unmasked prior to execve(). */
    {
        struct sigaction dfl;

        memset(&dfl, 0, sizeof(dfl));
        dfl.sa_handler = SIG_DFL;
        for (int sig = 1; sig < NSIG; ++sig) {
            bool force_dfl;

            if (sig == SIGKILL || sig == SIGSTOP) {
                continue;
            }
            force_dfl = attr != NULL
                && (attr->flags & MICROS_SPAWN_FLAG_SETSIGDEF) != 0
                && sigismember(&attr->sigdefault, sig) == 1;
            if (!force_dfl) {
                struct sigaction old_sa;

                if (sigaction(sig, NULL, &old_sa) != 0) {
                    spn_child_fail(err_wfd, errno);
                }
                if (
                    (old_sa.sa_flags & SA_SIGINFO) == 0
                    && (old_sa.sa_handler == SIG_DFL || old_sa.sa_handler == SIG_IGN)
                ) {
                    continue;
                }
            }
            if (sigaction(sig, &dfl, NULL) != 0) {
                spn_child_fail(err_wfd, errno);
            }
        }
    }
    if (attr != NULL) {
        if ((attr->flags & MICROS_SPAWN_FLAG_SETSID) != 0) {
            if (setsid() < 0) {
                spn_child_fail(err_wfd, errno);
            }
        }
        if ((attr->flags & MICROS_SPAWN_FLAG_SETPGROUP) != 0) {
            if (setpgid(0, (pid_t)attr->pgroup) != 0) {
                spn_child_fail(err_wfd, errno);
            }
        }
        if ((attr->flags & MICROS_SPAWN_FLAG_RESETIDS) != 0) {
            if (setgid(getgid()) != 0 || setuid(getuid()) != 0) {
                spn_child_fail(err_wfd, errno);
            }
        }
    }
    /* 2. Apply file actions strictly in order. */
    if (fa != NULL) {
        for (size_t i = 0; i < fa->count; ++i) {
            const struct micros_spawn_action_entry *a = &fa->actions[i];

            switch (a->kind) {
            case MICROS_SPAWN_ACT_CLOSE:
                if (a->fd == err_wfd) {
                    spn_child_fail(err_wfd, EBADF);
                }
                if (close(a->fd) != 0) {
                    spn_child_fail(err_wfd, errno);
                }
                break;
            case MICROS_SPAWN_ACT_DUP2:
                if (a->fd == err_wfd) {
                    spn_child_fail(err_wfd, EBADF);
                }
                if (a->newfd == err_wfd && !spn_relocate_errfd(&err_wfd, fa, a->newfd)) {
                    spn_child_fail(err_wfd, EMFILE);
                }
                if (a->fd == a->newfd) {
                    int fd_flags = fcntl(a->fd, F_GETFD);

                    if (fd_flags < 0) {
                        spn_child_fail(err_wfd, errno);
                    }
                    /* POSIX.1-2024: adddup2(fd, fd) must clear FD_CLOEXEC. */
                    if ((fd_flags & FD_CLOEXEC) != 0
                        && fcntl(a->fd, F_SETFD, fd_flags & ~FD_CLOEXEC) != 0) {
                        spn_child_fail(err_wfd, errno);
                    }
                } else if (dup2(a->fd, a->newfd) < 0) {
                    spn_child_fail(err_wfd, errno);
                }
                break;
            case MICROS_SPAWN_ACT_OPEN: {
                int opened;

                if (a->fd == err_wfd && !spn_relocate_errfd(&err_wfd, fa, a->fd)) {
                    spn_child_fail(err_wfd, EMFILE);
                }
                /* POSIX.1-2024: close any existing descriptor at fildes BEFORE opening path. */
                (void)close(a->fd);
                opened = open(a->path, a->oflag, (mode_t)a->mode);
                if (opened < 0) {
                    spn_child_fail(err_wfd, errno);
                }
                if (opened != a->fd) {
                    int dup_rc;
                    int saved_err;
                    int want_fd_flags = 0;

                    if ((a->oflag & O_CLOEXEC) != 0) {
                        want_fd_flags |= FD_CLOEXEC;
                    }
                    if ((a->oflag & O_CLOFORK) != 0) {
                        want_fd_flags |= FD_CLOFORK;
                    }
                    dup_rc = dup2(opened, a->fd);
                    saved_err = errno;
                    (void)close(opened);
                    if (dup_rc < 0) {
                        spn_child_fail(err_wfd, saved_err);
                    }
                    if (want_fd_flags != 0 && fcntl(a->fd, F_SETFD, want_fd_flags) != 0) {
                        spn_child_fail(err_wfd, errno);
                    }
                }
                break;
            }
            case MICROS_SPAWN_ACT_CHDIR:
                if (chdir(a->path) != 0) {
                    spn_child_fail(err_wfd, errno);
                }
                break;
            case MICROS_SPAWN_ACT_FCHDIR:
                if (a->fd == err_wfd) {
                    spn_child_fail(err_wfd, EBADF);
                }
                if (fchdir(a->fd) != 0) {
                    spn_child_fail(err_wfd, errno);
                }
                break;
            case MICROS_SPAWN_ACT_NONE:
            default:
                spn_child_fail(err_wfd, EINVAL);
                break;
            }
        }
    }
    /* 3. Restore or apply child signal mask before exec. */
    if (attr != NULL && (attr->flags & MICROS_SPAWN_FLAG_SETSIGMASK) != 0) {
        if (sigprocmask(SIG_SETMASK, &attr->sigmask, NULL) != 0) {
            spn_child_fail(err_wfd, errno);
        }
    } else {
        (void)sigprocmask(SIG_SETMASK, &saved_mask, NULL);
    }
    /* 4. Detach any inherited SysV IPC registry/shm accounting before exec. */
    if (micros_posix_sysv_exit_hook != NULL) {
        micros_posix_sysv_exit_hook();
    }
    /* 5. Execute target program image. */
    spn_child_exec(err_wfd, path, path_env, path_buf, argv, envp, search_path);
}

static int spn_spawn_common(
    pid_t *restrict pid,
    const char *restrict path,
    const posix_spawn_file_actions_t *file_actions,
    const posix_spawnattr_t *restrict attrp,
    char *const argv[restrict],
    char *const envp[restrict],
    bool search_path
)
{
    const struct micros_spawn_attr_core *attr = spn_attr_const(attrp);
    const struct micros_spawn_actions_core *fa = spn_fa_const(file_actions);
    const char *path_env = NULL;
    char *path_buf = NULL;
    int errpipe[2];
    sigset_t all_mask;
    sigset_t saved_mask;
    bool mask_saved = false;
    pid_t child;

    if (path == NULL || argv == NULL) {
        return EINVAL;
    }
    if (
        attr != NULL
        && ((unsigned int)(unsigned short)attr->flags
            & ~(unsigned int)MICROS_SPAWN_FLAG_DEFINED_MASK) != 0U
    ) {
        return EINVAL;
    }
    if (search_path && strchr(path, '/') == NULL) {
        path_env = getenv("PATH");
        path_buf = (char *)malloc(PATH_MAX);
        if (path_buf == NULL) {
            return ENOMEM;
        }
    }
    if (pipe2(errpipe, O_CLOEXEC) != 0) {
        int err = errno;

        free(path_buf);
        return err;
    }
    (void)sigfillset(&all_mask);
    if (sigprocmask(SIG_SETMASK, &all_mask, &saved_mask) == 0) {
        mask_saved = true;
    }
    child = _Fork();
    if (child < 0) {
        int err = errno;

        if (mask_saved) {
            (void)sigprocmask(SIG_SETMASK, &saved_mask, NULL);
        }
        (void)close(errpipe[0]);
        (void)close(errpipe[1]);
        free(path_buf);
        return err;
    }
    if (child == 0) {
        (void)close(errpipe[0]);
        spn_child_run(
            errpipe[1], path, path_env, path_buf, fa, attr, saved_mask,
            argv, envp, search_path
        );
        _exit(127);
    }
    if (mask_saved) {
        (void)sigprocmask(SIG_SETMASK, &saved_mask, NULL);
    }
    free(path_buf);
    (void)close(errpipe[1]);
    {
        int child_err = 0;
        uint8_t *dst = (uint8_t *)&child_err;
        size_t got = 0U;

        while (got < sizeof(child_err)) {
            ssize_t n = read(errpipe[0], dst + got, sizeof(child_err) - got);

            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                child_err = errno;
                got = sizeof(child_err);
                break;
            }
            if (n == 0) {
                break;
            }
            got += (size_t)n;
        }
        (void)close(errpipe[0]);
        if (got == 0U) {
            if (pid != NULL) {
                *pid = child;
            }
            return 0;
        }
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
        }
        return child_err != 0 ? child_err : EIO;
    }
}

int posix_spawn(
    pid_t *restrict pid,
    const char *restrict path,
    const posix_spawn_file_actions_t *file_actions,
    const posix_spawnattr_t *restrict attrp,
    char *const argv[restrict],
    char *const envp[restrict]
)
{
    return spn_spawn_common(pid, path, file_actions, attrp, argv, envp, false);
}

int posix_spawnp(
    pid_t *restrict pid,
    const char *restrict file,
    const posix_spawn_file_actions_t *file_actions,
    const posix_spawnattr_t *restrict attrp,
    char *const argv[restrict],
    char *const envp[restrict]
)
{
    return spn_spawn_common(pid, file, file_actions, attrp, argv, envp, true);
}
