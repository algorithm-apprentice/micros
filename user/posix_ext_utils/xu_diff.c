#include "user/posix_ext_utils/xu_core.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum diff_fmt {
    DIFF_FMT_NORMAL = 0,
    DIFF_FMT_UNIFIED,
    DIFF_FMT_CONTEXT,
    DIFF_FMT_ED,
    DIFF_FMT_BRIEF,
};

struct diff_cfg {
    enum diff_fmt fmt;
    int context_lines;
    bool ignore_space_change;
    bool ignore_all_space;
    bool ignore_case;
    bool recursive;
};

struct diff_line {
    char *raw;
    size_t len;
    bool had_nl;
    uint64_t hash;
};

struct diff_file {
    struct diff_line *lines;
    size_t count;
    size_t cap;
};

enum diff_op_kind {
    DIFF_OP_KEEP = 0,
    DIFF_OP_DEL,
    DIFF_OP_INS,
};

struct diff_op {
    enum diff_op_kind kind;
    size_t a_idx;
    size_t b_idx;
};

static uint64_t diff_hash_line(const char *s, size_t len, bool had_nl, const struct diff_cfg *cfg)
{
    uint64_t h = UINT64_C(14695981039346656037);
    bool in_ws = false;

    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];

        if (cfg->ignore_all_space) {
            if (c == ' ' || c == '\t' || c == '\r') {
                continue;
            }
        } else if (cfg->ignore_space_change) {
            if (c == ' ' || c == '\t' || c == '\r') {
                if (!in_ws) {
                    in_ws = true;
                    h ^= (uint64_t)' ';
                    h *= UINT64_C(1099511628211);
                }
                continue;
            }
            in_ws = false;
        }
        if (cfg->ignore_case) {
            c = (unsigned char)tolower(c);
        }
        h ^= (uint64_t)c;
        h *= UINT64_C(1099511628211);
    }
    h ^= (uint64_t)(had_nl ? 1U : 0U);
    h *= UINT64_C(1099511628211);
    return h;
}

static bool diff_lines_eq(const struct diff_line *a, const struct diff_line *b, const struct diff_cfg *cfg)
{
    size_t i = 0;
    size_t j = 0;

    if (a->had_nl != b->had_nl) {
        return false;
    }

    if (!cfg->ignore_space_change && !cfg->ignore_all_space && !cfg->ignore_case) {
        return a->hash == b->hash && a->len == b->len && memcmp(a->raw, b->raw, a->len) == 0;
    }
    if (cfg->ignore_all_space) {
        for (;;) {
            while (i < a->len && (a->raw[i] == ' ' || a->raw[i] == '\t' || a->raw[i] == '\r')) ++i;
            while (j < b->len && (b->raw[j] == ' ' || b->raw[j] == '\t' || b->raw[j] == '\r')) ++j;
            if (i >= a->len || j >= b->len) {
                return i >= a->len && j >= b->len;
            }
            {
                unsigned char ca = (unsigned char)a->raw[i++];
                unsigned char cb = (unsigned char)b->raw[j++];

                if (cfg->ignore_case) {
                    ca = (unsigned char)tolower(ca);
                    cb = (unsigned char)tolower(cb);
                }
                if (ca != cb) {
                    return false;
                }
            }
        }
    }
    if (cfg->ignore_space_change) {
        size_t alen = a->len;
        size_t blen = b->len;

        while (alen > 0 && (a->raw[alen - 1U] == ' ' || a->raw[alen - 1U] == '\t' || a->raw[alen - 1U] == '\r')) {
            --alen;
        }
        while (blen > 0 && (b->raw[blen - 1U] == ' ' || b->raw[blen - 1U] == '\t' || b->raw[blen - 1U] == '\r')) {
            --blen;
        }
        while (i < alen && j < blen) {
            bool wa = (a->raw[i] == ' ' || a->raw[i] == '\t' || a->raw[i] == '\r');
            bool wb = (b->raw[j] == ' ' || b->raw[j] == '\t' || b->raw[j] == '\r');

            if (wa && wb) {
                while (i < alen && (a->raw[i] == ' ' || a->raw[i] == '\t' || a->raw[i] == '\r')) ++i;
                while (j < blen && (b->raw[j] == ' ' || b->raw[j] == '\t' || b->raw[j] == '\r')) ++j;
                continue;
            }
            if (wa != wb) {
                return false;
            }
            {
                unsigned char ca = (unsigned char)a->raw[i++];
                unsigned char cb = (unsigned char)b->raw[j++];

                if (cfg->ignore_case) {
                    ca = (unsigned char)tolower(ca);
                    cb = (unsigned char)tolower(cb);
                }
                if (ca != cb) {
                    return false;
                }
            }
        }
        return i == alen && j == blen;
    }
    if (a->len != b->len) {
        return false;
    }
    for (i = 0; i < a->len; ++i) {
        if (tolower((unsigned char)a->raw[i]) != tolower((unsigned char)b->raw[i])) {
            return false;
        }
    }
    return true;
}

static void diff_file_free(struct diff_file *f)
{
    for (size_t i = 0; i < f->count; ++i) {
        free(f->lines[i].raw);
    }
    free(f->lines);
    f->lines = NULL;
    f->count = 0;
    f->cap = 0;
}

static bool diff_read_file(const char *path, const struct diff_cfg *cfg, struct diff_file *out)
{
    FILE *fp;
    bool close_fp = false;
    struct xu_buf line;
    bool had_nl = false;

    memset(out, 0, sizeof(*out));
    xu_buf_init(&line);
    if (strcmp(path, "-") == 0) {
        fp = stdin;
    } else {
        fp = fopen(path, "r");
        if (fp == NULL) {
            (void)fprintf(stderr, "diff: %s: %s\n", path, strerror(errno));
            return false;
        }
        close_fp = true;
    }
    while (xu_read_line(fp, &line, &had_nl)) {
        char *dup;

        if (out->count == out->cap) {
            size_t ncap = out->cap == 0 ? 32U : out->cap * 2U;
            struct diff_line *nl = (struct diff_line *)realloc(out->lines, ncap * sizeof(*nl));

            if (nl == NULL) {
                xu_buf_free(&line);
                if (close_fp) (void)fclose(fp);
                diff_file_free(out);
                return false;
            }
            out->lines = nl;
            out->cap = ncap;
        }
        dup = (char *)malloc(line.len + 1U);
        if (dup == NULL) {
            xu_buf_free(&line);
            if (close_fp) (void)fclose(fp);
            diff_file_free(out);
            return false;
        }
        if (line.len > 0) {
            memcpy(dup, line.data, line.len);
        }
        dup[line.len] = '\0';
        out->lines[out->count].raw = dup;
        out->lines[out->count].len = line.len;
        out->lines[out->count].had_nl = had_nl;
        out->lines[out->count].hash = diff_hash_line(dup, line.len, had_nl, cfg);
        ++out->count;
    }
    xu_buf_free(&line);
    if (ferror(fp)) {
        (void)fprintf(stderr, "diff: %s: read error\n", path);
        if (close_fp) (void)fclose(fp);
        diff_file_free(out);
        return false;
    }
    if (close_fp) {
        (void)fclose(fp);
    }
    return true;
}

/*
 * Exact Myers O((N+M)D) shortest edit script with prefix/suffix trimming.
 * Bounded to D <= 512 (trace <= 1 MiB) with deterministic replace-all fallback for extreme D.
 */
static bool diff_compute_ses(
    const struct diff_file *a,
    const struct diff_file *b,
    const struct diff_cfg *cfg,
    struct diff_op **ops_out,
    size_t *count_out
)
{
    size_t prefix = 0;
    size_t suffix = 0;
    size_t n;
    size_t m;
    int max_d;
    int *v = NULL;
    int **traces = NULL;
    int found_d = -1;
    struct diff_op *ops = NULL;
    size_t op_count = 0;
    size_t op_cap = 0;

    *ops_out = NULL;
    *count_out = 0;

    while (prefix < a->count && prefix < b->count && diff_lines_eq(&a->lines[prefix], &b->lines[prefix], cfg)) {
        ++prefix;
    }
    while (
        suffix < (a->count - prefix)
        && suffix < (b->count - prefix)
        && diff_lines_eq(&a->lines[a->count - 1U - suffix], &b->lines[b->count - 1U - suffix], cfg)
    ) {
        ++suffix;
    }
    n = a->count - prefix - suffix;
    m = b->count - prefix - suffix;

    op_cap = a->count + b->count + 1U;
    ops = (struct diff_op *)malloc(op_cap * sizeof(*ops));
    if (ops == NULL) {
        return false;
    }
    for (size_t i = 0; i < prefix; ++i) {
        ops[op_count++] = (struct diff_op){DIFF_OP_KEEP, i, i};
    }

    if (n == 0 && m == 0) {
        /* Identical */
    } else if (n == 0) {
        for (size_t j = 0; j < m; ++j) {
            ops[op_count++] = (struct diff_op){DIFF_OP_INS, prefix, prefix + j};
        }
    } else if (m == 0) {
        for (size_t i = 0; i < n; ++i) {
            ops[op_count++] = (struct diff_op){DIFF_OP_DEL, prefix + i, prefix};
        }
    } else {
        size_t total_nm = n + m;

        max_d = total_nm > 512U ? 512 : (int)total_nm;
        v = (int *)calloc((size_t)(2 * max_d + 3), sizeof(int));
        traces = (int **)calloc((size_t)(max_d + 1), sizeof(int *));
        if (v != NULL && traces != NULL) {
            int off = max_d + 1;

            for (int d = 0; d <= max_d; ++d) {
                bool done = false;

                for (int k = -d; k <= d; k += 2) {
                    int x;
                    int y;

                    if (d == 0) {
                        x = 0;
                    } else if (k == -d || (k != d && v[off + k - 1] < v[off + k + 1])) {
                        x = v[off + k + 1];
                    } else {
                        x = v[off + k - 1] + 1;
                    }
                    y = x - k;
                    while (
                        x < (int)n
                        && y < (int)m
                        && diff_lines_eq(&a->lines[prefix + (size_t)x], &b->lines[prefix + (size_t)y], cfg)
                    ) {
                        ++x;
                        ++y;
                    }
                    v[off + k] = x;
                    if (x >= (int)n && y >= (int)m) {
                        done = true;
                        break;
                    }
                }
                traces[d] = (int *)malloc((size_t)(2 * d + 1) * sizeof(int));
                if (traces[d] == NULL) {
                    found_d = -1;
                    break;
                }
                memcpy(traces[d], &v[off - d], (size_t)(2 * d + 1) * sizeof(int));
                if (done) {
                    found_d = d;
                    break;
                }
            }
        }
        if (found_d >= 0) {
            size_t mid_start = op_count;
            int x = (int)n;
            int y = (int)m;

            for (int d = found_d; d > 0; --d) {
                int *prev = traces[d - 1];
                int k = x - y;
                int prev_k;
                int prev_x;
                int prev_y;
                int mid_x;
                int mid_y;

                if (k == -d || (k != d && prev[(k - 1) + (d - 1)] < prev[(k + 1) + (d - 1)])) {
                    prev_k = k + 1;
                    prev_x = prev[prev_k + (d - 1)];
                    prev_y = prev_x - prev_k;
                    mid_x = prev_x;
                    mid_y = prev_y + 1;
                } else {
                    prev_k = k - 1;
                    prev_x = prev[prev_k + (d - 1)];
                    prev_y = prev_x - prev_k;
                    mid_x = prev_x + 1;
                    mid_y = prev_y;
                }
                while (x > mid_x && y > mid_y) {
                    --x;
                    --y;
                    ops[op_count++] = (struct diff_op){
                        DIFF_OP_KEEP, prefix + (size_t)x, prefix + (size_t)y
                    };
                }
                if (mid_x > prev_x) {
                    ops[op_count++] = (struct diff_op){
                        DIFF_OP_DEL, prefix + (size_t)prev_x, prefix + (size_t)prev_y
                    };
                } else {
                    ops[op_count++] = (struct diff_op){
                        DIFF_OP_INS, prefix + (size_t)prev_x, prefix + (size_t)prev_y
                    };
                }
                x = prev_x;
                y = prev_y;
            }
            while (x > 0 && y > 0) {
                --x;
                --y;
                ops[op_count++] = (struct diff_op){
                    DIFF_OP_KEEP, prefix + (size_t)x, prefix + (size_t)y
                };
            }
            /* Reverse middle segment */
            for (size_t lo = mid_start, hi = op_count; lo + 1U < hi; ++lo, --hi) {
                struct diff_op tmp = ops[lo];

                ops[lo] = ops[hi - 1U];
                ops[hi - 1U] = tmp;
            }
        } else {
            /* Fallback for huge edit distance > 512 */
            for (size_t i = 0; i < n; ++i) {
                ops[op_count++] = (struct diff_op){DIFF_OP_DEL, prefix + i, prefix};
            }
            for (size_t j = 0; j < m; ++j) {
                ops[op_count++] = (struct diff_op){DIFF_OP_INS, prefix + n, prefix + j};
            }
        }
        if (traces != NULL) {
            for (int d = 0; d <= max_d; ++d) {
                free(traces[d]);
            }
            free(traces);
        }
        free(v);
    }

    for (size_t i = 0; i < suffix; ++i) {
        ops[op_count++] = (struct diff_op){
            DIFF_OP_KEEP, a->count - suffix + i, b->count - suffix + i
        };
    }
    *ops_out = ops;
    *count_out = op_count;
    return true;
}

static void diff_print_line(const char *prefix, const struct diff_line *ln)
{
    (void)fputs(prefix, stdout);
    if (ln->len > 0) {
        (void)fwrite(ln->raw, 1, ln->len, stdout);
    }
    (void)putchar('\n');
    if (!ln->had_nl) {
        (void)fputs("\\ No newline at end of file\n", stdout);
    }
}

static void diff_emit_normal(const struct diff_file *a, const struct diff_file *b, const struct diff_op *ops, size_t n)
{
    size_t i = 0;

    while (i < n) {
        size_t a_start;
        size_t b_start;
        size_t del_cnt = 0;
        size_t ins_cnt = 0;
        size_t start;

        if (ops[i].kind == DIFF_OP_KEEP) {
            ++i;
            continue;
        }
        start = i;
        a_start = ops[i].a_idx;
        b_start = ops[i].b_idx;
        while (i < n && ops[i].kind != DIFF_OP_KEEP) {
            if (ops[i].kind == DIFF_OP_DEL) {
                if (del_cnt == 0) a_start = ops[i].a_idx;
                ++del_cnt;
            } else {
                if (ins_cnt == 0) b_start = ops[i].b_idx;
                ++ins_cnt;
            }
            ++i;
        }
        if (del_cnt > 0 && ins_cnt > 0) {
            if (del_cnt == 1) (void)printf("%zu", a_start + 1U);
            else (void)printf("%zu,%zu", a_start + 1U, a_start + del_cnt);
            (void)putchar('c');
            if (ins_cnt == 1) (void)printf("%zu\n", b_start + 1U);
            else (void)printf("%zu,%zu\n", b_start + 1U, b_start + ins_cnt);
        } else if (del_cnt > 0) {
            if (del_cnt == 1) (void)printf("%zu", a_start + 1U);
            else (void)printf("%zu,%zu", a_start + 1U, a_start + del_cnt);
            (void)printf("d%zu\n", b_start);
        } else {
            (void)printf("%zua", a_start);
            if (ins_cnt == 1) (void)printf("%zu\n", b_start + 1U);
            else (void)printf("%zu,%zu\n", b_start + 1U, b_start + ins_cnt);
        }
        for (size_t k = start; k < i; ++k) {
            if (ops[k].kind == DIFF_OP_DEL) {
                diff_print_line("< ", &a->lines[ops[k].a_idx]);
            }
        }
        if (del_cnt > 0 && ins_cnt > 0) {
            (void)fputs("---\n", stdout);
        }
        for (size_t k = start; k < i; ++k) {
            if (ops[k].kind == DIFF_OP_INS) {
                diff_print_line("> ", &b->lines[ops[k].b_idx]);
            }
        }
    }
}

static void diff_emit_ed(const struct diff_file *b, const struct diff_op *ops, size_t n)
{
    struct hunk {
        size_t a_start;
        size_t del_cnt;
        size_t ins_start;
        size_t ins_cnt;
        size_t op_start;
        size_t op_end;
    };
    struct hunk *hunks = NULL;
    size_t hcount = 0;
    size_t hcap = 0;
    size_t i = 0;

    while (i < n) {
        size_t start;
        size_t a_start;
        size_t del_cnt = 0;
        size_t ins_cnt = 0;

        if (ops[i].kind == DIFF_OP_KEEP) {
            ++i;
            continue;
        }
        start = i;
        a_start = ops[i].a_idx;
        while (i < n && ops[i].kind != DIFF_OP_KEEP) {
            if (ops[i].kind == DIFF_OP_DEL) {
                if (del_cnt == 0) a_start = ops[i].a_idx;
                ++del_cnt;
            } else {
                ++ins_cnt;
            }
            ++i;
        }
        if (hcount == hcap) {
            size_t ncap = hcap == 0 ? 16U : hcap * 2U;
            struct hunk *nh = (struct hunk *)realloc(hunks, ncap * sizeof(*nh));

            if (nh == NULL) {
                free(hunks);
                return;
            }
            hunks = nh;
            hcap = ncap;
        }
        hunks[hcount++] = (struct hunk){a_start, del_cnt, 0, ins_cnt, start, i};
    }
    for (size_t h = hcount; h > 0; --h) {
        const struct hunk *hk = &hunks[h - 1U];

        if (hk->del_cnt > 0 && hk->ins_cnt > 0) {
            if (hk->del_cnt == 1) (void)printf("%zuc\n", hk->a_start + 1U);
            else (void)printf("%zu,%zuc\n", hk->a_start + 1U, hk->a_start + hk->del_cnt);
        } else if (hk->del_cnt > 0) {
            if (hk->del_cnt == 1) (void)printf("%zud\n", hk->a_start + 1U);
            else (void)printf("%zu,%zud\n", hk->a_start + 1U, hk->a_start + hk->del_cnt);
        } else {
            (void)printf("%zua\n", hk->a_start);
        }
        if (hk->ins_cnt > 0) {
            for (size_t k = hk->op_start; k < hk->op_end; ++k) {
                if (ops[k].kind == DIFF_OP_INS) {
                    const struct diff_line *ln = &b->lines[ops[k].b_idx];

                    if (ln->len == 1U && ln->raw[0] == '.') {
                        (void)fputs("..\n.\ns/.//\na\n", stdout);
                    } else {
                        if (ln->len > 0) (void)fwrite(ln->raw, 1, ln->len, stdout);
                        (void)putchar('\n');
                    }
                }
            }
            (void)fputs(".\n", stdout);
        }
    }
    free(hunks);
}

static void diff_emit_unified(
    const char *path_a,
    const char *path_b,
    const struct diff_file *a,
    const struct diff_file *b,
    const struct diff_op *ops,
    size_t n,
    size_t ctx
)
{
    size_t i = 0;

    (void)printf("--- %s\n+++ %s\n", path_a, path_b);
    while (i < n) {
        size_t first_chg = i;
        size_t h_start;
        size_t h_end;
        size_t last_chg;
        size_t a_cnt = 0;
        size_t b_cnt = 0;
        size_t a_first = 0;
        size_t b_first = 0;
        bool has_a = false;
        bool has_b = false;

        while (first_chg < n && ops[first_chg].kind == DIFF_OP_KEEP) {
            ++first_chg;
        }
        if (first_chg >= n) {
            break;
        }
        h_start = first_chg > ctx ? (first_chg - ctx) : 0;
        last_chg = first_chg;
        for (size_t scan = first_chg; scan < n; ++scan) {
            if (ops[scan].kind != DIFF_OP_KEEP) {
                last_chg = scan;
            } else if (scan - last_chg > ctx * 2U) {
                break;
            }
        }
        h_end = last_chg + 1U + ctx;
        if (h_end > n) {
            h_end = n;
        }
        for (size_t k = h_start; k < h_end; ++k) {
            if (ops[k].kind != DIFF_OP_INS) {
                if (!has_a) {
                    a_first = ops[k].a_idx;
                    has_a = true;
                }
                ++a_cnt;
            }
            if (ops[k].kind != DIFF_OP_DEL) {
                if (!has_b) {
                    b_first = ops[k].b_idx;
                    has_b = true;
                }
                ++b_cnt;
            }
        }
        if (!has_a) {
            a_first = ops[h_start].a_idx;
        }
        if (!has_b) {
            b_first = ops[h_start].b_idx;
        }
        (void)printf(
            "@@ -%zu,%zu +%zu,%zu @@\n",
            a_cnt == 0 ? a_first : (a_first + 1U), a_cnt,
            b_cnt == 0 ? b_first : (b_first + 1U), b_cnt
        );
        for (size_t k = h_start; k < h_end; ++k) {
            if (ops[k].kind == DIFF_OP_KEEP) {
                diff_print_line(" ", &a->lines[ops[k].a_idx]);
            } else if (ops[k].kind == DIFF_OP_DEL) {
                diff_print_line("-", &a->lines[ops[k].a_idx]);
            } else {
                diff_print_line("+", &b->lines[ops[k].b_idx]);
            }
        }
        i = h_end;
    }
}

static void diff_emit_context(
    const char *path_a,
    const char *path_b,
    const struct diff_file *a,
    const struct diff_file *b,
    const struct diff_op *ops,
    size_t n,
    size_t ctx
)
{
    size_t i = 0;

    (void)printf("*** %s\n--- %s\n", path_a, path_b);
    while (i < n) {
        size_t first_chg = i;
        size_t h_start;
        size_t h_end;
        size_t last_chg;
        size_t a_cnt = 0;
        size_t b_cnt = 0;
        size_t a_first = 0;
        size_t b_first = 0;
        bool has_a = false;
        bool has_b = false;
        bool any_del = false;
        bool any_ins = false;

        while (first_chg < n && ops[first_chg].kind == DIFF_OP_KEEP) ++first_chg;
        if (first_chg >= n) break;
        h_start = first_chg > ctx ? (first_chg - ctx) : 0;
        last_chg = first_chg;
        for (size_t scan = first_chg; scan < n; ++scan) {
            if (ops[scan].kind != DIFF_OP_KEEP) last_chg = scan;
            else if (scan - last_chg > ctx * 2U) break;
        }
        h_end = last_chg + 1U + ctx;
        if (h_end > n) h_end = n;
        for (size_t k = h_start; k < h_end; ++k) {
            if (ops[k].kind == DIFF_OP_DEL) any_del = true;
            if (ops[k].kind == DIFF_OP_INS) any_ins = true;
            if (ops[k].kind != DIFF_OP_INS) {
                if (!has_a) { a_first = ops[k].a_idx; has_a = true; }
                ++a_cnt;
            }
            if (ops[k].kind != DIFF_OP_DEL) {
                if (!has_b) { b_first = ops[k].b_idx; has_b = true; }
                ++b_cnt;
            }
        }
        if (!has_a) {
            a_first = ops[h_start].a_idx;
        }
        if (!has_b) {
            b_first = ops[h_start].b_idx;
        }
        (void)fputs("***************\n", stdout);
        if (a_cnt <= 1) (void)printf("*** %zu ****\n", a_cnt == 0 ? a_first : a_first + 1U);
        else (void)printf("*** %zu,%zu ****\n", a_first + 1U, a_first + a_cnt);
        if (any_del) {
            for (size_t k = h_start; k < h_end; ) {
                if (ops[k].kind == DIFF_OP_KEEP) {
                    diff_print_line("  ", &a->lines[ops[k].a_idx]);
                    ++k;
                } else {
                    size_t run = k;
                    bool rdel = false;
                    bool rins = false;

                    while (run < h_end && ops[run].kind != DIFF_OP_KEEP) {
                        if (ops[run].kind == DIFF_OP_DEL) rdel = true;
                        else rins = true;
                        ++run;
                    }
                    for (size_t j = k; j < run; ++j) {
                        if (ops[j].kind == DIFF_OP_DEL) {
                            diff_print_line(rdel && rins ? "! " : "- ", &a->lines[ops[j].a_idx]);
                        }
                    }
                    k = run;
                }
            }
        }
        if (b_cnt <= 1) (void)printf("--- %zu ----\n", b_cnt == 0 ? b_first : b_first + 1U);
        else (void)printf("--- %zu,%zu ----\n", b_first + 1U, b_first + b_cnt);
        if (any_ins) {
            for (size_t k = h_start; k < h_end; ) {
                if (ops[k].kind == DIFF_OP_KEEP) {
                    diff_print_line("  ", &b->lines[ops[k].b_idx]);
                    ++k;
                } else {
                    size_t run = k;
                    bool rdel = false;
                    bool rins = false;

                    while (run < h_end && ops[run].kind != DIFF_OP_KEEP) {
                        if (ops[run].kind == DIFF_OP_DEL) rdel = true;
                        else rins = true;
                        ++run;
                    }
                    for (size_t j = k; j < run; ++j) {
                        if (ops[j].kind == DIFF_OP_INS) {
                            diff_print_line(rdel && rins ? "! " : "+ ", &b->lines[ops[j].b_idx]);
                        }
                    }
                    k = run;
                }
            }
        }
        i = h_end;
    }
}

static int diff_files(const char *path_a, const char *path_b, const struct diff_cfg *cfg)
{
    struct diff_file fa;
    struct diff_file fb;
    struct diff_op *ops = NULL;
    size_t op_count = 0;
    bool differs = false;

    if (!diff_read_file(path_a, cfg, &fa)) {
        return 2;
    }
    if (!diff_read_file(path_b, cfg, &fb)) {
        diff_file_free(&fa);
        return 2;
    }
    if (!diff_compute_ses(&fa, &fb, cfg, &ops, &op_count)) {
        diff_file_free(&fa);
        diff_file_free(&fb);
        return 2;
    }
    for (size_t i = 0; i < op_count; ++i) {
        if (ops[i].kind != DIFF_OP_KEEP) {
            differs = true;
            break;
        }
    }
    if (differs) {
        if (cfg->fmt == DIFF_FMT_BRIEF) {
            (void)printf("Files %s and %s differ\n", path_a, path_b);
        } else if (cfg->fmt == DIFF_FMT_UNIFIED) {
            diff_emit_unified(path_a, path_b, &fa, &fb, ops, op_count, (size_t)cfg->context_lines);
        } else if (cfg->fmt == DIFF_FMT_CONTEXT) {
            diff_emit_context(path_a, path_b, &fa, &fb, ops, op_count, (size_t)cfg->context_lines);
        } else if (cfg->fmt == DIFF_FMT_ED) {
            diff_emit_ed(&fb, ops, op_count);
        } else {
            diff_emit_normal(&fa, &fb, ops, op_count);
        }
    }
    free(ops);
    diff_file_free(&fa);
    diff_file_free(&fb);
    return differs ? 1 : 0;
}

static int diff_cmp_strptr(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static bool diff_read_dir(const char *dir, char ***names_out, size_t *count_out)
{
    DIR *dp = opendir(dir);
    char **names = NULL;
    size_t count = 0;
    size_t cap = 0;
    struct dirent *de;

    *names_out = NULL;
    *count_out = 0;
    if (dp == NULL) {
        (void)fprintf(stderr, "diff: %s: %s\n", dir, strerror(errno));
        return false;
    }
    while ((de = readdir(dp)) != NULL) {
        char *dup;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        if (count == cap) {
            size_t ncap = cap == 0 ? 16U : cap * 2U;
            char **nn = (char **)realloc(names, ncap * sizeof(*nn));

            if (nn == NULL) {
                (void)closedir(dp);
                for (size_t i = 0; i < count; ++i) free(names[i]);
                free(names);
                return false;
            }
            names = nn;
            cap = ncap;
        }
        dup = strdup(de->d_name);
        if (dup == NULL) {
            (void)closedir(dp);
            for (size_t i = 0; i < count; ++i) free(names[i]);
            free(names);
            return false;
        }
        names[count++] = dup;
    }
    (void)closedir(dp);
    if (count > 1U) {
        qsort(names, count, sizeof(*names), diff_cmp_strptr);
    }
    *names_out = names;
    *count_out = count;
    return true;
}

static int diff_dirs(const char *dir_a, const char *dir_b, const struct diff_cfg *cfg, int depth)
{
    char **na = NULL;
    char **nb = NULL;
    size_t ca = 0;
    size_t cb = 0;
    size_t ia = 0;
    size_t ib = 0;
    int rc = 0;

    if (depth > 64) {
        return 2;
    }
    if (!diff_read_dir(dir_a, &na, &ca)) {
        return 2;
    }
    if (!diff_read_dir(dir_b, &nb, &cb)) {
        for (size_t i = 0; i < ca; ++i) free(na[i]);
        free(na);
        return 2;
    }
    while (ia < ca || ib < cb) {
        int cmp;

        if (ia >= ca) cmp = 1;
        else if (ib >= cb) cmp = -1;
        else cmp = strcmp(na[ia], nb[ib]);

        if (cmp < 0) {
            (void)printf("Only in %s: %s\n", dir_a, na[ia]);
            if (rc == 0) rc = 1;
            ++ia;
        } else if (cmp > 0) {
            (void)printf("Only in %s: %s\n", dir_b, nb[ib]);
            if (rc == 0) rc = 1;
            ++ib;
        } else {
            char *pa = xu_join_path(dir_a, na[ia]);
            char *pb = xu_join_path(dir_b, nb[ib]);
            struct stat sa;
            struct stat sb;

            if (pa == NULL || pb == NULL) {
                rc = 2;
            } else if (stat(pa, &sa) != 0 || stat(pb, &sb) != 0) {
                (void)fprintf(stderr, "diff: stat error on %s or %s\n", pa, pb);
                rc = 2;
            } else if (S_ISDIR(sa.st_mode) && S_ISDIR(sb.st_mode)) {
                if (cfg->recursive) {
                    int sub = diff_dirs(pa, pb, cfg, depth + 1);

                    if (sub > rc) rc = sub;
                } else {
                    (void)printf("Common subdirectories: %s and %s\n", pa, pb);
                }
            } else if (S_ISDIR(sa.st_mode) != S_ISDIR(sb.st_mode)) {
                (void)printf(
                    "File %s is a %s while file %s is a %s\n",
                    pa, S_ISDIR(sa.st_mode) ? "directory" : "regular file",
                    pb, S_ISDIR(sb.st_mode) ? "directory" : "regular file"
                );
                if (rc == 0) rc = 1;
            } else {
                int sub = diff_files(pa, pb, cfg);

                if (sub > rc) rc = sub;
            }
            free(pa);
            free(pb);
            ++ia;
            ++ib;
        }
    }
    for (size_t i = 0; i < ca; ++i) free(na[i]);
    for (size_t i = 0; i < cb; ++i) free(nb[i]);
    free(na);
    free(nb);
    return rc;
}

int xu_cmd_diff(int argc, char **argv)
{
    struct diff_cfg cfg;
    int opt;
    const char *p1;
    const char *p2;
    struct stat s1;
    struct stat s2;
    bool d1 = false;
    bool d2 = false;
    int rc;

    memset(&cfg, 0, sizeof(cfg));
    cfg.fmt = DIFF_FMT_NORMAL;
    cfg.context_lines = 3;

    xu_reset_getopt();
    while ((opt = getopt(argc, argv,
#ifdef __GLIBC__
        "+"
#endif
        "bcC:eiqruU:w")) != -1) {
        int64_t v = 0;

        switch (opt) {
        case 'b': cfg.ignore_space_change = true; break;
        case 'w': cfg.ignore_all_space = true; break;
        case 'i': cfg.ignore_case = true; break;
        case 'r': cfg.recursive = true; break;
        case 'q': cfg.fmt = DIFF_FMT_BRIEF; break;
        case 'e': cfg.fmt = DIFF_FMT_ED; break;
        case 'u':
            cfg.fmt = DIFF_FMT_UNIFIED;
            cfg.context_lines = 3;
            break;
        case 'U':
            if (!xu_parse_i64(optarg, &v) || v < 0 || v > 1000) {
                (void)fprintf(stderr, "diff: invalid context count '%s'\n", optarg);
                return 2;
            }
            cfg.fmt = DIFF_FMT_UNIFIED;
            cfg.context_lines = (int)v;
            break;
        case 'c':
            cfg.fmt = DIFF_FMT_CONTEXT;
            cfg.context_lines = 3;
            break;
        case 'C':
            if (!xu_parse_i64(optarg, &v) || v < 0 || v > 1000) {
                (void)fprintf(stderr, "diff: invalid context count '%s'\n", optarg);
                return 2;
            }
            cfg.fmt = DIFF_FMT_CONTEXT;
            cfg.context_lines = (int)v;
            break;
        default:
            (void)fprintf(stderr, "diff: invalid option -%c\n", optopt);
            return 2;
        }
    }
    if (argc - optind != 2) {
        (void)fprintf(stderr, "diff: usage: diff [-bcC e i q r u U w] file1 file2\n");
        return 2;
    }
    p1 = argv[optind];
    p2 = argv[optind + 1];
    if (strcmp(p1, "-") == 0 && strcmp(p2, "-") == 0) {
        return 0;
    }
    if (strcmp(p1, "-") != 0 && stat(p1, &s1) == 0 && S_ISDIR(s1.st_mode)) d1 = true;
    if (strcmp(p2, "-") != 0 && stat(p2, &s2) == 0 && S_ISDIR(s2.st_mode)) d2 = true;

    if (d1 && d2) {
        rc = diff_dirs(p1, p2, &cfg, 0);
    } else if (d1 && strcmp(p2, "-") != 0) {
        char *joined = xu_join_path(p1, xu_basename_ptr(p2));

        rc = joined != NULL ? diff_files(joined, p2, &cfg) : 2;
        free(joined);
    } else if (d2 && strcmp(p1, "-") != 0) {
        char *joined = xu_join_path(p2, xu_basename_ptr(p1));

        rc = joined != NULL ? diff_files(p1, joined, &cfg) : 2;
        free(joined);
    } else {
        rc = diff_files(p1, p2, &cfg);
    }
    (void)fflush(stdout);
    return rc;
}
