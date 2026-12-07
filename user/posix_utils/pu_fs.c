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

static int pfs_mkdir_parents(const char *path, mode_t mode)
{
    char *copy = strdup(path);
    size_t len;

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
            if (mkdir(copy, 0777) != 0 && errno != EEXIST) {
                free(copy);
                return -1;
            }
            copy[i] = '/';
        }
    }
    if (mkdir(copy, mode) != 0) {
        struct stat st;

        if (errno != EEXIST || stat(copy, &st) != 0 || !S_ISDIR(st.st_mode)) {
            free(copy);
            return -1;
        }
    }
    free(copy);
    return 0;
}

int pu_cmd_mkdir(int argc, char **argv)
{
    bool parents = false;
    unsigned int mode = 0777U;
    bool has_mode = false;
    int opt;
    int rc = 0;

    optind = 1;
    opterr = 0;
    while ((opt = getopt(argc, argv, "pm:")) != -1) {
        if (opt == 'p') {
            parents = true;
        } else if (opt == 'm') {
            if (!pu_parse_mode(optarg, 0777U, &mode)) {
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
        int res = parents ? pfs_mkdir_parents(argv[i], (mode_t)mode) : mkdir(argv[i], (mode_t)mode);

        if (res != 0) {
            (void)fprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        } else if (has_mode) {
            (void)chmod(argv[i], (mode_t)mode);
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
                {
                    char *slash = strrchr(cur, '/');

                    if (slash == NULL || slash == cur) {
                        break;
                    }
                    *slash = '\0';
                }
            }
            free(cur);
        }
    }
    return rc;
}

static int pfs_rm_tree(const char *path, bool force, bool recursive, int depth)
{
    struct stat st;

    if (depth > PFS_MAX_DEPTH) {
        (void)fprintf(stderr, "rm: %s: too deeply nested\n", path);
        return 1;
    }
    if (lstat(path, &st) != 0) {
        if (force && errno == ENOENT) {
            return 0;
        }
        (void)fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (!S_ISDIR(st.st_mode)) {
        if (unlink(path) != 0) {
            if (force && errno == ENOENT) {
                return 0;
            }
            (void)fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
            return 1;
        }
        return 0;
    }
    if (!recursive) {
        (void)fprintf(stderr, "rm: %s: is a directory\n", path);
        return 1;
    }
    {
        DIR *dir = opendir(path);
        struct dirent *ent;
        char **names = NULL;
        size_t count = 0;
        int rc = 0;

        if (dir == NULL) {
            (void)fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
            return 1;
        }
        while ((ent = readdir(dir)) != NULL) {
            char **grown;
            char *dup;

            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            grown = (char **)realloc(names, (count + 1U) * sizeof(*grown));
            dup = strdup(ent->d_name);
            if (grown == NULL || dup == NULL) {
                free(dup);
                if (grown != NULL) {
                    names = grown;
                }
                rc = 1;
                break;
            }
            names = grown;
            names[count++] = dup;
        }
        (void)closedir(dir);
        for (size_t i = 0; i < count; ++i) {
            char *child = pfs_join_path(path, names[i]);

            if (child == NULL || pfs_rm_tree(child, force, true, depth + 1) != 0) {
                rc = 1;
            }
            free(child);
            free(names[i]);
        }
        free(names);
        if (rc == 0 && rmdir(path) != 0) {
            (void)fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
            rc = 1;
        }
        return rc;
    }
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
        else if (opt == 'i') { /* non-interactive test mode */ }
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
        if (pfs_rm_tree(argv[i], force, recursive, 0) != 0) {
            rc = 1;
        }
    }
    return rc;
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
    if (stat(dst, &dst_st) == 0 && sst.st_ino != 0 && sst.st_ino == dst_st.st_ino) {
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
        {
            ssize_t off = 0;

            while (off < n) {
                ssize_t w = write(out_fd, buf + off, (size_t)(n - off));

                if (w < 0) {
                    if (errno == EINTR) continue;
                    (void)fprintf(stderr, "cp: %s: %s\n", dst, strerror(errno));
                    rc = 1;
                    break;
                }
                off += w;
            }
            if (rc != 0) {
                break;
            }
        }
    }
    free(buf);
    (void)close(in_fd);
    if (close(out_fd) != 0) {
        rc = 1;
    }
    if (rc == 0 && preserve) {
        (void)chmod(dst, mode & 07777U);
    }
    return rc;
}

static int pfs_copy_tree(const char *src, const char *dst, bool recursive, bool preserve, int depth)
{
    struct stat st;

    if (depth > PFS_MAX_DEPTH) {
        (void)fprintf(stderr, "cp: %s: too deeply nested\n", src);
        return 1;
    }
    if (stat(src, &st) != 0) {
        (void)fprintf(stderr, "cp: %s: %s\n", src, strerror(errno));
        return 1;
    }
    if (!S_ISDIR(st.st_mode)) {
        return pfs_copy_file(src, dst, st.st_mode, preserve);
    }
    if (!recursive) {
        (void)fprintf(stderr, "cp: -r not specified; omitting directory '%s'\n", src);
        return 1;
    }
    if (mkdir(dst, st.st_mode & 0777U) != 0 && errno != EEXIST) {
        (void)fprintf(stderr, "cp: %s: %s\n", dst, strerror(errno));
        return 1;
    }
    {
        DIR *dir = opendir(src);
        struct dirent *ent;
        char **names = NULL;
        size_t count = 0;
        int rc = 0;

        if (dir == NULL) {
            (void)fprintf(stderr, "cp: %s: %s\n", src, strerror(errno));
            return 1;
        }
        while ((ent = readdir(dir)) != NULL) {
            char **grown;
            char *dup;

            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            grown = (char **)realloc(names, (count + 1U) * sizeof(*grown));
            dup = strdup(ent->d_name);
            if (grown == NULL || dup == NULL) {
                free(dup);
                if (grown != NULL) names = grown;
                rc = 1;
                break;
            }
            names = grown;
            names[count++] = dup;
        }
        (void)closedir(dir);
        for (size_t i = 0; i < count; ++i) {
            char *cs = pfs_join_path(src, names[i]);
            char *cd = pfs_join_path(dst, names[i]);

            if (cs == NULL || cd == NULL || pfs_copy_tree(cs, cd, true, preserve, depth + 1) != 0) {
                rc = 1;
            }
            free(cs);
            free(cd);
            free(names[i]);
        }
        free(names);
        if (rc == 0 && preserve) {
            (void)chmod(dst, st.st_mode & 07777U);
        }
        return rc;
    }
}

int pu_cmd_cp(int argc, char **argv)
{
    bool recursive = false;
    bool preserve = false;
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
            if (target == NULL || pfs_copy_tree(argv[i], target, recursive, preserve, 0) != 0) {
                rc = 1;
            }
            free(target);
            free(base);
        } else if (pfs_copy_tree(argv[i], dst, recursive, preserve, 0) != 0) {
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
            if (target == NULL || rename(argv[i], target) != 0) {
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
                rc = 1;
            } else {
                if (force) (void)unlink(target);
                if (link(argv[i], target) != 0) {
                    (void)fprintf(stderr, "ln: %s: %s\n", target, strerror(errno));
                    rc = 1;
                }
            }
            free(target);
            free(base);
        } else {
            if (force) (void)unlink(dst);
            if (link(argv[i], dst) != 0) {
                (void)fprintf(stderr, "ln: %s: %s\n", dst, strerror(errno));
                rc = 1;
            }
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
            continue;
        }
        {
            int fd = open(argv[i], O_WRONLY | O_CREAT, 0666);

            if (fd < 0) {
                (void)fprintf(stderr, "touch: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
            } else {
                (void)close(fd);
            }
        }
    }
    return rc;
}

int pu_cmd_chmod(int argc, char **argv)
{
    const char *spec;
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
        if (!pu_parse_mode(spec, (unsigned int)st.st_mode, &new_mode)) {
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

static void pfs_print_ls_entry(const char *full_path, const char *display, bool long_fmt)
{
    if (!long_fmt) {
        (void)printf("%s\n", display);
        return;
    }
    {
        struct stat st;
        char mode_str[11];

        if (stat(full_path, &st) != 0) {
            (void)printf("?????????? 0 0 0 0 %s\n", display);
            return;
        }
        pu_format_ls_mode((unsigned int)st.st_mode, mode_str);
        (void)printf(
            "%s %lu %u %u %lld %s\n",
            mode_str, (unsigned long)st.st_nlink,
            (unsigned int)st.st_uid, (unsigned int)st.st_gid,
            (long long)st.st_size, display
        );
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
            pfs_print_ls_entry(paths[p], paths[p], long_fmt);
            continue;
        }
        {
            DIR *dir = opendir(paths[p]);
            struct dirent *ent;
            char **names = NULL;
            size_t count = 0;

            if (dir == NULL) {
                (void)fprintf(stderr, "ls: %s: %s\n", paths[p], strerror(errno));
                rc = 1;
                continue;
            }
            if (pcount > 1) {
                (void)printf("%s%s:\n", p > 0 ? "\n" : "", paths[p]);
            }
            while ((ent = readdir(dir)) != NULL) {
                char **grown;
                char *dup;

                if (!show_all && ent->d_name[0] == '.') {
                    continue;
                }
                grown = (char **)realloc(names, (count + 1U) * sizeof(*grown));
                dup = strdup(ent->d_name);
                if (grown == NULL || dup == NULL) {
                    free(dup);
                    if (grown != NULL) names = grown;
                    rc = 1;
                    break;
                }
                names = grown;
                names[count++] = dup;
            }
            (void)closedir(dir);
            if (count > 1) {
                qsort(names, count, sizeof(names[0]), pfs_cmp_str);
            }
            for (size_t i = 0; i < count; ++i) {
                char *full = pfs_join_path(paths[p], names[i]);

                if (full != NULL) {
                    pfs_print_ls_entry(full, names[i], long_fmt);
                    free(full);
                }
                free(names[i]);
            }
            free(names);
        }
    }
    return fflush(stdout) == 0 ? rc : 1;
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
        {
            ssize_t off = 0;

            while (off < n) {
                ssize_t w = write(STDOUT_FILENO, buf + off, (size_t)(n - off));

                if (w < 0) {
                    if (errno == EINTR) continue;
                    rc = 1;
                    break;
                }
                off += w;
            }
            if (rc != 0) break;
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
