#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "lib/pkg/pkg_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t g_stage_seq = 0U;

struct pkg_name_list {
    char items[PKG_DB_MAX][PKG_NAME_MAX];
    size_t count;
};

/* ==================== Filesystem & DB Lock Helpers ==================== */

enum pkg_error pkg_mkdirs_abs(const char *abs_dir)
{
    char buf[PKG_PATH_MAX];
    size_t len;

    if (!pkg_parse_abs_prefix(abs_dir, buf, sizeof(buf))) {
        return PKG_ERR_INVALID;
    }
    len = strlen(buf);
    for (size_t i = 1U; i <= len; ++i) {
        if (buf[i] == '/' || buf[i] == '\0') {
            char saved = buf[i];
            struct stat st;

            buf[i] = '\0';
            if (lstat(buf, &st) == 0) {
                if (!S_ISDIR(st.st_mode)) {
                    return PKG_ERR_EXIST;
                }
            } else if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
                return errno == EACCES || errno == EPERM ? PKG_ERR_PERM : PKG_ERR_IO;
            }
            buf[i] = saved;
        }
    }
    return PKG_OK;
}

enum pkg_error pkg_mkdirs_under(const char *root, const char *rel_dir)
{
    char cur[PKG_PATH_MAX];
    char clean_rel[PKG_PATH_MAX];
    size_t pos = 0U;

    if (rel_dir == NULL || rel_dir[0] == '\0') {
        return PKG_OK;
    }
    if (!pkg_parse_rel_path(rel_dir, clean_rel, sizeof(clean_rel))) {
        return PKG_ERR_ARCHIVE;
    }
    if (!pkg_fmt_path(cur, sizeof(cur), "%s", root)) {
        return PKG_ERR_INVALID;
    }
    while (clean_rel[pos] != '\0') {
        size_t s = pos;
        size_t clen;
        size_t cur_len = strlen(cur);
        struct stat st;

        while (clean_rel[pos] != '\0' && clean_rel[pos] != '/') {
            ++pos;
        }
        clen = pos - s;
        if (cur_len + 1U + clen >= sizeof(cur)) {
            return PKG_ERR_INVALID;
        }
        cur[cur_len] = '/';
        memcpy(cur + cur_len + 1U, clean_rel + s, clen);
        cur[cur_len + 1U + clen] = '\0';

        if (lstat(cur, &st) == 0) {
            if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
                return PKG_ERR_ARCHIVE;
            }
        } else if (mkdir(cur, 0755) != 0 && errno != EEXIST) {
            return errno == EACCES || errno == EPERM ? PKG_ERR_PERM : PKG_ERR_IO;
        }
        if (clean_rel[pos] == '/') {
            ++pos;
        }
    }
    return PKG_OK;
}

static void pkg_rm_rf_depth(const char *path, unsigned depth)
{
    struct stat st;

    if (path == NULL || depth > PKG_MAX_DIR_DEPTH || lstat(path, &st) != 0) {
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        (void)unlink(path);
        return;
    }
    DIR *dp = opendir(path);
    if (dp != NULL) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            char child[PKG_PATH_MAX];
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                continue;
            }
            if (pkg_fmt_path(child, sizeof(child), "%s/%s", path, de->d_name)) {
                pkg_rm_rf_depth(child, depth + 1U);
            }
        }
        (void)closedir(dp);
    }
    (void)rmdir(path);
}

void pkg_rm_rf(const char *path)
{
    pkg_rm_rf_depth(path, 0U);
}

void pkg_prune_empty_dirs(const char *root, const char *rel_path)
{
    char rel[PKG_PATH_MAX];

    if (root == NULL || rel_path == NULL) {
        return;
    }
    (void)snprintf(rel, sizeof(rel), "%s", rel_path);
    for (;;) {
        char *slash = strrchr(rel, '/');
        char abs_dir[PKG_PATH_MAX];

        if (slash == NULL) {
            break;
        }
        *slash = '\0';
        if (rel[0] == '\0') {
            break;
        }
        if (!pkg_fmt_path(abs_dir, sizeof(abs_dir), "%s/%s", root, rel)) {
            break;
        }
        if (rmdir(abs_dir) != 0) {
            break;
        }
    }
}

enum pkg_error pkg_read_entire_file(
    const char *path,
    size_t max_bytes,
    char **buf_out,
    size_t *len_out
)
{
    int fd = open(path, O_RDONLY);
    struct stat st;
    char *buf;
    size_t off = 0U;

    if (fd < 0) {
        return errno == ENOENT ? PKG_ERR_NOENT : PKG_ERR_IO;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        (void)close(fd);
        return PKG_ERR_IO;
    }
    if ((uint64_t)st.st_size > max_bytes) {
        (void)close(fd);
        return PKG_ERR_LIMIT;
    }
    buf = malloc((size_t)st.st_size + 1U);
    if (buf == NULL) {
        (void)close(fd);
        return PKG_ERR_NOMEM;
    }
    while (off < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + off, (size_t)st.st_size - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            (void)close(fd);
            return PKG_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        off += (size_t)n;
    }
    (void)close(fd);
    buf[off] = '\0';
    *buf_out = buf;
    if (len_out != NULL) {
        *len_out = off;
    }
    return PKG_OK;
}

enum pkg_error pkg_write_file_atomic(
    const char *path,
    const void *data,
    size_t len,
    uint32_t mode
)
{
    char tmp[PKG_PATH_MAX];
    int fd;
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0U;

    if (!pkg_fmt_path(tmp, sizeof(tmp), "%s.tmp.XXXXXX", path)) {
        return PKG_ERR_INVALID;
    }
    fd = mkstemp(tmp);
    if (fd < 0) {
        return errno == EACCES || errno == EPERM ? PKG_ERR_PERM : PKG_ERR_IO;
    }
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            (void)unlink(tmp);
            return PKG_ERR_IO;
        }
        off += (size_t)n;
    }
    (void)chmod(tmp, (mode_t)(mode & 0777U));
    if (close(fd) != 0) {
        (void)unlink(tmp);
        return PKG_ERR_IO;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return PKG_ERR_IO;
    }
    return PKG_OK;
}

enum pkg_error pkg_copy_file_mode(const char *src, const char *dst, uint32_t mode)
{
    int sfd = open(src, O_RDONLY);
    int dfd;
    uint8_t buf[4096];

    if (sfd < 0) {
        return PKG_ERR_IO;
    }
    dfd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, (mode_t)(mode & 0777U));
    if (dfd < 0) {
        (void)close(sfd);
        return errno == EACCES || errno == EPERM ? PKG_ERR_PERM : PKG_ERR_IO;
    }
    for (;;) {
        ssize_t n = read(sfd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(sfd);
            (void)close(dfd);
            (void)unlink(dst);
            return PKG_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        size_t off = 0U;
        while (off < (size_t)n) {
            ssize_t w = write(dfd, buf + off, (size_t)n - off);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                (void)close(sfd);
                (void)close(dfd);
                (void)unlink(dst);
                return PKG_ERR_IO;
            }
            off += (size_t)w;
        }
    }
    (void)chmod(dst, (mode_t)(mode & 0777U));
    (void)close(sfd);
    if (close(dfd) != 0) {
        (void)unlink(dst);
        return PKG_ERR_IO;
    }
    return PKG_OK;
}

static enum pkg_error pkg_check_write_perm(const struct pkg_config *cfg, FILE *err_out)
{
    if (cfg->enforce_root && geteuid() != 0) {
        pkg_errf(err_out, "permission denied: root privileges required to modify %s", cfg->db_dir);
        return PKG_ERR_PERM;
    }
    return PKG_OK;
}

static int pkg_db_lock(const struct pkg_config *cfg, enum pkg_error *err_out)
{
    char lock_path[PKG_PATH_MAX];
    enum pkg_error rc = pkg_mkdirs_abs(cfg->db_dir);
    int fd;

    if (rc != PKG_OK) {
        *err_out = rc;
        return -1;
    }
    if (!pkg_fmt_path(lock_path, sizeof(lock_path), "%s/.pkg.lock", cfg->db_dir)) {
        *err_out = PKG_ERR_INVALID;
        return -1;
    }
    fd = open(lock_path, O_RDWR | O_CREAT | O_NOFOLLOW, 0644);
    if (fd < 0) {
        *err_out = errno == EACCES || errno == EPERM ? PKG_ERR_PERM : PKG_ERR_IO;
        return -1;
    }
    while (flock(fd, LOCK_EX) != 0) {
        if (errno != EINTR) {
            (void)close(fd);
            *err_out = PKG_ERR_IO;
            return -1;
        }
    }
    *err_out = PKG_OK;
    return fd;
}

static void pkg_db_unlock(int lock_fd)
{
    if (lock_fd >= 0) {
        (void)flock(lock_fd, LOCK_UN);
        (void)close(lock_fd);
    }
}

const char *pkg_effective_prefix(
    const struct pkg_config *cfg,
    const struct pkg_manifest *m
)
{
    if (cfg != NULL && cfg->prefix[0] != '\0') {
        return cfg->prefix;
    }
    if (m != NULL && m->cwd[0] != '\0') {
        return m->cwd;
    }
    return "/usr/pkg";
}

/* ==================== Package Database Queries ==================== */

static int name_str_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

enum pkg_error pkg_db_list(
    const struct pkg_config *cfg,
    char names_out[PKG_DB_MAX][PKG_NAME_MAX],
    size_t *count_out
)
{
    DIR *dp;
    struct dirent *de;
    size_t n = 0U;

    if (cfg == NULL || names_out == NULL || count_out == NULL) {
        return PKG_ERR_INVALID;
    }
    *count_out = 0U;
    dp = opendir(cfg->db_dir);
    if (dp == NULL) {
        return errno == ENOENT ? PKG_OK : PKG_ERR_IO;
    }
    while ((de = readdir(dp)) != NULL) {
        char cpath[PKG_PATH_MAX];
        struct stat st;

        if (de->d_name[0] == '.') {
            continue;
        }
        if (!pkg_split_name(de->d_name, NULL, 0U, NULL, 0U)) {
            continue;
        }
        if (!pkg_fmt_path(cpath, sizeof(cpath), "%s/%s/+CONTENTS", cfg->db_dir, de->d_name)) {
            continue;
        }
        if (lstat(cpath, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (n >= PKG_DB_MAX) {
            (void)closedir(dp);
            return PKG_ERR_LIMIT;
        }
        (void)snprintf(names_out[n++], PKG_NAME_MAX, "%s", de->d_name);
    }
    (void)closedir(dp);
    if (n > 1U) {
        qsort(names_out, n, PKG_NAME_MAX, name_str_cmp);
    }
    *count_out = n;
    return PKG_OK;
}

static enum pkg_error db_resolve_query(
    const struct pkg_config *cfg,
    const char *query,
    char full_out[PKG_NAME_MAX]
)
{
    struct pkg_name_list *nl = calloc(1U, sizeof(*nl));
    enum pkg_error rc;

    if (nl == NULL) {
        return PKG_ERR_NOMEM;
    }
    rc = pkg_db_list(cfg, nl->items, &nl->count);
    if (rc != PKG_OK) {
        free(nl);
        return rc;
    }
    for (size_t i = 0U; i < nl->count; ++i) {
        if (strcmp(nl->items[i], query) == 0) {
            (void)snprintf(full_out, PKG_NAME_MAX, "%s", nl->items[i]);
            free(nl);
            return PKG_OK;
        }
    }
    for (size_t i = 0U; i < nl->count; ++i) {
        char base[PKG_NAME_MAX];
        if (pkg_split_name(nl->items[i], base, sizeof(base), NULL, 0U)
            && strcmp(base, query) == 0) {
            (void)snprintf(full_out, PKG_NAME_MAX, "%s", nl->items[i]);
            free(nl);
            return PKG_OK;
        }
    }
    for (size_t i = 0U; i < nl->count; ++i) {
        if (pkg_pattern_match(query, nl->items[i])) {
            (void)snprintf(full_out, PKG_NAME_MAX, "%s", nl->items[i]);
            free(nl);
            return PKG_OK;
        }
    }
    free(nl);
    return PKG_ERR_NOENT;
}

static enum pkg_error db_read_required_by(
    const struct pkg_config *cfg,
    const char *full_name,
    char req_by[PKG_DB_MAX][PKG_NAME_MAX],
    size_t *count_out
)
{
    char path[PKG_PATH_MAX];
    char *buf = NULL;
    size_t count = 0U;
    enum pkg_error rc;

    *count_out = 0U;
    if (!pkg_fmt_path(path, sizeof(path), "%s/%s/+REQUIRED_BY", cfg->db_dir, full_name)) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_read_entire_file(path, 65536U, &buf, NULL);
    if (rc == PKG_ERR_NOENT) {
        return PKG_OK;
    }
    if (rc != PKG_OK) {
        return rc;
    }
    const char *p = buf;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
        if (len > 0U && p[len - 1U] == '\r') {
            --len;
        }
        if (len > 0U && len < PKG_NAME_MAX && count < PKG_DB_MAX) {
            memcpy(req_by[count], p, len);
            req_by[count][len] = '\0';
            ++count;
        }
        p = nl != NULL ? (nl + 1) : (p + strlen(p));
    }
    free(buf);
    *count_out = count;
    return PKG_OK;
}

static enum pkg_error db_write_required_by_at(
    const char *dir_path,
    char req_by[PKG_DB_MAX][PKG_NAME_MAX],
    size_t count
)
{
    char path[PKG_PATH_MAX];

    if (!pkg_fmt_path(path, sizeof(path), "%s/+REQUIRED_BY", dir_path)) {
        return PKG_ERR_INVALID;
    }
    if (count == 0U) {
        (void)unlink(path);
        return PKG_OK;
    }
    size_t cap = count * (PKG_NAME_MAX + 2U) + 1U;
    char *buf = malloc(cap);
    size_t off = 0U;
    if (buf == NULL) {
        return PKG_ERR_NOMEM;
    }
    for (size_t i = 0U; i < count; ++i) {
        int n = snprintf(buf + off, cap - off, "%s\n", req_by[i]);
        if (n > 0) {
            off += (size_t)n;
        }
    }
    enum pkg_error rc = pkg_write_file_atomic(path, buf, off, 0644U);
    free(buf);
    return rc;
}

static enum pkg_error db_write_required_by(
    const struct pkg_config *cfg,
    const char *full_name,
    char req_by[PKG_DB_MAX][PKG_NAME_MAX],
    size_t count
)
{
    char dir[PKG_PATH_MAX];

    if (!pkg_fmt_path(dir, sizeof(dir), "%s/%s", cfg->db_dir, full_name)) {
        return PKG_ERR_INVALID;
    }
    return db_write_required_by_at(dir, req_by, count);
}

static enum pkg_error db_add_required_by(
    const struct pkg_config *cfg,
    const char *dep_full,
    const char *requiring_full
)
{
    struct pkg_name_list *nl = calloc(1U, sizeof(*nl));
    enum pkg_error rc;

    if (nl == NULL) {
        return PKG_ERR_NOMEM;
    }
    rc = db_read_required_by(cfg, dep_full, nl->items, &nl->count);
    if (rc != PKG_OK) {
        free(nl);
        return rc;
    }
    for (size_t i = 0U; i < nl->count; ++i) {
        if (strcmp(nl->items[i], requiring_full) == 0) {
            free(nl);
            return PKG_OK;
        }
    }
    if (nl->count >= PKG_DB_MAX) {
        free(nl);
        return PKG_ERR_LIMIT;
    }
    (void)snprintf(nl->items[nl->count++], PKG_NAME_MAX, "%s", requiring_full);
    rc = db_write_required_by(cfg, dep_full, nl->items, nl->count);
    free(nl);
    return rc;
}

static void db_remove_required_by(
    const struct pkg_config *cfg,
    const char *dep_full,
    const char *requiring_full
)
{
    struct pkg_name_list *nl = calloc(1U, sizeof(*nl));
    size_t out_n = 0U;

    if (nl == NULL) {
        return;
    }
    if (db_read_required_by(cfg, dep_full, nl->items, &nl->count) == PKG_OK) {
        for (size_t i = 0U; i < nl->count; ++i) {
            if (strcmp(nl->items[i], requiring_full) != 0) {
                if (out_n != i) {
                    memcpy(nl->items[out_n], nl->items[i], PKG_NAME_MAX);
                }
                ++out_n;
            }
        }
        if (out_n != nl->count) {
            (void)db_write_required_by(cfg, dep_full, nl->items, out_n);
        }
    }
    free(nl);
}

enum pkg_error pkg_db_load(
    const struct pkg_config *cfg,
    const char *pkg_query,
    struct pkg_manifest *out,
    char required_by[PKG_DB_MAX][PKG_NAME_MAX],
    size_t *req_by_count
)
{
    char full[PKG_NAME_MAX];
    char path[PKG_PATH_MAX];
    char *buf = NULL;
    enum pkg_error rc;
    struct stat st;

    if (cfg == NULL || pkg_query == NULL || out == NULL) {
        return PKG_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));
    rc = db_resolve_query(cfg, pkg_query, full);
    if (rc != PKG_OK) {
        return rc;
    }
    if (!pkg_fmt_path(path, sizeof(path), "%s/%s/+CONTENTS", cfg->db_dir, full)) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_read_entire_file(path, 262144U, &buf, NULL);
    if (rc != PKG_OK) {
        return rc;
    }
    rc = pkg_manifest_parse_contents(buf, out);
    free(buf);
    if (rc != PKG_OK) {
        return rc;
    }
    if (pkg_fmt_path(path, sizeof(path), "%s/%s/+COMMENT", cfg->db_dir, full)) {
        char *cbuf = NULL;
        if (pkg_read_entire_file(path, 4096U, &cbuf, NULL) == PKG_OK) {
            size_t cl = strlen(cbuf);
            while (cl > 0U && (cbuf[cl - 1U] == '\n' || cbuf[cl - 1U] == '\r')) {
                --cl;
            }
            size_t take = cl < sizeof(out->comment) - 1U ? cl : sizeof(out->comment) - 1U;
            memcpy(out->comment, cbuf, take);
            out->comment[take] = '\0';
            free(cbuf);
        }
    }
    if (pkg_fmt_path(path, sizeof(path), "%s/%s/+DESC", cfg->db_dir, full)) {
        char *dbuf = NULL;
        if (pkg_read_entire_file(path, 4096U, &dbuf, NULL) == PKG_OK) {
            size_t dl = strlen(dbuf);
            size_t take = dl < sizeof(out->desc) - 1U ? dl : sizeof(out->desc) - 1U;
            memcpy(out->desc, dbuf, take);
            out->desc[take] = '\0';
            free(dbuf);
        }
    }
    if (pkg_fmt_path(path, sizeof(path), "%s/%s/+AUTOMATIC", cfg->db_dir, full)
        && lstat(path, &st) == 0) {
        out->automatic = true;
    }
    if (required_by != NULL && req_by_count != NULL) {
        rc = db_read_required_by(cfg, full, required_by, req_by_count);
        if (rc != PKG_OK) {
            pkg_manifest_free(out);
            return rc;
        }
    }
    return PKG_OK;
}

/* ==================== Transactional pkg_add ==================== */

static bool manifest_has_file(const struct pkg_manifest *m, const char *rel_path)
{
    for (size_t i = 0U; i < m->file_count; ++i) {
        if (strcmp(m->files[i].rel_path, rel_path) == 0) {
            return true;
        }
    }
    return false;
}

static enum pkg_error install_staged_entry(
    const char *stage_dir,
    const char *prefix,
    const struct pkg_file_entry *fe
)
{
    char src[PKG_PATH_MAX];
    char dst[PKG_PATH_MAX];
    char parent[PKG_PATH_MAX];
    char *slash;

    (void)snprintf(parent, sizeof(parent), "%s", fe->rel_path);
    slash = strrchr(parent, '/');
    if (slash != NULL) {
        *slash = '\0';
        enum pkg_error rc = pkg_mkdirs_under(prefix, parent);
        if (rc != PKG_OK) {
            return rc;
        }
    }
    if (!pkg_fmt_path(src, sizeof(src), "%s/%s", stage_dir, fe->rel_path)
        || !pkg_fmt_path(dst, sizeof(dst), "%s/%s", prefix, fe->rel_path)) {
        return PKG_ERR_INVALID;
    }
    /* Atomic same-filesystem replace for both regular files and staged symlinks. */
    if (rename(src, dst) == 0) {
        if (fe->kind == 0U) {
            (void)chmod(dst, (mode_t)(fe->mode & 0777U));
        }
        return PKG_OK;
    }
    if (fe->kind == 1U) {
        (void)unlink(dst);
        return symlink(fe->link_target, dst) == 0 ? PKG_OK : PKG_ERR_IO;
    }
    /* Cross-device fallback: copy into sibling temp file then rename atomically. */
    char tmp_dst[PKG_PATH_MAX];
    if (!pkg_fmt_path(tmp_dst, sizeof(tmp_dst), "%s.new.%ld.%u",
                      dst, (long)getpid(), (unsigned)(++g_stage_seq))) {
        return PKG_ERR_INVALID;
    }
    enum pkg_error rc = pkg_copy_file_mode(src, tmp_dst, fe->mode);
    if (rc != PKG_OK) {
        return rc;
    }
    if (rename(tmp_dst, dst) != 0) {
        (void)unlink(tmp_dst);
        return PKG_ERR_IO;
    }
    return PKG_OK;
}

struct add_scratch {
    struct pkg_manifest m;
    struct pkg_manifest old_m;
    struct pkg_manifest tmp_m;
    struct pkg_name_list installed;
    struct pkg_name_list old_req;
    char resolved_deps[PKG_DEPS_MAX][PKG_NAME_MAX];
    size_t resolved_dep_count;
};

static enum pkg_error pkg_add_locked(
    const struct pkg_config *cfg,
    const char *tgz_path,
    const char *expected_name,
    bool upgrade,
    bool automatic,
    bool force,
    FILE *err_out
)
{
    char stage_dir[PKG_PATH_MAX];
    char backup_dir[PKG_PATH_MAX];
    char tmp_db[PKG_PATH_MAX];
    char new_db[PKG_PATH_MAX];
    char bak_db[PKG_PATH_MAX];
    bool have_old = false;
    bool moved_old_db = false;
    char *raw_contents = NULL;
    char *raw_comment = NULL;
    char *raw_desc = NULL;
    char *raw_binfo = NULL;
    struct add_scratch *as = NULL;
    const char *prefix = NULL;
    enum pkg_error rc;
    uint32_t seq = ++g_stage_seq;
    size_t backed_up = 0U;
    size_t committed = 0U;

    stage_dir[0] = '\0';
    backup_dir[0] = '\0';
    tmp_db[0] = '\0';
    new_db[0] = '\0';
    bak_db[0] = '\0';

    as = calloc(1U, sizeof(*as));
    if (as == NULL) {
        return PKG_ERR_NOMEM;
    }

    rc = pkg_mkdirs_abs(cfg->prefix);
    if (rc != PKG_OK) {
        goto cleanup;
    }
    if (!pkg_fmt_path(stage_dir, sizeof(stage_dir), "%s/.pkg-stage-%ld-%u",
                      cfg->prefix, (long)getpid(), (unsigned)seq)) {
        rc = PKG_ERR_INVALID;
        goto cleanup;
    }
    pkg_rm_rf(stage_dir);
    if (mkdir(stage_dir, 0700) != 0) {
        rc = PKG_ERR_IO;
        goto cleanup;
    }

    rc = pkg_extract_and_verify_tgz(
        tgz_path, stage_dir, &as->m,
        &raw_contents, &raw_comment, &raw_desc, &raw_binfo, err_out
    );
    if (rc != PKG_OK) {
        goto cleanup;
    }
    if (expected_name != NULL && strcmp(as->m.full_name, expected_name) != 0) {
        pkg_errf(err_out, "pkg_add: archive @name '%s' does not match expected '%s'",
                 as->m.full_name, expected_name);
        rc = PKG_ERR_ARCHIVE;
        goto cleanup;
    }
    prefix = pkg_effective_prefix(cfg, &as->m);
    rc = pkg_mkdirs_abs(prefix);
    if (rc != PKG_OK) {
        goto cleanup;
    }

    rc = pkg_db_list(cfg, as->installed.items, &as->installed.count);
    if (rc != PKG_OK) {
        goto cleanup;
    }

    /* Check existing installation of same pkgbase. */
    for (size_t i = 0U; i < as->installed.count; ++i) {
        char ibase[PKG_NAME_MAX];
        if (!pkg_split_name(as->installed.items[i], ibase, sizeof(ibase), NULL, 0U)) {
            continue;
        }
        if (strcmp(ibase, as->m.base_name) == 0) {
            if (!upgrade) {
                pkg_errf(err_out, "pkg_add: package '%s' is already installed (use -u to upgrade)",
                         as->installed.items[i]);
                rc = PKG_ERR_EXIST;
                goto cleanup;
            }
            rc = pkg_db_load(cfg, as->installed.items[i], &as->old_m,
                             as->old_req.items, &as->old_req.count);
            if (rc != PKG_OK) {
                goto cleanup;
            }
            have_old = true;
            /* Verify upgrading does not break any package requiring the old version. */
            for (size_t r = 0U; r < as->old_req.count; ++r) {
                if (pkg_db_load(cfg, as->old_req.items[r], &as->tmp_m, NULL, NULL) == PKG_OK) {
                    for (size_t d = 0U; d < as->tmp_m.dep_count; ++d) {
                        if (pkg_pattern_match(as->tmp_m.deps[d], as->old_m.full_name)
                            && !pkg_pattern_match(as->tmp_m.deps[d], as->m.full_name)
                            && !force) {
                            pkg_errf(err_out,
                                     "pkg_add: upgrading '%s' to '%s' would break '%s' (requires '%s')",
                                     as->old_m.full_name, as->m.full_name,
                                     as->tmp_m.full_name, as->tmp_m.deps[d]);
                            pkg_manifest_free(&as->tmp_m);
                            rc = PKG_ERR_DEPEND;
                            goto cleanup;
                        }
                    }
                    pkg_manifest_free(&as->tmp_m);
                }
            }
            break;
        }
    }

    /* Check conflicts both ways against all other installed packages. */
    for (size_t i = 0U; i < as->installed.count; ++i) {
        if (have_old && strcmp(as->installed.items[i], as->old_m.full_name) == 0) {
            continue;
        }
        for (size_t c = 0U; c < as->m.conflict_count; ++c) {
            if (pkg_pattern_match(as->m.conflicts[c], as->installed.items[i])) {
                pkg_errf(err_out, "pkg_add: '%s' conflicts with installed '%s'",
                         as->m.full_name, as->installed.items[i]);
                rc = PKG_ERR_CONFLICT;
                goto cleanup;
            }
        }
        if (pkg_db_load(cfg, as->installed.items[i], &as->tmp_m, NULL, NULL) == PKG_OK) {
            for (size_t c = 0U; c < as->tmp_m.conflict_count; ++c) {
                if (pkg_pattern_match(as->tmp_m.conflicts[c], as->m.full_name)) {
                    pkg_errf(err_out, "pkg_add: installed '%s' conflicts with '%s'",
                             as->tmp_m.full_name, as->m.full_name);
                    pkg_manifest_free(&as->tmp_m);
                    rc = PKG_ERR_CONFLICT;
                    goto cleanup;
                }
            }
            pkg_manifest_free(&as->tmp_m);
        }
    }

    /* Verify every @pkgdep is satisfied by an installed package. */
    for (size_t d = 0U; d < as->m.dep_count; ++d) {
        bool found = false;
        for (size_t i = 0U; i < as->installed.count; ++i) {
            if (have_old && strcmp(as->installed.items[i], as->old_m.full_name) == 0) {
                continue;
            }
            if (pkg_pattern_match(as->m.deps[d], as->installed.items[i])) {
                (void)snprintf(as->resolved_deps[as->resolved_dep_count++], PKG_NAME_MAX,
                               "%s", as->installed.items[i]);
                found = true;
                break;
            }
        }
        if (!found && !force) {
            pkg_errf(err_out, "pkg_add: '%s' has unsatisfied dependency '%s'",
                     as->m.full_name, as->m.deps[d]);
            rc = PKG_ERR_DEPEND;
            goto cleanup;
        }
    }

    /* Verify no live file collisions with unowned files (unless owned by old_m or -f). */
    for (size_t i = 0U; i < as->m.file_count; ++i) {
        char dst[PKG_PATH_MAX];
        struct stat st;
        if (!pkg_fmt_path(dst, sizeof(dst), "%s/%s", prefix, as->m.files[i].rel_path)) {
            rc = PKG_ERR_INVALID;
            goto cleanup;
        }
        if (lstat(dst, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                pkg_errf(err_out, "pkg_add: cannot overwrite directory '%s'", dst);
                rc = PKG_ERR_EXIST;
                goto cleanup;
            }
            if (!force && !(have_old && manifest_has_file(&as->old_m, as->m.files[i].rel_path))) {
                pkg_errf(err_out, "pkg_add: file collision at '%s'", dst);
                rc = PKG_ERR_EXIST;
                goto cleanup;
            }
        }
    }

    /* Prepare staged DB metadata directory BEFORE touching live prefix files. */
    if (!pkg_fmt_path(new_db, sizeof(new_db), "%s/%s", cfg->db_dir, as->m.full_name)
        || !pkg_fmt_path(tmp_db, sizeof(tmp_db), "%s/.pkg-db-%ld-%u",
                         cfg->db_dir, (long)getpid(), (unsigned)seq)
        || !pkg_fmt_path(bak_db, sizeof(bak_db), "%s/.pkg-dbbak-%ld-%u",
                         cfg->db_dir, (long)getpid(), (unsigned)seq)) {
        rc = PKG_ERR_INVALID;
        goto cleanup;
    }
    pkg_rm_rf(tmp_db);
    if (mkdir(tmp_db, 0755) != 0) {
        rc = PKG_ERR_IO;
        goto cleanup;
    }
    char meta_p[PKG_PATH_MAX];
    if (!pkg_fmt_path(meta_p, sizeof(meta_p), "%s/+CONTENTS", tmp_db)
        || (rc = pkg_write_file_atomic(meta_p, raw_contents, strlen(raw_contents), 0644U)) != PKG_OK) {
        goto cleanup;
    }
    if (raw_comment != NULL) {
        if (!pkg_fmt_path(meta_p, sizeof(meta_p), "%s/+COMMENT", tmp_db)
            || (rc = pkg_write_file_atomic(meta_p, raw_comment, strlen(raw_comment), 0644U)) != PKG_OK) {
            goto cleanup;
        }
    }
    if (raw_desc != NULL) {
        if (!pkg_fmt_path(meta_p, sizeof(meta_p), "%s/+DESC", tmp_db)
            || (rc = pkg_write_file_atomic(meta_p, raw_desc, strlen(raw_desc), 0644U)) != PKG_OK) {
            goto cleanup;
        }
    }
    if (raw_binfo != NULL) {
        if (!pkg_fmt_path(meta_p, sizeof(meta_p), "%s/+BUILD_INFO", tmp_db)
            || (rc = pkg_write_file_atomic(meta_p, raw_binfo, strlen(raw_binfo), 0644U)) != PKG_OK) {
            goto cleanup;
        }
    }
    if (automatic || (have_old && as->old_m.automatic)) {
        if (!pkg_fmt_path(meta_p, sizeof(meta_p), "%s/+AUTOMATIC", tmp_db)
            || (rc = pkg_write_file_atomic(meta_p, "yes\n", 4U, 0644U)) != PKG_OK) {
            goto cleanup;
        }
    }
    if (have_old && as->old_req.count > 0U) {
        rc = db_write_required_by_at(tmp_db, as->old_req.items, as->old_req.count);
        if (rc != PKG_OK) {
            goto cleanup;
        }
    }

    /* If upgrading, back up old files first for atomic rollback. */
    if (have_old) {
        if (!pkg_fmt_path(backup_dir, sizeof(backup_dir), "%s/.pkg-backup-%ld-%u",
                          prefix, (long)getpid(), (unsigned)seq)) {
            rc = PKG_ERR_INVALID;
            goto cleanup;
        }
        pkg_rm_rf(backup_dir);
        if (mkdir(backup_dir, 0700) != 0) {
            rc = PKG_ERR_IO;
            goto cleanup;
        }
        for (size_t i = 0U; i < as->old_m.file_count; ++i) {
            char live_p[PKG_PATH_MAX];
            char bak_p[PKG_PATH_MAX];
            char parent[PKG_PATH_MAX];
            struct stat st;

            if (!pkg_fmt_path(live_p, sizeof(live_p), "%s/%s", prefix, as->old_m.files[i].rel_path)
                || !pkg_fmt_path(bak_p, sizeof(bak_p), "%s/%s", backup_dir, as->old_m.files[i].rel_path)) {
                rc = PKG_ERR_INVALID;
                goto rollback;
            }
            if (lstat(live_p, &st) != 0) {
                continue;
            }
            (void)snprintf(parent, sizeof(parent), "%s", as->old_m.files[i].rel_path);
            char *sl = strrchr(parent, '/');
            if (sl != NULL) {
                *sl = '\0';
                rc = pkg_mkdirs_under(backup_dir, parent);
                if (rc != PKG_OK) {
                    goto rollback;
                }
            }
            if (S_ISLNK(st.st_mode)) {
                char ltgt[PKG_PATH_MAX];
                ssize_t rl = readlink(live_p, ltgt, sizeof(ltgt) - 1U);
                if (rl < 0) {
                    rc = PKG_ERR_IO;
                    goto rollback;
                }
                ltgt[rl] = '\0';
                if (symlink(ltgt, bak_p) != 0) {
                    rc = PKG_ERR_IO;
                    goto rollback;
                }
            } else if (S_ISREG(st.st_mode)) {
                rc = pkg_copy_file_mode(live_p, bak_p, (uint32_t)(st.st_mode & 0777U));
                if (rc != PKG_OK) {
                    goto rollback;
                }
            }
            backed_up = i + 1U;
        }
    }

    /* Commit staged files into prefix. */
    for (size_t i = 0U; i < as->m.file_count; ++i) {
        rc = install_staged_entry(stage_dir, prefix, &as->m.files[i]);
        if (rc != PKG_OK) {
            pkg_errf(err_out, "pkg_add: failed installing '%s': %s",
                     as->m.files[i].rel_path, pkg_strerror(rc));
            goto rollback_committed;
        }
        committed = i + 1U;
    }

    /* Atomically swap staged DB directory into place. */
    if (have_old && strcmp(as->old_m.full_name, as->m.full_name) == 0) {
        pkg_rm_rf(bak_db);
        if (rename(new_db, bak_db) != 0) {
            rc = PKG_ERR_IO;
            goto rollback_committed;
        }
        moved_old_db = true;
    }
    if (rename(tmp_db, new_db) != 0) {
        if (moved_old_db) {
            (void)rename(bak_db, new_db);
        }
        rc = PKG_ERR_IO;
        goto rollback_committed;
    }
    tmp_db[0] = '\0';
    if (moved_old_db) {
        pkg_rm_rf(bak_db);
    }

    /* Update +REQUIRED_BY links and clean obsolete files / old DB directory on upgrade. */
    if (have_old) {
        for (size_t d = 0U; d < as->old_m.dep_count; ++d) {
            for (size_t i = 0U; i < as->installed.count; ++i) {
                if (pkg_pattern_match(as->old_m.deps[d], as->installed.items[i])) {
                    db_remove_required_by(cfg, as->installed.items[i], as->old_m.full_name);
                }
            }
        }
        for (size_t i = 0U; i < as->old_m.file_count; ++i) {
            if (!manifest_has_file(&as->m, as->old_m.files[i].rel_path)) {
                char old_p[PKG_PATH_MAX];
                if (pkg_fmt_path(old_p, sizeof(old_p), "%s/%s", prefix, as->old_m.files[i].rel_path)) {
                    (void)unlink(old_p);
                    pkg_prune_empty_dirs(prefix, as->old_m.files[i].rel_path);
                }
            }
        }
        if (strcmp(as->old_m.full_name, as->m.full_name) != 0) {
            char old_db[PKG_PATH_MAX];
            if (pkg_fmt_path(old_db, sizeof(old_db), "%s/%s", cfg->db_dir, as->old_m.full_name)) {
                pkg_rm_rf(old_db);
            }
        }
    }
    for (size_t d = 0U; d < as->resolved_dep_count; ++d) {
        (void)db_add_required_by(cfg, as->resolved_deps[d], as->m.full_name);
    }
    rc = PKG_OK;
    goto cleanup;

rollback_committed:
    for (size_t i = committed; i > 0U; --i) {
        char dst[PKG_PATH_MAX];
        if (pkg_fmt_path(dst, sizeof(dst), "%s/%s", prefix, as->m.files[i - 1U].rel_path)) {
            (void)unlink(dst);
            pkg_prune_empty_dirs(prefix, as->m.files[i - 1U].rel_path);
        }
    }
rollback:
    if (have_old && backup_dir[0] != '\0') {
        for (size_t i = 0U; i < backed_up; ++i) {
            char bak_p[PKG_PATH_MAX];
            char live_p[PKG_PATH_MAX];
            char parent[PKG_PATH_MAX];
            struct stat st;

            if (!pkg_fmt_path(bak_p, sizeof(bak_p), "%s/%s", backup_dir, as->old_m.files[i].rel_path)
                || !pkg_fmt_path(live_p, sizeof(live_p), "%s/%s", prefix, as->old_m.files[i].rel_path)) {
                continue;
            }
            if (lstat(bak_p, &st) != 0) {
                continue;
            }
            /* Recreate parent directories that may have been pruned during rollback_committed. */
            (void)snprintf(parent, sizeof(parent), "%s", as->old_m.files[i].rel_path);
            char *sl = strrchr(parent, '/');
            if (sl != NULL) {
                *sl = '\0';
                (void)pkg_mkdirs_under(prefix, parent);
            }
            if (rename(bak_p, live_p) == 0) {
                if (S_ISREG(st.st_mode)) {
                    (void)chmod(live_p, (mode_t)(st.st_mode & 0777U));
                }
                continue;
            }
            (void)unlink(live_p);
            if (S_ISLNK(st.st_mode)) {
                char ltgt[PKG_PATH_MAX];
                ssize_t rl = readlink(bak_p, ltgt, sizeof(ltgt) - 1U);
                if (rl > 0) {
                    ltgt[rl] = '\0';
                    (void)symlink(ltgt, live_p);
                }
            } else if (S_ISREG(st.st_mode)) {
                (void)pkg_copy_file_mode(bak_p, live_p, (uint32_t)(st.st_mode & 0777U));
            }
        }
    }
cleanup:
    if (stage_dir[0] != '\0') {
        pkg_rm_rf(stage_dir);
    }
    if (backup_dir[0] != '\0') {
        pkg_rm_rf(backup_dir);
    }
    if (tmp_db[0] != '\0') {
        pkg_rm_rf(tmp_db);
    }
    if (as != NULL) {
        pkg_manifest_free(&as->m);
        pkg_manifest_free(&as->old_m);
        pkg_manifest_free(&as->tmp_m);
        free(as);
    }
    free(raw_contents);
    free(raw_comment);
    free(raw_desc);
    free(raw_binfo);
    return rc;
}

enum pkg_error pkg_add(
    const struct pkg_config *cfg,
    const char *tgz_path,
    bool upgrade,
    bool automatic,
    bool force,
    FILE *err_out
)
{
    enum pkg_error rc;
    int lock_fd;

    if (cfg == NULL || tgz_path == NULL) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_check_write_perm(cfg, err_out);
    if (rc != PKG_OK) {
        return rc;
    }
    lock_fd = pkg_db_lock(cfg, &rc);
    if (lock_fd < 0) {
        return rc;
    }
    rc = pkg_add_locked(cfg, tgz_path, NULL, upgrade, automatic, force, err_out);
    pkg_db_unlock(lock_fd);
    return rc;
}

/* ==================== pkg_delete ==================== */

static enum pkg_error pkg_delete_locked(
    const struct pkg_config *cfg,
    const char *pkg_query,
    bool force,
    FILE *err_out
)
{
    struct pkg_manifest *m = calloc(1U, sizeof(*m));
    struct pkg_name_list *req = calloc(1U, sizeof(*req));
    struct pkg_name_list *inst = calloc(1U, sizeof(*inst));
    char db_entry[PKG_PATH_MAX];
    const char *prefix;
    enum pkg_error rc;

    if (m == NULL || req == NULL || inst == NULL) {
        free(m);
        free(req);
        free(inst);
        return PKG_ERR_NOMEM;
    }
    rc = pkg_db_load(cfg, pkg_query, m, req->items, &req->count);
    if (rc != PKG_OK) {
        pkg_errf(err_out, "pkg_delete: package '%s' not installed", pkg_query);
        free(m);
        free(req);
        free(inst);
        return rc;
    }
    if (req->count > 0U && !force) {
        pkg_errf(err_out, "pkg_delete: '%s' is required by '%s' (and %zu other(s))",
                 m->full_name, req->items[0], req->count - 1U);
        pkg_manifest_free(m);
        free(m);
        free(req);
        free(inst);
        return PKG_ERR_REQUIRED;
    }

    prefix = pkg_effective_prefix(cfg, m);
    for (size_t i = m->file_count; i > 0U; --i) {
        char p[PKG_PATH_MAX];
        if (pkg_fmt_path(p, sizeof(p), "%s/%s", prefix, m->files[i - 1U].rel_path)) {
            (void)unlink(p);
            pkg_prune_empty_dirs(prefix, m->files[i - 1U].rel_path);
        }
    }

    if (pkg_db_list(cfg, inst->items, &inst->count) == PKG_OK) {
        for (size_t d = 0U; d < m->dep_count; ++d) {
            for (size_t i = 0U; i < inst->count; ++i) {
                if (pkg_pattern_match(m->deps[d], inst->items[i])) {
                    db_remove_required_by(cfg, inst->items[i], m->full_name);
                }
            }
        }
    }

    if (pkg_fmt_path(db_entry, sizeof(db_entry), "%s/%s", cfg->db_dir, m->full_name)) {
        pkg_rm_rf(db_entry);
    }
    pkg_manifest_free(m);
    free(m);
    free(req);
    free(inst);
    return PKG_OK;
}

enum pkg_error pkg_delete(
    const struct pkg_config *cfg,
    const char *pkg_query,
    bool force,
    FILE *err_out
)
{
    enum pkg_error rc;
    int lock_fd;

    if (cfg == NULL || pkg_query == NULL) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_check_write_perm(cfg, err_out);
    if (rc != PKG_OK) {
        return rc;
    }
    lock_fd = pkg_db_lock(cfg, &rc);
    if (lock_fd < 0) {
        return rc;
    }
    rc = pkg_delete_locked(cfg, pkg_query, force, err_out);
    pkg_db_unlock(lock_fd);
    return rc;
}

/* ==================== pkg_admin check ==================== */

static void admin_check_one(
    const struct pkg_config *cfg,
    const char *full_name,
    size_t *checked_files,
    size_t *errors,
    FILE *err_out
)
{
    struct pkg_manifest *m = calloc(1U, sizeof(*m));
    const char *prefix;

    if (m == NULL) {
        ++(*errors);
        return;
    }
    if (pkg_db_load(cfg, full_name, m, NULL, NULL) != PKG_OK) {
        pkg_errf(err_out, "pkg_admin: failed to load metadata for '%s'", full_name);
        ++(*errors);
        free(m);
        return;
    }
    prefix = pkg_effective_prefix(cfg, m);
    for (size_t i = 0U; i < m->file_count; ++i) {
        const struct pkg_file_entry *fe = &m->files[i];
        char p[PKG_PATH_MAX];
        struct stat st;

        ++(*checked_files);
        if (!pkg_fmt_path(p, sizeof(p), "%s/%s", prefix, fe->rel_path)) {
            ++(*errors);
            continue;
        }
        if (lstat(p, &st) != 0) {
            pkg_errf(err_out, "pkg_admin: %s: missing file '%s'", m->full_name, p);
            ++(*errors);
            continue;
        }
        if (fe->kind == 1U) {
            char ltgt[PKG_PATH_MAX];
            ssize_t rl;
            if (!S_ISLNK(st.st_mode)) {
                pkg_errf(err_out, "pkg_admin: %s: '%s' is not a symlink", m->full_name, p);
                ++(*errors);
                continue;
            }
            rl = readlink(p, ltgt, sizeof(ltgt) - 1U);
            if (rl < 0) {
                ++(*errors);
                continue;
            }
            ltgt[rl] = '\0';
            if (strcmp(ltgt, fe->link_target) != 0) {
                pkg_errf(err_out, "pkg_admin: %s: symlink '%s' target mismatch", m->full_name, p);
                ++(*errors);
            }
        } else {
            char actual[PKG_HASH_HEX_LEN + 1];
            if (!S_ISREG(st.st_mode)) {
                pkg_errf(err_out, "pkg_admin: %s: '%s' is not a regular file", m->full_name, p);
                ++(*errors);
                continue;
            }
            if (pkg_sha256_file(p, actual) != PKG_OK || strcmp(actual, fe->sha256) != 0) {
                pkg_errf(err_out, "pkg_admin: %s: SHA-256 mismatch on '%s'", m->full_name, p);
                ++(*errors);
            }
        }
    }
    pkg_manifest_free(m);
    free(m);
}

enum pkg_error pkg_admin_check(
    const struct pkg_config *cfg,
    const char *pkg_query_or_null,
    size_t *checked_files_out,
    size_t *errors_out,
    FILE *err_out
)
{
    size_t checked = 0U;
    size_t errs = 0U;

    if (cfg == NULL) {
        return PKG_ERR_INVALID;
    }
    if (pkg_query_or_null != NULL && pkg_query_or_null[0] != '\0') {
        char full[PKG_NAME_MAX];
        enum pkg_error rc = db_resolve_query(cfg, pkg_query_or_null, full);
        if (rc != PKG_OK) {
            pkg_errf(err_out, "pkg_admin: package '%s' not installed", pkg_query_or_null);
            return rc;
        }
        admin_check_one(cfg, full, &checked, &errs, err_out);
    } else {
        struct pkg_name_list *nl = calloc(1U, sizeof(*nl));
        if (nl == NULL) {
            return PKG_ERR_NOMEM;
        }
        enum pkg_error rc = pkg_db_list(cfg, nl->items, &nl->count);
        if (rc != PKG_OK) {
            free(nl);
            return rc;
        }
        for (size_t i = 0U; i < nl->count; ++i) {
            admin_check_one(cfg, nl->items[i], &checked, &errs, err_out);
        }
        free(nl);
    }
    if (checked_files_out != NULL) {
        *checked_files_out = checked;
    }
    if (errors_out != NULL) {
        *errors_out = errs;
    }
    return errs == 0U ? PKG_OK : PKG_ERR_HASH;
}

/* ==================== pkgin Repository & Solver ==================== */

static int default_file_fetch(const char *url, const char *dest_path, void *ctx)
{
    (void)ctx;
    if (strncmp(url, "file://", 7U) != 0) {
        return -1;
    }
    return pkg_copy_file_mode(url + 7U, dest_path, 0644U) == PKG_OK ? 0 : -1;
}

static bool join_repo_url(const char *repo_url, const char *leaf, char *out, size_t cap)
{
    size_t rlen;

    if (repo_url == NULL || leaf == NULL || repo_url[0] == '\0') {
        return false;
    }
    rlen = strlen(repo_url);
    while (rlen > 0U && repo_url[rlen - 1U] == '/') {
        --rlen;
    }
    int n = snprintf(out, cap, "%.*s/%s", (int)rlen, repo_url, leaf);
    return n > 0 && (size_t)n < cap;
}

enum pkg_error pkgin_update(
    const struct pkg_config *cfg,
    const char *repo_url,
    pkg_fetch_fn fetch_fn,
    void *fetch_ctx,
    FILE *err_out
)
{
    char url[PKG_LINE_MAX];
    char tmp_path[PKG_PATH_MAX];
    char dst_path[PKG_PATH_MAX];
    struct pkg_summary_list test_list;
    enum pkg_error rc;
    pkg_fetch_fn fn = fetch_fn != NULL ? fetch_fn : default_file_fetch;

    if (cfg == NULL || repo_url == NULL || repo_url[0] == '\0') {
        return PKG_ERR_INVALID;
    }
    rc = pkg_check_write_perm(cfg, err_out);
    if (rc != PKG_OK) {
        return rc;
    }
    rc = pkg_mkdirs_abs(cfg->pkgin_dir);
    if (rc != PKG_OK) {
        return rc;
    }
    if (!pkg_fmt_path(dst_path, sizeof(dst_path), "%s/pkg_summary", cfg->pkgin_dir)
        || !pkg_fmt_path(tmp_path, sizeof(tmp_path), "%s/pkg_summary.tmp.%ld.%u",
                         cfg->pkgin_dir, (long)getpid(), (unsigned)(++g_stage_seq))) {
        return PKG_ERR_INVALID;
    }
    (void)unlink(tmp_path);

    /* Try pkg_summary.gz first (standard NetBSD/pkgin), then plain pkg_summary. */
    bool fetched = false;
    if (join_repo_url(repo_url, "pkg_summary.gz", url, sizeof(url))
        && fn(url, tmp_path, fetch_ctx) == 0) {
        fetched = true;
    } else if (join_repo_url(repo_url, "pkg_summary", url, sizeof(url))
               && fn(url, tmp_path, fetch_ctx) == 0) {
        fetched = true;
    }
    if (!fetched) {
        (void)unlink(tmp_path);
        pkg_errf(err_out, "pkgin: failed to fetch pkg_summary from '%s'", repo_url);
        return PKG_ERR_FETCH;
    }

    rc = pkg_summary_load_file(tmp_path, &test_list);
    if (rc != PKG_OK) {
        (void)unlink(tmp_path);
        pkg_errf(err_out, "pkgin: invalid pkg_summary from '%s': %s", repo_url, pkg_strerror(rc));
        return rc;
    }
    pkg_summary_free(&test_list);

    if (rename(tmp_path, dst_path) != 0) {
        (void)unlink(tmp_path);
        return PKG_ERR_IO;
    }
    return PKG_OK;
}

static int find_best_repo_match(
    const struct pkg_summary_list *repo,
    const char *query
)
{
    int best = -1;

    for (size_t i = 0U; i < repo->count; ++i) {
        const struct pkg_summary_entry *e = &repo->items[i];
        bool match = strcmp(e->full_name, query) == 0
            || strcmp(e->base_name, query) == 0
            || pkg_pattern_match(query, e->full_name);
        if (!match) {
            continue;
        }
        if (best < 0 || pkg_dewey_cmp(e->version, repo->items[best].version) > 0) {
            best = (int)i;
        }
    }
    return best;
}

struct solve_ctx {
    const struct pkg_summary_list *repo;
    struct pkg_name_list installed;
    uint8_t color[PKG_REPO_MAX]; /* 0=unvisited, 1=visiting, 2=done */
    int plan[PKG_REPO_MAX];
    bool plan_auto[PKG_REPO_MAX];
    bool plan_upgrade[PKG_REPO_MAX];
    char plan_old[PKG_REPO_MAX][PKG_NAME_MAX];
    char fetched_paths[PKG_REPO_MAX][PKG_PATH_MAX];
    size_t plan_count;
};

static int find_installed_base(const struct solve_ctx *sc, const char *base_name)
{
    for (size_t i = 0U; i < sc->installed.count; ++i) {
        char ibase[PKG_NAME_MAX];
        if (pkg_split_name(sc->installed.items[i], ibase, sizeof(ibase), NULL, 0U)
            && strcmp(ibase, base_name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool installed_satisfies(const struct solve_ctx *sc, const char *pattern)
{
    for (size_t i = 0U; i < sc->installed.count; ++i) {
        if (strcmp(sc->installed.items[i], pattern) == 0
            || pkg_pattern_match(pattern, sc->installed.items[i])) {
            return true;
        }
        char base[PKG_NAME_MAX];
        if (pkg_split_name(sc->installed.items[i], base, sizeof(base), NULL, 0U)
            && strcmp(base, pattern) == 0) {
            return true;
        }
    }
    return false;
}

static enum pkg_error solve_dfs(
    struct solve_ctx *sc,
    int idx,
    bool is_auto,
    bool allow_dep_upgrade,
    FILE *err_out
)
{
    if (sc->color[idx] == 1U) {
        pkg_errf(err_out, "pkgin: dependency cycle involving '%s'", sc->repo->items[idx].full_name);
        return PKG_ERR_CYCLE;
    }
    if (sc->color[idx] == 2U) {
        if (!is_auto) {
            for (size_t k = 0U; k < sc->plan_count; ++k) {
                if (sc->plan[k] == idx) {
                    sc->plan_auto[k] = false;
                }
            }
        }
        return PKG_OK;
    }
    sc->color[idx] = 1U;
    const struct pkg_summary_entry *e = &sc->repo->items[idx];
    for (size_t d = 0U; d < e->dep_count; ++d) {
        if (installed_satisfies(sc, e->deps[d])) {
            if (allow_dep_upgrade) {
                int best_dep = find_best_repo_match(sc->repo, e->deps[d]);
                if (best_dep >= 0) {
                    int inst_i = find_installed_base(sc, sc->repo->items[best_dep].base_name);
                    if (inst_i >= 0) {
                        char iver[PKG_NAME_MAX];
                        if (pkg_split_name(sc->installed.items[inst_i], NULL, 0U, iver, sizeof(iver))
                            && pkg_dewey_cmp(sc->repo->items[best_dep].version, iver) > 0) {
                            enum pkg_error rc = solve_dfs(sc, best_dep, true, allow_dep_upgrade, err_out);
                            if (rc != PKG_OK) {
                                return rc;
                            }
                        }
                    }
                }
            }
            continue;
        }
        int dep_idx = find_best_repo_match(sc->repo, e->deps[d]);
        if (dep_idx < 0) {
            pkg_errf(err_out, "pkgin: dependency '%s' required by '%s' not found in repository",
                     e->deps[d], e->full_name);
            return PKG_ERR_DEPEND;
        }
        enum pkg_error rc = solve_dfs(sc, dep_idx, true, allow_dep_upgrade, err_out);
        if (rc != PKG_OK) {
            return rc;
        }
    }
    /* Reject conflicting versions of the same package base within a single transaction. */
    for (size_t k = 0U; k < sc->plan_count; ++k) {
        const struct pkg_summary_entry *prev = &sc->repo->items[sc->plan[k]];
        if (strcmp(prev->base_name, e->base_name) == 0 && sc->plan[k] != idx) {
            pkg_errf(err_out, "pkgin: conflicting versions '%s' and '%s' in transaction",
                     prev->full_name, e->full_name);
            return PKG_ERR_CONFLICT;
        }
    }
    sc->color[idx] = 2U;
    int existing = find_installed_base(sc, e->base_name);
    sc->plan[sc->plan_count] = idx;
    sc->plan_auto[sc->plan_count] = is_auto;
    sc->plan_upgrade[sc->plan_count] = (existing >= 0);
    if (existing >= 0) {
        (void)snprintf(sc->plan_old[sc->plan_count], PKG_NAME_MAX, "%s",
                       sc->installed.items[existing]);
    } else {
        sc->plan_old[sc->plan_count][0] = '\0';
    }
    ++sc->plan_count;
    return PKG_OK;
}

static bool file_matches_summary(const char *path, const struct pkg_summary_entry *ent)
{
    struct stat st;
    char actual_sha[PKG_HASH_HEX_LEN + 1];

    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    if (ent->file_size > 0U && (uint64_t)st.st_size != ent->file_size) {
        return false;
    }
    return pkg_sha256_file(path, actual_sha) == PKG_OK
        && strcmp(actual_sha, ent->file_sha256) == 0;
}

static enum pkg_error pkgin_fetch_and_verify(
    const struct pkg_config *cfg,
    const char *repo_url,
    const struct pkg_summary_entry *ent,
    pkg_fetch_fn fn,
    void *fetch_ctx,
    char cache_path_out[PKG_PATH_MAX],
    FILE *err_out
)
{
    char cache_dir[PKG_PATH_MAX];
    char tmp_path[PKG_PATH_MAX];
    char url[PKG_LINE_MAX];
    char actual_sha[PKG_HASH_HEX_LEN + 1];
    struct stat st;
    enum pkg_error rc;

    if (!pkg_fmt_path(cache_dir, sizeof(cache_dir), "%s/cache", cfg->pkgin_dir)) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_mkdirs_abs(cache_dir);
    if (rc != PKG_OK) {
        return rc;
    }
    if (!pkg_fmt_path(cache_path_out, PKG_PATH_MAX, "%s/%s", cache_dir, ent->file_name)
        || !pkg_fmt_path(tmp_path, sizeof(tmp_path), "%s/%s.tmp.%ld.%u",
                         cache_dir, ent->file_name, (long)getpid(), (unsigned)(++g_stage_seq))) {
        return PKG_ERR_INVALID;
    }

    /* Reuse cached file only if its size and SHA-256 already match pkg_summary. */
    if (file_matches_summary(cache_path_out, ent)) {
        return PKG_OK;
    }
    if (!join_repo_url(repo_url, ent->file_name, url, sizeof(url))) {
        return PKG_ERR_INVALID;
    }
    (void)unlink(tmp_path);
    if (fn(url, tmp_path, fetch_ctx) != 0) {
        (void)unlink(tmp_path);
        pkg_errf(err_out, "pkgin: failed to download '%s'", url);
        return PKG_ERR_FETCH;
    }
    if (lstat(tmp_path, &st) != 0 || !S_ISREG(st.st_mode)
        || (ent->file_size > 0U && (uint64_t)st.st_size != ent->file_size)) {
        (void)unlink(tmp_path);
        pkg_errf(err_out, "pkgin: file size mismatch for '%s'", ent->file_name);
        return PKG_ERR_HASH;
    }
    rc = pkg_sha256_file(tmp_path, actual_sha);
    if (rc != PKG_OK || strcmp(actual_sha, ent->file_sha256) != 0) {
        (void)unlink(tmp_path);
        pkg_errf(err_out, "pkgin: SHA-256 mismatch for '%s' (expected %s, got %s)",
                 ent->file_name, ent->file_sha256, rc == PKG_OK ? actual_sha : "<io-err>");
        return PKG_ERR_HASH;
    }
    if (rename(tmp_path, cache_path_out) != 0) {
        (void)unlink(tmp_path);
        return PKG_ERR_IO;
    }
    return PKG_OK;
}

enum pkg_error pkgin_install(
    const struct pkg_config *cfg,
    const char *repo_url,
    const char *const *queries,
    size_t query_count,
    pkg_fetch_fn fetch_fn,
    void *fetch_ctx,
    FILE *out,
    FILE *err_out
)
{
    char sum_path[PKG_PATH_MAX];
    struct pkg_summary_list repo;
    struct solve_ctx *sc = NULL;
    enum pkg_error rc;
    int lock_fd;
    pkg_fetch_fn fn = fetch_fn != NULL ? fetch_fn : default_file_fetch;

    if (cfg == NULL || repo_url == NULL || queries == NULL || query_count == 0U) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_check_write_perm(cfg, err_out);
    if (rc != PKG_OK) {
        return rc;
    }
    if (!pkg_fmt_path(sum_path, sizeof(sum_path), "%s/pkg_summary", cfg->pkgin_dir)) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_summary_load_file(sum_path, &repo);
    if (rc != PKG_OK) {
        pkg_errf(err_out, "pkgin: cannot load '%s' (run 'pkgin update' first)", sum_path);
        return rc;
    }

    lock_fd = pkg_db_lock(cfg, &rc);
    if (lock_fd < 0) {
        pkg_summary_free(&repo);
        return rc;
    }
    sc = calloc(1U, sizeof(*sc));
    if (sc == NULL) {
        pkg_db_unlock(lock_fd);
        pkg_summary_free(&repo);
        return PKG_ERR_NOMEM;
    }
    sc->repo = &repo;
    rc = pkg_db_list(cfg, sc->installed.items, &sc->installed.count);
    if (rc != PKG_OK) {
        goto done;
    }

    for (size_t q = 0U; q < query_count; ++q) {
        if (installed_satisfies(sc, queries[q])) {
            continue;
        }
        int idx = find_best_repo_match(&repo, queries[q]);
        if (idx < 0) {
            pkg_errf(err_out, "pkgin: package '%s' not found in repository", queries[q]);
            rc = PKG_ERR_NOENT;
            goto done;
        }
        rc = solve_dfs(sc, idx, false, false, err_out);
        if (rc != PKG_OK) {
            goto done;
        }
    }

    /* Fetch and verify ALL planned archives before installing any of them. */
    for (size_t i = 0U; i < sc->plan_count; ++i) {
        const struct pkg_summary_entry *ent = &repo.items[sc->plan[i]];
        rc = pkgin_fetch_and_verify(cfg, repo_url, ent, fn, fetch_ctx, sc->fetched_paths[i], err_out);
        if (rc != PKG_OK) {
            goto done;
        }
    }

    /* Install in topological dependency order, binding each archive @name to pkg_summary. */
    for (size_t i = 0U; i < sc->plan_count; ++i) {
        const struct pkg_summary_entry *ent = &repo.items[sc->plan[i]];
        rc = pkg_add_locked(cfg, sc->fetched_paths[i], ent->full_name,
                            sc->plan_upgrade[i], sc->plan_auto[i], false, err_out);
        if (rc != PKG_OK) {
            goto done;
        }
        if (out != NULL) {
            if (sc->plan_upgrade[i]) {
                (void)fprintf(out, "upgraded %s -> %s\n", sc->plan_old[i], ent->full_name);
            } else {
                (void)fprintf(out, "installed %s%s\n", ent->full_name,
                              sc->plan_auto[i] ? " (auto)" : "");
            }
        }
    }
    rc = PKG_OK;

done:
    free(sc);
    pkg_db_unlock(lock_fd);
    pkg_summary_free(&repo);
    return rc;
}

enum pkg_error pkgin_upgrade(
    const struct pkg_config *cfg,
    const char *repo_url,
    const char *const *queries_or_null,
    size_t query_count,
    pkg_fetch_fn fetch_fn,
    void *fetch_ctx,
    FILE *out,
    FILE *err_out
)
{
    char sum_path[PKG_PATH_MAX];
    struct pkg_summary_list repo;
    struct solve_ctx *sc = NULL;
    enum pkg_error rc;
    int lock_fd;
    pkg_fetch_fn fn = fetch_fn != NULL ? fetch_fn : default_file_fetch;

    if (cfg == NULL || repo_url == NULL) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_check_write_perm(cfg, err_out);
    if (rc != PKG_OK) {
        return rc;
    }
    if (!pkg_fmt_path(sum_path, sizeof(sum_path), "%s/pkg_summary", cfg->pkgin_dir)) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_summary_load_file(sum_path, &repo);
    if (rc != PKG_OK) {
        pkg_errf(err_out, "pkgin: cannot load '%s'", sum_path);
        return rc;
    }
    lock_fd = pkg_db_lock(cfg, &rc);
    if (lock_fd < 0) {
        pkg_summary_free(&repo);
        return rc;
    }
    sc = calloc(1U, sizeof(*sc));
    if (sc == NULL) {
        pkg_db_unlock(lock_fd);
        pkg_summary_free(&repo);
        return PKG_ERR_NOMEM;
    }
    sc->repo = &repo;
    rc = pkg_db_list(cfg, sc->installed.items, &sc->installed.count);
    if (rc != PKG_OK) {
        goto done;
    }

    /* Fail explicitly if any caller-requested upgrade target is not installed. */
    if (queries_or_null != NULL && query_count > 0U) {
        for (size_t q = 0U; q < query_count; ++q) {
            if (!installed_satisfies(sc, queries_or_null[q])) {
                pkg_errf(err_out, "pkgin: package '%s' is not installed", queries_or_null[q]);
                rc = PKG_ERR_NOENT;
                goto done;
            }
        }
    }

    for (size_t i = 0U; i < sc->installed.count; ++i) {
        char ibase[PKG_NAME_MAX];
        char iver[PKG_NAME_MAX];
        if (!pkg_split_name(sc->installed.items[i], ibase, sizeof(ibase), iver, sizeof(iver))) {
            continue;
        }
        if (queries_or_null != NULL && query_count > 0U) {
            bool wanted = false;
            for (size_t q = 0U; q < query_count; ++q) {
                if (strcmp(queries_or_null[q], ibase) == 0
                    || strcmp(queries_or_null[q], sc->installed.items[i]) == 0
                    || pkg_pattern_match(queries_or_null[q], sc->installed.items[i])) {
                    wanted = true;
                    break;
                }
            }
            if (!wanted) {
                continue;
            }
        }
        int best = find_best_repo_match(&repo, ibase);
        if (best >= 0 && pkg_dewey_cmp(repo.items[best].version, iver) > 0) {
            rc = solve_dfs(sc, best, false, true, err_out);
            if (rc != PKG_OK) {
                goto done;
            }
        }
    }

    for (size_t i = 0U; i < sc->plan_count; ++i) {
        rc = pkgin_fetch_and_verify(cfg, repo_url, &repo.items[sc->plan[i]], fn, fetch_ctx,
                                    sc->fetched_paths[i], err_out);
        if (rc != PKG_OK) {
            goto done;
        }
    }
    for (size_t i = 0U; i < sc->plan_count; ++i) {
        const struct pkg_summary_entry *ent = &repo.items[sc->plan[i]];
        rc = pkg_add_locked(cfg, sc->fetched_paths[i], ent->full_name,
                            sc->plan_upgrade[i], sc->plan_auto[i], false, err_out);
        if (rc != PKG_OK) {
            goto done;
        }
        if (out != NULL) {
            if (sc->plan_upgrade[i]) {
                (void)fprintf(out, "upgraded %s -> %s\n", sc->plan_old[i], ent->full_name);
            } else {
                (void)fprintf(out, "installed %s (auto)\n", ent->full_name);
            }
        }
    }
    rc = PKG_OK;

done:
    free(sc);
    pkg_db_unlock(lock_fd);
    pkg_summary_free(&repo);
    return rc;
}

enum pkg_error pkgin_remove(
    const struct pkg_config *cfg,
    const char *const *queries,
    size_t query_count,
    bool force,
    FILE *out,
    FILE *err_out
)
{
    enum pkg_error rc;
    int lock_fd;

    if (cfg == NULL || queries == NULL || query_count == 0U) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_check_write_perm(cfg, err_out);
    if (rc != PKG_OK) {
        return rc;
    }
    lock_fd = pkg_db_lock(cfg, &rc);
    if (lock_fd < 0) {
        return rc;
    }
    for (size_t i = 0U; i < query_count; ++i) {
        char full[PKG_NAME_MAX];
        rc = db_resolve_query(cfg, queries[i], full);
        if (rc != PKG_OK) {
            pkg_errf(err_out, "pkgin: package '%s' not installed", queries[i]);
            pkg_db_unlock(lock_fd);
            return rc;
        }
        rc = pkg_delete_locked(cfg, full, force, err_out);
        if (rc != PKG_OK) {
            pkg_db_unlock(lock_fd);
            return rc;
        }
        if (out != NULL) {
            (void)fprintf(out, "removed %s\n", full);
        }
    }
    pkg_db_unlock(lock_fd);
    return PKG_OK;
}

enum pkg_error pkgin_autoremove(
    const struct pkg_config *cfg,
    size_t *removed_count_out,
    FILE *out,
    FILE *err_out
)
{
    enum pkg_error rc;
    int lock_fd;
    size_t removed = 0U;
    struct pkg_name_list *nl = NULL;
    struct pkg_name_list *req = NULL;
    struct pkg_manifest *m = NULL;

    if (cfg == NULL) {
        return PKG_ERR_INVALID;
    }
    rc = pkg_check_write_perm(cfg, err_out);
    if (rc != PKG_OK) {
        return rc;
    }
    lock_fd = pkg_db_lock(cfg, &rc);
    if (lock_fd < 0) {
        return rc;
    }
    nl = calloc(1U, sizeof(*nl));
    req = calloc(1U, sizeof(*req));
    m = calloc(1U, sizeof(*m));
    if (nl == NULL || req == NULL || m == NULL) {
        free(nl);
        free(req);
        free(m);
        pkg_db_unlock(lock_fd);
        return PKG_ERR_NOMEM;
    }

    for (;;) {
        bool progressed = false;

        rc = pkg_db_list(cfg, nl->items, &nl->count);
        if (rc != PKG_OK) {
            break;
        }
        for (size_t i = 0U; i < nl->count; ++i) {
            if (pkg_db_load(cfg, nl->items[i], m, req->items, &req->count) != PKG_OK) {
                continue;
            }
            bool is_orphan = m->automatic && req->count == 0U;
            pkg_manifest_free(m);
            if (!is_orphan) {
                continue;
            }
            rc = pkg_delete_locked(cfg, nl->items[i], false, err_out);
            if (rc != PKG_OK) {
                free(nl);
                free(req);
                free(m);
                pkg_db_unlock(lock_fd);
                return rc;
            }
            if (out != NULL) {
                (void)fprintf(out, "autoremoved %s\n", nl->items[i]);
            }
            ++removed;
            progressed = true;
            break;
        }
        if (!progressed) {
            break;
        }
    }

    free(nl);
    free(req);
    free(m);
    pkg_db_unlock(lock_fd);
    if (removed_count_out != NULL) {
        *removed_count_out = removed;
    }
    return rc;
}
