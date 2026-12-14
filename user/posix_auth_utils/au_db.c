#include "user/posix_auth_utils/au_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<crypt.h>)
#include <crypt.h>
#endif
#endif

#ifdef MICROS_HOST_TEST
static const char *g_au_passwd_path = "/etc/passwd";
static const char *g_au_shadow_path = "/etc/shadow";
static const char *g_au_group_path = "/etc/group";
static const char *g_au_sudoers_path = "/etc/sudoers";
static uid_t g_au_real_uid = 0;
static uid_t g_au_eff_uid = 0;

void au_test_set_paths(const char *passwd_p, const char *shadow_p, const char *group_p)
{
    g_au_passwd_path = passwd_p != NULL ? passwd_p : "/etc/passwd";
    g_au_shadow_path = shadow_p != NULL ? shadow_p : "/etc/shadow";
    g_au_group_path = group_p != NULL ? group_p : "/etc/group";
}

void au_test_set_sudoers_path(const char *sudoers_p)
{
    g_au_sudoers_path = sudoers_p != NULL ? sudoers_p : "/etc/sudoers";
}

void au_test_set_uids(uid_t real_uid, uid_t eff_uid)
{
    g_au_real_uid = real_uid;
    g_au_eff_uid = eff_uid;
}

const char *au_passwd_path(void) { return g_au_passwd_path; }
const char *au_shadow_path(void) { return g_au_shadow_path; }
const char *au_group_path(void) { return g_au_group_path; }
const char *au_sudoers_path(void) { return g_au_sudoers_path; }
uid_t au_real_uid(void) { return g_au_real_uid; }
uid_t au_eff_uid(void) { return g_au_eff_uid; }
#else
const char *au_passwd_path(void) { return "/etc/passwd"; }
const char *au_shadow_path(void) { return "/etc/shadow"; }
const char *au_group_path(void) { return "/etc/group"; }
const char *au_sudoers_path(void) { return "/etc/sudoers"; }
uid_t au_real_uid(void) { return getuid(); }
uid_t au_eff_uid(void) { return geteuid(); }
#endif

struct au_sbuf {
    char *data;
    size_t len;
    size_t cap;
};

static bool sbuf_append(struct au_sbuf *b, const char *src, size_t n)
{
    if (n == 0U) return true;
    if (n > SIZE_MAX - b->len - 1U) return false;
    size_t need = b->len + n + 1U;

    if (need > b->cap) {
        size_t nc = b->cap == 0U ? 256U : b->cap;
        while (nc < need) {
            if (nc > SIZE_MAX / 2U) { nc = need; break; }
            nc *= 2U;
        }
        char *nd = (char *)realloc(b->data, nc);
        if (nd == NULL) return false;
        b->data = nd;
        b->cap = nc;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static bool sbuf_puts(struct au_sbuf *b, const char *s)
{
    return sbuf_append(b, s, strlen(s));
}

static char *au_strndup(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1U);

    if (p == NULL) return NULL;
    if (n > 0U) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

void au_zero_mem(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;

    while (len-- > 0U) {
        *p++ = 0U;
    }
}

bool au_ct_eq(const char *a, const char *b)
{
    if (a == NULL || b == NULL) return false;
    size_t la = strlen(a);
    size_t lb = strlen(b);

    if (la != lb || la == 0U) return false;
    uint8_t diff = 0U;

    for (size_t i = 0U; i < la; ++i) {
        diff |= (uint8_t)((uint8_t)a[i] ^ (uint8_t)b[i]);
    }
    return diff == 0U;
}

bool au_valid_name(const char *s)
{
    if (s == NULL || s[0] == '\0') return false;
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) return false;
    unsigned char c0 = (unsigned char)s[0];

    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') || c0 == '_')) {
        return false;
    }
    size_t len = 0U;

    for (; s[len] != '\0'; ++len) {
        unsigned char c = (unsigned char)s[len];
        if (len >= AU_NAME_MAX) return false;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
              || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) {
            return false;
        }
    }
    return len > 0U;
}

bool au_valid_field(const char *s)
{
    if (s == NULL) return false;
    for (size_t i = 0U; s[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (i >= 255U || c == ':' || c < 0x20U || c >= 0x7fU) {
            return false;
        }
    }
    return true;
}

bool au_valid_abs_path(const char *s)
{
    if (s == NULL || s[0] != '/' || !au_valid_field(s)) return false;
    size_t slen = strlen(s);
    if (slen > 1U && s[slen - 1U] == '/') return false;
    if (strstr(s, "//") != NULL) return false;
    const char *p = s;

    while (*p != '\0') {
        while (*p == '/') ++p;
        const char *start = p;
        while (*p != '\0' && *p != '/') ++p;
        size_t clen = (size_t)(p - start);
        if ((clen == 1U && start[0] == '.')
            || (clen == 2U && start[0] == '.' && start[1] == '.')) {
            return false;
        }
    }
    return true;
}

bool au_parse_u32(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] == '\0') return false;
    uint64_t v = 0U;

    for (size_t i = 0U; s[i] != '\0'; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10U + (uint64_t)(s[i] - '0');
        if (v > UINT32_MAX) return false;
    }
    *out = (uint32_t)v;
    return true;
}

static char *read_text_file(const char *path, bool allow_missing, bool *found_out)
{
    if (found_out != NULL) *found_out = false;
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        if (allow_missing && errno == ENOENT) {
            return au_strndup("", 0U);
        }
        return NULL;
    }
    if (found_out != NULL) *found_out = true;
    struct au_sbuf b = {0};
    char tmp[256];

    for (;;) {
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n < 0) {
            if (errno == EINTR) continue;
            int saved = errno;
            (void)close(fd);
            free(b.data);
            errno = saved;
            return NULL;
        }
        if (n == 0) break;
        if (memchr(tmp, '\0', (size_t)n) != NULL) {
            au_zero_mem(tmp, sizeof(tmp));
            (void)close(fd);
            if (b.data != NULL) au_zero_mem(b.data, b.len);
            free(b.data);
            errno = EINVAL;
            return NULL;
        }
        if (!sbuf_append(&b, tmp, (size_t)n)) {
            au_zero_mem(tmp, sizeof(tmp));
            (void)close(fd);
            if (b.data != NULL) au_zero_mem(b.data, b.len);
            free(b.data);
            errno = ENOMEM;
            return NULL;
        }
    }
    au_zero_mem(tmp, sizeof(tmp));
    (void)close(fd);
    if (b.data == NULL) {
        return au_strndup("", 0U);
    }
    return b.data;
}

static bool write_all_fd(int fd, const uint8_t *data, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

bool au_write_atomic(const char *path, const uint8_t *data, size_t len, mode_t mode)
{
    const char *sl = strrchr(path, '/');
    size_t dlen = sl != NULL ? (size_t)(sl - path + 1) : 0U;
    char *tmp = (char *)malloc(dlen + 36U);

    if (tmp == NULL) return false;
    if (dlen > 0U) memcpy(tmp, path, dlen);

    int fd = -1;
    mode_t perms = mode & (mode_t)0777U;

    for (unsigned seq = 0U; seq < 32U; ++seq) {
        (void)snprintf(tmp + dlen, 36U, ".au.%lu.%u", (unsigned long)getpid(), seq);
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, perms);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) {
        int saved = errno;
        free(tmp);
        errno = saved;
        return false;
    }

    /* Enforce root:root ownership (when effective root) and exact mode before writing sensitive bytes. */
    bool ok = true;
    if (geteuid() == 0U && fchown(fd, 0, 0) != 0) {
        ok = false;
    }
    if (ok && (fchmod(fd, perms) != 0 || !write_all_fd(fd, data, len))) {
        ok = false;
    }
    if (ok && fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) {
        ok = false;
    }
    int saved_err = ok ? 0 : errno;

    if (close(fd) != 0 && ok) {
        ok = false;
        saved_err = errno;
    }
    if (ok && rename(tmp, path) != 0) {
        ok = false;
        saved_err = errno;
    }
    if (!ok) {
        (void)unlink(tmp);
        errno = saved_err;
    }
    free(tmp);
    return ok;
}

int au_db_lock(void)
{
    const char *pp = au_passwd_path();
    const char *sl = strrchr(pp, '/');
    size_t dlen = sl != NULL ? (size_t)(sl - pp + 1) : 0U;
    char *lpath = (char *)malloc(dlen + 16U);

    if (lpath == NULL) return -1;
    if (dlen > 0U) memcpy(lpath, pp, dlen);
    memcpy(lpath + dlen, ".pwd.lock", 10U);

    int fd = open(lpath, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, (mode_t)0600U);
    free(lpath);
    if (fd < 0) return -1;

    if (geteuid() == 0U && fchown(fd, 0, 0) != 0) {
        (void)close(fd);
        return -1;
    }
    if (fchmod(fd, (mode_t)0600U) != 0) {
        (void)close(fd);
        return -1;
    }
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    for (;;) {
        if (fcntl(fd, F_SETLKW, &fl) == 0) break;
        if (errno == EINTR) continue;
        (void)close(fd);
        return -1;
    }
    return fd;
}

void au_db_unlock(int lock_fd)
{
    if (lock_fd >= 0) {
        (void)close(lock_fd);
    }
}

/* ---------- /etc/passwd ---------- */

void au_pw_free(struct au_pw_tab *t)
{
    if (t == NULL) return;
    for (size_t i = 0U; i < t->count; ++i) {
        free(t->items[i].name);
        free(t->items[i].passwd);
        free(t->items[i].gecos);
        free(t->items[i].dir);
        free(t->items[i].shell);
    }
    free(t->items);
    memset(t, 0, sizeof(*t));
}

bool au_pw_add(
    struct au_pw_tab *t,
    const char *name,
    const char *passwd,
    uint32_t uid,
    uint32_t gid,
    const char *gecos,
    const char *dir,
    const char *shell
)
{
    if (t->count >= t->cap) {
        size_t nc = t->cap == 0U ? 16U : t->cap * 2U;
        struct au_pw_rec *ni = (struct au_pw_rec *)realloc(t->items, nc * sizeof(*ni));
        if (ni == NULL) return false;
        t->items = ni;
        t->cap = nc;
    }
    struct au_pw_rec r = {
        .name = strdup(name),
        .passwd = strdup(passwd),
        .uid = uid,
        .gid = gid,
        .gecos = strdup(gecos),
        .dir = strdup(dir),
        .shell = strdup(shell),
    };
    if (!r.name || !r.passwd || !r.gecos || !r.dir || !r.shell) {
        free(r.name); free(r.passwd); free(r.gecos); free(r.dir); free(r.shell);
        return false;
    }
    t->items[t->count++] = r;
    return true;
}

static bool split_colon_line(const char *line, size_t len, int nfields, const char **fs, size_t *fl)
{
    size_t pos = 0U;

    for (int f = 0; f < nfields; ++f) {
        size_t st = pos;
        while (pos < len && line[pos] != ':') ++pos;
        fs[f] = line + st;
        fl[f] = pos - st;
        if (f < nfields - 1) {
            if (pos >= len || line[pos] != ':') return false;
            ++pos;
        } else if (pos != len) {
            return false;
        }
    }
    return true;
}

bool au_pw_load(struct au_pw_tab *t)
{
    memset(t, 0, sizeof(*t));
    char *raw = read_text_file(au_passwd_path(), false, NULL);

    if (raw == NULL) return false;
    const char *p = raw;

    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t llen = nl != NULL ? (size_t)(nl - p) : strlen(p);
        while (llen > 0U && p[llen - 1U] == '\r') --llen;

        if (llen > 0U && p[0] != '#') {
            const char *fs[7];
            size_t fl[7];
            char ubuf[16], gbuf[16];
            uint32_t uid = 0U, gid = 0U;

            if (!split_colon_line(p, llen, 7, fs, fl)
                || fl[0] == 0U || fl[2] >= sizeof(ubuf) || fl[3] >= sizeof(gbuf)) {
                free(raw);
                au_pw_free(t);
                return false;
            }
            memcpy(ubuf, fs[2], fl[2]); ubuf[fl[2]] = '\0';
            memcpy(gbuf, fs[3], fl[3]); gbuf[fl[3]] = '\0';
            if (!au_parse_u32(ubuf, &uid) || !au_parse_u32(gbuf, &gid)) {
                free(raw);
                au_pw_free(t);
                return false;
            }
            char *nm = au_strndup(fs[0], fl[0]);
            char *pw = au_strndup(fs[1], fl[1]);
            char *gc = au_strndup(fs[4], fl[4]);
            char *dr = au_strndup(fs[5], fl[5]);
            char *sh = au_strndup(fs[6], fl[6]);
            bool ok = nm && pw && gc && dr && sh
                && au_pw_add(t, nm, pw, uid, gid, gc, dr, sh);
            free(nm); free(pw); free(gc); free(dr); free(sh);
            if (!ok) {
                free(raw);
                au_pw_free(t);
                return false;
            }
        }
        p = nl != NULL ? (nl + 1) : (p + strlen(p));
    }
    free(raw);
    return true;
}

bool au_pw_save(const struct au_pw_tab *t)
{
    struct au_sbuf out = {0};
    char num[32];

    for (size_t i = 0U; i < t->count; ++i) {
        const struct au_pw_rec *r = &t->items[i];
        (void)snprintf(num, sizeof(num), ":%u:%u:", (unsigned)r->uid, (unsigned)r->gid);
        if (!sbuf_puts(&out, r->name) || !sbuf_puts(&out, ":") || !sbuf_puts(&out, r->passwd)
            || !sbuf_puts(&out, num) || !sbuf_puts(&out, r->gecos)
            || !sbuf_puts(&out, ":") || !sbuf_puts(&out, r->dir)
            || !sbuf_puts(&out, ":") || !sbuf_puts(&out, r->shell)
            || !sbuf_puts(&out, "\n")) {
            free(out.data);
            return false;
        }
    }
    bool ok = au_write_atomic(
        au_passwd_path(),
        (const uint8_t *)(out.data != NULL ? out.data : ""),
        out.len,
        0644
    );
    free(out.data);
    return ok;
}

struct au_pw_rec *au_pw_find_name(struct au_pw_tab *t, const char *name)
{
    for (size_t i = 0U; i < t->count; ++i) {
        if (strcmp(t->items[i].name, name) == 0) return &t->items[i];
    }
    return NULL;
}

struct au_pw_rec *au_pw_find_uid(struct au_pw_tab *t, uint32_t uid)
{
    for (size_t i = 0U; i < t->count; ++i) {
        if (t->items[i].uid == uid) return &t->items[i];
    }
    return NULL;
}

/* ---------- /etc/shadow ---------- */

void au_sp_free(struct au_sp_tab *t)
{
    if (t == NULL) return;
    for (size_t i = 0U; i < t->count; ++i) {
        if (t->items[i].hash != NULL) {
            au_zero_mem(t->items[i].hash, strlen(t->items[i].hash));
        }
        free(t->items[i].name);
        free(t->items[i].hash);
        free(t->items[i].rest);
    }
    free(t->items);
    memset(t, 0, sizeof(*t));
}

static bool sp_push(struct au_sp_tab *t, const char *name, const char *hash, const char *rest)
{
    if (t->count >= t->cap) {
        size_t nc = t->cap == 0U ? 16U : t->cap * 2U;
        struct au_sp_rec *ni = (struct au_sp_rec *)realloc(t->items, nc * sizeof(*ni));
        if (ni == NULL) return false;
        t->items = ni;
        t->cap = nc;
    }
    struct au_sp_rec r = {
        .name = strdup(name),
        .hash = strdup(hash),
        .rest = strdup(rest),
    };
    if (!r.name || !r.hash || !r.rest) {
        if (r.hash != NULL) au_zero_mem(r.hash, strlen(r.hash));
        free(r.name); free(r.hash); free(r.rest);
        return false;
    }
    t->items[t->count++] = r;
    return true;
}

bool au_sp_load(struct au_sp_tab *t, bool allow_missing)
{
    memset(t, 0, sizeof(*t));
    char *raw = read_text_file(au_shadow_path(), allow_missing, NULL);

    if (raw == NULL) return false;
    const char *p = raw;

    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t llen = nl != NULL ? (size_t)(nl - p) : strlen(p);
        while (llen > 0U && p[llen - 1U] == '\r') --llen;

        if (llen > 0U && p[0] != '#') {
            const char *c1 = (const char *)memchr(p, ':', llen);
            if (c1 == NULL || c1 == p) {
                au_zero_mem(raw, strlen(raw));
                free(raw);
                au_sp_free(t);
                return false;
            }
            size_t nlen = (size_t)(c1 - p);
            const char *hstart = c1 + 1;
            size_t rem = llen - nlen - 1U;
            const char *c2 = (const char *)memchr(hstart, ':', rem);
            size_t hlen = c2 != NULL ? (size_t)(c2 - hstart) : rem;
            const char *rstart = c2 != NULL ? (c2 + 1) : "0:0:99999:7:::";
            size_t rlen = c2 != NULL ? (llen - (size_t)(rstart - p)) : strlen(rstart);

            char *nm = au_strndup(p, nlen);
            char *hs = au_strndup(hstart, hlen);
            char *rs = au_strndup(rstart, rlen);
            bool ok = nm && hs && rs && sp_push(t, nm, hs, rs);
            if (hs != NULL) au_zero_mem(hs, hlen);
            free(nm); free(hs); free(rs);
            if (!ok) {
                au_zero_mem(raw, strlen(raw));
                free(raw);
                au_sp_free(t);
                return false;
            }
        }
        p = nl != NULL ? (nl + 1) : (p + strlen(p));
    }
    au_zero_mem(raw, strlen(raw));
    free(raw);
    return true;
}

bool au_sp_save(const struct au_sp_tab *t)
{
    struct au_sbuf out = {0};

    for (size_t i = 0U; i < t->count; ++i) {
        if (!sbuf_puts(&out, t->items[i].name) || !sbuf_puts(&out, ":")
            || !sbuf_puts(&out, t->items[i].hash) || !sbuf_puts(&out, ":")
            || !sbuf_puts(&out, t->items[i].rest) || !sbuf_puts(&out, "\n")) {
            if (out.data != NULL) au_zero_mem(out.data, out.len);
            free(out.data);
            return false;
        }
    }
    bool ok = au_write_atomic(
        au_shadow_path(),
        (const uint8_t *)(out.data != NULL ? out.data : ""),
        out.len,
        0600
    );
    if (out.data != NULL) au_zero_mem(out.data, out.len);
    free(out.data);
    return ok;
}

struct au_sp_rec *au_sp_find_name(struct au_sp_tab *t, const char *name)
{
    for (size_t i = 0U; i < t->count; ++i) {
        if (strcmp(t->items[i].name, name) == 0) return &t->items[i];
    }
    return NULL;
}

bool au_sp_set(struct au_sp_tab *t, const char *name, const char *hash)
{
    struct au_sp_rec *r = au_sp_find_name(t, name);

    if (r != NULL) {
        char *nh = strdup(hash);
        if (nh == NULL) return false;
        au_zero_mem(r->hash, strlen(r->hash));
        free(r->hash);
        r->hash = nh;
        return true;
    }
    return sp_push(t, name, hash, "0:0:99999:7:::");
}

/* ---------- /etc/group ---------- */

void au_gr_free(struct au_gr_tab *t)
{
    if (t == NULL) return;
    for (size_t i = 0U; i < t->count; ++i) {
        free(t->items[i].name);
        free(t->items[i].passwd);
        free(t->items[i].members);
    }
    free(t->items);
    memset(t, 0, sizeof(*t));
}

bool au_gr_add(struct au_gr_tab *t, const char *name, uint32_t gid, const char *members)
{
    if (t->count >= t->cap) {
        size_t nc = t->cap == 0U ? 16U : t->cap * 2U;
        struct au_gr_rec *ni = (struct au_gr_rec *)realloc(t->items, nc * sizeof(*ni));
        if (ni == NULL) return false;
        t->items = ni;
        t->cap = nc;
    }
    struct au_gr_rec r = {
        .name = strdup(name),
        .passwd = strdup("x"),
        .gid = gid,
        .members = strdup(members != NULL ? members : ""),
    };
    if (!r.name || !r.passwd || !r.members) {
        free(r.name); free(r.passwd); free(r.members);
        return false;
    }
    t->items[t->count++] = r;
    return true;
}

bool au_gr_load(struct au_gr_tab *t)
{
    memset(t, 0, sizeof(*t));
    char *raw = read_text_file(au_group_path(), false, NULL);

    if (raw == NULL) return false;
    const char *p = raw;

    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t llen = nl != NULL ? (size_t)(nl - p) : strlen(p);
        while (llen > 0U && p[llen - 1U] == '\r') --llen;

        if (llen > 0U && p[0] != '#') {
            const char *fs[4];
            size_t fl[4];
            char gbuf[16];
            uint32_t gid = 0U;

            if (!split_colon_line(p, llen, 4, fs, fl) || fl[0] == 0U || fl[2] >= sizeof(gbuf)) {
                free(raw);
                au_gr_free(t);
                return false;
            }
            memcpy(gbuf, fs[2], fl[2]); gbuf[fl[2]] = '\0';
            if (!au_parse_u32(gbuf, &gid)) {
                free(raw);
                au_gr_free(t);
                return false;
            }
            char *nm = au_strndup(fs[0], fl[0]);
            char *pw = au_strndup(fs[1], fl[1]);
            char *mm = au_strndup(fs[3], fl[3]);
            bool ok = nm && pw && mm && au_gr_add(t, nm, gid, mm);
            free(nm); free(mm);
            if (!ok) {
                free(pw);
                free(raw);
                au_gr_free(t);
                return false;
            }
            free(t->items[t->count - 1U].passwd);
            t->items[t->count - 1U].passwd = pw;
        }
        p = nl != NULL ? (nl + 1) : (p + strlen(p));
    }
    free(raw);
    return true;
}

bool au_gr_save(const struct au_gr_tab *t)
{
    struct au_sbuf out = {0};
    char num[24];

    for (size_t i = 0U; i < t->count; ++i) {
        const struct au_gr_rec *r = &t->items[i];
        (void)snprintf(num, sizeof(num), ":%u:", (unsigned)r->gid);
        if (!sbuf_puts(&out, r->name) || !sbuf_puts(&out, ":") || !sbuf_puts(&out, r->passwd)
            || !sbuf_puts(&out, num) || !sbuf_puts(&out, r->members) || !sbuf_puts(&out, "\n")) {
            free(out.data);
            return false;
        }
    }
    bool ok = au_write_atomic(
        au_group_path(),
        (const uint8_t *)(out.data != NULL ? out.data : ""),
        out.len,
        0644
    );
    free(out.data);
    return ok;
}

struct au_gr_rec *au_gr_find_name(struct au_gr_tab *t, const char *name)
{
    for (size_t i = 0U; i < t->count; ++i) {
        if (strcmp(t->items[i].name, name) == 0) return &t->items[i];
    }
    return NULL;
}

struct au_gr_rec *au_gr_find_gid(struct au_gr_tab *t, uint32_t gid)
{
    for (size_t i = 0U; i < t->count; ++i) {
        if (t->items[i].gid == gid) return &t->items[i];
    }
    return NULL;
}

bool au_gr_has_member(const struct au_gr_rec *gr, const char *user)
{
    size_t ulen = strlen(user);
    const char *p = gr->members;

    while (*p != '\0') {
        const char *cm = strchr(p, ',');
        size_t len = cm != NULL ? (size_t)(cm - p) : strlen(p);
        if (len == ulen && memcmp(p, user, ulen) == 0) return true;
        p = cm != NULL ? (cm + 1) : (p + len);
    }
    return false;
}

bool au_gr_member_add(struct au_gr_rec *gr, const char *user)
{
    if (au_gr_has_member(gr, user)) return true;
    struct au_sbuf b = {0};

    if (gr->members[0] != '\0') {
        if (!sbuf_puts(&b, gr->members) || !sbuf_puts(&b, ",")) {
            free(b.data);
            return false;
        }
    }
    if (!sbuf_puts(&b, user)) {
        free(b.data);
        return false;
    }
    free(gr->members);
    gr->members = b.data;
    return true;
}

bool au_gr_member_remove(struct au_gr_rec *gr, const char *user)
{
    size_t ulen = strlen(user);
    struct au_sbuf b = {0};
    const char *p = gr->members;

    while (*p != '\0') {
        const char *cm = strchr(p, ',');
        size_t len = cm != NULL ? (size_t)(cm - p) : strlen(p);
        if (len > 0U && !(len == ulen && memcmp(p, user, ulen) == 0)) {
            if (b.len > 0U && !sbuf_puts(&b, ",")) { free(b.data); return false; }
            if (!sbuf_append(&b, p, len)) { free(b.data); return false; }
        }
        p = cm != NULL ? (cm + 1) : (p + len);
    }
    char *res = b.data != NULL ? b.data : strdup("");
    if (res == NULL) return false;
    free(gr->members);
    gr->members = res;
    return true;
}

/* ---------- Password Hashing, Verification, Input & Credential Drop ---------- */

bool au_hash_password(const char *plain, char *out, size_t out_cap)
{
    static const char r64[64] =
        "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    uint8_t rnd[16];
    int fd = open("/dev/urandom", O_RDONLY);

    if (fd < 0) return false;
    size_t got = 0U;

    while (got < sizeof(rnd)) {
        ssize_t n = read(fd, rnd + got, sizeof(rnd) - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            (void)close(fd);
            return false;
        }
        if (n == 0) {
            (void)close(fd);
            return false;
        }
        got += (size_t)n;
    }
    (void)close(fd);

    char salt[3 + 16 + 2];
    salt[0] = '$'; salt[1] = '5'; salt[2] = '$';
    for (size_t i = 0U; i < 16U; ++i) {
        salt[3U + i] = r64[rnd[i] & 63U];
    }
    salt[19] = '$';
    salt[20] = '\0';
    au_zero_mem(rnd, sizeof(rnd));

    char *hashed = crypt(plain, salt);
    au_zero_mem(salt, sizeof(salt));
    if (hashed == NULL || strncmp(hashed, "$5$", 3U) != 0) {
        return false;
    }
    size_t hlen = strlen(hashed);
    if (hlen + 1U > out_cap || strchr(hashed, ':') != NULL) {
        return false;
    }
    memcpy(out, hashed, hlen + 1U);
    return true;
}

bool au_verify_password(const char *user, const char *plain)
{
    if (user == NULL || plain == NULL) return false;
    struct au_pw_tab pw = {0};
    struct au_sp_tab sp = {0};
    bool ok = false;

    if (!au_pw_load(&pw)) return false;
    struct au_pw_rec *pr = au_pw_find_name(&pw, user);

    if (pr == NULL) {
        au_pw_free(&pw);
        return false;
    }
    const char *stored = pr->passwd;

    if (strcmp(stored, "x") == 0) {
        if (!au_sp_load(&sp, false)) {
            au_pw_free(&pw);
            return false;
        }
        struct au_sp_rec *sr = au_sp_find_name(&sp, user);
        stored = sr != NULL ? sr->hash : NULL;
    }
    if (stored != NULL && stored[0] != '\0' && stored[0] != '!' && stored[0] != '*') {
        char *calc = crypt(plain, stored);
        if (calc != NULL) {
            ok = au_ct_eq(calc, stored);
        }
    }
    au_sp_free(&sp);
    au_pw_free(&pw);
    return ok;
}

int au_read_line(int fd, char *buf, size_t cap, bool noecho, const char *prompt)
{
    if (buf == NULL || cap < 2U) return -1;
    bool is_tty = (isatty(fd) == 1);
    struct termios saved;
    bool restore = false;

    if (is_tty) {
        if (prompt != NULL) {
            (void)fputs(prompt, stderr);
            (void)fflush(stderr);
        }
        if (noecho && tcgetattr(fd, &saved) == 0) {
            struct termios raw = saved;
            raw.c_lflag &= ~(tcflag_t)ECHO;
            if (tcsetattr(fd, TCSANOW, &raw) == 0) {
                restore = true;
            }
        }
    }

    size_t len = 0U;
    bool saw_any = false;
    bool overflow = false;

    for (;;) {
        char ch = 0;
        ssize_t n = read(fd, &ch, 1U);

        if (n < 0) {
            if (errno == EINTR) continue;
            if (restore) (void)tcsetattr(fd, TCSANOW, &saved);
            au_zero_mem(buf, cap);
            return -1;
        }
        if (n == 0) break;
        saw_any = true;
        if (ch == '\n') break;
        if (ch == '\r') continue;
        if (ch == '\0') {
            overflow = true;
            continue;
        }
        if (len + 1U < cap) {
            buf[len++] = ch;
        } else {
            overflow = true;
        }
    }
    buf[len] = '\0';

    if (restore) {
        (void)tcsetattr(fd, TCSANOW, &saved);
    }
    if (is_tty && noecho) {
        (void)fputc('\n', stderr);
        (void)fflush(stderr);
    }
    if (!saw_any) return -1;
    if (overflow) {
        au_zero_mem(buf, cap);
        return -2;
    }
    return (int)len;
}

size_t au_collect_user_gids(gid_t primary, const char *username, gid_t *out, size_t cap)
{
    if (out == NULL || cap == 0U) return 0U;
    size_t ng = 0U;

    out[ng++] = primary;
    struct au_gr_tab gr = {0};

    if (username != NULL && au_gr_load(&gr)) {
        for (size_t i = 0U; i < gr.count && ng < cap; ++i) {
            if (!au_gr_has_member(&gr.items[i], username)) continue;
            gid_t g = (gid_t)gr.items[i].gid;
            bool dup = false;
            for (size_t k = 0U; k < ng; ++k) {
                if (out[k] == g) { dup = true; break; }
            }
            if (!dup) out[ng++] = g;
        }
        au_gr_free(&gr);
    }
    return ng;
}

bool au_drop_credentials(uid_t uid, gid_t gid, const char *username)
{
    long ng_max = sysconf(_SC_NGROUPS_MAX);
    size_t cap = 8U;

    if (ng_max >= 1L) {
        cap = ng_max > (long)AU_MAX_GROUPS ? (size_t)AU_MAX_GROUPS : (size_t)ng_max;
    }
    gid_t gids[AU_MAX_GROUPS];
    size_t ng = au_collect_user_gids(gid, username, gids, cap);

    if (setgroups(ng, gids) != 0) return false;
    if (setgid(gid) != 0) return false;
    if (setuid(uid) != 0) return false;
    if (getuid() != uid || geteuid() != uid || getgid() != gid || getegid() != gid) {
        return false;
    }
    return true;
}
