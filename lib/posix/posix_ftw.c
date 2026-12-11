#include "lib/posix/posix_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct ftw_ancestor {
    dev_t dev;
    ino_t ino;
};

struct ftw_walk_ctx {
    int (*nftw_fn)(const char *, const struct stat *, int, struct FTW *);
    int (*ftw_fn)(const char *, const struct stat *, int);
    int flags;
    int max_fds;
    int open_fds;
    int orig_cwd;
    bool is_nftw;
    bool has_root_dev;
    dev_t root_dev;
    struct ftw_ancestor *ancestors;
    size_t anc_count;
    size_t anc_cap;
    char *path_buf;
    size_t path_cap;
};

static bool ftw_ensure_path(struct ftw_walk_ctx *ctx, size_t need)
{
    size_t cap;
    char *grown;

    if (need <= ctx->path_cap) {
        return true;
    }
    cap = ctx->path_cap == 0U ? 256U : ctx->path_cap * 2U;
    while (cap < need) {
        if (cap > SIZE_MAX / 2U) {
            return false;
        }
        cap *= 2U;
    }
    grown = (char *)realloc(ctx->path_buf, cap);
    if (grown == NULL) {
        return false;
    }
    ctx->path_buf = grown;
    ctx->path_cap = cap;
    return true;
}

static bool ftw_push_ancestor(struct ftw_walk_ctx *ctx, dev_t dev, ino_t ino)
{
    if (ctx->anc_count >= ctx->anc_cap) {
        size_t new_cap = ctx->anc_cap == 0U ? 16U : ctx->anc_cap * 2U;
        struct ftw_ancestor *grown = (struct ftw_ancestor *)realloc(
            ctx->ancestors, new_cap * sizeof(*grown)
        );

        if (grown == NULL) {
            return false;
        }
        ctx->ancestors = grown;
        ctx->anc_cap = new_cap;
    }
    ctx->ancestors[ctx->anc_count++] = (struct ftw_ancestor){.dev = dev, .ino = ino};
    return true;
}

static bool ftw_has_ancestor(const struct ftw_walk_ctx *ctx, dev_t dev, ino_t ino)
{
    for (size_t i = 0; i < ctx->anc_count; ++i) {
        if (ctx->ancestors[i].dev == dev && ctx->ancestors[i].ino == ino) {
            return true;
        }
    }
    return false;
}

static int ftw_compute_base(const char *path, size_t len)
{
    size_t i = len;

    while (i > 1U && path[i - 1U] == '/') {
        --i;
    }
    if (i == 1U && path[0] == '/') {
        return 0;
    }
    while (i > 0U && path[i - 1U] != '/') {
        --i;
    }
    return (int)i;
}

static int ftw_invoke(
    struct ftw_walk_ctx *ctx,
    const char *path,
    size_t path_len,
    const struct stat *st,
    int typeflag,
    int level
)
{
    if (ctx->is_nftw) {
        struct FTW info = {
            .base = ftw_compute_base(path, path_len),
            .level = level,
        };
        return ctx->nftw_fn(path, st, typeflag, &info);
    }
    return ctx->ftw_fn(path, st, typeflag);
}

/*
 * Returns:
 *   0  on success,
 *  -1  if opendir() failed with EACCES (caller should emit FTW_DNR),
 *  -2  on fatal opendir()/readdir()/ENOMEM error (errno preserved; caller fails with -1).
 */
static int ftw_collect_names(const char *dir_path, char ***names_out, size_t *count_out)
{
    DIR *dp = opendir(dir_path);
    char **names = NULL;
    size_t count = 0U;
    size_t cap = 0U;

    *names_out = NULL;
    *count_out = 0U;
    if (dp == NULL) {
        return errno == EACCES ? -1 : -2;
    }
    for (;;) {
        struct dirent *de;

        errno = 0;
        de = readdir(dp);
        if (de == NULL) {
            if (errno != 0) {
                int save = errno;

                for (size_t i = 0; i < count; ++i) {
                    free(names[i]);
                }
                free(names);
                (void)closedir(dp);
                errno = save;
                return -2;
            }
            break;
        }
        if (
            (de->d_name[0] == '.' && de->d_name[1] == '\0')
            || (de->d_name[0] == '.' && de->d_name[1] == '.' && de->d_name[2] == '\0')
        ) {
            continue;
        }
        if (count >= cap) {
            size_t new_cap = cap == 0U ? 16U : cap * 2U;
            char **grown = (char **)realloc(names, new_cap * sizeof(*grown));

            if (grown == NULL) {
                for (size_t i = 0; i < count; ++i) {
                    free(names[i]);
                }
                free(names);
                (void)closedir(dp);
                errno = ENOMEM;
                return -2;
            }
            names = grown;
            cap = new_cap;
        }
        size_t nlen = strlen(de->d_name);
        char *copy = (char *)malloc(nlen + 1U);

        if (copy == NULL) {
            for (size_t i = 0; i < count; ++i) {
                free(names[i]);
            }
            free(names);
            (void)closedir(dp);
            errno = ENOMEM;
            return -2;
        }
        memcpy(copy, de->d_name, nlen + 1U);
        names[count++] = copy;
    }
    (void)closedir(dp);
    *names_out = names;
    *count_out = count;
    return 0;
}

static void ftw_free_names(char **names, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        free(names[i]);
    }
    free(names);
}

static int ftw_restore_parent_dir(
    struct ftw_walk_ctx *ctx,
    int saved_dir_fd,
    size_t parent_len,
    int level
)
{
    if (saved_dir_fd >= 0) {
        int rc = fchdir(saved_dir_fd);

        (void)close(saved_dir_fd);
        if (ctx->open_fds > 0) {
            --ctx->open_fds;
        }
        return rc;
    }
    if (fchdir(ctx->orig_cwd) != 0) {
        return -1;
    }
    if (level > 0 && parent_len > 0U) {
        char saved = ctx->path_buf[parent_len];
        int rc;

        ctx->path_buf[parent_len] = '\0';
        rc = chdir(ctx->path_buf);
        ctx->path_buf[parent_len] = saved;
        return rc;
    }
    return 0;
}

static int ftw_walk(
    struct ftw_walk_ctx *ctx,
    size_t path_len,
    size_t parent_len,
    const char *rel_name,
    int level
)
{
    struct stat st;
    int typeflag;
    bool phys = (ctx->flags & FTW_PHYS) != 0;
    bool mount = (ctx->flags & FTW_MOUNT) != 0;
    bool depth = (ctx->flags & FTW_DEPTH) != 0;
    bool do_chdir = (ctx->flags & FTW_CHDIR) != 0;
    const char *target = do_chdir ? rel_name : ctx->path_buf;
    int stat_rc;

    memset(&st, 0, sizeof(st));
    stat_rc = phys ? lstat(target, &st) : stat(target, &st);
    if (stat_rc != 0) {
        int stat_err = errno;

        if (!phys && ctx->is_nftw) {
            struct stat lst;

            if (lstat(target, &lst) == 0 && S_ISLNK(lst.st_mode)) {
                return ftw_invoke(ctx, ctx->path_buf, path_len, &lst, FTW_SLN, level);
            }
        }
        if (level == 0) {
            errno = stat_err;
            return -1;
        }
        if (stat_err == EACCES || stat_err == ENOENT) {
            return ftw_invoke(ctx, ctx->path_buf, path_len, &st, FTW_NS, level);
        }
        errno = stat_err;
        return -1;
    }
    if (level == 0) {
        ctx->root_dev = st.st_dev;
        ctx->has_root_dev = true;
    } else if (mount && ctx->has_root_dev && st.st_dev != ctx->root_dev) {
        return 0;
    }
    if (S_ISLNK(st.st_mode)) {
        typeflag = FTW_SL;
        return ftw_invoke(ctx, ctx->path_buf, path_len, &st, typeflag, level);
    }
    if (!S_ISDIR(st.st_mode)) {
        typeflag = FTW_F;
        return ftw_invoke(ctx, ctx->path_buf, path_len, &st, typeflag, level);
    }
    if (ftw_has_ancestor(ctx, st.st_dev, st.st_ino)) {
        return 0;
    }

    char **names = NULL;
    size_t count = 0U;
    int dir_rc = ftw_collect_names(target, &names, &count);

    if (dir_rc == -2) {
        return -1;
    }
    if (dir_rc < 0) {
        return ftw_invoke(ctx, ctx->path_buf, path_len, &st, FTW_DNR, level);
    }
    if (!depth) {
        int rc = ftw_invoke(ctx, ctx->path_buf, path_len, &st, FTW_D, level);

        if (rc != 0) {
            ftw_free_names(names, count);
            return rc;
        }
    }
    if (!ftw_push_ancestor(ctx, st.st_dev, st.st_ino)) {
        ftw_free_names(names, count);
        errno = ENOMEM;
        return -1;
    }
    int saved_dir_fd = -1;

    if (do_chdir) {
        /* Respect fd_limit: keep at least one descriptor slot free for child opendir(). */
        if (ctx->open_fds + 1 < ctx->max_fds) {
            saved_dir_fd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (saved_dir_fd >= 0) {
                ++ctx->open_fds;
            }
        }
        if (chdir(target) != 0) {
            int save = errno;

            if (saved_dir_fd >= 0) {
                (void)close(saved_dir_fd);
                if (ctx->open_fds > 0) {
                    --ctx->open_fds;
                }
            }
            --ctx->anc_count;
            ftw_free_names(names, count);
            errno = save;
            return -1;
        }
    }
    int child_rc = 0;

    for (size_t i = 0; i < count; ++i) {
        size_t nlen = strlen(names[i]);
        bool need_slash = path_len > 0U && ctx->path_buf[path_len - 1U] != '/';
        size_t next_len = path_len + (need_slash ? 1U : 0U) + nlen;

        if (!ftw_ensure_path(ctx, next_len + 1U)) {
            errno = ENOMEM;
            child_rc = -1;
            break;
        }
        size_t pos = path_len;

        if (need_slash) {
            ctx->path_buf[pos++] = '/';
        }
        memcpy(ctx->path_buf + pos, names[i], nlen + 1U);
        child_rc = ftw_walk(ctx, next_len, path_len, names[i], level + 1);
        ctx->path_buf[path_len] = '\0';
        if (child_rc != 0) {
            break;
        }
    }
    if (do_chdir) {
        int save_err = errno;
        int restore_rc = ftw_restore_parent_dir(ctx, saved_dir_fd, parent_len, level);

        if (child_rc != 0) {
            errno = save_err;
        } else if (restore_rc != 0) {
            child_rc = -1;
        }
    }
    --ctx->anc_count;
    ftw_free_names(names, count);
    if (child_rc != 0) {
        return child_rc;
    }
    if (depth) {
        return ftw_invoke(ctx, ctx->path_buf, path_len, &st, FTW_DP, level);
    }
    return 0;
}

static int ftw_common(
    const char *path,
    int (*nftw_fn)(const char *, const struct stat *, int, struct FTW *),
    int (*ftw_fn)(const char *, const struct stat *, int),
    bool is_nftw,
    int fd_limit,
    int flags
)
{
    struct ftw_walk_ctx ctx;
    size_t len;
    int rc;

    if (
        path == NULL
        || path[0] == '\0'
        || (is_nftw ? (nftw_fn == NULL) : (ftw_fn == NULL))
        || (flags & ~(FTW_PHYS | FTW_MOUNT | FTW_DEPTH | FTW_CHDIR)) != 0
    ) {
        return micros_posix_set_errno(EINVAL);
    }
    if (fd_limit <= 0) {
        fd_limit = 1;
    }
    memset(&ctx, 0, sizeof(ctx));
    ctx.nftw_fn = nftw_fn;
    ctx.ftw_fn = ftw_fn;
    ctx.flags = flags;
    ctx.max_fds = fd_limit;
    ctx.orig_cwd = -1;
    ctx.is_nftw = is_nftw;
    len = strlen(path);
    if (!ftw_ensure_path(&ctx, len + 1U)) {
        return micros_posix_set_errno(ENOMEM);
    }
    memcpy(ctx.path_buf, path, len + 1U);
    if ((flags & FTW_CHDIR) != 0) {
        ctx.orig_cwd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (ctx.orig_cwd < 0) {
            int save = errno;

            free(ctx.path_buf);
            errno = save;
            return -1;
        }
        ctx.open_fds = 1;
    }
    rc = ftw_walk(&ctx, len, 0U, ctx.path_buf, 0);
    if (ctx.orig_cwd >= 0) {
        int saved_err = errno;

        (void)fchdir(ctx.orig_cwd);
        (void)close(ctx.orig_cwd);
        errno = saved_err;
    }
    free(ctx.ancestors);
    free(ctx.path_buf);
    return rc;
}

int ftw(
    const char *path,
    int (*fn)(const char *, const struct stat *, int),
    int fd_limit
)
{
    return ftw_common(path, NULL, fn, false, fd_limit, 0);
}

int nftw(
    const char *path,
    int (*fn)(const char *, const struct stat *, int, struct FTW *),
    int fd_limit,
    int flags
)
{
    return ftw_common(path, fn, NULL, true, fd_limit, flags);
}
