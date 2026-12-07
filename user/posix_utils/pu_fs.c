#include "user/posix_utils/pu_core.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    PFS_MAX_DEPTH = 32,
};

static unsigned int pfs_get_umask(void)
{
    mode_t m = umask(0);

    (void)umask(m);
    return (unsigned int)m;
}

static bool pfs_stdout_ok(void)
{
    return fflush(stdout) == 0 && !ferror(stdout);
}

static bool pfs_write_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;

    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) {
            errno = EIO;
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

static char *pfs_join_path(const char *dir, const char *name)
{
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    bool need_slash = dlen > 0 && dir[dlen - 1U] != '/';
    char *out = (char *)malloc(dlen + (need_slash ? 1U : 0U) + nlen + 1U);

    if (out == NULL) {
        return NULL;
    }
    memcpy(out, dir, dlen);
    if (need_slash) {
        out[dlen++] = '/';
    }
    memcpy(out + dlen, name, nlen + 1U);
    return out;
}

static void pfs_free_names(char **names, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        free(names[i]);
    }
    free(names);
}

static bool pfs_read_dir_names(
    const char *path,
    bool skip_dots,
    bool skip_hidden,
    char ***out_names,
    size_t *out_count
)
{
    DIR *dir = opendir(path);
    struct dirent *ent;
    char **names = NULL;
    size_t count = 0;
    size_t cap = 0;

    *out_names = NULL;
    *out_count = 0;
    if (dir == NULL) {
        return false;
    }
    while ((ent = readdir(dir)) != NULL) {
        char *dup;

        if (skip_dots && (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)) {
            continue;
        }
        if (skip_hidden && ent->d_name[0] == '.') {
            continue;
        }
        if (count == cap) {
            size_t ncap = cap == 0 ? 16U : cap * 2U;
            char **grown = (char **)realloc(names, ncap * sizeof(*grown));

            if (grown == NULL) {
                (void)closedir(dir);
                pfs_free_names(names, count);
                errno = ENOMEM;
                return false;
            }
            names = grown;
            cap = ncap;
        }
        dup = strdup(ent->d_name);
        if (dup == NULL) {
            (void)closedir(dir);
            pfs_free_names(names, count);
            errno = ENOMEM;
            return false;
        }
        names[count++] = dup;
    }
    (void)closedir(dir);
    *out_names = names;
    *out_count = count;
    return true;
}

static int pfs_mkdir_parents(const char *path, mode_t mode, bool *created_out)
{
    char *copy = strdup(path);
    size_t len;

    *created_out = false;
    if (copy == NULL) {
        return -1;
    }
    len = strlen(copy);
    while (len > 1U && copy[len - 1U] == '/') {
        copy[--len] = '\0';
    }
    for (size_t i = 1U; i < len; ++i) {
        if (copy[i] == '/') {
            copy[i] = '\0';
            if (mkdir(copy, 0777) != 0) {
                struct stat st;

                if (errno != EEXIST || stat(copy, &st) != 0 || !S_ISDIR(st.st_mode)) {
                    free(copy);
                    return -1;
                }
            }
            copy[i] = '/';
        }
    }
    if (mkdir(copy, mode) == 0) {
        *created_out = true;
        free(copy);
        return 0;
    }
    {
        struct stat st;

        if (errno == EEXIST && stat(copy, &st) == 0 && S_ISDIR(st.st_mode)) {
            free(copy);
            return 0;
        }
    }
    free(copy);
    return -1;
}

int pu_cmd_mkdir(int argc, char **argv)
{
    bool parents = false;
    unsigned int mode = 0777U;
    bool has_mode = false;
    unsigned int cur_umask = pfs_get_umask();
    int opt;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "pm:")) != -1) {
        if (opt == 'p') {
            parents = true;
        } else if (opt == 'm') {
            if (!pu_parse_mode(optarg, 0777U, cur_umask, &mode)) {
                (void)fprintf(stderr, "mkdir: invalid mode '%s'\n", optarg);
                return 1;
            }
            has_mode = true;
        } else {
            (void)fprintf(stderr, "mkdir: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (optind >= argc) {
        (void)fprintf(stderr, "mkdir: missing operand\n");
        return 1;
    }
    for (int i = optind; i < argc; ++i) {
        bool created = false;
        int res;

        if (parents) {
            res = pfs_mkdir_parents(argv[i], (mode_t)mode, &created);
        } else {
            res = mkdir(argv[i], (mode_t)mode);
            created = (res == 0);
        }
        if (res != 0) {
            (void)fprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        } else if (has_mode && created && chmod(argv[i], (mode_t)mode) != 0) {
            (void)fprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

int pu_cmd_rmdir(int argc, char **argv)
{
    bool parents = false;
    int opt;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "p")) != -1) {
        if (opt == 'p') {
            parents = true;
        } else {
            (void)fprintf(stderr, "rmdir: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (optind >= argc) {
        (void)fprintf(stderr, "rmdir: missing operand\n");
        return 1;
    }
    for (int i = optind; i < argc; ++i) {
        if (!parents) {
            if (rmdir(argv[i]) != 0) {
                (void)fprintf(stderr, "rmdir: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
            }
            continue;
        }
        {
            char *cur = strdup(argv[i]);

            if (cur == NULL) {
                return 1;
            }
            for (;;) {
                size_t len = strlen(cur);

                while (len > 1U && cur[len - 1U] == '/') {
                    cur[--len] = '\0';
                }
                if (rmdir(cur) != 0) {
                    (void)fprintf(stderr, "rmdir: %s: %s\n", cur, strerror(errno));
                    rc = 1;
                    break;
                }
                while (len > 0 && cur[len - 1U] != '/') {
                    --len;
                }
                while (len > 0 && cur[len - 1U] == '/') {
                    --len;
                }
                if (len == 0) {
                    break;
                }
                cur[len] = '\0';
            }
            free(cur);
        }
    }
    return rc;
}

static bool pfs_is_forbidden_rm_path(const char *path)
{
    size_t len;
    size_t start;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    len = strlen(path);
    while (len > 1U && path[len - 1U] == '/') {
        --len;
    }
    if (len == 1U && path[0] == '/') {
        return true;
    }
    start = len;
    while (start > 0 && path[start - 1U] != '/') {
        --start;
    }
    if (
        (len - start == 1U && path[start] == '.')
        || (len - start == 2U && path[start] == '.' && path[start + 1U] == '.')
    ) {
        return true;
    }
    return false;
}

struct pfs_rm_frame {
    char *path;
    int depth;
    bool expanded;
    bool child_failed;
    bool has_parent;
    size_t parent_idx;
};

static bool pfs_rm_push(
    struct pfs_rm_frame **stack,
    size_t *sp,
    size_t *cap,
    char *path,
    int depth,
    bool has_parent,
    size_t parent_idx
)
{
    if (*sp == *cap) {
        size_t ncap = *cap == 0 ? 16U : (*cap) * 2U;
        struct pfs_rm_frame *grown = (struct pfs_rm_frame *)realloc(
            *stack, ncap * sizeof(*grown)
        );

        if (grown == NULL) {
            return false;
        }
        *stack = grown;
        *cap = ncap;
    }
    (*stack)[*sp].path = path;
    (*stack)[*sp].depth = depth;
    (*stack)[*sp].expanded = false;
    (*stack)[*sp].child_failed = false;
    (*stack)[*sp].has_parent = has_parent;
    (*stack)[*sp].parent_idx = parent_idx;
    ++(*sp);
    return true;
}

static int pfs_rm_tree(const char *root_path, bool force, bool recursive)
{
    struct pfs_rm_frame *stack = NULL;
    size_t sp = 0;
    size_t cap = 0;
    char *root_dup;
    int rc = 0;

    if (pfs_is_forbidden_rm_path(root_path)) {
        (void)fprintf(stderr, "rm: refusing to remove '%s'\n", root_path);
        return 1;
    }
    root_dup = strdup(root_path);
    if (root_dup == NULL || !pfs_rm_push(&stack, &sp, &cap, root_dup, 0, false, 0)) {
        free(root_dup);
        free(stack);
        return 1;
    }
    while (sp > 0) {
        size_t idx = sp - 1U;

        if (stack[idx].expanded) {
            struct pfs_rm_frame f = stack[--sp];

            if (!f.child_failed && rmdir(f.path) != 0) {
                (void)fprintf(stderr, "rm: %s: %s\n", f.path, strerror(errno));
                rc = 1;
                if (f.has_parent) {
                    stack[f.parent_idx].child_failed = true;
                }
            } else if (f.child_failed && f.has_parent) {
                stack[f.parent_idx].child_failed = true;
            }
            free(f.path);
            continue;
        }
        {
            struct stat st;
            bool failed = false;

            if (lstat(stack[idx].path, &st) != 0) {
                if (!(force && errno == ENOENT)) {
                    (void)fprintf(stderr, "rm: %s: %s\n", stack[idx].path, strerror(errno));
                    failed = true;
                }
            } else if (!S_ISDIR(st.st_mode)) {
                if (unlink(stack[idx].path) != 0 && !(force && errno == ENOENT)) {
                    (void)fprintf(stderr, "rm: %s: %s\n", stack[idx].path, strerror(errno));
                    failed = true;
                }
            } else if (!recursive) {
                (void)fprintf(stderr, "rm: %s: is a directory\n", stack[idx].path);
                failed = true;
            } else if (stack[idx].depth >= PFS_MAX_DEPTH) {
                (void)fprintf(stderr, "rm: %s: too deeply nested\n", stack[idx].path);
                failed = true;
            } else {
                char **names = NULL;
                size_t count = 0;

                if (!pfs_read_dir_names(stack[idx].path, true, false, &names, &count)) {
                    (void)fprintf(stderr, "rm: %s: %s\n", stack[idx].path, strerror(errno));
                    failed = true;
                } else {
                    int child_depth = stack[idx].depth + 1;

                    stack[idx].expanded = true;
                    for (size_t i = 0; i < count; ++i) {
                        char *child = pfs_join_path(stack[idx].path, names[i]);

                        if (
                            child == NULL
                            || !pfs_rm_push(&stack, &sp, &cap, child, child_depth, true, idx)
                        ) {
                            free(child);
                            stack[idx].child_failed = true;
                            rc = 1;
                        }
                    }
                    pfs_free_names(names, count);
                    continue;
                }
            }
            {
                struct pfs_rm_frame f = stack[--sp];

                if (failed) {
                    rc = 1;
                    if (f.has_parent) {
                        stack[f.parent_idx].child_failed = true;
                    }
                }
                free(f.path);
            }
        }
    }
    free(stack);
    return rc;
}

int pu_cmd_rm(int argc, char **argv)
{
    bool force = false;
    bool recursive = false;
    int opt;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "frRi")) != -1) {
        if (opt == 'f') force = true;
        else if (opt == 'r' || opt == 'R') recursive = true;
        else if (opt == 'i') { /* non-interactive mode */ }
        else {
            (void)fprintf(stderr, "rm: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (optind >= argc) {
        if (force) {
            return 0;
        }
        (void)fprintf(stderr, "rm: missing operand\n");
        return 1;
    }
    for (int i = optind; i < argc; ++i) {
        if (pfs_rm_tree(argv[i], force, recursive) != 0) {
            rc = 1;
        }
    }
    return rc;
}

static bool pfs_same_inode(const struct stat *a, const struct stat *b)
{
    return a->st_ino != 0 && a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static bool pfs_is_ancestor_dir(const struct stat *src_st, const char *dst_path)
{
    char *cur = strdup(dst_path);
    char *parent = (char *)malloc(PATH_MAX);
    struct stat st;
    struct stat prev;
    bool have_prev = false;
    bool found = false;

    if (cur == NULL || parent == NULL) {
        free(cur);
        free(parent);
        return false;
    }
    /* Find deepest existing prefix of dst_path. */
    while (stat(cur, &st) != 0) {
        if (!pu_dirname(cur, parent, PATH_MAX) || strcmp(parent, cur) == 0) {
            free(cur);
            free(parent);
            return false;
        }
        free(cur);
        cur = strdup(parent);
        if (cur == NULL) {
            free(parent);
            return false;
        }
    }
    free(parent);
    /* Walk upward via "/.." up to root (bounded). */
    for (int step = 0; step <= PFS_MAX_DEPTH; ++step) {
        char *up;

        if (stat(cur, &st) != 0) {
            break;
        }
        if (pfs_same_inode(src_st, &st)) {
            found = true;
            break;
        }
        if (have_prev && pfs_same_inode(&prev, &st)) {
            break;
        }
        prev = st;
        have_prev = true;
        up = pfs_join_path(cur, "..");
        free(cur);
        cur = up;
        if (cur == NULL) {
            break;
        }
    }
    free(cur);
    return found;
}

static int pfs_copy_file(const char *src, const char *dst, mode_t mode, bool preserve)
{
    struct stat sst;
    struct stat dst_st;
    int in_fd;
    int out_fd;
    char *buf;
    int rc = 0;

    if (stat(src, &sst) != 0) {
        (void)fprintf(stderr, "cp: %s: %s\n", src, strerror(errno));
        return 1;
    }
    if (stat(dst, &dst_st) == 0 && pfs_same_inode(&sst, &dst_st)) {
        (void)fprintf(stderr, "cp: '%s' and '%s' are the same file\n", src, dst);
        return 1;
    }
    in_fd = open(src, O_RDONLY);
    if (in_fd < 0) {
        (void)fprintf(stderr, "cp: %s: %s\n", src, strerror(errno));
        return 1;
    }
    out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode & 0777U);
    if (out_fd < 0) {
        (void)fprintf(stderr, "cp: %s: %s\n", dst, strerror(errno));
        (void)close(in_fd);
        return 1;
    }
    buf = (char *)malloc(2048);
    if (buf == NULL) {
        (void)close(in_fd);
        (void)close(out_fd);
        return 1;
    }
    for (;;) {
        ssize_t n = read(in_fd, buf, 2048);

        if (n < 0) {
            if (errno == EINTR) continue;
            (void)fprintf(stderr, "cp: %s: %s\n", src, strerror(errno));
            rc = 1;
            break;
        }
        if (n == 0) {
            break;
        }
        if (!pfs_write_all(out_fd, buf, (size_t)n)) {
            (void)fprintf(stderr, "cp: %s: %s\n", dst, strerror(errno));
            rc = 1;
            break;
        }
    }
    free(buf);
    (void)close(in_fd);
    if (close(out_fd) != 0) {
        (void)fprintf(stderr, "cp: %s: %s\n", dst, strerror(errno));
        rc = 1;
    }
    if (rc == 0 && preserve && chmod(dst, mode & 07777U) != 0) {
        (void)fprintf(stderr, "cp: %s: %s\n", dst, strerror(errno));
        rc = 1;
    }
    return rc;
}

struct pfs_cp_frame {
    char *src;
    char *dst;
    mode_t final_mode;
    int depth;
    bool post_chmod;
};

static bool pfs_cp_push(
    struct pfs_cp_frame **stack,
    size_t *sp,
    size_t *cap,
    char *src,
    char *dst,
    mode_t final_mode,
    int depth,
    bool post_chmod
)
{
    if (*sp == *cap) {
        size_t ncap = *cap == 0 ? 16U : (*cap) * 2U;
        struct pfs_cp_frame *grown = (struct pfs_cp_frame *)realloc(
            *stack, ncap * sizeof(*grown)
        );

        if (grown == NULL) {
            return false;
        }
        *stack = grown;
        *cap = ncap;
    }
    (*stack)[*sp].src = src;
    (*stack)[*sp].dst = dst;
    (*stack)[*sp].final_mode = final_mode;
    (*stack)[*sp].depth = depth;
    (*stack)[*sp].post_chmod = post_chmod;
    ++(*sp);
    return true;
}

static int pfs_copy_tree(
    const char *root_src,
    const char *root_dst,
    bool recursive,
    bool preserve,
    unsigned int cur_umask
)
{
    struct stat root_st;
    struct pfs_cp_frame *stack = NULL;
    size_t sp = 0;
    size_t cap = 0;
    char *sdup;
    char *ddup;
    int rc = 0;

    if (stat(root_src, &root_st) != 0) {
        (void)fprintf(stderr, "cp: %s: %s\n", root_src, strerror(errno));
        return 1;
    }
    if (S_ISDIR(root_st.st_mode)) {
        if (!recursive) {
            (void)fprintf(stderr, "cp: -r not specified; omitting directory '%s'\n", root_src);
            return 1;
        }
        if (pfs_is_ancestor_dir(&root_st, root_dst)) {
            (void)fprintf(
                stderr,
                "cp: cannot copy directory '%s' into itself '%s'\n",
                root_src, root_dst
            );
            return 1;
        }
    }
    sdup = strdup(root_src);
    ddup = strdup(root_dst);
    if (
        sdup == NULL || ddup == NULL
        || !pfs_cp_push(&stack, &sp, &cap, sdup, ddup, 0, 0, false)
    ) {
        free(sdup);
        free(ddup);
        free(stack);
        return 1;
    }
    while (sp > 0) {
        struct pfs_cp_frame f = stack[--sp];

        if (f.post_chmod) {
            if (chmod(f.dst, f.final_mode) != 0) {
                (void)fprintf(stderr, "cp: %s: %s\n", f.dst, strerror(errno));
                rc = 1;
            }
            free(f.src);
            free(f.dst);
            continue;
        }
        {
            struct stat st;

            if (stat(f.src, &st) != 0) {
                (void)fprintf(stderr, "cp: %s: %s\n", f.src, strerror(errno));
                rc = 1;
                free(f.src);
                free(f.dst);
                continue;
            }
            if (!S_ISDIR(st.st_mode)) {
                if (pfs_copy_file(f.src, f.dst, st.st_mode, preserve) != 0) {
                    rc = 1;
                }
                free(f.src);
                free(f.dst);
                continue;
            }
            if (f.depth >= PFS_MAX_DEPTH) {
                (void)fprintf(stderr, "cp: %s: too deeply nested\n", f.src);
                rc = 1;
                free(f.src);
                free(f.dst);
                continue;
            }
            {
                char **names = NULL;
                size_t count = 0;
                bool created = false;
                mode_t final_mode = preserve
                    ? (mode_t)(st.st_mode & 07777U)
                    : (mode_t)((st.st_mode & 0777U) & ~cur_umask);

                if (!pfs_read_dir_names(f.src, true, false, &names, &count)) {
                    (void)fprintf(stderr, "cp: %s: %s\n", f.src, strerror(errno));
                    rc = 1;
                    free(f.src);
                    free(f.dst);
                    continue;
                }
                if (mkdir(f.dst, (st.st_mode & 0777U) | 0700U) == 0) {
                    created = true;
                } else {
                    struct stat dst_st;

                    if (errno != EEXIST || stat(f.dst, &dst_st) != 0 || !S_ISDIR(dst_st.st_mode)) {
                        (void)fprintf(
                            stderr,
                            "cp: %s: %s\n",
                            f.dst,
                            errno == EEXIST ? strerror(ENOTDIR) : strerror(errno)
                        );
                        rc = 1;
                        pfs_free_names(names, count);
                        free(f.src);
                        free(f.dst);
                        continue;
                    }
                }
                if (created || preserve) {
                    char *dst_copy = strdup(f.dst);

                    if (
                        dst_copy == NULL
                        || !pfs_cp_push(&stack, &sp, &cap, NULL, dst_copy, final_mode, f.depth, true)
                    ) {
                        free(dst_copy);
                        rc = 1;
                    }
                }
                for (size_t i = 0; i < count; ++i) {
                    char *cs = pfs_join_path(f.src, names[i]);
                    char *cd = pfs_join_path(f.dst, names[i]);

                    if (
                        cs == NULL || cd == NULL
                        || !pfs_cp_push(&stack, &sp, &cap, cs, cd, 0, f.depth + 1, false)
                    ) {
                        free(cs);
                        free(cd);
                        rc = 1;
                    }
                }
                pfs_free_names(names, count);
                free(f.src);
                free(f.dst);
            }
        }
    }
    free(stack);
    return rc;
}

int pu_cmd_cp(int argc, char **argv)
{
    bool recursive = false;
    bool preserve = false;
    unsigned int cur_umask = pfs_get_umask();
    int opt;
    int nsrc;
    const char *dst;
    struct stat dst_st;
    bool dst_is_dir = false;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "rRfp")) != -1) {
        if (opt == 'r' || opt == 'R') recursive = true;
        else if (opt == 'p') preserve = true;
        else if (opt == 'f') { /* accepted */ }
        else {
            (void)fprintf(stderr, "cp: invalid option -%c\n", optopt);
            return 1;
        }
    }
    nsrc = argc - optind - 1;
    if (nsrc < 1) {
        (void)fprintf(stderr, "cp: missing file operand\n");
        return 1;
    }
    dst = argv[argc - 1];
    if (stat(dst, &dst_st) == 0 && S_ISDIR(dst_st.st_mode)) {
        dst_is_dir = true;
    }
    if (nsrc > 1 && !dst_is_dir) {
        (void)fprintf(stderr, "cp: target '%s' is not a directory\n", dst);
        return 1;
    }
    for (int i = optind; i < argc - 1; ++i) {
        if (dst_is_dir) {
            char *base = (char *)malloc(PATH_MAX);
            char *target = NULL;

            if (base != NULL && pu_basename(argv[i], NULL, base, PATH_MAX)) {
                target = pfs_join_path(dst, base);
            }
            if (target == NULL) {
                (void)fprintf(stderr, "cp: %s: path error\n", argv[i]);
                rc = 1;
            } else if (pfs_copy_tree(argv[i], target, recursive, preserve, cur_umask) != 0) {
                rc = 1;
            }
            free(target);
            free(base);
        } else if (pfs_copy_tree(argv[i], dst, recursive, preserve, cur_umask) != 0) {
            rc = 1;
        }
    }
    return rc;
}

int pu_cmd_mv(int argc, char **argv)
{
    int opt;
    int nsrc;
    const char *dst;
    struct stat dst_st;
    bool dst_is_dir = false;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "fi")) != -1) {
        if (opt != 'f' && opt != 'i') {
            (void)fprintf(stderr, "mv: invalid option -%c\n", optopt);
            return 1;
        }
    }
    nsrc = argc - optind - 1;
    if (nsrc < 1) {
        (void)fprintf(stderr, "mv: missing file operand\n");
        return 1;
    }
    dst = argv[argc - 1];
    if (stat(dst, &dst_st) == 0 && S_ISDIR(dst_st.st_mode)) {
        dst_is_dir = true;
    }
    if (nsrc > 1 && !dst_is_dir) {
        (void)fprintf(stderr, "mv: target '%s' is not a directory\n", dst);
        return 1;
    }
    for (int i = optind; i < argc - 1; ++i) {
        if (dst_is_dir) {
            char *base = (char *)malloc(PATH_MAX);
            char *target = NULL;

            if (base != NULL && pu_basename(argv[i], NULL, base, PATH_MAX)) {
                target = pfs_join_path(dst, base);
            }
            if (target == NULL) {
                (void)fprintf(stderr, "mv: %s: path error\n", argv[i]);
                rc = 1;
            } else if (rename(argv[i], target) != 0) {
                (void)fprintf(stderr, "mv: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
            }
            free(target);
            free(base);
        } else if (rename(argv[i], dst) != 0) {
            (void)fprintf(stderr, "mv: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static int pfs_link_one(const char *src, const char *dest, bool force)
{
    struct stat sst;
    struct stat dst_st;

    if (stat(src, &sst) != 0) {
        (void)fprintf(stderr, "ln: %s: %s\n", src, strerror(errno));
        return 1;
    }
    if (S_ISDIR(sst.st_mode)) {
        (void)fprintf(stderr, "ln: %s: hard link not allowed for directory\n", src);
        return 1;
    }
    if (lstat(dest, &dst_st) == 0) {
        if (pfs_same_inode(&sst, &dst_st)) {
            (void)fprintf(stderr, "ln: '%s' and '%s' are the same file\n", src, dest);
            return 1;
        }
        if (force) {
            if (unlink(dest) != 0) {
                (void)fprintf(stderr, "ln: %s: %s\n", dest, strerror(errno));
                return 1;
            }
        }
    }
    if (link(src, dest) != 0) {
        (void)fprintf(stderr, "ln: %s: %s\n", dest, strerror(errno));
        return 1;
    }
    return 0;
}

int pu_cmd_ln(int argc, char **argv)
{
    bool force = false;
    int opt;
    int nsrc;
    const char *dst;
    struct stat dst_st;
    bool dst_is_dir = false;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "f")) != -1) {
        if (opt == 'f') force = true;
        else {
            (void)fprintf(stderr, "ln: invalid option -%c\n", optopt);
            return 1;
        }
    }
    nsrc = argc - optind - 1;
    if (nsrc < 1) {
        (void)fprintf(stderr, "ln: usage: ln [-f] target link_name\n");
        return 1;
    }
    dst = argv[argc - 1];
    if (stat(dst, &dst_st) == 0 && S_ISDIR(dst_st.st_mode)) {
        dst_is_dir = true;
    }
    if (nsrc > 1 && !dst_is_dir) {
        (void)fprintf(stderr, "ln: target '%s' is not a directory\n", dst);
        return 1;
    }
    for (int i = optind; i < argc - 1; ++i) {
        if (dst_is_dir) {
            char *base = (char *)malloc(PATH_MAX);
            char *target = NULL;

            if (base != NULL && pu_basename(argv[i], NULL, base, PATH_MAX)) {
                target = pfs_join_path(dst, base);
            }
            if (target == NULL) {
                (void)fprintf(stderr, "ln: %s: path error\n", argv[i]);
                rc = 1;
            } else if (pfs_link_one(argv[i], target, force) != 0) {
                rc = 1;
            }
            free(target);
            free(base);
        } else if (pfs_link_one(argv[i], dst, force) != 0) {
            rc = 1;
        }
    }
    return rc;
}

int pu_cmd_touch(int argc, char **argv)
{
    bool no_create = false;
    int opt;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "c")) != -1) {
        if (opt == 'c') no_create = true;
        else {
            (void)fprintf(stderr, "touch: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (optind >= argc) {
        (void)fprintf(stderr, "touch: missing operand\n");
        return 1;
    }
    for (int i = optind; i < argc; ++i) {
        struct stat st;

        if (stat(argv[i], &st) == 0) {
            continue;
        }
        if (no_create) {
            if (errno != ENOENT) {
                (void)fprintf(stderr, "touch: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
            }
            continue;
        }
        {
            int fd = open(argv[i], O_WRONLY | O_CREAT, 0666);

            if (fd < 0) {
                (void)fprintf(stderr, "touch: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
            } else if (close(fd) != 0) {
                (void)fprintf(stderr, "touch: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
            }
        }
    }
    return rc;
}

int pu_cmd_chmod(int argc, char **argv)
{
    const char *spec;
    unsigned int cur_umask = pfs_get_umask();
    int argi = 1;
    int rc = 0;

    if (argi < argc && strcmp(argv[argi], "--") == 0) {
        ++argi;
    }
    if (argc - argi < 2) {
        (void)fprintf(stderr, "chmod: usage: chmod mode file...\n");
        return 1;
    }
    spec = argv[argi++];
    for (int i = argi; i < argc; ++i) {
        struct stat st;
        unsigned int new_mode = 0;

        if (stat(argv[i], &st) != 0) {
            (void)fprintf(stderr, "chmod: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        if (!pu_parse_mode(spec, (unsigned int)st.st_mode, cur_umask, &new_mode)) {
            (void)fprintf(stderr, "chmod: invalid mode '%s'\n", spec);
            return 1;
        }
        if (chmod(argv[i], (mode_t)new_mode) != 0) {
            (void)fprintf(stderr, "chmod: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static int pfs_cmp_str(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int pfs_print_ls_entry(const char *full_path, const char *display, bool long_fmt)
{
    if (!long_fmt) {
        (void)printf("%s\n", display);
        return 0;
    }
    {
        struct stat st;
        char mode_str[11];

        if (lstat(full_path, &st) != 0) {
            (void)fprintf(stderr, "ls: %s: %s\n", full_path, strerror(errno));
            return 1;
        }
        pu_format_ls_mode((unsigned int)st.st_mode, mode_str);
        (void)printf(
            "%s %lu %u %u %lld %s\n",
            mode_str, (unsigned long)st.st_nlink,
            (unsigned int)st.st_uid, (unsigned int)st.st_gid,
            (long long)st.st_size, display
        );
        return 0;
    }
}

int pu_cmd_ls(int argc, char **argv)
{
    bool show_all = false;
    bool long_fmt = false;
    bool dir_only = false;
    int opt;
    int rc = 0;
    char *default_arg[1] = {"."};
    char **paths;
    int pcount;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "al1d")) != -1) {
        if (opt == 'a') show_all = true;
        else if (opt == 'l') long_fmt = true;
        else if (opt == 'd') dir_only = true;
        else if (opt == '1') { /* single column default */ }
        else {
            (void)fprintf(stderr, "ls: invalid option -%c\n", optopt);
            return 1;
        }
    }
    paths = optind < argc ? argv + optind : default_arg;
    pcount = optind < argc ? argc - optind : 1;

    for (int p = 0; p < pcount; ++p) {
        struct stat st;

        if (stat(paths[p], &st) != 0) {
            (void)fprintf(stderr, "ls: %s: %s\n", paths[p], strerror(errno));
            rc = 1;
            continue;
        }
        if (dir_only || !S_ISDIR(st.st_mode)) {
            if (pfs_print_ls_entry(paths[p], paths[p], long_fmt) != 0) {
                rc = 1;
            }
            continue;
        }
        {
            char **names = NULL;
            size_t count = 0;

            if (!pfs_read_dir_names(paths[p], false, !show_all, &names, &count)) {
                (void)fprintf(stderr, "ls: %s: %s\n", paths[p], strerror(errno));
                rc = 1;
                continue;
            }
            if (pcount > 1) {
                (void)printf("%s%s:\n", p > 0 ? "\n" : "", paths[p]);
            }
            if (count > 1) {
                qsort(names, count, sizeof(names[0]), pfs_cmp_str);
            }
            for (size_t i = 0; i < count; ++i) {
                char *full = pfs_join_path(paths[p], names[i]);

                if (full == NULL) {
                    rc = 1;
                } else {
                    if (pfs_print_ls_entry(full, names[i], long_fmt) != 0) {
                        rc = 1;
                    }
                    free(full);
                }
            }
            pfs_free_names(names, count);
        }
    }
    return pfs_stdout_ok() ? rc : 1;
}

static int pfs_cat_fd(int fd, const char *name)
{
    char *buf = (char *)malloc(2048);
    int rc = 0;

    if (buf == NULL) {
        return 1;
    }
    for (;;) {
        ssize_t n = read(fd, buf, 2048);

        if (n < 0) {
            if (errno == EINTR) continue;
            (void)fprintf(stderr, "cat: %s: %s\n", name, strerror(errno));
            rc = 1;
            break;
        }
        if (n == 0) {
            break;
        }
        if (!pfs_write_all(STDOUT_FILENO, buf, (size_t)n)) {
            (void)fprintf(stderr, "cat: write error: %s\n", strerror(errno));
            rc = 1;
            break;
        }
    }
    free(buf);
    return rc;
}

int pu_cmd_cat(int argc, char **argv)
{
    int opt;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "u")) != -1) {
        if (opt != 'u') {
            (void)fprintf(stderr, "cat: invalid option -%c\n", optopt);
            return 1;
        }
    }
    if (optind >= argc) {
        return pfs_cat_fd(STDIN_FILENO, "-");
    }
    for (int i = optind; i < argc; ++i) {
        if (strcmp(argv[i], "-") == 0) {
            if (pfs_cat_fd(STDIN_FILENO, "-") != 0) rc = 1;
        } else {
            int fd = open(argv[i], O_RDONLY);

            if (fd < 0) {
                (void)fprintf(stderr, "cat: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
            } else {
                if (pfs_cat_fd(fd, argv[i]) != 0) rc = 1;
                (void)close(fd);
            }
        }
    }
    return rc;
}
