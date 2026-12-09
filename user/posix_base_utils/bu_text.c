#include "user/posix_base_utils/bu_core.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *bu_open_in(const char *path, bool *need_close)
{
    if (path == NULL || strcmp(path, "-") == 0) {
        *need_close = false;
        return stdin;
    }
    *need_close = true;
    return fopen(path, "r");
}

static char *bu_strdup(const char *s, size_t len)
{
    char *p = (char *)malloc(len + 1U);
    if (p != NULL) {
        if (len > 0) memcpy(p, s, len);
        p[len] = '\0';
    }
    return p;
}

static void bu_strip_nl(char *s, size_t *len)
{
    if (*len > 0 && s[*len - 1U] == '\n') {
        s[--(*len)] = '\0';
    }
}

/* ==================== comm ==================== */

int bu_cmd_comm(int argc, char **argv)
{
    bool s1 = false, s2 = false, s3 = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == '1') s1 = true;
            else if (*p == '2') s2 = true;
            else if (*p == '3') s3 = true;
            else { (void)fprintf(stderr, "comm: unknown option -%c\n", *p); return 1; }
        }
        ++i;
    }
    if (argc - i != 2) {
        (void)fprintf(stderr, "comm: usage: comm [-123] file1 file2\n");
        return 1;
    }
    bool c1 = false, c2 = false;
    FILE *f1 = bu_open_in(argv[i], &c1);
    FILE *f2 = bu_open_in(argv[i + 1], &c2);
    if (f1 == NULL || f2 == NULL) {
        if (c1 && f1 != NULL) (void)fclose(f1);
        if (c2 && f2 != NULL) (void)fclose(f2);
        return 1;
    }
    char *b1 = NULL, *b2 = NULL;
    size_t cap1 = 0, cap2 = 0, l1 = 0, l2 = 0;
    int r1 = bu_read_line(f1, &b1, &cap1, &l1);
    int r2 = bu_read_line(f2, &b2, &cap2, &l2);
    if (r1 > 0) bu_strip_nl(b1, &l1);
    if (r2 > 0) bu_strip_nl(b2, &l2);

    while (r1 > 0 || r2 > 0) {
        int cmp;
        if (r1 > 0 && r2 > 0) cmp = strcmp(b1, b2);
        else cmp = (r1 > 0) ? -1 : 1;

        if (cmp < 0) {
            if (!s1) (void)printf("%s\n", b1);
            r1 = bu_read_line(f1, &b1, &cap1, &l1);
            if (r1 > 0) bu_strip_nl(b1, &l1);
        } else if (cmp > 0) {
            if (!s2) (void)printf("%s%s\n", s1 ? "" : "\t", b2);
            r2 = bu_read_line(f2, &b2, &cap2, &l2);
            if (r2 > 0) bu_strip_nl(b2, &l2);
        } else {
            if (!s3) (void)printf("%s%s%s\n", s1 ? "" : "\t", s2 ? "" : "\t", b1);
            r1 = bu_read_line(f1, &b1, &cap1, &l1);
            r2 = bu_read_line(f2, &b2, &cap2, &l2);
            if (r1 > 0) bu_strip_nl(b1, &l1);
            if (r2 > 0) bu_strip_nl(b2, &l2);
        }
    }
    free(b1);
    free(b2);
    if (c1) (void)fclose(f1);
    if (c2) (void)fclose(f2);
    (void)fflush(stdout);
    return 0;
}

/* ==================== join ==================== */

struct join_rec {
    char *raw;
    char **fields;
    size_t nfields;
};

static bool join_split_fields(const char *line, char sep, struct join_rec *rec)
{
    size_t cap = 8U;
    rec->raw = bu_strdup(line, strlen(line));
    rec->fields = (char **)malloc(cap * sizeof(char *));
    rec->nfields = 0;
    if (rec->raw == NULL || rec->fields == NULL) return false;
    char *p = rec->raw;
    if (sep == '\0') {
        while (*p == ' ' || *p == '\t') ++p;
        while (*p != '\0') {
            if (rec->nfields == cap) {
                cap *= 2U;
                char **nf = (char **)realloc(rec->fields, cap * sizeof(char *));
                if (nf == NULL) return false;
                rec->fields = nf;
            }
            rec->fields[rec->nfields++] = p;
            while (*p != '\0' && *p != ' ' && *p != '\t') ++p;
            if (*p != '\0') {
                *p++ = '\0';
                while (*p == ' ' || *p == '\t') ++p;
            }
        }
    } else {
        for (;;) {
            if (rec->nfields == cap) {
                cap *= 2U;
                char **nf = (char **)realloc(rec->fields, cap * sizeof(char *));
                if (nf == NULL) return false;
                rec->fields = nf;
            }
            rec->fields[rec->nfields++] = p;
            char *next = strchr(p, sep);
            if (next == NULL) break;
            *next = '\0';
            p = next + 1;
        }
    }
    return true;
}

static void join_free_all(struct join_rec *arr, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        free(arr[i].raw);
        free(arr[i].fields);
    }
    free(arr);
}

static bool join_read_all(FILE *fp, char sep, struct join_rec **out, size_t *n_out)
{
    struct join_rec *arr = NULL;
    size_t n = 0, cap = 0;
    char *lbuf = NULL;
    size_t lcap = 0, llen = 0;
    int r;

    *out = NULL;
    *n_out = 0;
    while ((r = bu_read_line(fp, &lbuf, &lcap, &llen)) > 0) {
        bu_strip_nl(lbuf, &llen);
        if (n == cap) {
            size_t nc = cap == 0 ? 16U : cap * 2U;
            struct join_rec *na = (struct join_rec *)realloc(arr, nc * sizeof(*na));
            if (na == NULL) {
                free(lbuf);
                join_free_all(arr, n);
                return false;
            }
            arr = na;
            cap = nc;
        }
        arr[n] = (struct join_rec){0};
        if (!join_split_fields(lbuf, sep, &arr[n])) {
            free(lbuf);
            free(arr[n].raw);
            free(arr[n].fields);
            join_free_all(arr, n);
            return false;
        }
        ++n;
    }
    free(lbuf);
    if (r < 0) {
        join_free_all(arr, n);
        return false;
    }
    *out = arr;
    *n_out = n;
    return true;
}

static const char *join_field(const struct join_rec *r, size_t idx, const char *empty)
{
    if (r == NULL || idx >= r->nfields || r->fields[idx][0] == '\0') {
        return empty != NULL ? empty : "";
    }
    return r->fields[idx];
}

static void join_emit(
    const struct join_rec *r1,
    const struct join_rec *r2,
    size_t k1,
    size_t k2,
    char osep,
    const char *empty,
    const char *olist
)
{
    if (olist != NULL) {
        const char *p = olist;
        bool first = true;
        while (*p != '\0') {
            while (*p == ' ' || *p == '\t' || *p == ',') ++p;
            if (*p == '\0') break;
            if (!first) (void)putchar(osep);
            first = false;
            if (*p == '0' && (p[1] == '\0' || p[1] == ',' || p[1] == ' ')) {
                const char *kv = r1 != NULL ? join_field(r1, k1, empty) : join_field(r2, k2, empty);
                (void)fputs(kv, stdout);
                ++p;
            } else {
                int fn = (*p == '1') ? 1 : 2;
                long fi = 1;
                if (p[0] != '\0' && p[1] == '.') {
                    char *end = NULL;
                    fi = strtol(p + 2, &end, 10);
                    p = end;
                } else {
                    while (*p != '\0' && *p != ',' && *p != ' ') ++p;
                }
                const struct join_rec *src = (fn == 1) ? r1 : r2;
                (void)fputs(join_field(src, fi > 0 ? (size_t)(fi - 1) : 0U, empty), stdout);
            }
        }
        (void)putchar('\n');
        return;
    }
    const char *key = r1 != NULL ? join_field(r1, k1, empty) : join_field(r2, k2, empty);
    (void)fputs(key, stdout);
    if (r1 != NULL) {
        for (size_t j = 0; j < r1->nfields; ++j) {
            if (j != k1) { (void)putchar(osep); (void)fputs(r1->fields[j], stdout); }
        }
    }
    if (r2 != NULL) {
        for (size_t j = 0; j < r2->nfields; ++j) {
            if (j != k2) { (void)putchar(osep); (void)fputs(r2->fields[j], stdout); }
        }
    }
    (void)putchar('\n');
}

int bu_cmd_join(int argc, char **argv)
{
    size_t k1 = 0, k2 = 0;
    bool unp1 = false, unp2 = false, only_unp = false;
    char sep = '\0';
    const char *empty = NULL;
    const char *olist = NULL;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        char opt = argv[i][1];
        const char *val = argv[i][2] != '\0' ? argv[i] + 2 : (i + 1 < argc ? argv[++i] : NULL);
        if (val == NULL) return 1;
        if (opt == '1') {
            long v = 1;
            if (!bu_parse_long(val, &v) || v < 1) return 1;
            k1 = (size_t)(v - 1);
        } else if (opt == '2') {
            long v = 1;
            if (!bu_parse_long(val, &v) || v < 1) return 1;
            k2 = (size_t)(v - 1);
        } else if (opt == 'a' || opt == 'v') {
            if (opt == 'v') only_unp = true;
            if (strcmp(val, "1") == 0) unp1 = true;
            else if (strcmp(val, "2") == 0) unp2 = true;
            else return 1;
        } else if (opt == 't') {
            sep = val[0];
        } else if (opt == 'e') {
            empty = val;
        } else if (opt == 'o') {
            olist = val;
        } else {
            (void)fprintf(stderr, "join: unknown option %s\n", argv[i]);
            return 1;
        }
        ++i;
    }
    if (argc - i != 2) {
        (void)fprintf(stderr, "join: usage: join [options] file1 file2\n");
        return 1;
    }
    bool c1 = false, c2 = false;
    FILE *f1 = bu_open_in(argv[i], &c1);
    FILE *f2 = bu_open_in(argv[i + 1], &c2);
    if (f1 == NULL || f2 == NULL) {
        if (c1 && f1 != NULL) (void)fclose(f1);
        if (c2 && f2 != NULL) (void)fclose(f2);
        return 1;
    }
    struct join_rec *a1 = NULL, *a2 = NULL;
    size_t n1 = 0, n2 = 0;
    bool ok = join_read_all(f1, sep, &a1, &n1) && join_read_all(f2, sep, &a2, &n2);
    if (c1) (void)fclose(f1);
    if (c2) (void)fclose(f2);
    if (!ok) {
        join_free_all(a1, n1);
        join_free_all(a2, n2);
        return 1;
    }
    char osep = sep != '\0' ? sep : ' ';
    size_t p1 = 0, p2 = 0;
    while (p1 < n1 && p2 < n2) {
        const char *s1 = join_field(&a1[p1], k1, "");
        const char *s2 = join_field(&a2[p2], k2, "");
        int cmp = strcmp(s1, s2);
        if (cmp < 0) {
            if (unp1) join_emit(&a1[p1], NULL, k1, k2, osep, empty, olist);
            ++p1;
        } else if (cmp > 0) {
            if (unp2) join_emit(NULL, &a2[p2], k1, k2, osep, empty, olist);
            ++p2;
        } else {
            size_t e1 = p1 + 1U, e2 = p2 + 1U;
            while (e1 < n1 && strcmp(join_field(&a1[e1], k1, ""), s1) == 0) ++e1;
            while (e2 < n2 && strcmp(join_field(&a2[e2], k2, ""), s2) == 0) ++e2;
            if (!only_unp) {
                for (size_t x = p1; x < e1; ++x) {
                    for (size_t y = p2; y < e2; ++y) {
                        join_emit(&a1[x], &a2[y], k1, k2, osep, empty, olist);
                    }
                }
            }
            p1 = e1;
            p2 = e2;
        }
    }
    while (p1 < n1) {
        if (unp1) join_emit(&a1[p1], NULL, k1, k2, osep, empty, olist);
        ++p1;
    }
    while (p2 < n2) {
        if (unp2) join_emit(NULL, &a2[p2], k1, k2, osep, empty, olist);
        ++p2;
    }
    join_free_all(a1, n1);
    join_free_all(a2, n2);
    (void)fflush(stdout);
    return 0;
}

/* ==================== paste ==================== */

static size_t paste_parse_delims(const char *spec, char *out, size_t cap)
{
    size_t n = 0;
    for (const char *p = spec; *p != '\0' && n < cap; ++p) {
        if (*p == '\\' && p[1] != '\0') {
            ++p;
            if (*p == 'n') out[n++] = '\n';
            else if (*p == 't') out[n++] = '\t';
            else if (*p == '0') out[n++] = '\0';
            else out[n++] = *p;
        } else {
            out[n++] = *p;
        }
    }
    if (n == 0 && cap > 0) out[n++] = '\t';
    return n;
}

int bu_cmd_paste(int argc, char **argv)
{
    bool serial = false;
    const char *dspec = "\t";
    char delims[64];
    size_t ndelims;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-s") == 0) { serial = true; ++i; }
        else if (strncmp(argv[i], "-d", 2) == 0) {
            if (argv[i][2] != '\0') { dspec = argv[i] + 2; ++i; }
            else if (i + 1 < argc) { dspec = argv[i + 1]; i += 2; }
            else return 1;
        } else {
            (void)fprintf(stderr, "paste: unknown option %s\n", argv[i]);
            return 1;
        }
    }
    ndelims = paste_parse_delims(dspec, delims, sizeof(delims));
    int nfiles = argc - i;
    char *def_files[1] = {"-"};
    char **files = nfiles > 0 ? argv + i : def_files;
    if (nfiles == 0) nfiles = 1;

    if (serial) {
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;
        for (int f = 0; f < nfiles; ++f) {
            bool need_close = false;
            FILE *fp = bu_open_in(files[f], &need_close);
            if (fp == NULL) { free(lbuf); return 1; }
            size_t di = 0;
            bool first = true;
            while (bu_read_line(fp, &lbuf, &lcap, &llen) > 0) {
                bu_strip_nl(lbuf, &llen);
                if (!first) {
                    char dc = delims[di++ % ndelims];
                    if (dc != '\0') (void)putchar(dc);
                }
                first = false;
                (void)fputs(lbuf, stdout);
            }
            if (!first) (void)putchar('\n');
            if (need_close) (void)fclose(fp);
        }
        free(lbuf);
        (void)fflush(stdout);
        return 0;
    }

    FILE **fps = (FILE **)calloc((size_t)nfiles, sizeof(FILE *));
    bool *clos = (bool *)calloc((size_t)nfiles, sizeof(bool));
    char **bufs = (char **)calloc((size_t)nfiles, sizeof(char *));
    size_t *caps = (size_t *)calloc((size_t)nfiles, sizeof(size_t));
    if (fps == NULL || clos == NULL || bufs == NULL || caps == NULL) {
        free(fps); free(clos); free(bufs); free(caps);
        return 1;
    }
    for (int f = 0; f < nfiles; ++f) {
        fps[f] = bu_open_in(files[f], &clos[f]);
        if (fps[f] == NULL) {
            for (int k = 0; k < f; ++k) if (clos[k]) (void)fclose(fps[k]);
            free(fps); free(clos); free(bufs); free(caps);
            return 1;
        }
    }
    for (;;) {
        bool any = false;
        size_t *lens = (size_t *)calloc((size_t)nfiles, sizeof(size_t));
        int *rc = (int *)calloc((size_t)nfiles, sizeof(int));
        if (lens == NULL || rc == NULL) { free(lens); free(rc); break; }
        for (int f = 0; f < nfiles; ++f) {
            rc[f] = bu_read_line(fps[f], &bufs[f], &caps[f], &lens[f]);
            if (rc[f] > 0) {
                bu_strip_nl(bufs[f], &lens[f]);
                any = true;
            }
        }
        if (!any) { free(lens); free(rc); break; }
        for (int f = 0; f < nfiles; ++f) {
            if (f > 0) {
                char dc = delims[(size_t)(f - 1) % ndelims];
                if (dc != '\0') (void)putchar(dc);
            }
            if (rc[f] > 0) (void)fputs(bufs[f], stdout);
        }
        (void)putchar('\n');
        free(lens);
        free(rc);
    }
    for (int f = 0; f < nfiles; ++f) {
        free(bufs[f]);
        if (clos[f]) (void)fclose(fps[f]);
    }
    free(fps); free(clos); free(bufs); free(caps);
    (void)fflush(stdout);
    return 0;
}

/* ==================== fold ==================== */

static void fold_stream(FILE *fp, size_t width, bool bytes_mode, bool spaces_mode)
{
    char *lbuf = NULL;
    size_t lcap = 0, llen = 0;

    while (bu_read_line(fp, &lbuf, &lcap, &llen) > 0) {
        bool has_nl = (llen > 0 && lbuf[llen - 1U] == '\n');
        size_t slen = has_nl ? llen - 1U : llen;
        size_t pos = 0;

        while (pos < slen) {
            size_t col = 0;
            size_t idx = pos;
            size_t last_sp = SIZE_MAX;

            while (idx < slen) {
                char c = lbuf[idx];
                size_t next_col = col;
                if (!bytes_mode && c == '\t') next_col = ((col / 8U) + 1U) * 8U;
                else if (!bytes_mode && c == '\b') next_col = col > 0 ? col - 1U : 0U;
                else if (!bytes_mode && c == '\r') next_col = 0U;
                else next_col = col + 1U;

                if (next_col > width && idx > pos) break;
                col = next_col;
                if (c == ' ' || c == '\t') last_sp = idx;
                ++idx;
            }
            size_t end = idx;
            if (spaces_mode && idx < slen && last_sp != SIZE_MAX && last_sp >= pos) {
                end = last_sp + 1U;
            }
            (void)fwrite(lbuf + pos, 1U, end - pos, stdout);
            if (end < slen || has_nl) (void)putchar('\n');
            pos = end;
        }
        if (slen == 0 && has_nl) (void)putchar('\n');
    }
    free(lbuf);
}

int bu_cmd_fold(int argc, char **argv)
{
    bool bytes_mode = false, spaces_mode = false;
    long width = 80;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-b") == 0) { bytes_mode = true; ++i; }
        else if (strcmp(argv[i], "-s") == 0) { spaces_mode = true; ++i; }
        else if (strncmp(argv[i], "-w", 2) == 0) {
            const char *val = argv[i][2] != '\0' ? argv[i] + 2 : (i + 1 < argc ? argv[++i] : NULL);
            if (!bu_parse_long(val, &width) || width < 1) return 1;
            ++i;
        } else {
            (void)fprintf(stderr, "fold: unknown option %s\n", argv[i]);
            return 1;
        }
    }
    if (i == argc) {
        fold_stream(stdin, (size_t)width, bytes_mode, spaces_mode);
    } else {
        for (; i < argc; ++i) {
            bool nc = false;
            FILE *fp = bu_open_in(argv[i], &nc);
            if (fp == NULL) return 1;
            fold_stream(fp, (size_t)width, bytes_mode, spaces_mode);
            if (nc) (void)fclose(fp);
        }
    }
    (void)fflush(stdout);
    return 0;
}

/* ==================== split ==================== */

static bool split_make_name(const char *prefix, size_t idx, size_t slen, char *out, size_t cap)
{
    size_t plen = strlen(prefix);
    if (plen + slen + 1U > cap) return false;
    memcpy(out, prefix, plen);
    size_t v = idx;
    for (size_t k = slen; k > 0; --k) {
        out[plen + k - 1U] = (char)('a' + (v % 26U));
        v /= 26U;
    }
    if (v != 0) return false;
    out[plen + slen] = '\0';
    return true;
}

int bu_cmd_split(int argc, char **argv)
{
    size_t max_lines = 1000U;
    size_t max_bytes = 0U;
    size_t slen = 2U;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            long v = 0;
            if (!bu_parse_long(argv[++i], &v) || v < 1) return 1;
            max_lines = (size_t)v;
            max_bytes = 0;
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            if (!bu_parse_size_suffix(argv[++i], &max_bytes) || max_bytes < 1) return 1;
        } else if (strcmp(argv[i], "-a") == 0 && i + 1 < argc) {
            long v = 0;
            if (!bu_parse_long(argv[++i], &v) || v < 1 || v > 16) return 1;
            slen = (size_t)v;
        } else {
            (void)fprintf(stderr, "split: unknown option %s\n", argv[i]);
            return 1;
        }
        ++i;
    }
    const char *inpath = i < argc ? argv[i++] : "-";
    const char *prefix = i < argc ? argv[i++] : "x";
    bool nc = false;
    FILE *in = bu_open_in(inpath, &nc);
    if (in == NULL) return 1;

    FILE *out = NULL;
    size_t part = 0, cur = 0;
    char fname[256];
    int rc = 0;

    if (max_bytes > 0) {
        int ch;
        while ((ch = fgetc(in)) != EOF) {
            if (out == NULL || cur >= max_bytes) {
                if (out != NULL) (void)fclose(out);
                if (!split_make_name(prefix, part++, slen, fname, sizeof(fname))) { rc = 1; break; }
                out = fopen(fname, "wb");
                if (out == NULL) { rc = 1; break; }
                cur = 0;
            }
            if (fputc(ch, out) == EOF) { rc = 1; break; }
            ++cur;
        }
    } else {
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;
        while (bu_read_line(in, &lbuf, &lcap, &llen) > 0) {
            if (out == NULL || cur >= max_lines) {
                if (out != NULL) (void)fclose(out);
                if (!split_make_name(prefix, part++, slen, fname, sizeof(fname))) { rc = 1; break; }
                out = fopen(fname, "w");
                if (out == NULL) { rc = 1; break; }
                cur = 0;
            }
            if (fwrite(lbuf, 1U, llen, out) != llen) { rc = 1; break; }
            ++cur;
        }
        free(lbuf);
    }
    if (out != NULL) (void)fclose(out);
    if (nc) (void)fclose(in);
    return rc;
}

/* ==================== expand / unexpand ==================== */

static bool parse_tabstops(const char *spec, size_t *stops, size_t max_stops, size_t *count_out)
{
    size_t n = 0;
    const char *p = spec;
    while (*p != '\0') {
        while (*p == ',' || *p == ' ') ++p;
        if (*p == '\0') break;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p || v < 1 || n >= max_stops) return false;
        if (n > 0 && (size_t)v <= stops[n - 1U]) return false;
        stops[n++] = (size_t)v;
        p = end;
    }
    if (n == 0) return false;
    *count_out = n;
    return true;
}

static size_t next_tab_col(size_t col, const size_t *stops, size_t nstops)
{
    if (nstops == 1U) {
        size_t w = stops[0];
        return ((col / w) + 1U) * w;
    }
    for (size_t i = 0; i < nstops; ++i) {
        if (stops[i] > col) return stops[i];
    }
    return col + 1U;
}

int bu_cmd_expand(int argc, char **argv)
{
    size_t stops[32] = {8};
    size_t nstops = 1;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strncmp(argv[i], "-t", 2) == 0) {
            const char *val = argv[i][2] != '\0' ? argv[i] + 2 : (i + 1 < argc ? argv[++i] : "");
            if (!parse_tabstops(val, stops, 32U, &nstops)) return 1;
            ++i;
        } else return 1;
    }
    char *def_f[1] = {"-"};
    int nf = argc - i;
    char **files = nf > 0 ? argv + i : def_f;
    if (nf == 0) nf = 1;
    for (int f = 0; f < nf; ++f) {
        bool nc = false;
        FILE *fp = bu_open_in(files[f], &nc);
        if (fp == NULL) return 1;
        size_t col = 0;
        int ch;
        while ((ch = fgetc(fp)) != EOF) {
            if (ch == '\t') {
                size_t nxt = next_tab_col(col, stops, nstops);
                while (col < nxt) { (void)putchar(' '); ++col; }
            } else {
                (void)putchar(ch);
                if (ch == '\n') col = 0;
                else if (ch == '\b') { if (col > 0) --col; }
                else ++col;
            }
        }
        if (nc) (void)fclose(fp);
    }
    (void)fflush(stdout);
    return 0;
}

int bu_cmd_unexpand(int argc, char **argv)
{
    size_t stops[32] = {8};
    size_t nstops = 1;
    bool all = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-a") == 0) { all = true; ++i; }
        else if (strncmp(argv[i], "-t", 2) == 0) {
            const char *val = argv[i][2] != '\0' ? argv[i] + 2 : (i + 1 < argc ? argv[++i] : "");
            if (!parse_tabstops(val, stops, 32U, &nstops)) return 1;
            all = true;
            ++i;
        } else return 1;
    }
    char *def_f[1] = {"-"};
    int nf = argc - i;
    char **files = nf > 0 ? argv + i : def_f;
    if (nf == 0) nf = 1;
    for (int f = 0; f < nf; ++f) {
        bool nc = false;
        FILE *fp = bu_open_in(files[f], &nc);
        if (fp == NULL) return 1;
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;
        while (bu_read_line(fp, &lbuf, &lcap, &llen) > 0) {
            size_t col = 0;
            bool leading = true;
            size_t p = 0;
            while (p < llen) {
                if ((leading || all) && (lbuf[p] == ' ' || lbuf[p] == '\t')) {
                    size_t start_col = col;
                    size_t run_start = p;
                    bool has_tab = false;
                    while (p < llen && (lbuf[p] == ' ' || lbuf[p] == '\t')) {
                        if (lbuf[p] == '\t') { col = next_tab_col(col, stops, nstops); has_tab = true; }
                        else ++col;
                        ++p;
                    }
                    if (p - run_start == 1U) {
                        (void)putchar(lbuf[run_start]);
                    } else {
                        size_t c = start_col;
                        while (c < col) {
                            size_t nxt = next_tab_col(c, stops, nstops);
                            if (nxt <= col && (nxt - c > 1U || (has_tab && nxt > c))) {
                                (void)putchar('\t');
                                c = nxt;
                            } else {
                                (void)putchar(' ');
                                ++c;
                            }
                        }
                    }
                } else {
                    leading = false;
                    (void)putchar(lbuf[p]);
                    if (lbuf[p] == '\b') { if (col > 0) --col; }
                    else if (lbuf[p] != '\n') ++col;
                    ++p;
                }
            }
        }
        free(lbuf);
        if (nc) (void)fclose(fp);
    }
    (void)fflush(stdout);
    return 0;
}

/* ==================== pr ==================== */

int bu_cmd_pr(int argc, char **argv)
{
    long page_lines = 66;
    const char *header = NULL;
    bool omit_hdr = false, number = false, dbl = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strcmp(argv[i], "-t") == 0) { omit_hdr = true; ++i; }
        else if (strcmp(argv[i], "-n") == 0) { number = true; ++i; }
        else if (strcmp(argv[i], "-d") == 0) { dbl = true; ++i; }
        else if (strcmp(argv[i], "-h") == 0 && i + 1 < argc) { header = argv[++i]; ++i; }
        else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            if (!bu_parse_long(argv[++i], &page_lines) || page_lines < 1) return 1;
            ++i;
        } else if (strcmp(argv[i], "-w") == 0 && i + 1 < argc) {
            ++i; ++i;
        } else return 1;
    }
    char *def_f[1] = {"-"};
    int nf = argc - i;
    char **files = nf > 0 ? argv + i : def_f;
    if (nf == 0) nf = 1;
    long body_max = omit_hdr ? page_lines : (page_lines > 10 ? page_lines - 10 : page_lines);

    for (int f = 0; f < nf; ++f) {
        bool nc = false;
        FILE *fp = bu_open_in(files[f], &nc);
        if (fp == NULL) return 1;
        const char *title = header != NULL ? header : (strcmp(files[f], "-") == 0 ? "" : files[f]);
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;
        long pageno = 1, lineno = 1, on_page = 0;
        while (bu_read_line(fp, &lbuf, &lcap, &llen) > 0) {
            if (on_page == 0 && !omit_hdr) {
                (void)printf("\n\n%s Page %ld\n\n\n", title, pageno);
            }
            if (number) (void)printf("%5ld\t%s", lineno, lbuf);
            else (void)fputs(lbuf, stdout);
            if (dbl) (void)putchar('\n');
            ++lineno;
            on_page += dbl ? 2 : 1;
            if (on_page >= body_max) {
                if (!omit_hdr) (void)fputs("\n\n\n\n\n", stdout);
                on_page = 0;
                ++pageno;
            }
        }
        if (on_page > 0 && !omit_hdr) {
            for (long k = on_page; k < body_max; ++k) (void)putchar('\n');
            (void)fputs("\n\n\n\n\n", stdout);
        }
        free(lbuf);
        if (nc) (void)fclose(fp);
    }
    (void)fflush(stdout);
    return 0;
}

/* ==================== tsort ==================== */

struct ts_node {
    char *name;
    size_t indeg;
    bool done;
    size_t *edges;
    size_t edge_count;
    size_t edge_cap;
};

static size_t ts_intern(struct ts_node **nodes, size_t *count, size_t *cap, const char *name)
{
    for (size_t i = 0; i < *count; ++i) {
        if (strcmp((*nodes)[i].name, name) == 0) return i;
    }
    if (*count == *cap) {
        size_t nc = *cap == 0 ? 16U : (*cap) * 2U;
        struct ts_node *nn = (struct ts_node *)realloc(*nodes, nc * sizeof(*nn));
        if (nn == NULL) return SIZE_MAX;
        *nodes = nn;
        *cap = nc;
    }
    char *ndup = bu_strdup(name, strlen(name));
    if (ndup == NULL) return SIZE_MAX;
    size_t idx = (*count)++;
    (*nodes)[idx] = (struct ts_node){.name = ndup};
    return idx;
}

static bool ts_read_tok(FILE *fp, char *buf, size_t cap)
{
    int ch;
    size_t n = 0;

    while ((ch = fgetc(fp)) != EOF && isspace(ch)) {}
    if (ch == EOF) return false;
    while (ch != EOF && !isspace(ch)) {
        if (n + 1U < cap) buf[n++] = (char)ch;
        ch = fgetc(fp);
    }
    buf[n] = '\0';
    return true;
}

int bu_cmd_tsort(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "-";
    bool nc = false;
    FILE *fp = bu_open_in(path, &nc);
    if (fp == NULL) return 1;

    struct ts_node *nodes = NULL;
    size_t count = 0, cap = 0;
    char tok1[128], tok2[128];
    int rc = 0;

    while (ts_read_tok(fp, tok1, sizeof(tok1))) {
        if (!ts_read_tok(fp, tok2, sizeof(tok2))) {
            (void)fprintf(stderr, "tsort: odd number of tokens\n");
            rc = 1;
            break;
        }
        size_t u = ts_intern(&nodes, &count, &cap, tok1);
        size_t v = ts_intern(&nodes, &count, &cap, tok2);
        if (u == SIZE_MAX || v == SIZE_MAX) { rc = 1; break; }
        if (u != v) {
            bool dup = false;
            for (size_t e = 0; e < nodes[u].edge_count; ++e) {
                if (nodes[u].edges[e] == v) { dup = true; break; }
            }
            if (!dup) {
                if (nodes[u].edge_count == nodes[u].edge_cap) {
                    size_t ncap = nodes[u].edge_cap == 0 ? 8U : nodes[u].edge_cap * 2U;
                    size_t *ne = (size_t *)realloc(nodes[u].edges, ncap * sizeof(*ne));
                    if (ne == NULL) { rc = 1; break; }
                    nodes[u].edges = ne;
                    nodes[u].edge_cap = ncap;
                }
                nodes[u].edges[nodes[u].edge_count++] = v;
                ++nodes[v].indeg;
            }
        }
    }
    if (nc) (void)fclose(fp);

    if (rc == 0) {
        size_t emitted = 0;
        while (emitted < count) {
            size_t pick = SIZE_MAX;
            for (size_t i = 0; i < count; ++i) {
                if (!nodes[i].done && nodes[i].indeg == 0) { pick = i; break; }
            }
            if (pick == SIZE_MAX) {
                (void)fprintf(stderr, "tsort: cycle in input\n");
                rc = 1;
                for (size_t i = 0; i < count; ++i) {
                    if (!nodes[i].done) { pick = i; break; }
                }
            }
            nodes[pick].done = true;
            (void)puts(nodes[pick].name);
            ++emitted;
            for (size_t e = 0; e < nodes[pick].edge_count; ++e) {
                size_t dst = nodes[pick].edges[e];
                if (nodes[dst].indeg > 0) --nodes[dst].indeg;
            }
        }
    }
    for (size_t i = 0; i < count; ++i) {
        free(nodes[i].name);
        free(nodes[i].edges);
    }
    free(nodes);
    (void)fflush(stdout);
    return rc;
}

/* ==================== patch ==================== */

struct patch_lines {
    char **items;
    size_t count;
    size_t cap;
};

static bool pl_push(struct patch_lines *pl, const char *s, size_t len)
{
    if (pl->count == pl->cap) {
        size_t nc = pl->cap == 0 ? 32U : pl->cap * 2U;
        char **ni = (char **)realloc(pl->items, nc * sizeof(*ni));
        if (ni == NULL) return false;
        pl->items = ni;
        pl->cap = nc;
    }
    char *copy = bu_strdup(s, len);
    if (copy == NULL) return false;
    pl->items[pl->count++] = copy;
    return true;
}

static void pl_free(struct patch_lines *pl)
{
    for (size_t i = 0; i < pl->count; ++i) free(pl->items[i]);
    free(pl->items);
    pl->items = NULL;
    pl->count = 0;
    pl->cap = 0;
}

static const char *patch_strip_path(const char *raw, int strip)
{
    const char *p = raw;
    if (strip < 0) {
        const char *sl = strrchr(p, '/');
        return sl != NULL ? sl + 1 : p;
    }
    for (int k = 0; k < strip; ++k) {
        const char *sl = strchr(p, '/');
        if (sl == NULL) break;
        p = sl + 1;
    }
    return p;
}

static bool patch_parse_normal_hdr(
    const char *s,
    long *a1,
    long *a2,
    char *cmd_out,
    long *b1,
    long *b2
)
{
    char *end = NULL;
    if (!isdigit((unsigned char)*s)) return false;
    *a1 = strtol(s, &end, 10);
    *a2 = *a1;
    if (*end == ',') {
        s = end + 1;
        if (!isdigit((unsigned char)*s)) return false;
        *a2 = strtol(s, &end, 10);
    }
    if (*end != 'a' && *end != 'd' && *end != 'c') return false;
    *cmd_out = *end++;
    if (!isdigit((unsigned char)*end)) return false;
    *b1 = strtol(end, &end, 10);
    *b2 = *b1;
    if (*end == ',') {
        s = end + 1;
        if (!isdigit((unsigned char)*s)) return false;
        *b2 = strtol(s, &end, 10);
    }
    return *end == '\0';
}

static bool patch_apply_one_file(
    const struct patch_lines *pl,
    size_t start_idx,
    size_t end_idx,
    const char *target,
    const char *out_path,
    bool reverse
)
{
    struct patch_lines orig = {0};
    struct patch_lines res = {0};
    FILE *tf = fopen(target, "r");
    bool ok = true;

    if (tf != NULL) {
        char *lbuf = NULL;
        size_t lcap = 0, llen = 0;
        int rr;
        while ((rr = bu_read_line(tf, &lbuf, &lcap, &llen)) > 0) {
            bu_strip_nl(lbuf, &llen);
            if (!pl_push(&orig, lbuf, llen)) { ok = false; break; }
        }
        if (rr < 0) ok = false;
        free(lbuf);
        (void)fclose(tf);
    }

    size_t orig_pos = 0;
    size_t idx = start_idx;
    while (ok && idx < end_idx) {
        if (strncmp(pl->items[idx], "@@ ", 3) == 0) {
            long a1 = 0, c1 = 1, a2 = 0, c2 = 1;
            const char *p = pl->items[idx] + 3;
            if (*p == '-') ++p;
            a1 = strtol(p, (char **)&p, 10);
            if (*p == ',') c1 = strtol(p + 1, (char **)&p, 10);
            while (*p == ' ') ++p;
            if (*p == '+') ++p;
            a2 = strtol(p, (char **)&p, 10);
            if (*p == ',') c2 = strtol(p + 1, (char **)&p, 10);

            long rem_old = reverse ? c2 : c1;
            long rem_new = reverse ? c1 : c2;
            long base = reverse ? a2 : a1;
            size_t start_line = (size_t)(base > 0 ? base - 1L : 0L);

            if (rem_old < 0 || rem_new < 0 || start_line < orig_pos || start_line > orig.count) {
                ok = false;
                break;
            }
            while (orig_pos < start_line) {
                if (!pl_push(&res, orig.items[orig_pos], strlen(orig.items[orig_pos]))) { ok = false; break; }
                ++orig_pos;
            }
            ++idx;
            while (ok && idx < end_idx && (rem_old > 0 || rem_new > 0)) {
                const char *ln = pl->items[idx];
                char tag = ln[0];
                if (tag == '\\') { ++idx; continue; }
                if (reverse) {
                    if (tag == '+') tag = '-';
                    else if (tag == '-') tag = '+';
                }
                if (tag == ' ') {
                    if (rem_old <= 0 || rem_new <= 0 || orig_pos >= orig.count
                        || strcmp(orig.items[orig_pos], ln + 1) != 0) {
                        ok = false; break;
                    }
                    if (!pl_push(&res, orig.items[orig_pos], strlen(orig.items[orig_pos]))) { ok = false; break; }
                    ++orig_pos;
                    --rem_old;
                    --rem_new;
                } else if (tag == '-') {
                    if (rem_old <= 0 || orig_pos >= orig.count
                        || strcmp(orig.items[orig_pos], ln + 1) != 0) {
                        ok = false; break;
                    }
                    ++orig_pos;
                    --rem_old;
                } else if (tag == '+') {
                    if (rem_new <= 0) { ok = false; break; }
                    if (!pl_push(&res, ln + 1, strlen(ln + 1))) { ok = false; break; }
                    --rem_new;
                } else {
                    ok = false;
                    break;
                }
                ++idx;
            }
            if (rem_old != 0 || rem_new != 0) ok = false;
            continue;
        }
        /* Normal diff hunk: <a1>[,<a2>](a|d|c)<b1>[,<b2>] */
        long a1 = 0, a2 = 0, b1 = 0, b2 = 0;
        char ncmd = 0;
        if (patch_parse_normal_hdr(pl->items[idx], &a1, &a2, &ncmd, &b1, &b2)) {
            long del_cnt = (ncmd == 'a') ? 0 : (a2 - a1 + 1L);
            long add_cnt = (ncmd == 'd') ? 0 : (b2 - b1 + 1L);
            size_t start_line;
            if (!reverse) {
                start_line = (ncmd == 'a') ? (size_t)a1 : (size_t)(a1 > 0 ? a1 - 1L : 0L);
            } else {
                start_line = (ncmd == 'd') ? (size_t)b1 : (size_t)(b1 > 0 ? b1 - 1L : 0L);
            }
            if (start_line < orig_pos || start_line > orig.count) { ok = false; break; }
            while (orig_pos < start_line) {
                if (!pl_push(&res, orig.items[orig_pos], strlen(orig.items[orig_pos]))) { ok = false; break; }
                ++orig_pos;
            }
            ++idx;
            struct patch_lines old_sec = {0}, new_sec = {0};
            for (long k = 0; ok && k < del_cnt; ++k) {
                if (idx >= end_idx || strncmp(pl->items[idx], "< ", 2) != 0) { ok = false; break; }
                if (!pl_push(&old_sec, pl->items[idx] + 2, strlen(pl->items[idx] + 2))) { ok = false; break; }
                ++idx;
            }
            if (ok && ncmd == 'c') {
                if (idx >= end_idx || strcmp(pl->items[idx], "---") != 0) ok = false;
                else ++idx;
            }
            for (long k = 0; ok && k < add_cnt; ++k) {
                if (idx >= end_idx || strncmp(pl->items[idx], "> ", 2) != 0) { ok = false; break; }
                if (!pl_push(&new_sec, pl->items[idx] + 2, strlen(pl->items[idx] + 2))) { ok = false; break; }
                ++idx;
            }
            const struct patch_lines *expect = reverse ? &new_sec : &old_sec;
            const struct patch_lines *insert = reverse ? &old_sec : &new_sec;
            for (size_t k = 0; ok && k < expect->count; ++k) {
                if (orig_pos >= orig.count || strcmp(orig.items[orig_pos], expect->items[k]) != 0) {
                    ok = false; break;
                }
                ++orig_pos;
            }
            for (size_t k = 0; ok && k < insert->count; ++k) {
                if (!pl_push(&res, insert->items[k], strlen(insert->items[k]))) { ok = false; break; }
            }
            pl_free(&old_sec);
            pl_free(&new_sec);
            continue;
        }
        ++idx;
    }
    while (ok && orig_pos < orig.count) {
        if (!pl_push(&res, orig.items[orig_pos], strlen(orig.items[orig_pos]))) { ok = false; break; }
        ++orig_pos;
    }
    if (ok) {
        const char *dest = out_path != NULL ? out_path : target;
        FILE *of = fopen(dest, "w");
        if (of == NULL) {
            ok = false;
        } else {
            for (size_t k = 0; k < res.count; ++k) {
                if (fprintf(of, "%s\n", res.items[k]) < 0) { ok = false; break; }
            }
            if (fclose(of) != 0) ok = false;
        }
    }
    pl_free(&orig);
    pl_free(&res);
    return ok;
}

int bu_cmd_patch(int argc, char **argv)
{
    int strip = -1;
    const char *patch_path = NULL;
    const char *out_path = NULL;
    bool reverse = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strncmp(argv[i], "-p", 2) == 0) {
            const char *v = argv[i][2] != '\0' ? argv[i] + 2 : (i + 1 < argc ? argv[++i] : NULL);
            long n = 0;
            if (!bu_parse_long(v, &n) || n < 0) return 1;
            strip = (int)n;
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            patch_path = argv[++i];
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "-R") == 0) {
            reverse = true;
        } else if (strcmp(argv[i], "-N") == 0 || strcmp(argv[i], "-s") == 0) {
            /* accepted */
        } else {
            (void)fprintf(stderr, "patch: unknown option %s\n", argv[i]);
            return 1;
        }
        ++i;
    }
    const char *explicit_target = i < argc ? argv[i] : NULL;
    bool nc = false;
    FILE *pf = bu_open_in(patch_path, &nc);
    if (pf == NULL) return 1;

    struct patch_lines pl = {0};
    char *lbuf = NULL;
    size_t lcap = 0, llen = 0;
    int rr;
    while ((rr = bu_read_line(pf, &lbuf, &lcap, &llen)) > 0) {
        bu_strip_nl(lbuf, &llen);
        if (!pl_push(&pl, lbuf, llen)) { free(lbuf); pl_free(&pl); if (nc) (void)fclose(pf); return 1; }
    }
    free(lbuf);
    if (nc) (void)fclose(pf);
    if (rr < 0) { pl_free(&pl); return 1; }

    if (explicit_target != NULL) {
        bool ok = patch_apply_one_file(&pl, 0, pl.count, explicit_target, out_path, reverse);
        pl_free(&pl);
        return ok ? 0 : 1;
    }

    /* Multi-file unified patch dispatch by --- / +++ headers outside hunks. */
    bool ok = true;
    bool any_file = false;
    size_t pos = 0;
    while (ok && pos < pl.count) {
        if (pos + 1U < pl.count && strncmp(pl.items[pos], "--- ", 4) == 0 && strncmp(pl.items[pos + 1U], "+++ ", 4) == 0) {
            char target_buf[256];
            const char *s = pl.items[pos + 1U] + 4;
            size_t n = 0;
            while (s[n] != '\0' && s[n] != '\t' && s[n] != ' ' && n + 1U < sizeof(target_buf)) {
                target_buf[n] = s[n];
                ++n;
            }
            target_buf[n] = '\0';
            const char *target = patch_strip_path(target_buf, strip);
            size_t seg_start = pos + 2U;
            size_t seg_end = seg_start;
            while (seg_end < pl.count) {
                if (strncmp(pl.items[seg_end], "@@ ", 3) == 0) {
                    long c1 = 1, c2 = 1;
                    const char *hp = pl.items[seg_end] + 3;
                    if (*hp == '-') ++hp;
                    (void)strtol(hp, (char **)&hp, 10);
                    if (*hp == ',') c1 = strtol(hp + 1, (char **)&hp, 10);
                    while (*hp == ' ') ++hp;
                    if (*hp == '+') ++hp;
                    (void)strtol(hp, (char **)&hp, 10);
                    if (*hp == ',') c2 = strtol(hp + 1, (char **)&hp, 10);
                    ++seg_end;
                    while (seg_end < pl.count && (c1 > 0 || c2 > 0)) {
                        char t = pl.items[seg_end][0];
                        if (t == '\\') { ++seg_end; continue; }
                        if (t == ' ') { --c1; --c2; }
                        else if (t == '-') --c1;
                        else if (t == '+') --c2;
                        else break;
                        ++seg_end;
                    }
                    continue;
                }
                if (seg_end + 1U < pl.count && strncmp(pl.items[seg_end], "--- ", 4) == 0 && strncmp(pl.items[seg_end + 1U], "+++ ", 4) == 0) {
                    break;
                }
                ++seg_end;
            }
            if (target[0] == '\0' || !patch_apply_one_file(&pl, seg_start, seg_end, target, out_path, reverse)) {
                ok = false;
            }
            any_file = true;
            pos = seg_end;
        } else {
            ++pos;
        }
    }
    pl_free(&pl);
    return (ok && any_file) ? 0 : 1;
}
