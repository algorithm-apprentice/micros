#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    CHROOT_MAX_GROUPS = 16,
};

int (*tu_chroot_fn)(const char *path) = chroot;
int (*tu_chdir_fn)(const char *path) = chdir;
int (*tu_setgroups_fn)(size_t size, const gid_t *list) = setgroups;
int (*tu_setgid_fn)(gid_t gid) = setgid;
int (*tu_setuid_fn)(uid_t uid) = setuid;
int (*tu_execvp_fn)(const char *file, char *const argv[]) = execvp;

static bool chroot_parse_u32(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] < '0' || s[0] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0' || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

static FILE *chroot_fopen_nofollow(const char *path)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) return NULL;
    struct stat sb;

    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        (void)close(fd);
        return NULL;
    }
    FILE *fp = fdopen(fd, "r");

    if (fp == NULL) {
        (void)close(fd);
        return NULL;
    }
    return fp;
}

static __attribute__((noinline)) bool chroot_lookup_user(
    const char *authdir,
    const char *user,
    uid_t *uid_out,
    gid_t *gid_out,
    bool *is_named_out
)
{
    uint32_t num = 0U;

    if (chroot_parse_u32(user, &num)) {
        *uid_out = (uid_t)num;
        *gid_out = (gid_t)num;
        *is_named_out = false;
        return true;
    }
    char path[192];

    if (snprintf(path, sizeof(path), "%s/passwd", authdir) >= (int)sizeof(path)) return false;
    FILE *fp = chroot_fopen_nofollow(path);

    if (fp == NULL) return false;
    char line[256];
    bool found = false;

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t l = strlen(line);

        while (l > 0U && (line[l - 1U] == '\n' || line[l - 1U] == '\r')) line[--l] = '\0';
        char *f[7];
        size_t nf = 0U;
        char *p = line;

        while (nf < 7U) {
            f[nf++] = p;
            char *col = strchr(p, ':');

            if (col == NULL) break;
            *col = '\0';
            p = col + 1;
        }
        uint32_t u = 0U, g = 0U;

        if (nf == 7U && strcmp(f[0], user) == 0
            && chroot_parse_u32(f[2], &u) && chroot_parse_u32(f[3], &g)) {
            *uid_out = (uid_t)u;
            *gid_out = (gid_t)g;
            *is_named_out = true;
            found = true;
            break;
        }
    }
    (void)fclose(fp);
    return found;
}

static __attribute__((noinline)) bool chroot_lookup_group(
    const char *authdir,
    const char *grp,
    gid_t *gid_out
)
{
    uint32_t num = 0U;

    if (chroot_parse_u32(grp, &num)) {
        *gid_out = (gid_t)num;
        return true;
    }
    char path[192];

    if (snprintf(path, sizeof(path), "%s/group", authdir) >= (int)sizeof(path)) return false;
    FILE *fp = chroot_fopen_nofollow(path);

    if (fp == NULL) return false;
    char line[256];
    bool found = false;

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t l = strlen(line);

        while (l > 0U && (line[l - 1U] == '\n' || line[l - 1U] == '\r')) line[--l] = '\0';
        char *f[4];
        size_t nf = 0U;
        char *p = line;

        while (nf < 4U) {
            f[nf++] = p;
            char *col = strchr(p, ':');

            if (col == NULL) break;
            *col = '\0';
            p = col + 1;
        }
        uint32_t g = 0U;

        if (nf == 4U && strcmp(f[0], grp) == 0 && chroot_parse_u32(f[2], &g)) {
            *gid_out = (gid_t)g;
            found = true;
            break;
        }
    }
    (void)fclose(fp);
    return found;
}

static __attribute__((noinline)) size_t chroot_collect_groups(
    const char *authdir,
    const char *user,
    gid_t primary_gid,
    gid_t out[CHROOT_MAX_GROUPS]
)
{
    long sys_max = sysconf(_SC_NGROUPS_MAX);
    size_t cap = (sys_max <= 0)
        ? 8U
        : ((sys_max < (long)CHROOT_MAX_GROUPS) ? (size_t)sys_max : (size_t)CHROOT_MAX_GROUPS);
    size_t n = 0U;

    out[n++] = primary_gid;
    if (user == NULL || user[0] == '\0') return n;

    char path[192];

    if (snprintf(path, sizeof(path), "%s/group", authdir) >= (int)sizeof(path)) return n;
    FILE *fp = chroot_fopen_nofollow(path);

    if (fp == NULL) return n;
    char line[256];

    while (n < cap && fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t l = strlen(line);

        while (l > 0U && (line[l - 1U] == '\n' || line[l - 1U] == '\r')) line[--l] = '\0';
        char *f[4];
        size_t nf = 0U;
        char *p = line;

        while (nf < 4U) {
            f[nf++] = p;
            char *col = strchr(p, ':');

            if (col == NULL) break;
            *col = '\0';
            p = col + 1;
        }
        uint32_t gid_u = 0U;

        if (nf != 4U || !chroot_parse_u32(f[2], &gid_u)) continue;
        char *m = f[3];

        while (*m != '\0') {
            char *cm = strchr(m, ',');

            if (cm != NULL) *cm = '\0';
            if (strcmp(m, user) == 0) {
                gid_t g = (gid_t)gid_u;
                bool dup = false;

                for (size_t i = 0U; i < n; ++i) {
                    if (out[i] == g) { dup = true; break; }
                }
                if (!dup && n < cap) out[n++] = g;
                break;
            }
            if (cm == NULL) break;
            m = cm + 1;
        }
    }
    (void)fclose(fp);
    return n;
}

static __attribute__((noinline)) bool chroot_parse_userspec(
    const char *authdir,
    const char *spec,
    uid_t *uid_out,
    gid_t *gid_out,
    gid_t groups_out[CHROOT_MAX_GROUPS],
    size_t *ngroups_out
)
{
    if (spec == NULL || spec[0] == '\0') {
        (void)fprintf(stderr, "chroot: invalid userspec ''\n");
        return false;
    }
    char ubuf[64];
    char gbuf[64];
    const char *colon = strchr(spec, ':');

    gbuf[0] = '\0';
    if (colon != NULL) {
        size_t ulen = (size_t)(colon - spec);
        size_t glen = strlen(colon + 1);

        if (ulen == 0U || ulen >= sizeof(ubuf) || glen == 0U || glen >= sizeof(gbuf)) {
            (void)fprintf(stderr, "chroot: invalid userspec '%s'\n", spec);
            return false;
        }
        memcpy(ubuf, spec, ulen);
        ubuf[ulen] = '\0';
        memcpy(gbuf, colon + 1, glen + 1U);
    } else {
        size_t ulen = strlen(spec);

        if (ulen == 0U || ulen >= sizeof(ubuf)) {
            (void)fprintf(stderr, "chroot: invalid userspec '%s'\n", spec);
            return false;
        }
        memcpy(ubuf, spec, ulen + 1U);
    }

    uid_t u = 0;
    gid_t g = 0;
    bool is_named = false;

    if (!chroot_lookup_user(authdir, ubuf, &u, &g, &is_named)) {
        (void)fprintf(stderr, "chroot: invalid user '%s'\n", ubuf);
        return false;
    }
    if (gbuf[0] != '\0') {
        if (!chroot_lookup_group(authdir, gbuf, &g)) {
            (void)fprintf(stderr, "chroot: invalid group '%s'\n", gbuf);
            return false;
        }
    } else if (!is_named) {
        /* Numeric UID without explicit :GID requires a group unless caller gave UID:GID */
        (void)fprintf(stderr, "chroot: numeric user '%s' requires explicit :group\n", ubuf);
        return false;
    }
    *uid_out = u;
    *gid_out = g;
    *ngroups_out = chroot_collect_groups(authdir, is_named ? ubuf : NULL, g, groups_out);
    return true;
}

int tu_cmd_chroot(int argc, char **argv)
{
    const char *userspec = NULL;
    const char *authdir = "/etc";
    int idx = 1;

    while (idx < argc && argv[idx][0] == '-' && argv[idx][1] != '\0') {
        if (strcmp(argv[idx], "--") == 0) {
            ++idx;
            break;
        }
        if (strncmp(argv[idx], "--userspec=", 11U) == 0) {
            userspec = argv[idx] + 11;
            ++idx;
        } else if (strcmp(argv[idx], "--userspec") == 0 && idx + 1 < argc) {
            userspec = argv[++idx];
            ++idx;
        } else if (strcmp(argv[idx], "-a") == 0 && idx + 1 < argc) {
            authdir = argv[++idx];
            ++idx;
        } else {
            (void)fprintf(
                stderr,
                "usage: chroot [--userspec=USER[:GROUP]] [-a authdir] NEWROOT [COMMAND [ARG...]]\n"
            );
            return 125;
        }
    }
    if (idx >= argc || argv[idx][0] == '\0') {
        (void)fprintf(
            stderr,
            "usage: chroot [--userspec=USER[:GROUP]] [-a authdir] NEWROOT [COMMAND [ARG...]]\n"
        );
        return 125;
    }

    const char *newroot = argv[idx++];
    uid_t drop_uid = 0;
    gid_t drop_gid = 0;
    gid_t drop_groups[CHROOT_MAX_GROUPS];
    size_t drop_ngroups = 0U;

    /* Resolve user/group database BEFORE chroot so minimal jails need no /etc. */
    if (userspec != NULL) {
        if (!chroot_parse_userspec(
                authdir, userspec, &drop_uid, &drop_gid, drop_groups, &drop_ngroups
            )) {
            return 125;
        }
    }

    if (tu_chroot_fn(newroot) != 0) {
        (void)fprintf(stderr, "chroot: cannot change root directory to '%s': %s\n",
                      newroot, strerror(errno));
        return 125;
    }
    if (tu_chdir_fn("/") != 0) {
        (void)fprintf(stderr, "chroot: cannot chdir to '/': %s\n", strerror(errno));
        return 125;
    }

    if (userspec != NULL) {
        if (tu_setgroups_fn(drop_ngroups, drop_groups) != 0
            || tu_setgid_fn(drop_gid) != 0
            || tu_setuid_fn(drop_uid) != 0) {
            (void)fprintf(stderr, "chroot: failed dropping privileges: %s\n", strerror(errno));
            return 125;
        }
        if (tu_setuid_fn == setuid && tu_setgid_fn == setgid) {
            if (getuid() != drop_uid || geteuid() != drop_uid
                || getgid() != drop_gid || getegid() != drop_gid) {
                (void)fprintf(stderr, "chroot: post-drop credential verification failed\n");
                return 125;
            }
        }
    }

    char *default_argv[3];
    char **exec_argv;

    if (idx < argc) {
        exec_argv = argv + idx;
    } else {
        const char *sh = getenv("SHELL");

        if (sh == NULL || sh[0] == '\0') {
            sh = "/bin/sh";
        }
        default_argv[0] = (char *)(uintptr_t)sh;
        default_argv[1] = (char *)(uintptr_t)"-i";
        default_argv[2] = NULL;
        exec_argv = default_argv;
    }

    (void)tu_execvp_fn(exec_argv[0], exec_argv);
    int err = errno;

    (void)fprintf(stderr, "chroot: failed to run command '%s': %s\n",
                  exec_argv[0], strerror(err));
    return err == ENOENT ? 127 : 126;
}
