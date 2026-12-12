#include "user/posix_tool_utils/tu_core.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    TAR_BLOCK = 512U,
    TAR_MAX_DECOMPRESS = 16U * 1024U * 1024U,
    TAR_MAX_DEPTH = 64
};

enum tar_mode {
    TAR_MODE_NONE = 0,
    TAR_MODE_CREATE,
    TAR_MODE_EXTRACT,
    TAR_MODE_LIST
};

struct tar_opts {
    enum tar_mode mode;
    bool gzip;
    bool verbose;
    bool preserve_perm;
    bool deref;
    bool keep_old;
    size_t strip_components;
    const char *archive;
    const char *chdir_path;
    char **members;
    int member_count;
};

struct tar_link_entry {
    dev_t dev;
    ino_t ino;
    char *path;
};

struct tar_link_table {
    struct tar_link_entry *items;
    size_t count;
    size_t cap;
};

struct tar_pax_meta {
    char *path;
    char *linkpath;
    uint64_t size;
    bool has_size;
};

static void tar_pax_clear(struct tar_pax_meta *m)
{
    free(m->path);
    free(m->linkpath);
    m->path = NULL;
    m->linkpath = NULL;
    m->size = 0U;
    m->has_size = false;
}

static void tar_links_free(struct tar_link_table *t)
{
    for (size_t i = 0U; i < t->count; ++i) {
        free(t->items[i].path);
    }
    free(t->items);
    t->items = NULL;
    t->count = 0U;
    t->cap = 0U;
}

static const char *tar_links_find(const struct tar_link_table *t, dev_t dev, ino_t ino)
{
    for (size_t i = 0U; i < t->count; ++i) {
        if (t->items[i].dev == dev && t->items[i].ino == ino) {
            return t->items[i].path;
        }
    }
    return NULL;
}

static bool tar_links_add(struct tar_link_table *t, dev_t dev, ino_t ino, const char *path)
{
    if (t->count >= t->cap) {
        size_t ncap = t->cap == 0U ? 16U : (t->cap * 2U);
        struct tar_link_entry *ni = (struct tar_link_entry *)realloc(t->items, ncap * sizeof(*ni));

        if (ni == NULL) {
            return false;
        }
        t->items = ni;
        t->cap = ncap;
    }
    char *dup = strdup(path);

    if (dup == NULL) {
        return false;
    }
    t->items[t->count++] = (struct tar_link_entry){.dev = dev, .ino = ino, .path = dup};
    return true;
}

static bool tar_block_is_zero(const uint8_t *blk)
{
    for (size_t i = 0U; i < TAR_BLOCK; ++i) {
        if (blk[i] != 0U) {
            return false;
        }
    }
    return true;
}

static bool tar_parse_octal(const uint8_t *field, size_t len, uint64_t *out)
{
    if (len > 0U && (field[0] & 0x80U) != 0U) {
        /* GNU base-256 positive integer encoding only; reject negative sign bit (0x40). */
        if ((field[0] & 0x40U) != 0U) {
            return false;
        }
        uint64_t v = (uint64_t)(field[0] & 0x3fU);

        for (size_t i = 1U; i < len; ++i) {
            if (v > (UINT64_MAX >> 8)) {
                return false;
            }
            v = (v << 8) | (uint64_t)field[i];
        }
        *out = v;
        return true;
    }
    size_t i = 0U;

    while (i < len && (field[i] == ' ' || field[i] == '\0')) {
        ++i;
    }
    uint64_t v = 0U;
    bool any = false;

    while (i < len && field[i] >= '0' && field[i] <= '7') {
        if (v > (UINT64_MAX >> 3)) {
            return false;
        }
        v = (v << 3) | (uint64_t)(field[i] - '0');
        any = true;
        ++i;
    }
    while (i < len && (field[i] == ' ' || field[i] == '\0')) {
        ++i;
    }
    if (i < len) {
        return false;
    }
    *out = any ? v : 0U;
    return true;
}

static bool tar_verify_checksum(const uint8_t *blk)
{
    const uint8_t *field = blk + 148U;
    size_t i = 0U;
    uint64_t stored = 0U;
    bool any = false;

    /* Checksum must be non-empty ASCII octal (reject blank/NUL or base-256 checksums). */
    while (i < 8U && (field[i] == ' ' || field[i] == '\0')) {
        ++i;
    }
    while (i < 8U && field[i] >= '0' && field[i] <= '7') {
        stored = (stored << 3) | (uint64_t)(field[i] - '0');
        any = true;
        ++i;
    }
    while (i < 8U && (field[i] == ' ' || field[i] == '\0')) {
        ++i;
    }
    if (!any || i < 8U) {
        return false;
    }
    uint64_t usum = 0U;
    int64_t ssum = 0;

    for (size_t j = 0U; j < TAR_BLOCK; ++j) {
        uint8_t b = (j >= 148U && j < 156U) ? (uint8_t)' ' : blk[j];

        usum += (uint64_t)b;
        ssum += (int64_t)(int8_t)b;
    }
    return stored == usum || (ssum >= 0 && stored == (uint64_t)ssum);
}

static void tar_write_octal(uint8_t *dst, size_t width, uint64_t val)
{
    size_t digits = width - 1U;

    dst[digits] = '\0';
    for (size_t i = digits; i > 0U; --i) {
        dst[i - 1U] = (uint8_t)('0' + (val & 7U));
        val >>= 3;
    }
}

static void tar_finalize_checksum(uint8_t *blk)
{
    memset(blk + 148U, ' ', 8U);
    uint64_t sum = 0U;

    for (size_t i = 0U; i < TAR_BLOCK; ++i) {
        sum += (uint64_t)blk[i];
    }
    tar_write_octal(blk + 148U, 7U, sum);
    blk[155U] = ' ';
}

static bool tar_append_pax_record(struct tu_buf *pax, const char *key, const char *val)
{
    size_t klen = strlen(key);
    size_t vlen = strlen(val);
    /* "<len> <key>=<val>\n" */
    size_t base = 1U + klen + 1U + vlen + 1U;
    size_t digits = 1U;
    size_t total = base + digits;

    for (;;) {
        size_t d = 1U;
        size_t tmp = total;

        while (tmp >= 10U) {
            tmp /= 10U;
            ++d;
        }
        if (d == digits) {
            break;
        }
        digits = d;
        total = base + digits;
    }
    char num[32];
    int n = snprintf(num, sizeof(num), "%zu ", total);

    if (n <= 0 || (size_t)n >= sizeof(num)) {
        return false;
    }
    return tu_buf_append(pax, num, (size_t)n)
        && tu_buf_append(pax, key, klen)
        && tu_buf_putc(pax, '=')
        && tu_buf_append(pax, val, vlen)
        && tu_buf_putc(pax, '\n');
}

static bool tar_split_ustar_path(const char *path, size_t *prefix_len_out, const char **name_out)
{
    size_t len = strlen(path);

    if (len <= 100U) {
        *prefix_len_out = 0U;
        *name_out = path;
        return true;
    }
    if (len > 255U) {
        return false;
    }
    /* Find a '/' split point so prefix <= 155 and 1 <= name <= 100. */
    size_t min_split = len > 100U ? (len - 101U) : 0U;
    size_t max_split = len - 2U;

    if (max_split > 155U) {
        max_split = 155U;
    }
    for (size_t s = max_split + 1U; s > min_split; --s) {
        size_t pos = s - 1U;

        if (path[pos] == '/' && pos > 0U && pos <= 155U && (len - pos - 1U) <= 100U) {
            *prefix_len_out = pos;
            *name_out = path + pos + 1U;
            return true;
        }
    }
    return false;
}

static bool tar_emit_header(
    struct tu_buf *out,
    const char *arc_path,
    uint8_t typeflag,
    uint32_t mode,
    uint32_t uid,
    uint32_t gid,
    uint64_t size,
    uint64_t mtime,
    const char *linkname
)
{
    size_t pref_len = 0U;
    const char *short_name = NULL;
    bool need_pax = !tar_split_ustar_path(arc_path, &pref_len, &short_name);
    bool need_pax_link = (linkname != NULL && strlen(linkname) > 100U);
    bool need_pax_size = (size > UINT64_C(077777777777));

    if (need_pax || need_pax_link || need_pax_size) {
        struct tu_buf pax = {0};

        if (need_pax && !tar_append_pax_record(&pax, "path", arc_path)) {
            tu_buf_free(&pax);
            return false;
        }
        if (need_pax_link && !tar_append_pax_record(&pax, "linkpath", linkname)) {
            tu_buf_free(&pax);
            return false;
        }
        if (need_pax_size) {
            char sbuf[32];

            (void)snprintf(sbuf, sizeof(sbuf), "%llu", (unsigned long long)size);
            if (!tar_append_pax_record(&pax, "size", sbuf)) {
                tu_buf_free(&pax);
                return false;
            }
        }
        uint8_t *phdr = (uint8_t *)calloc(1U, TAR_BLOCK);

        if (phdr == NULL) {
            tu_buf_free(&pax);
            return false;
        }
        (void)snprintf((char *)phdr, 100U, "PaxHeader/%.89s", arc_path);
        tar_write_octal(phdr + 100U, 8U, 0644U);
        tar_write_octal(phdr + 108U, 8U, 0U);
        tar_write_octal(phdr + 116U, 8U, 0U);
        tar_write_octal(phdr + 124U, 12U, pax.len);
        tar_write_octal(phdr + 136U, 12U, mtime);
        phdr[156U] = 'x';
        memcpy(phdr + 257U, "ustar", 6U);
        memcpy(phdr + 263U, "00", 2U);
        tar_finalize_checksum(phdr);
        bool pok = tu_buf_append(out, phdr, TAR_BLOCK)
            && tu_buf_append(out, pax.data, pax.len);
        size_t pad = (TAR_BLOCK - (pax.len % TAR_BLOCK)) % TAR_BLOCK;

        if (pok && pad > 0U) {
            memset(phdr, 0, pad);
            pok = tu_buf_append(out, phdr, pad);
        }
        free(phdr);
        tu_buf_free(&pax);
        if (!pok) {
            return false;
        }
    }

    uint8_t *hdr = (uint8_t *)calloc(1U, TAR_BLOCK);

    if (hdr == NULL) {
        return false;
    }
    if (!need_pax) {
        size_t nlen = strlen(short_name);

        if (nlen > 100U) nlen = 100U;
        memcpy(hdr, short_name, nlen);
        if (pref_len > 0U) {
            memcpy(hdr + 345U, arc_path, pref_len);
        }
    } else {
        size_t alen = strlen(arc_path);

        if (alen > 100U) alen = 100U;
        memcpy(hdr, arc_path, alen);
    }
    tar_write_octal(hdr + 100U, 8U, mode & 07777U);
    tar_write_octal(hdr + 108U, 8U, uid & 07777777U);
    tar_write_octal(hdr + 116U, 8U, gid & 07777777U);
    tar_write_octal(hdr + 124U, 12U, need_pax_size ? 0U : size);
    tar_write_octal(hdr + 136U, 12U, mtime);
    hdr[156U] = typeflag;
    if (linkname != NULL) {
        size_t llen = strlen(linkname);

        if (llen > 100U) llen = 100U;
        memcpy(hdr + 157U, linkname, llen);
    }
    memcpy(hdr + 257U, "ustar", 6U);
    memcpy(hdr + 263U, "00", 2U);
    tar_finalize_checksum(hdr);
    bool ok = tu_buf_append(out, hdr, TAR_BLOCK);

    free(hdr);
    return ok;
}

static char *tar_clean_create_name(const char *raw, bool is_dir)
{
    while (raw[0] == '/') {
        ++raw;
    }
    while (raw[0] == '.' && raw[1] == '/') {
        raw += 2;
        while (raw[0] == '/') {
            ++raw;
        }
    }
    size_t len = strlen(raw);

    while (len > 0U && raw[len - 1U] == '/') {
        --len;
    }
    if (len == 0U || (len == 1U && raw[0] == '.')) {
        return NULL;
    }
    char *out = (char *)malloc(len + (is_dir ? 2U : 1U));

    if (out == NULL) {
        return NULL;
    }
    size_t w = 0U;

    for (size_t i = 0U; i < len; ++i) {
        if (raw[i] == '/' && w > 0U && out[w - 1U] == '/') {
            continue;
        }
        out[w++] = raw[i];
    }
    if (is_dir && w > 0U && out[w - 1U] != '/') {
        out[w++] = '/';
    }
    out[w] = '\0';
    return out;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;

    return strcmp(*sa, *sb);
}

static bool tar_add_path(
    const struct tar_opts *opts,
    struct tu_buf *out,
    struct tar_link_table *links,
    const char *fs_path,
    int depth
)
{
    if (depth > TAR_MAX_DEPTH) {
        (void)fprintf(stderr, "tar: %s: directory nesting too deep\n", fs_path);
        return false;
    }
    struct stat st;
    int sr = opts->deref ? stat(fs_path, &st) : lstat(fs_path, &st);

    if (sr != 0) {
        (void)fprintf(stderr, "tar: %s: %s\n", fs_path, strerror(errno));
        return false;
    }
    bool is_dir = S_ISDIR(st.st_mode);
    char *arc_name = tar_clean_create_name(fs_path, is_dir);
    uint64_t mtime = st.st_mtime >= 0 ? (uint64_t)st.st_mtime : 0U;

    if (is_dir) {
        if (arc_name != NULL) {
            if (!tar_emit_header(
                out, arc_name, '5', (uint32_t)st.st_mode,
                (uint32_t)st.st_uid, (uint32_t)st.st_gid, 0U, mtime, NULL
            )) {
                free(arc_name);
                return false;
            }
            if (opts->verbose) {
                (void)fprintf(stderr, "%s\n", arc_name);
            }
            free(arc_name);
        }
        DIR *dir = opendir(fs_path);

        if (dir == NULL) {
            (void)fprintf(stderr, "tar: %s: %s\n", fs_path, strerror(errno));
            return false;
        }
        char **names = NULL;
        size_t ncnt = 0U, ncap = 0U;
        struct dirent *de;

        while ((de = readdir(dir)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                continue;
            }
            if (ncnt >= ncap) {
                size_t nn = ncap == 0U ? 16U : (ncap * 2U);
                char **na = (char **)realloc(names, nn * sizeof(*na));

                if (na == NULL) {
                    (void)closedir(dir);
                    for (size_t i = 0U; i < ncnt; ++i) free(names[i]);
                    free(names);
                    return false;
                }
                names = na;
                ncap = nn;
            }
            names[ncnt] = strdup(de->d_name);
            if (names[ncnt] == NULL) {
                (void)closedir(dir);
                for (size_t i = 0U; i < ncnt; ++i) free(names[i]);
                free(names);
                return false;
            }
            ++ncnt;
        }
        (void)closedir(dir);
        if (ncnt > 1U) {
            qsort(names, ncnt, sizeof(*names), cmp_str_ptr);
        }
        size_t flen = strlen(fs_path);
        bool ok = true;

        for (size_t i = 0U; i < ncnt && ok; ++i) {
            size_t clen = strlen(names[i]);
            bool sep = flen > 0U && fs_path[flen - 1U] != '/';
            char *child = (char *)malloc(flen + (sep ? 1U : 0U) + clen + 1U);

            if (child == NULL) {
                ok = false;
                break;
            }
            memcpy(child, fs_path, flen);
            size_t pos = flen;

            if (sep) child[pos++] = '/';
            memcpy(child + pos, names[i], clen + 1U);
            ok = tar_add_path(opts, out, links, child, depth + 1);
            free(child);
        }
        for (size_t i = 0U; i < ncnt; ++i) {
            free(names[i]);
        }
        free(names);
        return ok;
    }

    if (arc_name == NULL) {
        return true;
    }
    if (S_ISLNK(st.st_mode)) {
        size_t cap = 256U;
        char *lbuf = NULL;
        ssize_t llen = -1;

        for (;;) {
            lbuf = (char *)malloc(cap);
            if (lbuf == NULL) {
                free(arc_name);
                return false;
            }
            llen = readlink(fs_path, lbuf, cap - 1U);
            if (llen < 0) {
                (void)fprintf(stderr, "tar: %s: %s\n", fs_path, strerror(errno));
                free(lbuf);
                free(arc_name);
                return false;
            }
            if ((size_t)llen < cap - 1U || cap >= 4096U) {
                lbuf[llen] = '\0';
                break;
            }
            free(lbuf);
            cap *= 2U;
        }
        bool ok = tar_emit_header(
            out, arc_name, '2', (uint32_t)st.st_mode,
            (uint32_t)st.st_uid, (uint32_t)st.st_gid, 0U, mtime, lbuf
        );

        if (ok && opts->verbose) {
            (void)fprintf(stderr, "%s\n", arc_name);
        }
        free(lbuf);
        free(arc_name);
        return ok;
    }

    if (!S_ISREG(st.st_mode)) {
        free(arc_name);
        return true;
    }

    if (st.st_nlink > 1U) {
        const char *prev = tar_links_find(links, st.st_dev, st.st_ino);

        if (prev != NULL) {
            bool ok = tar_emit_header(
                out, arc_name, '1', (uint32_t)st.st_mode,
                (uint32_t)st.st_uid, (uint32_t)st.st_gid, 0U, mtime, prev
            );

            if (ok && opts->verbose) {
                (void)fprintf(stderr, "%s\n", arc_name);
            }
            free(arc_name);
            return ok;
        }
        if (!tar_links_add(links, st.st_dev, st.st_ino, arc_name)) {
            free(arc_name);
            return false;
        }
    }

    size_t fsz = 0U;
    uint8_t *fdata = tu_read_file(fs_path, &fsz);

    if (fdata == NULL) {
        (void)fprintf(stderr, "tar: %s: %s\n", fs_path, strerror(errno));
        free(arc_name);
        return false;
    }
    bool ok = tar_emit_header(
        out, arc_name, '0', (uint32_t)st.st_mode,
        (uint32_t)st.st_uid, (uint32_t)st.st_gid, (uint64_t)fsz, mtime, NULL
    ) && tu_buf_append(out, fdata, fsz);
    size_t pad = (TAR_BLOCK - (fsz % TAR_BLOCK)) % TAR_BLOCK;

    if (ok && pad > 0U) {
        uint8_t *zeros = (uint8_t *)calloc(1U, pad);

        if (zeros == NULL) {
            ok = false;
        } else {
            ok = tu_buf_append(out, zeros, pad);
            free(zeros);
        }
    }
    if (ok && opts->verbose) {
        (void)fprintf(stderr, "%s\n", arc_name);
    }
    free(fdata);
    free(arc_name);
    return ok;
}

static int tar_do_create(const struct tar_opts *opts)
{
    if (opts->member_count <= 0) {
        (void)fprintf(stderr, "tar: refusing to create an empty archive\n");
        return 2;
    }
    int saved_cwd = -1;

    if (opts->chdir_path != NULL) {
        saved_cwd = open(".", O_RDONLY);
        if (saved_cwd < 0 || chdir(opts->chdir_path) != 0) {
            (void)fprintf(stderr, "tar: %s: %s\n", opts->chdir_path, strerror(errno));
            if (saved_cwd >= 0) (void)close(saved_cwd);
            return 1;
        }
    }
    struct tu_buf raw = {0};
    struct tar_link_table links = {0};
    bool ok = true;

    for (int i = 0; i < opts->member_count && ok; ++i) {
        ok = tar_add_path(opts, &raw, &links, opts->members[i], 0);
    }
    tar_links_free(&links);
    if (saved_cwd >= 0) {
        (void)fchdir(saved_cwd);
        (void)close(saved_cwd);
    }
    if (!ok) {
        tu_buf_free(&raw);
        return 1;
    }
    /* Append two 512-byte zero blocks. */
    uint8_t *eof_pad = (uint8_t *)calloc(2U, TAR_BLOCK);

    if (eof_pad == NULL || !tu_buf_append(&raw, eof_pad, 2U * TAR_BLOCK)) {
        free(eof_pad);
        tu_buf_free(&raw);
        return 1;
    }
    free(eof_pad);

    struct tu_buf final_buf = {0};
    const uint8_t *out_ptr = raw.data;
    size_t out_len = raw.len;

    if (opts->gzip) {
        if (!tu_gzip_compress(raw.data, raw.len, 6, NULL, 0U, &final_buf)) {
            tu_buf_free(&raw);
            tu_buf_free(&final_buf);
            (void)fprintf(stderr, "tar: gzip compression failed\n");
            return 1;
        }
        out_ptr = final_buf.data;
        out_len = final_buf.len;
    }
    bool wrote;

    if (opts->archive == NULL || strcmp(opts->archive, "-") == 0) {
        wrote = tu_write_fd(STDOUT_FILENO, out_ptr, out_len);
    } else {
        wrote = tu_write_file_atomic(opts->archive, out_ptr, out_len, 0644U);
    }
    if (!wrote) {
        (void)fprintf(
            stderr, "tar: %s: %s\n",
            opts->archive != NULL ? opts->archive : "-",
            strerror(errno)
        );
    }
    tu_buf_free(&final_buf);
    tu_buf_free(&raw);
    return wrote ? 0 : 1;
}

static bool tar_parse_pax_records(const uint8_t *data, size_t len, struct tar_pax_meta *meta)
{
    size_t pos = 0U;

    while (pos < len) {
        size_t sp = pos;

        while (sp < len && data[sp] >= '0' && data[sp] <= '9') {
            ++sp;
        }
        if (sp == pos || sp >= len || data[sp] != ' ') {
            return false;
        }
        size_t rec_len = 0U;

        for (size_t i = pos; i < sp; ++i) {
            if (rec_len > (SIZE_MAX - 9U) / 10U) {
                return false;
            }
            rec_len = rec_len * 10U + (size_t)(data[i] - '0');
        }
        if (rec_len < (sp - pos) + 3U || rec_len > len - pos || data[pos + rec_len - 1U] != '\n') {
            return false;
        }
        size_t kv_start = sp + 1U;
        size_t kv_end = pos + rec_len - 1U;
        const uint8_t *eq = (const uint8_t *)memchr(data + kv_start, '=', kv_end - kv_start);

        if (eq != NULL) {
            size_t klen = (size_t)(eq - (data + kv_start));
            const char *val = (const char *)(eq + 1U);
            size_t vlen = (size_t)((data + kv_end) - (eq + 1U));

            if (klen == 4U && memcmp(data + kv_start, "path", 4U) == 0) {
                char *cp = (char *)malloc(vlen + 1U);

                if (cp == NULL) return false;
                memcpy(cp, val, vlen);
                cp[vlen] = '\0';
                free(meta->path);
                meta->path = cp;
            } else if (klen == 8U && memcmp(data + kv_start, "linkpath", 8U) == 0) {
                char *cp = (char *)malloc(vlen + 1U);

                if (cp == NULL) return false;
                memcpy(cp, val, vlen);
                cp[vlen] = '\0';
                free(meta->linkpath);
                meta->linkpath = cp;
            } else if (klen == 4U && memcmp(data + kv_start, "size", 4U) == 0) {
                uint64_t sv = 0U;
                bool ok = vlen > 0U;

                for (size_t i = 0U; i < vlen && ok; ++i) {
                    if (val[i] < '0' || val[i] > '9' || sv > (UINT64_MAX - 9U) / 10U) {
                        ok = false;
                        break;
                    }
                    sv = sv * 10U + (uint64_t)(val[i] - '0');
                }
                if (ok) {
                    meta->size = sv;
                    meta->has_size = true;
                }
            }
        }
        pos += rec_len;
    }
    return true;
}

static char *tar_extract_ustar_name(const uint8_t *hdr)
{
    size_t nlen = 0U;

    while (nlen < 100U && hdr[nlen] != '\0') {
        ++nlen;
    }
    size_t plen = 0U;

    if (memcmp(hdr + 257U, "ustar", 5U) == 0) {
        while (plen < 155U && hdr[345U + plen] != '\0') {
            ++plen;
        }
    }
    char *out = (char *)malloc(plen + (plen > 0U ? 1U : 0U) + nlen + 1U);

    if (out == NULL) {
        return NULL;
    }
    size_t pos = 0U;

    if (plen > 0U) {
        memcpy(out, hdr + 345U, plen);
        pos = plen;
        if (out[pos - 1U] != '/') {
            out[pos++] = '/';
        }
    }
    memcpy(out + pos, hdr, nlen);
    out[pos + nlen] = '\0';
    return out;
}

static char *tar_sanitize_extract_path(
    const char *raw,
    size_t strip_components,
    bool *skipped_out,
    bool *unsafe_out
)
{
    *skipped_out = false;
    *unsafe_out = false;
    if (raw == NULL) {
        *unsafe_out = true;
        return NULL;
    }
    /* Strip leading '/' and './'. */
    while (*raw == '/') {
        ++raw;
    }
    size_t rlen = strlen(raw);
    char *out = (char *)malloc(rlen + 1U);

    if (out == NULL) {
        return NULL;
    }
    size_t w = 0U;
    size_t comp_idx = 0U;
    const char *p = raw;

    while (*p != '\0') {
        while (*p == '/') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;

        while (*p != '\0' && *p != '/') {
            ++p;
        }
        size_t clen = (size_t)(p - start);

        if (clen == 1U && start[0] == '.') {
            continue;
        }
        if (clen == 2U && start[0] == '.' && start[1] == '.') {
            free(out);
            *unsafe_out = true;
            return NULL;
        }
        if (comp_idx < strip_components) {
            ++comp_idx;
            continue;
        }
        if (w > 0U) {
            out[w++] = '/';
        }
        memcpy(out + w, start, clen);
        w += clen;
        ++comp_idx;
    }
    out[w] = '\0';
    if (w == 0U) {
        free(out);
        *skipped_out = true;
        return NULL;
    }
    return out;
}

static bool tar_member_selected(const struct tar_opts *opts, const char *name)
{
    if (opts->member_count <= 0) {
        return true;
    }
    for (int i = 0; i < opts->member_count; ++i) {
        const char *pat = opts->members[i];

        while (pat[0] == '/') ++pat;
        while (pat[0] == '.' && pat[1] == '/') pat += 2;
        size_t plen = strlen(pat);

        while (plen > 0U && pat[plen - 1U] == '/') --plen;
        if (plen == 0U) {
            return true;
        }
        if (strncmp(name, pat, plen) == 0 && (name[plen] == '\0' || name[plen] == '/')) {
            return true;
        }
    }
    return false;
}

static bool tar_mkdir_parents(const char *path)
{
    char *copy = strdup(path);

    if (copy == NULL) {
        return false;
    }
    for (char *p = copy + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            struct stat st;

            if (lstat(copy, &st) == 0) {
                if (!S_ISDIR(st.st_mode)) {
                    free(copy);
                    errno = ENOTDIR;
                    return false;
                }
            } else if (mkdir(copy, 0755) != 0 && errno != EEXIST) {
                free(copy);
                return false;
            }
            *p = '/';
        }
    }
    free(copy);
    return true;
}

static bool tar_hardlink_target_is_safe(const char *path)
{
    char *copy = strdup(path);

    if (copy == NULL) {
        return false;
    }
    /* Every parent component of the hardlink target must be a real directory (not a symlink). */
    for (char *p = copy + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            struct stat pst;

            if (lstat(copy, &pst) != 0 || !S_ISDIR(pst.st_mode)) {
                free(copy);
                errno = EPERM;
                return false;
            }
            *p = '/';
        }
    }
    struct stat tst;
    bool ok = (lstat(copy, &tst) == 0 && !S_ISLNK(tst.st_mode) && !S_ISDIR(tst.st_mode));

    free(copy);
    if (!ok) {
        errno = EPERM;
    }
    return ok;
}

struct tar_dir_meta {
    char *path;
    mode_t mode;
    uint64_t mtime;
};

struct tar_dir_meta_list {
    struct tar_dir_meta *items;
    size_t count;
    size_t cap;
};

static void tar_dir_meta_apply_and_free(struct tar_dir_meta_list *list)
{
    /* Apply in reverse order so nested children are finalized before parent directories become read-only. */
    for (size_t i = list->count; i > 0U; --i) {
        struct tar_dir_meta *d = &list->items[i - 1U];
        struct stat st;

        if (lstat(d->path, &st) == 0 && S_ISDIR(st.st_mode)) {
            struct timespec ts[2];

            ts[0].tv_sec = (time_t)d->mtime;
            ts[0].tv_nsec = 0;
            ts[1] = ts[0];
            (void)utimensat(AT_FDCWD, d->path, ts, 0);
            (void)chmod(d->path, d->mode);
        }
        free(d->path);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0U;
    list->cap = 0U;
}

static bool tar_dir_meta_push(
    struct tar_dir_meta_list *list,
    const char *path,
    mode_t mode,
    uint64_t mtime
)
{
    if (list->count >= list->cap) {
        size_t ncap = list->cap == 0U ? 8U : (list->cap * 2U);
        struct tar_dir_meta *ni = (struct tar_dir_meta *)realloc(list->items, ncap * sizeof(*ni));

        if (ni == NULL) {
            return false;
        }
        list->items = ni;
        list->cap = ncap;
    }
    char *dup = strdup(path);

    if (dup == NULL) {
        return false;
    }
    list->items[list->count++] = (struct tar_dir_meta){
        .path = dup,
        .mode = mode,
        .mtime = mtime,
    };
    return true;
}

static void tar_format_mode(uint8_t typeflag, uint32_t mode, char out[11])
{
    out[0] = (typeflag == '5') ? 'd'
        : (typeflag == '2') ? 'l'
        : (typeflag == '1') ? 'h'
        : '-';
    static const uint32_t bits[9] = {0400, 0200, 0100, 0040, 0020, 0010, 0004, 0002, 0001};
    static const char chs[9] = {'r', 'w', 'x', 'r', 'w', 'x', 'r', 'w', 'x'};

    for (size_t i = 0U; i < 9U; ++i) {
        out[i + 1U] = (mode & bits[i]) != 0U ? chs[i] : '-';
    }
    out[10] = '\0';
}

static int tar_do_read(const struct tar_opts *opts)
{
    size_t raw_len = 0U;
    uint8_t *raw = (opts->archive == NULL || strcmp(opts->archive, "-") == 0)
        ? tu_read_fd(STDIN_FILENO, &raw_len)
        : tu_read_file(opts->archive, &raw_len);

    if (raw == NULL) {
        (void)fprintf(
            stderr, "tar: %s: %s\n",
            opts->archive != NULL ? opts->archive : "-",
            strerror(errno)
        );
        return 1;
    }

    struct tu_buf gunzip_buf = {0};
    const uint8_t *buf = raw;
    size_t len = raw_len;
    bool is_gz = opts->gzip || (raw_len >= 2U && raw[0] == 0x1fU && raw[1] == 0x8bU);

    if (is_gz) {
        char err[96];

        if (!tu_gzip_decompress(raw, raw_len, &gunzip_buf, TAR_MAX_DECOMPRESS, err, sizeof(err))) {
            (void)fprintf(stderr, "tar: gzip decompression failed: %s\n", err);
            free(raw);
            tu_buf_free(&gunzip_buf);
            return 1;
        }
        buf = gunzip_buf.data;
        len = gunzip_buf.len;
    }

    int saved_cwd = -1;

    if (opts->mode == TAR_MODE_EXTRACT && opts->chdir_path != NULL) {
        saved_cwd = open(".", O_RDONLY);
        if (saved_cwd < 0 || chdir(opts->chdir_path) != 0) {
            (void)fprintf(stderr, "tar: %s: %s\n", opts->chdir_path, strerror(errno));
            if (saved_cwd >= 0) (void)close(saved_cwd);
            free(raw);
            tu_buf_free(&gunzip_buf);
            return 1;
        }
    }

    mode_t saved_umask = 0;

    if (opts->mode == TAR_MODE_EXTRACT) {
        saved_umask = umask(0);
        (void)umask(saved_umask);
    }

    struct tar_pax_meta gmeta = {0};
    struct tar_pax_meta xmeta = {0};
    struct tar_dir_meta_list deferred_dirs = {0};
    bool saw_eof = false;
    size_t pos = 0U;
    int rc = 0;

    while (pos + TAR_BLOCK <= len) {
        const uint8_t *hdr = buf + pos;

        if (tar_block_is_zero(hdr)) {
            saw_eof = true;
            break;
        }
        if (!tar_verify_checksum(hdr)) {
            (void)fprintf(stderr, "tar: invalid header checksum at offset %zu\n", pos);
            rc = 1;
            break;
        }
        uint64_t mode = 0U, uid = 0U, gid = 0U, size = 0U, mtime = 0U;

        if (!tar_parse_octal(hdr + 100U, 8U, &mode)
            || !tar_parse_octal(hdr + 108U, 8U, &uid)
            || !tar_parse_octal(hdr + 116U, 8U, &gid)
            || !tar_parse_octal(hdr + 124U, 12U, &size)
            || !tar_parse_octal(hdr + 136U, 12U, &mtime)) {
            (void)fprintf(stderr, "tar: malformed octal header at offset %zu\n", pos);
            rc = 1;
            break;
        }
        uint8_t tf = hdr[156U];

        if (tf == '\0') {
            tf = '0';
        }
        if (xmeta.has_size && tf != 'x' && tf != 'g' && tf != 'L' && tf != 'K') {
            size = xmeta.size;
        } else if (gmeta.has_size && tf != 'x' && tf != 'g' && tf != 'L' && tf != 'K') {
            size = gmeta.size;
        }
        pos += TAR_BLOCK;
        if (size > len - pos || size > (uint64_t)(SIZE_MAX - TAR_BLOCK)) {
            (void)fprintf(stderr, "tar: truncated archive payload\n");
            rc = 1;
            break;
        }
        const uint8_t *payload = buf + pos;
        size_t padded = (size_t)(((size + TAR_BLOCK - 1U) / TAR_BLOCK) * TAR_BLOCK);

        if (padded > len - pos) {
            (void)fprintf(stderr, "tar: truncated archive block padding\n");
            rc = 1;
            break;
        }
        pos += padded;

        if (tf == 'x') {
            tar_pax_clear(&xmeta);
            if (!tar_parse_pax_records(payload, (size_t)size, &xmeta)) {
                (void)fprintf(stderr, "tar: malformed PAX extended header\n");
                rc = 1;
                break;
            }
            continue;
        }
        if (tf == 'g') {
            if (!tar_parse_pax_records(payload, (size_t)size, &gmeta)) {
                (void)fprintf(stderr, "tar: malformed PAX global header\n");
                rc = 1;
                break;
            }
            continue;
        }
        if (tf == 'L' || tf == 'K') {
            size_t slen = (size_t)size;

            while (slen > 0U && payload[slen - 1U] == '\0') {
                --slen;
            }
            char *cp = (char *)malloc(slen + 1U);

            if (cp == NULL) {
                rc = 1;
                break;
            }
            memcpy(cp, payload, slen);
            cp[slen] = '\0';
            if (tf == 'L') {
                free(xmeta.path);
                xmeta.path = cp;
            } else {
                free(xmeta.linkpath);
                xmeta.linkpath = cp;
            }
            continue;
        }

        char *raw_name = xmeta.path != NULL
            ? strdup(xmeta.path)
            : (gmeta.path != NULL ? strdup(gmeta.path) : tar_extract_ustar_name(hdr));
        char *raw_link = NULL;

        if (xmeta.linkpath != NULL) {
            raw_link = strdup(xmeta.linkpath);
        } else if (gmeta.linkpath != NULL) {
            raw_link = strdup(gmeta.linkpath);
        } else {
            size_t llen = 0U;

            while (llen < 100U && hdr[157U + llen] != '\0') ++llen;
            raw_link = (char *)malloc(llen + 1U);
            if (raw_link != NULL) {
                memcpy(raw_link, hdr + 157U, llen);
                raw_link[llen] = '\0';
            }
        }
        tar_pax_clear(&xmeta);
        if (raw_name == NULL || raw_link == NULL) {
            free(raw_name);
            free(raw_link);
            rc = 1;
            break;
        }

        if (opts->mode == TAR_MODE_LIST) {
            if (tar_member_selected(opts, raw_name)) {
                if (opts->verbose) {
                    char mstr[11];

                    tar_format_mode(tf, (uint32_t)mode, mstr);
                    (void)printf(
                        "%s %llu/%llu %8llu %s",
                        mstr,
                        (unsigned long long)uid,
                        (unsigned long long)gid,
                        (unsigned long long)size,
                        raw_name
                    );
                    if (tf == '2') {
                        (void)printf(" -> %s", raw_link);
                    } else if (tf == '1') {
                        (void)printf(" link to %s", raw_link);
                    }
                    (void)putchar('\n');
                } else {
                    (void)printf("%s\n", raw_name);
                }
            }
            free(raw_name);
            free(raw_link);
            continue;
        }

        /* Extract mode */
        if (!tar_member_selected(opts, raw_name)) {
            free(raw_name);
            free(raw_link);
            continue;
        }
        bool skipped = false;
        bool unsafe = false;
        char *dest = tar_sanitize_extract_path(
            raw_name, opts->strip_components, &skipped, &unsafe
        );

        if (unsafe) {
            (void)fprintf(stderr, "tar: refusing unsafe path '%s'\n", raw_name);
            free(raw_name);
            free(raw_link);
            rc = 1;
            break;
        }
        if (skipped || dest == NULL) {
            free(dest);
            free(raw_name);
            free(raw_link);
            continue;
        }
        mode_t apply_mode = (mode_t)(mode & 0777U);

        if (!opts->preserve_perm) {
            apply_mode &= (mode_t)~saved_umask;
        }
        if (tf == '5') {
            if (!tar_mkdir_parents(dest)) {
                (void)fprintf(stderr, "tar: %s: %s\n", dest, strerror(errno));
                rc = 1;
            } else if (mkdir(dest, apply_mode | 0700U) != 0) {
                struct stat dst_st;

                if (errno != EEXIST || lstat(dest, &dst_st) != 0 || !S_ISDIR(dst_st.st_mode)) {
                    (void)fprintf(
                        stderr, "tar: %s: %s\n", dest,
                        strerror(errno == EEXIST ? ENOTDIR : errno)
                    );
                    rc = 1;
                } else if (!tar_dir_meta_push(&deferred_dirs, dest, apply_mode, mtime)) {
                    rc = 1;
                }
            } else if (!tar_dir_meta_push(&deferred_dirs, dest, apply_mode, mtime)) {
                rc = 1;
            }
        } else if (tf == '0') {
            if (!tar_mkdir_parents(dest)) {
                (void)fprintf(stderr, "tar: %s: %s\n", dest, strerror(errno));
                rc = 1;
            } else {
                int oflags = O_WRONLY | O_CREAT | O_NOFOLLOW
                    | (opts->keep_old ? O_EXCL : O_TRUNC);

                if (!opts->keep_old) {
                    (void)unlink(dest);
                }
                int fd = open(dest, oflags, apply_mode);

                if (fd < 0) {
                    if (!(opts->keep_old && errno == EEXIST)) {
                        (void)fprintf(stderr, "tar: %s: %s\n", dest, strerror(errno));
                        rc = 1;
                    }
                } else {
                    bool wok = tu_write_fd(fd, payload, (size_t)size);

                    if (wok) {
                        struct timespec ts[2];

                        (void)fchmod(fd, apply_mode);
                        ts[0].tv_sec = (time_t)mtime;
                        ts[0].tv_nsec = 0;
                        ts[1] = ts[0];
                        (void)futimens(fd, ts);
                    }
                    if (close(fd) != 0 || !wok) {
                        (void)unlink(dest);
                        (void)fprintf(stderr, "tar: %s: write failed\n", dest);
                        rc = 1;
                    }
                }
            }
        } else if (tf == '2') {
            if (!tar_mkdir_parents(dest)) {
                (void)fprintf(stderr, "tar: %s: %s\n", dest, strerror(errno));
                rc = 1;
            } else {
                if (!opts->keep_old) {
                    (void)unlink(dest);
                }
                if (symlink(raw_link, dest) != 0 && !(opts->keep_old && errno == EEXIST)) {
                    (void)fprintf(stderr, "tar: %s: %s\n", dest, strerror(errno));
                    rc = 1;
                }
            }
        } else if (tf == '1') {
            bool lskip = false, lunsafe = false;
            char *target = tar_sanitize_extract_path(
                raw_link, opts->strip_components, &lskip, &lunsafe
            );

            if (lunsafe || lskip || target == NULL || !tar_hardlink_target_is_safe(target)) {
                (void)fprintf(stderr, "tar: refusing unsafe hardlink '%s' -> '%s'\n", dest, raw_link);
                free(target);
                rc = 1;
            } else if (!tar_mkdir_parents(dest)) {
                (void)fprintf(stderr, "tar: %s: %s\n", dest, strerror(errno));
                free(target);
                rc = 1;
            } else {
                if (!opts->keep_old) {
                    (void)unlink(dest);
                }
                if (link(target, dest) != 0 && !(opts->keep_old && errno == EEXIST)) {
                    (void)fprintf(stderr, "tar: %s: %s\n", dest, strerror(errno));
                    rc = 1;
                }
                free(target);
            }
        }
        if (rc == 0 && opts->verbose) {
            (void)printf("%s\n", dest);
        }
        free(dest);
        free(raw_name);
        free(raw_link);
        if (rc != 0) {
            break;
        }
    }

    if (rc == 0 && !saw_eof && (len < TAR_BLOCK || pos < len)) {
        (void)fprintf(stderr, "tar: truncated or invalid archive\n");
        rc = 1;
    }
    tar_dir_meta_apply_and_free(&deferred_dirs);
    tar_pax_clear(&xmeta);
    tar_pax_clear(&gmeta);
    if (saved_cwd >= 0) {
        (void)fchdir(saved_cwd);
        (void)close(saved_cwd);
    }
    free(raw);
    tu_buf_free(&gunzip_buf);
    return rc;
}

static bool tar_parse_strip(const char *s, size_t *out)
{
    if (s == NULL || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);

    if (end == s || *end != '\0' || v > 1024UL) {
        return false;
    }
    *out = (size_t)v;
    return true;
}

static bool tar_apply_short_cluster(
    const char *cluster,
    bool is_bare_cluster,
    int argc,
    char **argv,
    int *idx,
    struct tar_opts *opts
)
{
    for (size_t k = 0U; cluster[k] != '\0'; ++k) {
        char c = cluster[k];

        if (c == 'c') {
            opts->mode = TAR_MODE_CREATE;
        } else if (c == 'x') {
            opts->mode = TAR_MODE_EXTRACT;
        } else if (c == 't') {
            opts->mode = TAR_MODE_LIST;
        } else if (c == 'z') {
            opts->gzip = true;
        } else if (c == 'v') {
            opts->verbose = true;
        } else if (c == 'p') {
            opts->preserve_perm = true;
        } else if (c == 'h') {
            opts->deref = true;
        } else if (c == 'k') {
            opts->keep_old = true;
        } else if (c == 'f' || c == 'C') {
            const char *val = NULL;

            if (!is_bare_cluster && cluster[k + 1U] != '\0') {
                val = &cluster[k + 1U];
                k = strlen(cluster) - 1U;
            } else {
                if (*idx + 1 >= argc) {
                    (void)fprintf(stderr, "tar: option '-%c' requires an argument\n", c);
                    return false;
                }
                val = argv[++(*idx)];
            }
            if (c == 'f') {
                opts->archive = val;
            } else {
                opts->chdir_path = val;
            }
        } else {
            (void)fprintf(stderr, "tar: invalid option -- '%c'\n", c);
            return false;
        }
    }
    return true;
}

int tu_cmd_tar(int argc, char **argv)
{
    struct tar_opts opts;

    memset(&opts, 0, sizeof(opts));
    if (argc < 2) {
        (void)fprintf(stderr, "usage: tar [-c|-x|-t] [-z] [-v] [-p] [-C dir] [-f archive] [files...]\n");
        return 2;
    }
    int i = 1;

    /* Classic BSD/tar bare option cluster in argv[1] (e.g. `tar czf out.tar.gz dir`). */
    if (argv[1][0] != '-' && argv[1][0] != '\0') {
        if (!tar_apply_short_cluster(argv[1], true, argc, argv, &i, &opts)) {
            return 2;
        }
        ++i;
    }
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--create") == 0) {
            opts.mode = TAR_MODE_CREATE;
        } else if (strcmp(argv[i], "--extract") == 0) {
            opts.mode = TAR_MODE_EXTRACT;
        } else if (strcmp(argv[i], "--list") == 0) {
            opts.mode = TAR_MODE_LIST;
        } else if (strcmp(argv[i], "--gzip") == 0) {
            opts.gzip = true;
        } else if (strcmp(argv[i], "--verbose") == 0) {
            opts.verbose = true;
        } else if (strcmp(argv[i], "--preserve-permissions") == 0) {
            opts.preserve_perm = true;
        } else if (strcmp(argv[i], "--dereference") == 0) {
            opts.deref = true;
        } else if (strcmp(argv[i], "--keep-old-files") == 0) {
            opts.keep_old = true;
        } else if (strncmp(argv[i], "--file=", 7U) == 0) {
            opts.archive = argv[i] + 7U;
        } else if (strncmp(argv[i], "--directory=", 12U) == 0) {
            opts.chdir_path = argv[i] + 12U;
        } else if (strncmp(argv[i], "--strip-components=", 19U) == 0) {
            if (!tar_parse_strip(argv[i] + 19U, &opts.strip_components)) {
                (void)fprintf(stderr, "tar: invalid --strip-components value\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--strip-components") == 0) {
            if (i + 1 >= argc || !tar_parse_strip(argv[i + 1], &opts.strip_components)) {
                (void)fprintf(stderr, "tar: invalid --strip-components value\n");
                return 2;
            }
            ++i;
        } else if (argv[i][1] != '-') {
            if (!tar_apply_short_cluster(argv[i] + 1, false, argc, argv, &i, &opts)) {
                return 2;
            }
        } else {
            (void)fprintf(stderr, "tar: unrecognized option '%s'\n", argv[i]);
            return 2;
        }
        ++i;
    }

    if (opts.mode == TAR_MODE_NONE) {
        (void)fprintf(stderr, "tar: must specify one of -c, -x, or -t\n");
        return 2;
    }
    opts.members = &argv[i];
    opts.member_count = argc - i;
    if (opts.mode == TAR_MODE_CREATE) {
        return tar_do_create(&opts);
    }
    return tar_do_read(&opts);
}
