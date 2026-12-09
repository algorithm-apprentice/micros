#include "user/posix_ext_utils/xu_core.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <inttypes.h>
#include <limits.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum pax_fmt {
    PAX_FMT_USTAR = 0,
    PAX_FMT_CPIO,
};

struct pax_subst {
    regex_t re;
    char *repl;
    bool global;
    bool print;
};

struct pax_hlink {
    dev_t dev;
    ino_t ino;
    char *name;
};

struct pax_cfg {
    bool opt_r;
    bool opt_w;
    bool opt_d;
    bool opt_k;
    bool opt_u;
    bool opt_v;
    bool preserve_mode;
    enum pax_fmt fmt;
    const char *archive_path;
    struct pax_subst *substs;
    size_t subst_count;
    const char **patterns;
    size_t pattern_count;
    struct pax_hlink *hlinks;
    size_t hlink_count;
    size_t hlink_cap;
    int exit_code;
};

struct pax_entry {
    char *name;
    char *linkname;
    mode_t mode;
    uid_t uid;
    gid_t gid;
    uint64_t size;
    time_t mtime;
    char type; /* '0' reg, '1' hardlink, '2' symlink, '5' dir, '6' fifo */
};

static void pax_entry_free(struct pax_entry *e)
{
    free(e->name);
    free(e->linkname);
    memset(e, 0, sizeof(*e));
}

static bool pax_parse_subst(struct pax_cfg *cfg, const char *spec)
{
    char delim;
    const char *p;
    struct xu_buf pat;
    struct xu_buf rep;
    bool global = false;
    bool print = false;
    struct pax_subst *ns;
    int rerr;

    if (spec == NULL || spec[0] == '\0') {
        return false;
    }
    delim = spec[0];
    p = spec + 1;
    xu_buf_init(&pat);
    xu_buf_init(&rep);
    while (*p != '\0' && *p != delim) {
        if (*p == '\\' && p[1] != '\0') {
            if (p[1] == delim) {
                if (!xu_buf_push(&pat, delim)) goto fail;
            } else {
                if (!xu_buf_push(&pat, '\\') || !xu_buf_push(&pat, p[1])) goto fail;
            }
            p += 2;
        } else {
            if (!xu_buf_push(&pat, *p++)) goto fail;
        }
    }
    if (*p != delim) goto fail;
    ++p;
    while (*p != '\0' && *p != delim) {
        if (*p == '\\' && p[1] != '\0') {
            if (p[1] == delim) {
                if (!xu_buf_push(&rep, delim)) goto fail;
            } else {
                if (!xu_buf_push(&rep, '\\') || !xu_buf_push(&rep, p[1])) goto fail;
            }
            p += 2;
        } else {
            if (!xu_buf_push(&rep, *p++)) goto fail;
        }
    }
    if (*p != delim) goto fail;
    ++p;
    while (*p != '\0') {
        if (*p == 'g') global = true;
        else if (*p == 'p') print = true;
        else goto fail;
        ++p;
    }
    ns = (struct pax_subst *)realloc(cfg->substs, (cfg->subst_count + 1U) * sizeof(*ns));
    if (ns == NULL) goto fail;
    cfg->substs = ns;
    rerr = regcomp(&cfg->substs[cfg->subst_count].re, pat.data != NULL ? pat.data : "", 0);
    if (rerr != 0) goto fail;
    cfg->substs[cfg->subst_count].repl = strdup(rep.data != NULL ? rep.data : "");
    if (cfg->substs[cfg->subst_count].repl == NULL) {
        regfree(&cfg->substs[cfg->subst_count].re);
        goto fail;
    }
    cfg->substs[cfg->subst_count].global = global;
    cfg->substs[cfg->subst_count].print = print;
    ++cfg->subst_count;
    xu_buf_free(&pat);
    xu_buf_free(&rep);
    return true;
fail:
    xu_buf_free(&pat);
    xu_buf_free(&rep);
    return false;
}

static char *pax_apply_substs(const struct pax_cfg *cfg, const char *orig)
{
    char *cur = strdup(orig);

    if (cur == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < cfg->subst_count; ++i) {
        const struct pax_subst *s = &cfg->substs[i];
        regmatch_t pm[10];
        struct xu_buf out;
        const char *p = cur;
        bool matched = false;

        xu_buf_init(&out);
        for (;;) {
            if (regexec(&s->re, p, 10, pm, p == cur ? 0 : REG_NOTBOL) != 0) {
                (void)xu_buf_append_str(&out, p);
                break;
            }
            matched = true;
            (void)xu_buf_append(&out, p, (size_t)pm[0].rm_so);
            for (const char *r = s->repl; *r != '\0'; ++r) {
                if (*r == '&') {
                    (void)xu_buf_append(&out, p + pm[0].rm_so, (size_t)(pm[0].rm_eo - pm[0].rm_so));
                } else if (*r == '\\' && r[1] != '\0') {
                    ++r;
                    if (*r >= '1' && *r <= '9') {
                        int idx = *r - '0';

                        if (pm[idx].rm_so >= 0 && pm[idx].rm_eo >= pm[idx].rm_so) {
                            (void)xu_buf_append(
                                &out, p + pm[idx].rm_so, (size_t)(pm[idx].rm_eo - pm[idx].rm_so)
                            );
                        }
                    } else {
                        (void)xu_buf_push(&out, *r);
                    }
                } else {
                    (void)xu_buf_push(&out, *r);
                }
            }
            if (pm[0].rm_eo == 0) {
                if (*p == '\0') break;
                (void)xu_buf_push(&out, *p++);
            } else {
                p += pm[0].rm_eo;
            }
            if (!s->global || *p == '\0') {
                (void)xu_buf_append_str(&out, p);
                break;
            }
        }
        if (matched) {
            if (s->print) {
                (void)fprintf(stderr, "%s >> %s\n", cur, out.data != NULL ? out.data : "");
            }
            free(cur);
            cur = out.data != NULL ? out.data : strdup("");
            break; /* POSIX: stop after first matching -s */
        }
        xu_buf_free(&out);
    }
    return cur;
}

static bool pax_matches_patterns(const struct pax_cfg *cfg, const char *name)
{
    if (cfg->pattern_count == 0) {
        return true;
    }
    for (size_t i = 0; i < cfg->pattern_count; ++i) {
        size_t plen = strlen(cfg->patterns[i]);

        if (fnmatch(cfg->patterns[i], name, 0) == 0) {
            return true;
        }
        if (strncmp(name, cfg->patterns[i], plen) == 0 && name[plen] == '/') {
            return true;
        }
    }
    return false;
}

/* Validate extracted path has no '..' escape components; normalize leading slashes for relative safety. */
static bool pax_safe_rel_path(const char *raw, char **clean_out)
{
    const char *p = raw;

    *clean_out = NULL;
    if (p == NULL || *p == '\0') {
        return false;
    }
    while (*p == '/') {
        ++p;
    }
    if (*p == '\0') {
        return false;
    }
    {
        const char *q = p;

        while (*q != '\0') {
            const char *slash = strchr(q, '/');
            size_t len = slash != NULL ? (size_t)(slash - q) : strlen(q);

            if (len == 2U && q[0] == '.' && q[1] == '.') {
                return false;
            }
            if (slash == NULL) {
                break;
            }
            q = slash + 1;
        }
    }
    *clean_out = strdup(p);
    return *clean_out != NULL;
}

/*
 * Verify every component (or every ancestor when !include_leaf) of rel_path under root
 * is a real directory (never a symlink) and optionally create missing directories.
 */
static __attribute__((noinline)) bool pax_ensure_safe_dir_prefix(
    const char *root,
    const char *rel_path,
    bool include_leaf,
    bool create_missing,
    mode_t leaf_mode
)
{
    struct xu_buf cur;
    const char *p = rel_path;

    xu_buf_init(&cur);
    if (root != NULL && root[0] != '\0') {
        if (!xu_buf_append_str(&cur, root)) {
            xu_buf_free(&cur);
            return false;
        }
    }
    while (*p != '\0') {
        const char *slash;
        size_t clen;
        bool is_last;
        struct stat st;

        while (*p == '/') ++p;
        if (*p == '\0') break;
        slash = strchr(p, '/');
        clen = slash != NULL ? (size_t)(slash - p) : strlen(p);
        is_last = (slash == NULL);
        if (!is_last) {
            const char *after = slash;

            while (*after == '/') ++after;
            if (*after == '\0') is_last = true;
        }
        if (is_last && !include_leaf) {
            break;
        }
        if (clen == 1U && p[0] == '.') {
            if (slash == NULL) break;
            p = slash + 1;
            continue;
        }
        if (cur.len > 0 && cur.data[cur.len - 1U] != '/') {
            if (!xu_buf_push(&cur, '/')) {
                xu_buf_free(&cur);
                return false;
            }
        }
        if (!xu_buf_append(&cur, p, clen)) {
            xu_buf_free(&cur);
            return false;
        }
        if (lstat(cur.data, &st) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                xu_buf_free(&cur);
                return false;
            }
        } else if (errno == ENOENT && create_missing) {
            mode_t mk_mode = (is_last && include_leaf) ? leaf_mode : 0755;

            if (mkdir(cur.data, mk_mode) != 0) {
                xu_buf_free(&cur);
                return false;
            }
        } else {
            xu_buf_free(&cur);
            return false;
        }
        if (slash == NULL) break;
        p = slash + 1;
    }
    xu_buf_free(&cur);
    return true;
}

static bool pax_symlink_target_is_safe(const char *dest_rel, const char *target)
{
    size_t depth = 0;
    const char *p;

    if (dest_rel == NULL || target == NULL || target[0] == '\0' || target[0] == '/') {
        return false;
    }
    /* Compute directory depth of dest_rel's parent inside extraction root. */
    p = dest_rel;
    while (*p != '\0') {
        const char *slash = strchr(p, '/');

        if (slash == NULL) break;
        if (slash > p && !(slash - p == 1 && p[0] == '.')) {
            ++depth;
        }
        p = slash + 1;
        while (*p == '/') ++p;
    }
    p = target;
    while (*p != '\0') {
        const char *slash = strchr(p, '/');
        size_t len = slash != NULL ? (size_t)(slash - p) : strlen(p);

        if (len == 2U && p[0] == '.' && p[1] == '.') {
            if (depth == 0) return false;
            --depth;
        } else if (len > 0 && !(len == 1U && p[0] == '.')) {
            ++depth;
        }
        if (slash == NULL) break;
        p = slash + 1;
    }
    return true;
}

static void pax_format_mode_str(char type, mode_t mode, char out[11])
{
    out[0] = type == '5' ? 'd' : (type == '2' ? 'l' : (type == '6' ? 'p' : '-'));
    out[1] = (mode & S_IRUSR) ? 'r' : '-';
    out[2] = (mode & S_IWUSR) ? 'w' : '-';
    out[3] = (mode & S_IXUSR) ? 'x' : '-';
    out[4] = (mode & S_IRGRP) ? 'r' : '-';
    out[5] = (mode & S_IWGRP) ? 'w' : '-';
    out[6] = (mode & S_IXGRP) ? 'x' : '-';
    out[7] = (mode & S_IROTH) ? 'r' : '-';
    out[8] = (mode & S_IWOTH) ? 'w' : '-';
    out[9] = (mode & S_IXOTH) ? 'x' : '-';
    out[10] = '\0';
}

static bool pax_read_exact(FILE *fp, void *buf, size_t n)
{
    return fread(buf, 1, n, fp) == n;
}

static bool pax_skip_bytes(FILE *fp, uint64_t n)
{
    unsigned char tmp[512];

    while (n > 0) {
        size_t chunk = n > sizeof(tmp) ? sizeof(tmp) : (size_t)n;

        if (!pax_read_exact(fp, tmp, chunk)) {
            return false;
        }
        n -= chunk;
    }
    return true;
}

static bool pax_parse_octal(const char *s, size_t n, uint64_t *out)
{
    uint64_t val = 0;
    size_t i = 0;

    while (i < n && (s[i] == ' ' || s[i] == '\0')) {
        ++i;
    }
    while (i < n && s[i] >= '0' && s[i] <= '7') {
        val = (val << 3) | (uint64_t)(s[i] - '0');
        ++i;
    }
    *out = val;
    return true;
}

static void pax_write_octal(char *dst, size_t width, uint64_t val)
{
    size_t digits = width > 0 ? width - 1U : 0;

    if (width == 0) return;
    dst[width - 1U] = '\0';
    for (size_t i = digits; i > 0; --i) {
        dst[i - 1U] = (char)('0' + (val & 7U));
        val >>= 3;
    }
}

static __attribute__((noinline)) bool pax_write_zeros(FILE *out, size_t n)
{
    unsigned char zeros[256];

    memset(zeros, 0, sizeof(zeros));
    while (n > 0) {
        size_t chunk = n > sizeof(zeros) ? sizeof(zeros) : n;

        if (fwrite(zeros, 1, chunk, out) != chunk) {
            return false;
        }
        n -= chunk;
    }
    return true;
}

static __attribute__((noinline)) bool pax_ustar_write_header(FILE *fp, const struct pax_entry *e)
{
    unsigned char hdr[512];
    size_t nlen = strlen(e->name);
    uint32_t chksum = 0;

    memset(hdr, 0, sizeof(hdr));
    if (nlen <= 100U) {
        memcpy(hdr, e->name, nlen);
    } else {
        /* Split at '/' so prefix <= 155 and name <= 100 */
        const char *split = NULL;

        for (size_t i = 1; i < nlen && i <= 155U; ++i) {
            if (e->name[i] == '/' && (nlen - i - 1U) > 0U && (nlen - i - 1U) <= 100U) {
                split = e->name + i;
            }
        }
        if (split == NULL) {
            (void)fprintf(stderr, "pax: pathname too long for ustar: %s\n", e->name);
            return false;
        }
        memcpy(hdr + 345, e->name, (size_t)(split - e->name));
        memcpy(hdr, split + 1, strlen(split + 1));
    }
    if ((e->type == '0' && e->size > UINT64_C(077777777777)) || e->mtime < 0 || (uint64_t)e->mtime > UINT64_C(077777777777)) {
        (void)fprintf(stderr, "pax: ustar field out of range for %s\n", e->name);
        return false;
    }
    pax_write_octal((char *)(hdr + 100), 8, (uint64_t)(e->mode & 07777U));
    pax_write_octal((char *)(hdr + 108), 8, (uint64_t)e->uid);
    pax_write_octal((char *)(hdr + 116), 8, (uint64_t)e->gid);
    pax_write_octal((char *)(hdr + 124), 12, e->type == '0' ? e->size : 0U);
    pax_write_octal((char *)(hdr + 136), 12, (uint64_t)e->mtime);
    memset(hdr + 148, ' ', 8);
    hdr[156] = (unsigned char)e->type;
    if (e->linkname != NULL) {
        size_t llen = strlen(e->linkname);

        if (llen > 100U) {
            (void)fprintf(stderr, "pax: linkname too long for ustar: %s\n", e->linkname);
            return false;
        }
        memcpy(hdr + 157, e->linkname, llen);
    }
    memcpy(hdr + 257, "ustar", 6);
    hdr[263] = '0';
    hdr[264] = '0';
    for (size_t i = 0; i < 512U; ++i) {
        chksum += hdr[i];
    }
    pax_write_octal((char *)(hdr + 148), 7, chksum);
    hdr[155] = ' ';
    return fwrite(hdr, 1, 512U, fp) == 512U;
}

static __attribute__((noinline)) bool pax_cpio_write_header(FILE *fp, const struct pax_entry *e, uint64_t ino_num)
{
    char hdr[77];
    uint32_t ftype = S_IFREG;
    uint64_t fsize = 0;
    size_t nsize = strlen(e->name) + 1U;

    if (e->type == '5') ftype = S_IFDIR;
    else if (e->type == '2') {
        ftype = S_IFLNK;
        fsize = e->linkname != NULL ? strlen(e->linkname) : 0U;
    } else if (e->type == '6') {
        ftype = S_IFIFO;
    } else {
        ftype = S_IFREG;
        fsize = e->size;
    }
    if (
        nsize > 0777777U
        || fsize > UINT64_C(077777777777)
        || e->mtime < 0
        || (uint64_t)e->mtime > UINT64_C(077777777777)
    ) {
        (void)fprintf(stderr, "pax: cpio field out of range for %s\n", e->name);
        return false;
    }
    (void)snprintf(
        hdr, sizeof(hdr),
        "070707%06o%06o%06o%06o%06o%06o%06o%011llo%06o%011llo",
        0U,
        (unsigned int)(ino_num & 0777777U),
        (unsigned int)((ftype | (e->mode & 07777U)) & 0777777U),
        (unsigned int)(e->uid & 0777777U),
        (unsigned int)(e->gid & 0777777U),
        1U,
        0U,
        (unsigned long long)e->mtime,
        (unsigned int)(nsize & 0777777U),
        (unsigned long long)fsize
    );
    if (fwrite(hdr, 1, 76U, fp) != 76U) return false;
    if (fwrite(e->name, 1, nsize, fp) != nsize) return false;
    if (e->type == '2' && fsize > 0) {
        if (fwrite(e->linkname, 1, (size_t)fsize, fp) != (size_t)fsize) return false;
    }
    return true;
}

static const char *pax_find_hlink(const struct pax_cfg *cfg, dev_t dev, ino_t ino)
{
    for (size_t i = 0; i < cfg->hlink_count; ++i) {
        if (cfg->hlinks[i].dev == dev && cfg->hlinks[i].ino == ino) {
            return cfg->hlinks[i].name;
        }
    }
    return NULL;
}

static void pax_record_hlink(struct pax_cfg *cfg, dev_t dev, ino_t ino, const char *name)
{
    char *dup;

    if (cfg->hlink_count == cfg->hlink_cap) {
        size_t ncap = cfg->hlink_cap == 0 ? 16U : cfg->hlink_cap * 2U;
        struct pax_hlink *nh = (struct pax_hlink *)realloc(cfg->hlinks, ncap * sizeof(*nh));

        if (nh == NULL) return;
        cfg->hlinks = nh;
        cfg->hlink_cap = ncap;
    }
    dup = strdup(name);
    if (dup == NULL) return;
    cfg->hlinks[cfg->hlink_count].dev = dev;
    cfg->hlinks[cfg->hlink_count].ino = ino;
    cfg->hlinks[cfg->hlink_count].name = dup;
    ++cfg->hlink_count;
}

static int pax_cmp_strptr(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static __attribute__((noinline)) void pax_write_path(struct pax_cfg *cfg, FILE *out, const char *path, uint64_t *ino_seq, int depth)
{
    struct stat st;
    struct pax_entry e;
    char *arch_name;

    if (depth > 64) {
        cfg->exit_code = 1;
        return;
    }
    if (lstat(path, &st) != 0) {
        (void)fprintf(stderr, "pax: %s: %s\n", path, strerror(errno));
        cfg->exit_code = 1;
        return;
    }
    arch_name = pax_apply_substs(cfg, path);
    if (arch_name == NULL) {
        cfg->exit_code = 1;
        return;
    }
    if (arch_name[0] == '\0') {
        free(arch_name);
        return;
    }
    memset(&e, 0, sizeof(e));
    e.name = arch_name;
    e.mode = st.st_mode & 07777U;
    e.uid = st.st_uid;
    e.gid = st.st_gid;
    e.mtime = st.st_mtime;

    if (S_ISDIR(st.st_mode)) {
        e.type = '5';
        e.size = 0;
    } else if (S_ISLNK(st.st_mode)) {
        char *lbuf = (char *)malloc(PATH_MAX);
        ssize_t rlen;

        if (lbuf == NULL) {
            pax_entry_free(&e);
            cfg->exit_code = 1;
            return;
        }
        rlen = readlink(path, lbuf, PATH_MAX - 1U);
        if (rlen < 0) {
            free(lbuf);
            pax_entry_free(&e);
            cfg->exit_code = 1;
            return;
        }
        lbuf[rlen] = '\0';
        e.type = '2';
        e.linkname = lbuf;
        e.size = 0;
    } else if (S_ISFIFO(st.st_mode)) {
        e.type = '6';
        e.size = 0;
    } else if (S_ISREG(st.st_mode)) {
        const char *prior = (cfg->fmt == PAX_FMT_USTAR && st.st_nlink > 1)
            ? pax_find_hlink(cfg, st.st_dev, st.st_ino)
            : NULL;

        if (prior != NULL) {
            e.type = '1';
            e.linkname = strdup(prior);
            e.size = 0;
        } else {
            e.type = '0';
            e.size = (uint64_t)st.st_size;
            if (cfg->fmt == PAX_FMT_USTAR && st.st_nlink > 1) {
                pax_record_hlink(cfg, st.st_dev, st.st_ino, e.name);
            }
        }
    } else {
        pax_entry_free(&e);
        return;
    }

    {
        FILE *in_fp = NULL;

        if (e.type == '0' && e.size > 0) {
            in_fp = fopen(path, "r");
            if (in_fp == NULL) {
                (void)fprintf(stderr, "pax: %s: %s\n", path, strerror(errno));
                cfg->exit_code = 1;
                pax_entry_free(&e);
                return;
            }
        }
        if (cfg->opt_v) {
            (void)fprintf(stderr, "%s\n", e.name);
        }
        if (cfg->fmt == PAX_FMT_USTAR) {
            if (!pax_ustar_write_header(out, &e)) {
                if (in_fp != NULL) (void)fclose(in_fp);
                cfg->exit_code = 1;
                pax_entry_free(&e);
                return;
            }
        } else {
            ++(*ino_seq);
            if (!pax_cpio_write_header(out, &e, *ino_seq)) {
                if (in_fp != NULL) (void)fclose(in_fp);
                cfg->exit_code = 1;
                pax_entry_free(&e);
                return;
            }
        }

        if (in_fp != NULL) {
            unsigned char buf[256];
            uint64_t rem = e.size;

            while (rem > 0) {
                size_t chunk = rem > sizeof(buf) ? sizeof(buf) : (size_t)rem;
                size_t got = fread(buf, 1, chunk, in_fp);

                if (got < chunk) {
                    if (ferror(in_fp)) cfg->exit_code = 1;
                    memset(buf + got, 0, chunk - got);
                }
                if (fwrite(buf, 1, chunk, out) != chunk) {
                    cfg->exit_code = 1;
                    break;
                }
                rem -= chunk;
            }
            (void)fclose(in_fp);
            if (cfg->fmt == PAX_FMT_USTAR) {
                size_t pad = (size_t)((512U - (e.size % 512U)) % 512U);

                if (pad > 0 && !pax_write_zeros(out, pad)) {
                    cfg->exit_code = 1;
                }
            }
        }
    }
    pax_entry_free(&e);

    if (S_ISDIR(st.st_mode) && !cfg->opt_d) {
        DIR *dp = opendir(path);

        if (dp == NULL) {
            (void)fprintf(stderr, "pax: %s: %s\n", path, strerror(errno));
            cfg->exit_code = 1;
            return;
        }
        {
            char **names = NULL;
            size_t count = 0;
            size_t cap = 0;
            struct dirent *de;

            while ((de = readdir(dp)) != NULL) {
                char *dup;

                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                    continue;
                }
                if (count == cap) {
                    size_t ncap = cap == 0 ? 16U : cap * 2U;
                    char **nn = (char **)realloc(names, ncap * sizeof(*nn));

                    if (nn == NULL) {
                        cfg->exit_code = 1;
                        break;
                    }
                    names = nn;
                    cap = ncap;
                }
                dup = strdup(de->d_name);
                if (dup == NULL) {
                    cfg->exit_code = 1;
                    break;
                }
                names[count++] = dup;
            }
            (void)closedir(dp);
            if (count > 1U) {
                qsort(names, count, sizeof(*names), pax_cmp_strptr);
            }
            for (size_t i = 0; i < count; ++i) {
                char *child = xu_join_path(path, names[i]);

                free(names[i]);
                if (child != NULL) {
                    pax_write_path(cfg, out, child, ino_seq, depth + 1);
                    free(child);
                }
            }
            free(names);
        }
    }
}

static __attribute__((noinline)) bool pax_ustar_read_header(const unsigned char hdr[512], struct pax_entry *e, bool *is_eof)
{
    bool all_zero = true;
    uint64_t expected_sum = 0;
    uint32_t actual_sum = 0;
    uint64_t v = 0;
    char name_part[101];
    char prefix_part[156];
    char link_part[101];

    *is_eof = false;
    memset(e, 0, sizeof(*e));
    for (size_t i = 0; i < 512U; ++i) {
        if (hdr[i] != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) {
        *is_eof = true;
        return true;
    }
    (void)pax_parse_octal((const char *)(hdr + 148), 8, &expected_sum);
    for (size_t i = 0; i < 512U; ++i) {
        actual_sum += (i >= 148U && i < 156U) ? (uint32_t)' ' : hdr[i];
    }
    if (actual_sum != expected_sum) {
        (void)fprintf(stderr, "pax: invalid tar header checksum\n");
        return false;
    }
    memcpy(name_part, hdr, 100U);
    name_part[100] = '\0';
    memcpy(prefix_part, hdr + 345, 155U);
    prefix_part[155] = '\0';
    if (prefix_part[0] != '\0') {
        e->name = xu_join_path(prefix_part, name_part);
    } else {
        e->name = strdup(name_part);
    }
    if (e->name == NULL) {
        return false;
    }
    (void)pax_parse_octal((const char *)(hdr + 100), 8, &v);
    e->mode = (mode_t)(v & 07777U);
    (void)pax_parse_octal((const char *)(hdr + 108), 8, &v);
    e->uid = (uid_t)v;
    (void)pax_parse_octal((const char *)(hdr + 116), 8, &v);
    e->gid = (gid_t)v;
    (void)pax_parse_octal((const char *)(hdr + 124), 12, &e->size);
    (void)pax_parse_octal((const char *)(hdr + 136), 12, &v);
    e->mtime = (time_t)v;
    e->type = hdr[156] == '\0' ? '0' : (char)hdr[156];
    if (e->type == '1' || e->type == '2') {
        memcpy(link_part, hdr + 157, 100U);
        link_part[100] = '\0';
        e->linkname = strdup(link_part);
    }
    return true;
}

static __attribute__((noinline)) bool pax_extract_entry(struct pax_cfg *cfg, FILE *in, const struct pax_entry *e, const char *dest_name, bool ustar_pad)
{
    uint64_t pad = ustar_pad ? ((512U - (e->size % 512U)) % 512U) : 0U;
    struct stat existing;
    bool exists;
    bool skip_write = false;

    if (e->type == '5') {
        if (!pax_ensure_safe_dir_prefix(NULL, dest_name, true, true, cfg->preserve_mode ? e->mode : 0755)) {
            (void)fprintf(stderr, "pax: refusing unsafe directory '%s'\n", dest_name);
            cfg->exit_code = 1;
        } else if (cfg->preserve_mode) {
            (void)chmod(dest_name, e->mode);
        }
        return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
    }
    if (!pax_ensure_safe_dir_prefix(NULL, dest_name, false, true, 0755)) {
        (void)fprintf(stderr, "pax: refusing symlink/non-directory ancestor for '%s'\n", dest_name);
        cfg->exit_code = 1;
        return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
    }
    exists = (lstat(dest_name, &existing) == 0);
    if (exists) {
        if (cfg->opt_k) {
            skip_write = true;
        } else if (cfg->opt_u && existing.st_mtime >= e->mtime) {
            skip_write = true;
        }
    }
    if (skip_write) {
        return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
    }
    if (e->type == '2') {
        if (!pax_symlink_target_is_safe(dest_name, e->linkname)) {
            (void)fprintf(stderr, "pax: refusing escaping symlink '%s' -> '%s'\n", dest_name, e->linkname != NULL ? e->linkname : "");
            cfg->exit_code = 1;
            return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
        }
        if (exists) (void)unlink(dest_name);
        if (symlink(e->linkname, dest_name) != 0) {
            (void)fprintf(stderr, "pax: symlink %s: %s\n", dest_name, strerror(errno));
            cfg->exit_code = 1;
        }
        return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
    }
    if (e->type == '1') {
        char *mapped_link = e->linkname != NULL ? pax_apply_substs(cfg, e->linkname) : NULL;
        char *safe_target = NULL;
        struct stat tst;

        if (
            mapped_link == NULL
            || !pax_safe_rel_path(mapped_link, &safe_target)
            || !pax_ensure_safe_dir_prefix(NULL, safe_target, false, false, 0)
            || lstat(safe_target, &tst) != 0
            || S_ISLNK(tst.st_mode)
        ) {
            (void)fprintf(stderr, "pax: unsafe hardlink target\n");
            cfg->exit_code = 1;
            free(mapped_link);
            free(safe_target);
            return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
        }
        if (exists) (void)unlink(dest_name);
        if (link(safe_target, dest_name) != 0) {
            (void)fprintf(stderr, "pax: link %s -> %s: %s\n", dest_name, safe_target, strerror(errno));
            cfg->exit_code = 1;
        }
        free(mapped_link);
        free(safe_target);
        return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
    }
    if (e->type == '6') {
        if (exists) (void)unlink(dest_name);
        if (mkfifo(dest_name, cfg->preserve_mode ? e->mode : 0644) != 0) {
            (void)fprintf(stderr, "pax: mkfifo %s: %s\n", dest_name, strerror(errno));
            cfg->exit_code = 1;
        }
        return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
    }
    if (e->type == '0') {
        int fd;
        unsigned char buf[512];
        uint64_t rem = e->size;

        if (exists) (void)unlink(dest_name);
        fd = open(dest_name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, cfg->preserve_mode ? e->mode : 0644);
        if (fd < 0) {
            (void)fprintf(stderr, "pax: %s: %s\n", dest_name, strerror(errno));
            cfg->exit_code = 1;
            return pax_skip_bytes(in, e->size + pad);
        }
        while (rem > 0) {
            size_t chunk = rem > sizeof(buf) ? sizeof(buf) : (size_t)rem;

            if (!pax_read_exact(in, buf, chunk)) {
                (void)close(fd);
                return false;
            }
            if (write(fd, buf, chunk) != (ssize_t)chunk) {
                (void)fprintf(stderr, "pax: write %s: %s\n", dest_name, strerror(errno));
                cfg->exit_code = 1;
            }
            rem -= chunk;
        }
        (void)close(fd);
        if (cfg->preserve_mode) {
            (void)chmod(dest_name, e->mode);
        }
        return pad > 0 ? pax_skip_bytes(in, pad) : true;
    }
    return e->size > 0 ? pax_skip_bytes(in, e->size + pad) : true;
}

static __attribute__((noinline)) int pax_do_read_or_list(struct pax_cfg *cfg)
{
    FILE *in = stdin;
    bool close_in = false;
    unsigned char peek[6];
    size_t got;
    bool is_cpio = false;

    if (cfg->archive_path != NULL && strcmp(cfg->archive_path, "-") != 0) {
        in = fopen(cfg->archive_path, "r");
        if (in == NULL) {
            (void)fprintf(stderr, "pax: %s: %s\n", cfg->archive_path, strerror(errno));
            return 1;
        }
        close_in = true;
    }
    got = fread(peek, 1, 6, in);
    if (got == 0) {
        if (close_in) (void)fclose(in);
        return 0;
    }
    if (got == 6 && memcmp(peek, "070707", 6) == 0) {
        is_cpio = true;
    }
    if (is_cpio) {
        bool first = true;
        bool saw_trailer = false;

        for (;;) {
            char hdr[76];
            uint64_t mode_v = 0;
            uint64_t uid_v = 0;
            uint64_t gid_v = 0;
            uint64_t mtime_v = 0;
            uint64_t nsize_v = 0;
            uint64_t fsize_v = 0;
            struct pax_entry e;
            char *mapped = NULL;
            bool selected;

            if (first) {
                memcpy(hdr, peek, 6);
                if (!pax_read_exact(in, hdr + 6, 70U)) {
                    cfg->exit_code = 1;
                    break;
                }
                first = false;
            } else {
                if (!pax_read_exact(in, hdr, 76U)) {
                    cfg->exit_code = 1;
                    break;
                }
                if (memcmp(hdr, "070707", 6) != 0) {
                    (void)fprintf(stderr, "pax: invalid cpio magic\n");
                    cfg->exit_code = 1;
                    break;
                }
            }
            (void)pax_parse_octal(hdr + 18, 6, &mode_v);
            (void)pax_parse_octal(hdr + 24, 6, &uid_v);
            (void)pax_parse_octal(hdr + 30, 6, &gid_v);
            (void)pax_parse_octal(hdr + 48, 11, &mtime_v);
            (void)pax_parse_octal(hdr + 59, 6, &nsize_v);
            (void)pax_parse_octal(hdr + 65, 11, &fsize_v);
            if (nsize_v == 0 || nsize_v > 4096U) {
                (void)fprintf(stderr, "pax: invalid cpio name length\n");
                cfg->exit_code = 1;
                break;
            }
            memset(&e, 0, sizeof(e));
            e.name = (char *)malloc((size_t)nsize_v + 1U);
            if (e.name == NULL || !pax_read_exact(in, e.name, (size_t)nsize_v)) {
                pax_entry_free(&e);
                cfg->exit_code = 1;
                break;
            }
            e.name[nsize_v] = '\0';
            if (strcmp(e.name, "TRAILER!!!") == 0) {
                saw_trailer = true;
                pax_entry_free(&e);
                break;
            }
            e.mode = (mode_t)(mode_v & 07777U);
            e.uid = (uid_t)uid_v;
            e.gid = (gid_t)gid_v;
            e.mtime = (time_t)mtime_v;
            e.size = fsize_v;
            if ((mode_v & S_IFMT) == S_IFDIR) e.type = '5';
            else if ((mode_v & S_IFMT) == S_IFLNK) {
                e.type = '2';
                if (fsize_v > 4096U) {
                    pax_entry_free(&e);
                    cfg->exit_code = 1;
                    break;
                }
                e.linkname = (char *)malloc((size_t)fsize_v + 1U);
                if (e.linkname == NULL || (fsize_v > 0 && !pax_read_exact(in, e.linkname, (size_t)fsize_v))) {
                    pax_entry_free(&e);
                    cfg->exit_code = 1;
                    break;
                }
                e.linkname[fsize_v] = '\0';
                e.size = 0;
            } else if ((mode_v & S_IFMT) == S_IFIFO) e.type = '6';
            else e.type = '0';

            /* POSIX: match operand patterns before -s filename substitution. */
            selected = pax_matches_patterns(cfg, e.name);
            if (selected) {
                mapped = pax_apply_substs(cfg, e.name);
            }
            if (selected && mapped != NULL && mapped[0] != '\0') {
                if (!cfg->opt_r) {
                    if (cfg->opt_v) {
                        char mstr[11];

                        pax_format_mode_str(e.type, e.mode, mstr);
                        (void)printf("%s %u %u %" PRIu64 " %s", mstr, (unsigned)e.uid, (unsigned)e.gid, e.size, mapped);
                        if (e.type == '2' && e.linkname != NULL) (void)printf(" -> %s", e.linkname);
                        (void)putchar('\n');
                    } else {
                        (void)printf("%s\n", mapped);
                    }
                    if (e.size > 0 && !pax_skip_bytes(in, e.size)) {
                        cfg->exit_code = 1;
                        free(mapped);
                        pax_entry_free(&e);
                        break;
                    }
                } else {
                    char *safe = NULL;

                    if (!pax_safe_rel_path(mapped, &safe)) {
                        (void)fprintf(stderr, "pax: refusing unsafe path '%s'\n", mapped);
                        cfg->exit_code = 1;
                        if (e.size > 0 && !pax_skip_bytes(in, e.size)) {
                            free(mapped);
                            pax_entry_free(&e);
                            break;
                        }
                    } else {
                        if (cfg->opt_v) (void)fprintf(stderr, "%s\n", safe);
                        if (!pax_extract_entry(cfg, in, &e, safe, false)) {
                            cfg->exit_code = 1;
                            free(safe);
                            free(mapped);
                            pax_entry_free(&e);
                            break;
                        }
                        free(safe);
                    }
                }
            } else if (e.size > 0 && !pax_skip_bytes(in, e.size)) {
                cfg->exit_code = 1;
                free(mapped);
                pax_entry_free(&e);
                break;
            }
            free(mapped);
            pax_entry_free(&e);
        }
        if (!saw_trailer) {
            cfg->exit_code = 1;
        }
    } else {
        bool first = true;

        for (;;) {
            unsigned char hdr[512];
            struct pax_entry e;
            bool is_eof = false;
            char *mapped = NULL;
            bool selected;
            uint64_t pad;

            if (first) {
                if (got < 6) {
                    cfg->exit_code = 1;
                    break;
                }
                memcpy(hdr, peek, 6);
                if (!pax_read_exact(in, hdr + 6, 506U)) {
                    cfg->exit_code = 1;
                    break;
                }
                first = false;
            } else {
                if (!pax_read_exact(in, hdr, 512U)) {
                    cfg->exit_code = 1;
                    break;
                }
            }
            if (!pax_ustar_read_header(hdr, &e, &is_eof)) {
                cfg->exit_code = 1;
                break;
            }
            if (is_eof) {
                break;
            }
            pad = (512U - (e.size % 512U)) % 512U;
            selected = pax_matches_patterns(cfg, e.name);
            if (selected) {
                mapped = pax_apply_substs(cfg, e.name);
            }
            if (selected && mapped != NULL && mapped[0] != '\0') {
                if (!cfg->opt_r) {
                    if (cfg->opt_v) {
                        char mstr[11];

                        pax_format_mode_str(e.type, e.mode, mstr);
                        (void)printf("%s %u %u %" PRIu64 " %s", mstr, (unsigned)e.uid, (unsigned)e.gid, e.size, mapped);
                        if ((e.type == '2' || e.type == '1') && e.linkname != NULL) {
                            (void)printf(" %s %s", e.type == '2' ? "->" : "==", e.linkname);
                        }
                        (void)putchar('\n');
                    } else {
                        (void)printf("%s\n", mapped);
                    }
                    if (e.size > 0 && !pax_skip_bytes(in, e.size + pad)) {
                        cfg->exit_code = 1;
                        free(mapped);
                        pax_entry_free(&e);
                        break;
                    }
                } else {
                    char *safe = NULL;

                    if (!pax_safe_rel_path(mapped, &safe)) {
                        (void)fprintf(stderr, "pax: refusing unsafe path '%s'\n", mapped);
                        cfg->exit_code = 1;
                        if (e.size > 0 && !pax_skip_bytes(in, e.size + pad)) {
                            free(mapped);
                            pax_entry_free(&e);
                            break;
                        }
                    } else {
                        if (cfg->opt_v) (void)fprintf(stderr, "%s\n", safe);
                        if (!pax_extract_entry(cfg, in, &e, safe, true)) {
                            cfg->exit_code = 1;
                            free(safe);
                            free(mapped);
                            pax_entry_free(&e);
                            break;
                        }
                        free(safe);
                    }
                }
            } else if (e.size > 0 && !pax_skip_bytes(in, e.size + pad)) {
                cfg->exit_code = 1;
                free(mapped);
                pax_entry_free(&e);
                break;
            }
            free(mapped);
            pax_entry_free(&e);
        }
    }
    if (close_in) {
        (void)fclose(in);
    }
    (void)fflush(stdout);
    return cfg->exit_code;
}

static __attribute__((noinline)) void pax_copy_one(struct pax_cfg *cfg, const char *src, const char *dst_root, int depth)
{
    struct stat st;
    char *mapped;
    char *safe = NULL;
    char *dest;

    if (depth > 64) {
        cfg->exit_code = 1;
        return;
    }
    if (lstat(src, &st) != 0) {
        (void)fprintf(stderr, "pax: %s: %s\n", src, strerror(errno));
        cfg->exit_code = 1;
        return;
    }
    mapped = pax_apply_substs(cfg, src);
    if (mapped == NULL || mapped[0] == '\0') {
        free(mapped);
        return;
    }
    if (!pax_safe_rel_path(mapped, &safe)) {
        (void)fprintf(stderr, "pax: refusing unsafe path '%s'\n", mapped);
        free(mapped);
        cfg->exit_code = 1;
        return;
    }
    free(mapped);
    dest = xu_join_path(dst_root, safe);
    if (dest == NULL) {
        free(safe);
        cfg->exit_code = 1;
        return;
    }
    if (cfg->opt_v) {
        (void)fprintf(stderr, "%s\n", dest);
    }
    if (S_ISDIR(st.st_mode)) {
        if (!pax_ensure_safe_dir_prefix(dst_root, safe, true, true, cfg->preserve_mode ? (st.st_mode & 07777U) : 0755)) {
            cfg->exit_code = 1;
            free(safe);
            free(dest);
            return;
        }
        if (!cfg->opt_d) {
            DIR *dp = opendir(src);

            if (dp != NULL) {
                struct dirent *de;

                while ((de = readdir(dp)) != NULL) {
                    char *child;

                    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                    child = xu_join_path(src, de->d_name);
                    if (child != NULL) {
                        pax_copy_one(cfg, child, dst_root, depth + 1);
                        free(child);
                    }
                }
                (void)closedir(dp);
            }
        }
        if (cfg->preserve_mode) {
            (void)chmod(dest, st.st_mode & 07777U);
        }
    } else {
        struct stat dst_existing;
        bool dst_exists;

        if (!pax_ensure_safe_dir_prefix(dst_root, safe, false, true, 0755)) {
            cfg->exit_code = 1;
            free(safe);
            free(dest);
            return;
        }
        dst_exists = (lstat(dest, &dst_existing) == 0);
        if (dst_exists && (cfg->opt_k || (cfg->opt_u && dst_existing.st_mtime >= st.st_mtime))) {
            free(safe);
            free(dest);
            return;
        }
        if (S_ISLNK(st.st_mode)) {
            char *lbuf = (char *)malloc(PATH_MAX);
            ssize_t rlen = lbuf != NULL ? readlink(src, lbuf, PATH_MAX - 1U) : -1;

            if (rlen >= 0) {
                lbuf[rlen] = '\0';
                if (!pax_symlink_target_is_safe(safe, lbuf)) {
                    (void)fprintf(stderr, "pax: refusing escaping symlink '%s'\n", dest);
                    cfg->exit_code = 1;
                } else {
                    if (dst_exists) (void)unlink(dest);
                    if (symlink(lbuf, dest) != 0) cfg->exit_code = 1;
                }
            } else {
                cfg->exit_code = 1;
            }
            free(lbuf);
        } else if (S_ISFIFO(st.st_mode)) {
            if (dst_exists) (void)unlink(dest);
            if (mkfifo(dest, cfg->preserve_mode ? (st.st_mode & 07777U) : 0644) != 0) {
                cfg->exit_code = 1;
            }
        } else if (S_ISREG(st.st_mode)) {
            int in_fd = open(src, O_RDONLY);
            int out_fd = -1;
            unsigned char buf[256];
            bool ok = false;

            if (in_fd >= 0) {
                if (dst_exists) (void)unlink(dest);
                out_fd = open(dest, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, cfg->preserve_mode ? (st.st_mode & 07777U) : 0644);
            }
            if (in_fd < 0 || out_fd < 0) {
                cfg->exit_code = 1;
            } else {
                ssize_t r;

                ok = true;
                while ((r = read(in_fd, buf, sizeof(buf))) > 0) {
                    if (write(out_fd, buf, (size_t)r) != r) {
                        cfg->exit_code = 1;
                        ok = false;
                        break;
                    }
                }
                if (r < 0) {
                    cfg->exit_code = 1;
                    ok = false;
                }
            }
            if (in_fd >= 0) (void)close(in_fd);
            if (out_fd >= 0) (void)close(out_fd);
            if (ok && cfg->preserve_mode) (void)chmod(dest, st.st_mode & 07777U);
        }
    }
    free(safe);
    free(dest);
}

int xu_cmd_pax(int argc, char **argv)
{
    struct pax_cfg cfg;
    int opt;
    int rc = 0;

    memset(&cfg, 0, sizeof(cfg));
    cfg.fmt = PAX_FMT_USTAR;

    xu_reset_getopt();
    while ((opt = getopt(argc, argv,
#ifdef __GLIBC__
        "+"
#endif
        "df:kp:rs:uvwx:")) != -1) {
        switch (opt) {
        case 'd': cfg.opt_d = true; break;
        case 'f': cfg.archive_path = optarg; break;
        case 'k': cfg.opt_k = true; break;
        case 'p':
            for (const char *p = optarg; *p != '\0'; ++p) {
                if (*p == 'p' || *p == 'e') cfg.preserve_mode = true;
            }
            break;
        case 'r': cfg.opt_r = true; break;
        case 's':
            if (!pax_parse_subst(&cfg, optarg)) {
                (void)fprintf(stderr, "pax: invalid -s specification '%s'\n", optarg);
                rc = 1;
                goto cleanup;
            }
            break;
        case 'u': cfg.opt_u = true; break;
        case 'v': cfg.opt_v = true; break;
        case 'w': cfg.opt_w = true; break;
        case 'x':
            if (strcmp(optarg, "ustar") == 0) cfg.fmt = PAX_FMT_USTAR;
            else if (strcmp(optarg, "cpio") == 0) cfg.fmt = PAX_FMT_CPIO;
            else {
                (void)fprintf(stderr, "pax: unsupported format '%s'\n", optarg);
                rc = 1;
                goto cleanup;
            }
            break;
        default:
            (void)fprintf(stderr, "pax: invalid option -%c\n", optopt);
            rc = 1;
            goto cleanup;
        }
    }

    if (cfg.opt_r && cfg.opt_w) {
        /* Copy mode: last operand is destination directory */
        const char *dst_dir;
        struct stat dst_st;

        if (optind >= argc) {
            (void)fprintf(stderr, "pax: -rw requires destination directory\n");
            rc = 1;
            goto cleanup;
        }
        dst_dir = argv[argc - 1];
        if (stat(dst_dir, &dst_st) != 0 || !S_ISDIR(dst_st.st_mode)) {
            (void)fprintf(stderr, "pax: '%s' is not a directory\n", dst_dir);
            rc = 1;
            goto cleanup;
        }
        if (optind == argc - 1) {
            struct xu_buf line;
            bool had_nl = false;

            xu_buf_init(&line);
            while (xu_read_line(stdin, &line, &had_nl)) {
                if (line.len > 0) {
                    pax_copy_one(&cfg, line.data, dst_dir, 0);
                }
            }
            xu_buf_free(&line);
        } else {
            for (int i = optind; i < argc - 1; ++i) {
                pax_copy_one(&cfg, argv[i], dst_dir, 0);
            }
        }
        rc = cfg.exit_code;
    } else if (cfg.opt_w) {
        /* Write archive mode */
        FILE *out = stdout;
        bool close_out = false;
        uint64_t ino_seq = 0;

        if (cfg.archive_path != NULL && strcmp(cfg.archive_path, "-") != 0) {
            out = fopen(cfg.archive_path, "w");
            if (out == NULL) {
                (void)fprintf(stderr, "pax: %s: %s\n", cfg.archive_path, strerror(errno));
                rc = 1;
                goto cleanup;
            }
            close_out = true;
        }
        if (optind < argc) {
            for (int i = optind; i < argc; ++i) {
                pax_write_path(&cfg, out, argv[i], &ino_seq, 0);
            }
        } else {
            struct xu_buf line;
            bool had_nl = false;

            xu_buf_init(&line);
            while (xu_read_line(stdin, &line, &had_nl)) {
                if (line.len > 0) {
                    pax_write_path(&cfg, out, line.data, &ino_seq, 0);
                }
            }
            xu_buf_free(&line);
        }
        if (cfg.fmt == PAX_FMT_USTAR) {
            if (!pax_write_zeros(out, 1024U)) {
                cfg.exit_code = 1;
            }
        } else {
            struct pax_entry trailer;

            memset(&trailer, 0, sizeof(trailer));
            trailer.name = "TRAILER!!!";
            trailer.type = '0';
            if (!pax_cpio_write_header(out, &trailer, 0)) {
                cfg.exit_code = 1;
            }
        }
        if (fflush(out) != 0) {
            cfg.exit_code = 1;
        }
        if (close_out && fclose(out) != 0) {
            cfg.exit_code = 1;
        }
        rc = cfg.exit_code;
    } else {
        /* List or Read/Extract mode */
        if (optind < argc) {
            cfg.patterns = (const char **)&argv[optind];
            cfg.pattern_count = (size_t)(argc - optind);
        }
        rc = pax_do_read_or_list(&cfg);
    }

cleanup:
    for (size_t i = 0; i < cfg.subst_count; ++i) {
        regfree(&cfg.substs[i].re);
        free(cfg.substs[i].repl);
    }
    free(cfg.substs);
    for (size_t i = 0; i < cfg.hlink_count; ++i) {
        free(cfg.hlinks[i].name);
    }
    free(cfg.hlinks);
    return rc;
}
