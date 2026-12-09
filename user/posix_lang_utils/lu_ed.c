#include "user/posix_lang_utils/lu_core.h"

#include <ctype.h>
#include <errno.h>
#include <regex.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ed_line {
    char *text; /* NUL-terminated, without trailing newline */
    bool marked_global;
};

struct ed_state {
    struct ed_line *lines;
    size_t count;
    size_t cap;
    size_t dot; /* 1-based; 0 when empty */

    struct ed_line *undo_lines;
    size_t undo_count;
    size_t undo_dot;
    bool has_undo;

    size_t marks[26];
    char filename[256];
    char last_re[256];
    char last_repl[256];
    char last_err[128];
    char prompt[64];

    bool dirty;
    bool warn_quit;
    bool silent;
    bool help_mode;
    bool show_prompt;
    bool quit;
    int exit_status;
};

static char *ed_strdup(const char *s, size_t len)
{
    char *p = (char *)malloc(len + 1U);

    if (p != NULL) {
        if (len > 0) {
            memcpy(p, s, len);
        }
        p[len] = '\0';
    }
    return p;
}

static void ed_free_lines(struct ed_line *arr, size_t n)
{
    if (arr == NULL) {
        return;
    }
    for (size_t i = 0; i < n; ++i) {
        free(arr[i].text);
    }
    free(arr);
}

static void ed_error(struct ed_state *ed, const char *msg)
{
    size_t len = strlen(msg);

    if (len >= sizeof(ed->last_err)) {
        len = sizeof(ed->last_err) - 1U;
    }
    memcpy(ed->last_err, msg, len);
    ed->last_err[len] = '\0';
    (void)puts("?");
    if (ed->help_mode) {
        (void)puts(ed->last_err);
    }
    (void)fflush(stdout);
}

static bool ed_save_undo(struct ed_state *ed)
{
    struct ed_line *copy = NULL;

    if (ed->count > 0) {
        copy = (struct ed_line *)calloc(ed->count, sizeof(*copy));
        if (copy == NULL) {
            return false;
        }
        for (size_t i = 0; i < ed->count; ++i) {
            copy[i].text = ed_strdup(ed->lines[i].text, strlen(ed->lines[i].text));
            if (copy[i].text == NULL) {
                ed_free_lines(copy, i);
                return false;
            }
        }
    }
    ed_free_lines(ed->undo_lines, ed->undo_count);
    ed->undo_lines = copy;
    ed->undo_count = ed->count;
    ed->undo_dot = ed->dot;
    ed->has_undo = true;
    return true;
}

static bool ed_ensure_cap(struct ed_state *ed, size_t need)
{
    if (need <= ed->cap) {
        return true;
    }
    size_t ncap = ed->cap == 0 ? 32U : ed->cap;

    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            return false;
        }
        ncap *= 2U;
    }
    {
        struct ed_line *nl = (struct ed_line *)realloc(ed->lines, ncap * sizeof(*nl));

        if (nl == NULL) {
            return false;
        }
        ed->lines = nl;
        ed->cap = ncap;
        return true;
    }
}

static bool ed_insert_lines(
    struct ed_state *ed,
    size_t after_line, /* 0..count */
    char **new_texts,
    size_t n_new
)
{
    if (n_new == 0) {
        return true;
    }
    if (!ed_ensure_cap(ed, ed->count + n_new)) {
        return false;
    }
    if (after_line < ed->count) {
        memmove(
            &ed->lines[after_line + n_new],
            &ed->lines[after_line],
            (ed->count - after_line) * sizeof(*ed->lines)
        );
    }
    for (size_t i = 0; i < n_new; ++i) {
        ed->lines[after_line + i].text = new_texts[i];
        ed->lines[after_line + i].marked_global = false;
    }
    for (int m = 0; m < 26; ++m) {
        if (ed->marks[m] > after_line) {
            ed->marks[m] += n_new;
        }
    }
    ed->count += n_new;
    ed->dot = after_line + n_new;
    ed->dirty = true;
    return true;
}

static void ed_delete_range(struct ed_state *ed, size_t a1, size_t a2)
{
    size_t n = a2 - a1 + 1U;

    for (size_t i = a1 - 1U; i < a2; ++i) {
        free(ed->lines[i].text);
    }
    if (a2 < ed->count) {
        memmove(
            &ed->lines[a1 - 1U],
            &ed->lines[a2],
            (ed->count - a2) * sizeof(*ed->lines)
        );
    }
    ed->count -= n;
    for (int m = 0; m < 26; ++m) {
        if (ed->marks[m] >= a1 && ed->marks[m] <= a2) {
            ed->marks[m] = 0;
        } else if (ed->marks[m] > a2) {
            ed->marks[m] -= n;
        }
    }
    if (ed->count == 0) {
        ed->dot = 0;
    } else if (a1 <= ed->count) {
        ed->dot = a1;
    } else {
        ed->dot = ed->count;
    }
    ed->dirty = true;
}

static bool ed_read_file_into(struct ed_state *ed, const char *path, size_t after_line, bool replace)
{
    FILE *fp = fopen(path, "r");
    char *lbuf = NULL;
    size_t lcap = 0;
    size_t llen = 0;
    char **arr = NULL;
    size_t n = 0;
    size_t cap = 0;
    size_t total_bytes = 0;
    int r;

    if (fp == NULL) {
        ed_error(ed, "cannot open input file");
        return false;
    }
    while ((r = lu_read_line(fp, &lbuf, &lcap, &llen)) > 0) {
        total_bytes += llen;
        size_t slen = (llen > 0 && lbuf[llen - 1U] == '\n') ? llen - 1U : llen;
        char *copy = ed_strdup(lbuf, slen);

        if (copy == NULL) {
            r = -1;
            break;
        }
        if (n == cap) {
            size_t ncap = cap == 0 ? 32U : cap * 2U;
            char **na = (char **)realloc(arr, ncap * sizeof(*na));

            if (na == NULL) {
                free(copy);
                r = -1;
                break;
            }
            arr = na;
            cap = ncap;
        }
        arr[n++] = copy;
    }
    free(lbuf);
    (void)fclose(fp);
    if (r < 0) {
        for (size_t i = 0; i < n; ++i) free(arr[i]);
        free(arr);
        ed_error(ed, "read error");
        return false;
    }
    if (replace) {
        ed_free_lines(ed->lines, ed->count);
        ed->lines = NULL;
        ed->count = 0;
        ed->cap = 0;
        ed->dot = 0;
        memset(ed->marks, 0, sizeof(ed->marks));
        after_line = 0;
    }
    if (!ed_insert_lines(ed, after_line, arr, n)) {
        for (size_t i = 0; i < n; ++i) free(arr[i]);
        free(arr);
        ed_error(ed, "out of memory");
        return false;
    }
    free(arr);
    if (replace) {
        ed->dirty = false;
    }
    if (!ed->silent) {
        (void)printf("%zu\n", total_bytes);
        (void)fflush(stdout);
    }
    return true;
}

static bool ed_write_range(
    struct ed_state *ed,
    const char *path,
    size_t a1,
    size_t a2,
    bool append
)
{
    FILE *fp = fopen(path, append ? "a" : "w");
    size_t total_bytes = 0;

    if (fp == NULL) {
        ed_error(ed, "cannot open output file");
        return false;
    }
    if (ed->count > 0 && a1 >= 1 && a2 >= a1 && a2 <= ed->count) {
        for (size_t i = a1 - 1U; i < a2; ++i) {
            size_t len = strlen(ed->lines[i].text);

            if (
                (len > 0 && fwrite(ed->lines[i].text, 1U, len, fp) != len)
                || fputc('\n', fp) == EOF
            ) {
                (void)fclose(fp);
                ed_error(ed, "write error");
                return false;
            }
            total_bytes += len + 1U;
        }
    }
    if (fclose(fp) != 0) {
        ed_error(ed, "write error");
        return false;
    }
    if (!append && (ed->count == 0 || (a1 == 1 && a2 == ed->count))) {
        ed->dirty = false;
    }
    if (!ed->silent) {
        (void)printf("%zu\n", total_bytes);
        (void)fflush(stdout);
    }
    return true;
}

static bool ed_extract_delim(const char **p_io, char delim, char *out, size_t cap)
{
    const char *p = *p_io;
    size_t len = 0;

    while (*p != '\0' && *p != delim) {
        if (*p == '\\' && p[1] != '\0') {
            if (p[1] == delim) {
                if (len + 1U < cap) {
                    out[len++] = delim;
                }
                p += 2;
                continue;
            }
            if (len + 2U < cap) {
                out[len++] = p[0];
                out[len++] = p[1];
            }
            p += 2;
            continue;
        }
        if (len + 1U < cap) {
            out[len++] = *p;
        }
        ++p;
    }
    out[len] = '\0';
    if (*p == delim) {
        ++p;
    }
    *p_io = p;
    return true;
}

static bool ed_regex_search(
    struct ed_state *ed,
    const char *pattern,
    bool forward,
    size_t *line_out
)
{
    regex_t re;
    const char *pat = pattern[0] != '\0' ? pattern : ed->last_re;

    if (pat[0] == '\0' || ed->count == 0) {
        return false;
    }
    if (pattern[0] != '\0') {
        size_t plen = strlen(pattern);

        if (plen >= sizeof(ed->last_re)) plen = sizeof(ed->last_re) - 1U;
        memcpy(ed->last_re, pattern, plen);
        ed->last_re[plen] = '\0';
    }
    if (regcomp(&re, pat, 0) != 0) {
        return false;
    }
    for (size_t step = 1; step <= ed->count; ++step) {
        size_t idx;

        if (forward) {
            idx = ((ed->dot == 0 ? 0 : ed->dot - 1U) + step) % ed->count;
        } else {
            size_t base = ed->dot == 0 ? 0 : ed->dot - 1U;

            idx = (base + ed->count - (step % ed->count)) % ed->count;
        }
        if (regexec(&re, ed->lines[idx].text, 0, NULL, 0) == 0) {
            regfree(&re);
            *line_out = idx + 1U;
            return true;
        }
    }
    regfree(&re);
    return false;
}

static int ed_parse_addr(struct ed_state *ed, const char **p_io, size_t *out)
{
    const char *p = *p_io;
    long val = -1;
    bool has_base = false;

    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p == '.') {
        val = (long)ed->dot;
        has_base = true;
        ++p;
    } else if (*p == '$') {
        val = (long)ed->count;
        has_base = true;
        ++p;
    } else if (isdigit((unsigned char)*p)) {
        val = 0;
        while (isdigit((unsigned char)*p)) {
            if (val < 100000000L) {
                val = val * 10L + (*p - '0');
            }
            ++p;
        }
        has_base = true;
    } else if (*p == '/' || *p == '?') {
        char delim = *p++;
        char pat[256];
        size_t found = 0;

        (void)ed_extract_delim(&p, delim, pat, sizeof(pat));
        if (!ed_regex_search(ed, pat, delim == '/', &found)) {
            return -1;
        }
        val = (long)found;
        has_base = true;
    } else if (*p == '\'' && p[1] >= 'a' && p[1] <= 'z') {
        size_t m = ed->marks[p[1] - 'a'];

        if (m == 0 || m > ed->count) {
            return -1;
        }
        val = (long)m;
        has_base = true;
        p += 2;
    } else if (*p == '+' || *p == '-') {
        val = (long)ed->dot;
        has_base = true;
    }

    if (!has_base) {
        return 0; /* no address present */
    }
    while (*p == '+' || *p == '-' || *p == ' ' || *p == '\t') {
        if (*p == ' ' || *p == '\t') {
            ++p;
            continue;
        }
        int sign = (*p == '+') ? 1 : -1;
        long delta = 1;

        ++p;
        if (isdigit((unsigned char)*p)) {
            delta = 0;
            while (isdigit((unsigned char)*p)) {
                if (delta < 100000000L) {
                    delta = delta * 10L + (*p - '0');
                }
                ++p;
            }
        }
        val += sign * delta;
    }
    if (val < 0 || (size_t)val > ed->count) {
        return -1;
    }
    *p_io = p;
    *out = (size_t)val;
    return 1;
}

static void ed_print_line(const struct ed_state *ed, size_t idx, char style)
{
    const char *s = ed->lines[idx].text;

    if (style == 'n') {
        (void)printf("%zu\t%s\n", idx + 1U, s);
    } else if (style == 'l') {
        for (const char *p = s; *p != '\0'; ++p) {
            unsigned char c = (unsigned char)*p;

            if (c == '\\') (void)fputs("\\\\", stdout);
            else if (c == '$') (void)fputs("\\$", stdout);
            else if (c == '\t') (void)fputs("\\t", stdout);
            else if (c == '\b') (void)fputs("\\b", stdout);
            else if (c < 0x20U || c >= 0x7FU) (void)printf("\\%03o", c);
            else (void)putchar((int)c);
        }
        (void)puts("$");
    } else {
        (void)puts(s);
    }
}

static bool ed_collect_input(FILE *in, char ***arr_out, size_t *count_out)
{
    char **arr = NULL;
    size_t n = 0;
    size_t cap = 0;
    char *lbuf = NULL;
    size_t lcap = 0;
    size_t llen = 0;
    int r;

    while ((r = lu_read_line(in, &lbuf, &lcap, &llen)) > 0) {
        size_t slen = (llen > 0 && lbuf[llen - 1U] == '\n') ? llen - 1U : llen;

        if (slen == 1U && lbuf[0] == '.') {
            break;
        }
        char *copy = ed_strdup(lbuf, slen);

        if (copy == NULL) {
            r = -1;
            break;
        }
        if (n == cap) {
            size_t ncap = cap == 0 ? 16U : cap * 2U;
            char **na = (char **)realloc(arr, ncap * sizeof(*na));

            if (na == NULL) {
                free(copy);
                r = -1;
                break;
            }
            arr = na;
            cap = ncap;
        }
        arr[n++] = copy;
    }
    free(lbuf);
    if (r < 0) {
        for (size_t i = 0; i < n; ++i) free(arr[i]);
        free(arr);
        return false;
    }
    *arr_out = arr;
    *count_out = n;
    return true;
}

static bool ed_subst_line(
    const regex_t *re,
    const char *src,
    const char *repl,
    bool global,
    size_t nth,
    char **out_text,
    bool *matched_out
)
{
    size_t cap = strlen(src) + 64U;
    char *dst = (char *)malloc(cap);
    size_t dlen = 0;
    const char *p = src;
    size_t occ = 0;
    bool matched = false;
    int eflags = 0;

    if (dst == NULL) {
        return false;
    }
    while (*p != '\0' || occ == 0) {
        regmatch_t pm[10];

        if (regexec(re, p, 10, pm, eflags) != 0) {
            break;
        }
        ++occ;
        bool do_rep = global || (occ == nth);
        size_t prefix = (size_t)pm[0].rm_so;
        size_t mlen = (size_t)(pm[0].rm_eo - pm[0].rm_so);

        if (dlen + prefix + 1U > cap) {
            cap = (dlen + prefix + 64U) * 2U;
            char *nd = (char *)realloc(dst, cap);
            if (nd == NULL) { free(dst); return false; }
            dst = nd;
        }
        if (prefix > 0) {
            memcpy(dst + dlen, p, prefix);
            dlen += prefix;
        }
        if (do_rep) {
            matched = true;
            for (const char *r = repl; *r != '\0'; ++r) {
                const char *ins = NULL;
                size_t ilen = 0;
                char lit = 0;

                if (*r == '&') {
                    ins = p + pm[0].rm_so;
                    ilen = mlen;
                } else if (*r == '\\' && r[1] != '\0') {
                    ++r;
                    if (*r >= '1' && *r <= '9') {
                        int g = *r - '0';
                        if (pm[g].rm_so >= 0 && pm[g].rm_eo >= pm[g].rm_so) {
                            ins = p + pm[g].rm_so;
                            ilen = (size_t)(pm[g].rm_eo - pm[g].rm_so);
                        }
                    } else {
                        lit = *r;
                        ins = &lit;
                        ilen = 1U;
                    }
                } else {
                    lit = *r;
                    ins = &lit;
                    ilen = 1U;
                }
                if (ilen > 0) {
                    if (dlen + ilen + 1U > cap) {
                        cap = (dlen + ilen + 64U) * 2U;
                        char *nd = (char *)realloc(dst, cap);
                        if (nd == NULL) { free(dst); return false; }
                        dst = nd;
                    }
                    memcpy(dst + dlen, ins, ilen);
                    dlen += ilen;
                }
            }
        } else {
            if (dlen + mlen + 1U > cap) {
                cap = (dlen + mlen + 64U) * 2U;
                char *nd = (char *)realloc(dst, cap);
                if (nd == NULL) { free(dst); return false; }
                dst = nd;
            }
            if (mlen > 0) {
                memcpy(dst + dlen, p + pm[0].rm_so, mlen);
                dlen += mlen;
            }
        }
        p += pm[0].rm_eo;
        eflags = REG_NOTBOL;
        if (!global && matched) {
            break;
        }
        if (mlen == 0) {
            if (*p == '\0') {
                break;
            }
            if (dlen + 2U > cap) {
                cap = (dlen + 64U) * 2U;
                char *nd = (char *)realloc(dst, cap);
                if (nd == NULL) { free(dst); return false; }
                dst = nd;
            }
            dst[dlen++] = *p++;
        }
    }
    {
        size_t tail = strlen(p);

        if (dlen + tail + 1U > cap) {
            char *nd = (char *)realloc(dst, dlen + tail + 1U);
            if (nd == NULL) { free(dst); return false; }
            dst = nd;
        }
        memcpy(dst + dlen, p, tail + 1U);
    }
    *out_text = dst;
    *matched_out = matched;
    return true;
}

static bool ed_exec_cmd(struct ed_state *ed, const char *cmdline, FILE *in, bool in_global);

static bool ed_cmd_substitute(struct ed_state *ed, size_t a1, size_t a2, const char *args)
{
    char delim;
    char *pat;
    char *repl;
    const char *p = args;
    bool global = false;
    size_t nth = 1U;
    char print_style = 0;
    regex_t re;
    bool any = false;

    if (a1 < 1 || a2 < a1 || a2 > ed->count) {
        ed_error(ed, "invalid address");
        return false;
    }
    if (*p == '\0' || isspace((unsigned char)*p)) {
        ed_error(ed, "invalid substitution delimiter");
        return false;
    }
    pat = (char *)malloc(512U);
    if (pat == NULL) {
        ed_error(ed, "out of memory");
        return false;
    }
    repl = pat + 256U;
    delim = *p++;
    (void)ed_extract_delim(&p, delim, pat, 256U);
    (void)ed_extract_delim(&p, delim, repl, 256U);
    while (*p != '\0') {
        if (*p == 'g') {
            global = true;
            ++p;
        } else if (*p == 'p' || *p == 'n' || *p == 'l') {
            print_style = *p++;
        } else if (isdigit((unsigned char)*p)) {
            nth = 0;
            while (isdigit((unsigned char)*p)) {
                nth = nth * 10U + (size_t)(*p - '0');
                ++p;
            }
            if (nth == 0) nth = 1U;
        } else if (*p == ' ' || *p == '\t') {
            ++p;
        } else {
            free(pat);
            ed_error(ed, "invalid substitution flag");
            return false;
        }
    }
    if (pat[0] != '\0') {
        size_t plen = strlen(pat);
        if (plen >= sizeof(ed->last_re)) plen = sizeof(ed->last_re) - 1U;
        memcpy(ed->last_re, pat, plen);
        ed->last_re[plen] = '\0';
    }
    if (ed->last_re[0] == '\0') {
        free(pat);
        ed_error(ed, "no previous pattern");
        return false;
    }
    if (strcmp(repl, "%") == 0) {
        size_t rlen = strlen(ed->last_repl);
        if (rlen >= 256U) rlen = 255U;
        memcpy(repl, ed->last_repl, rlen);
        repl[rlen] = '\0';
    } else {
        size_t rlen = strlen(repl);
        if (rlen >= sizeof(ed->last_repl)) rlen = sizeof(ed->last_repl) - 1U;
        memcpy(ed->last_repl, repl, rlen);
        ed->last_repl[rlen] = '\0';
    }
    if (regcomp(&re, ed->last_re, 0) != 0) {
        free(pat);
        ed_error(ed, "invalid regular expression");
        return false;
    }
    for (size_t i = a1 - 1U; i < a2; ++i) {
        char *new_text = NULL;
        bool matched = false;

        if (!ed_subst_line(&re, ed->lines[i].text, repl, global, nth, &new_text, &matched)) {
            regfree(&re);
            free(pat);
            ed_error(ed, "out of memory");
            return false;
        }
        if (matched) {
            if (!any) {
                (void)ed_save_undo(ed);
            }
            free(ed->lines[i].text);
            ed->lines[i].text = new_text;
            ed->dot = i + 1U;
            ed->dirty = true;
            any = true;
        } else {
            free(new_text);
        }
    }
    regfree(&re);
    free(pat);
    if (!any) {
        ed_error(ed, "no match");
        return false;
    }
    if (print_style != 0 && ed->dot >= 1) {
        ed_print_line(ed, ed->dot - 1U, print_style);
        (void)fflush(stdout);
    }
    return true;
}

static bool ed_exec_cmd(struct ed_state *ed, const char *cmdline, FILE *in, bool in_global)
{
    const char *p = cmdline;
    size_t a1 = 0;
    size_t a2 = 0;
    int addr_count = 0;
    int r;

    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p == ',' || *p == '%') {
        a1 = ed->count > 0 ? 1U : 0U;
        a2 = ed->count;
        addr_count = 2;
        ++p;
    } else if (*p == ';') {
        a1 = ed->dot;
        a2 = ed->count;
        addr_count = 2;
        ++p;
    } else {
        r = ed_parse_addr(ed, &p, &a1);
        if (r < 0) {
            ed_error(ed, "invalid address");
            return false;
        }
        if (r > 0) {
            a2 = a1;
            addr_count = 1;
            while (*p == ',' || *p == ';') {
                bool semi = (*p == ';');

                ++p;
                if (semi) {
                    ed->dot = a2;
                }
                a1 = a2;
                r = ed_parse_addr(ed, &p, &a2);
                if (r < 0) {
                    ed_error(ed, "invalid address");
                    return false;
                }
                if (r == 0) {
                    a2 = ed->count;
                }
                addr_count = 2;
            }
        }
    }
    while (*p == ' ' || *p == '\t') {
        ++p;
    }

    char cmd = *p;
    if (cmd == '\0') {
        if (addr_count == 0) {
            if (ed->dot >= ed->count) {
                ed_error(ed, "invalid address");
                return false;
            }
            ++ed->dot;
            ed_print_line(ed, ed->dot - 1U, 'p');
        } else {
            if (a2 < 1 || a2 > ed->count) {
                ed_error(ed, "invalid address");
                return false;
            }
            ed->dot = a2;
            ed_print_line(ed, ed->dot - 1U, 'p');
        }
        (void)fflush(stdout);
        return true;
    }
    ++p;
    if (cmd != 'q' && cmd != 'e') {
        ed->warn_quit = false;
    }

    switch (cmd) {
    case 'q':
        if (ed->dirty && !ed->warn_quit) {
            ed->warn_quit = true;
            ed_error(ed, "warning: file modified");
            return false;
        }
        ed->quit = true;
        return true;
    case 'Q':
        ed->quit = true;
        return true;
    case 'H':
        ed->help_mode = !ed->help_mode;
        if (ed->help_mode && ed->last_err[0] != '\0') {
            (void)puts(ed->last_err);
            (void)fflush(stdout);
        }
        return true;
    case 'h':
        if (ed->last_err[0] != '\0') {
            (void)puts(ed->last_err);
            (void)fflush(stdout);
        }
        return true;
    case 'P':
        ed->show_prompt = !ed->show_prompt;
        return true;
    case '=': {
        size_t ln = addr_count == 0 ? ed->count : a2;

        (void)printf("%zu\n", ln);
        (void)fflush(stdout);
        return true;
    }
    case 'p':
    case 'n':
    case 'l': {
        if (addr_count == 0) {
            a1 = a2 = ed->dot;
        }
        if (a1 < 1 || a2 < a1 || a2 > ed->count) {
            ed_error(ed, "invalid address");
            return false;
        }
        for (size_t i = a1 - 1U; i < a2; ++i) {
            ed_print_line(ed, i, cmd);
        }
        ed->dot = a2;
        (void)fflush(stdout);
        return true;
    }
    case 'a':
    case 'i': {
        size_t pos = addr_count == 0 ? ed->dot : a2;
        char **added = NULL;
        size_t n_add = 0;

        if (cmd == 'i' && pos > 0) {
            --pos;
        }
        if (pos > ed->count) {
            ed_error(ed, "invalid address");
            return false;
        }
        if (!ed_collect_input(in, &added, &n_add)) {
            ed_error(ed, "out of memory");
            return false;
        }
        (void)ed_save_undo(ed);
        if (!ed_insert_lines(ed, pos, added, n_add)) {
            for (size_t i = 0; i < n_add; ++i) free(added[i]);
            free(added);
            ed_error(ed, "out of memory");
            return false;
        }
        free(added);
        return true;
    }
    case 'c': {
        if (addr_count == 0) a1 = a2 = ed->dot;
        if (a1 < 1 || a2 < a1 || a2 > ed->count) {
            ed_error(ed, "invalid address");
            return false;
        }
        char **added = NULL;
        size_t n_add = 0;

        if (!ed_collect_input(in, &added, &n_add)) {
            ed_error(ed, "out of memory");
            return false;
        }
        (void)ed_save_undo(ed);
        ed_delete_range(ed, a1, a2);
        if (!ed_insert_lines(ed, a1 - 1U, added, n_add)) {
            for (size_t i = 0; i < n_add; ++i) free(added[i]);
            free(added);
            ed_error(ed, "out of memory");
            return false;
        }
        free(added);
        return true;
    }
    case 'd': {
        if (addr_count == 0) a1 = a2 = ed->dot;
        if (a1 < 1 || a2 < a1 || a2 > ed->count) {
            ed_error(ed, "invalid address");
            return false;
        }
        (void)ed_save_undo(ed);
        ed_delete_range(ed, a1, a2);
        return true;
    }
    case 'j': {
        if (addr_count == 0) {
            a1 = ed->dot;
            a2 = ed->dot + 1U;
        } else if (addr_count == 1) {
            return true;
        }
        if (a1 < 1 || a2 < a1 || a2 > ed->count) {
            ed_error(ed, "invalid address");
            return false;
        }
        size_t total = 0;
        for (size_t i = a1 - 1U; i < a2; ++i) {
            total += strlen(ed->lines[i].text);
        }
        char *joined = (char *)malloc(total + 1U);
        if (joined == NULL) {
            ed_error(ed, "out of memory");
            return false;
        }
        size_t off = 0;
        for (size_t i = a1 - 1U; i < a2; ++i) {
            size_t len = strlen(ed->lines[i].text);
            memcpy(joined + off, ed->lines[i].text, len);
            off += len;
        }
        joined[off] = '\0';
        (void)ed_save_undo(ed);
        ed_delete_range(ed, a1, a2);
        if (!ed_insert_lines(ed, a1 - 1U, &joined, 1U)) {
            free(joined);
            ed_error(ed, "out of memory");
            return false;
        }
        return true;
    }
    case 'm':
    case 't': {
        size_t dest = 0;

        if (addr_count == 0) a1 = a2 = ed->dot;
        if (a1 < 1 || a2 < a1 || a2 > ed->count) {
            ed_error(ed, "invalid address");
            return false;
        }
        r = ed_parse_addr(ed, &p, &dest);
        if (r < 0) {
            ed_error(ed, "invalid destination");
            return false;
        }
        if (r == 0) dest = ed->dot;
        if (cmd == 'm' && dest >= a1 && dest <= a2) {
            ed_error(ed, "invalid destination");
            return false;
        }
        size_t n = a2 - a1 + 1U;
        char **copies = (char **)calloc(n, sizeof(*copies));
        if (copies == NULL) {
            ed_error(ed, "out of memory");
            return false;
        }
        for (size_t i = 0; i < n; ++i) {
            const char *s = ed->lines[a1 - 1U + i].text;
            copies[i] = ed_strdup(s, strlen(s));
            if (copies[i] == NULL) {
                for (size_t j = 0; j < i; ++j) free(copies[j]);
                free(copies);
                ed_error(ed, "out of memory");
                return false;
            }
        }
        (void)ed_save_undo(ed);
        if (cmd == 'm') {
            if (dest > a2) {
                dest -= n;
            }
            ed_delete_range(ed, a1, a2);
        }
        if (!ed_insert_lines(ed, dest, copies, n)) {
            for (size_t i = 0; i < n; ++i) free(copies[i]);
            free(copies);
            ed_error(ed, "out of memory");
            return false;
        }
        free(copies);
        return true;
    }
    case 'k': {
        if (addr_count == 0) a2 = ed->dot;
        if (a2 < 1 || a2 > ed->count || *p < 'a' || *p > 'z') {
            ed_error(ed, "invalid mark");
            return false;
        }
        ed->marks[*p - 'a'] = a2;
        return true;
    }
    case 'u': {
        if (!ed->has_undo) {
            ed_error(ed, "nothing to undo");
            return false;
        }
        struct ed_line *tmp_l = ed->lines;
        size_t tmp_c = ed->count;
        size_t tmp_d = ed->dot;

        ed->lines = ed->undo_lines;
        ed->count = ed->undo_count;
        ed->cap = ed->undo_count;
        ed->dot = ed->undo_dot;
        ed->undo_lines = tmp_l;
        ed->undo_count = tmp_c;
        ed->undo_dot = tmp_d;
        ed->dirty = true;
        return true;
    }
    case 's': {
        if (addr_count == 0) a1 = a2 = ed->dot;
        return ed_cmd_substitute(ed, a1, a2, p);
    }
    case 'g':
    case 'v': {
        char delim;
        char pat[256];
        regex_t re;

        if (in_global) {
            ed_error(ed, "cannot nest global commands");
            return false;
        }
        if (addr_count == 0) {
            a1 = ed->count > 0 ? 1U : 0U;
            a2 = ed->count;
        }
        if (a1 < 1 || a2 < a1 || a2 > ed->count || *p == '\0' || isspace((unsigned char)*p)) {
            ed_error(ed, "invalid global command");
            return false;
        }
        delim = *p++;
        (void)ed_extract_delim(&p, delim, pat, sizeof(pat));
        if (pat[0] != '\0') {
            size_t plen = strlen(pat);
            if (plen >= sizeof(ed->last_re)) plen = sizeof(ed->last_re) - 1U;
            memcpy(ed->last_re, pat, plen);
            ed->last_re[plen] = '\0';
        }
        if (ed->last_re[0] == '\0' || regcomp(&re, ed->last_re, 0) != 0) {
            ed_error(ed, "invalid regular expression");
            return false;
        }
        for (size_t i = 0; i < ed->count; ++i) {
            ed->lines[i].marked_global = false;
        }
        for (size_t i = a1 - 1U; i < a2; ++i) {
            bool m = (regexec(&re, ed->lines[i].text, 0, NULL, 0) == 0);

            if ((cmd == 'g' && m) || (cmd == 'v' && !m)) {
                ed->lines[i].marked_global = true;
            }
        }
        regfree(&re);
        const char *subcmd = (*p != '\0') ? p : "p";

        for (;;) {
            size_t found = 0;

            for (size_t i = 0; i < ed->count; ++i) {
                if (ed->lines[i].marked_global) {
                    ed->lines[i].marked_global = false;
                    found = i + 1U;
                    break;
                }
            }
            if (found == 0 || ed->quit) {
                break;
            }
            ed->dot = found;
            if (!ed_exec_cmd(ed, subcmd, in, true)) {
                return false;
            }
        }
        return true;
    }
    case 'f': {
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '\0') {
            size_t len = strlen(p);
            if (len >= sizeof(ed->filename)) len = sizeof(ed->filename) - 1U;
            memcpy(ed->filename, p, len);
            ed->filename[len] = '\0';
        }
        if (ed->filename[0] == '\0') {
            ed_error(ed, "no current filename");
            return false;
        }
        (void)puts(ed->filename);
        (void)fflush(stdout);
        return true;
    }
    case 'w':
    case 'W': {
        bool quit_after = false;

        if (cmd == 'w' && *p == 'q') {
            quit_after = true;
            ++p;
        }
        while (*p == ' ' || *p == '\t') ++p;
        const char *target = *p != '\0' ? p : ed->filename;

        if (target[0] == '\0') {
            ed_error(ed, "no current filename");
            return false;
        }
        if (ed->filename[0] == '\0' && *p != '\0') {
            size_t len = strlen(p);
            if (len >= sizeof(ed->filename)) len = sizeof(ed->filename) - 1U;
            memcpy(ed->filename, p, len);
            ed->filename[len] = '\0';
        }
        if (addr_count == 0) {
            a1 = ed->count > 0 ? 1U : 0U;
            a2 = ed->count;
        }
        if (!ed_write_range(ed, target, a1, a2, cmd == 'W')) {
            return false;
        }
        if (quit_after) {
            ed->quit = true;
        }
        return true;
    }
    case 'r': {
        while (*p == ' ' || *p == '\t') ++p;
        const char *target = *p != '\0' ? p : ed->filename;
        size_t pos = addr_count == 0 ? ed->count : a2;

        if (target[0] == '\0') {
            ed_error(ed, "no current filename");
            return false;
        }
        (void)ed_save_undo(ed);
        return ed_read_file_into(ed, target, pos, false);
    }
    case 'e':
    case 'E': {
        if (cmd == 'e' && ed->dirty && !ed->warn_quit) {
            ed->warn_quit = true;
            ed_error(ed, "warning: file modified");
            return false;
        }
        while (*p == ' ' || *p == '\t') ++p;
        const char *target = *p != '\0' ? p : ed->filename;

        if (target[0] == '\0') {
            ed_error(ed, "no current filename");
            return false;
        }
        if (*p != '\0') {
            size_t len = strlen(p);
            if (len >= sizeof(ed->filename)) len = sizeof(ed->filename) - 1U;
            memcpy(ed->filename, p, len);
            ed->filename[len] = '\0';
        }
        return ed_read_file_into(ed, target, 0, true);
    }
    default:
        ed_error(ed, "unknown command");
        return false;
    }
}

int lu_cmd_ed(int argc, char **argv)
{
    struct ed_state *ed = (struct ed_state *)calloc(1U, sizeof(*ed));
    int i = 1;
    char *lbuf = NULL;
    size_t lcap = 0;
    size_t llen = 0;
    int exit_rc = 0;

    if (ed == NULL) {
        return 1;
    }
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "-s") == 0) {
            ed->silent = true;
            ++i;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            size_t len = strlen(argv[i + 1]);
            if (len >= sizeof(ed->prompt)) len = sizeof(ed->prompt) - 1U;
            memcpy(ed->prompt, argv[i + 1], len);
            ed->prompt[len] = '\0';
            ed->show_prompt = true;
            i += 2;
        } else {
            (void)fprintf(stderr, "ed: unknown option %s\n", argv[i]);
            free(ed);
            return 1;
        }
    }
    if (i < argc) {
        size_t len = strlen(argv[i]);
        if (len >= sizeof(ed->filename)) len = sizeof(ed->filename) - 1U;
        memcpy(ed->filename, argv[i], len);
        ed->filename[len] = '\0';
        FILE *probe = fopen(ed->filename, "r");
        if (probe != NULL) {
            (void)fclose(probe);
            (void)ed_read_file_into(ed, ed->filename, 0, true);
        } else if (!ed->silent) {
            (void)printf("%s: No such file or directory\n", ed->filename);
            (void)fflush(stdout);
        }
    }
    while (!ed->quit) {
        int r;

        if (ed->show_prompt) {
            (void)fputs(ed->prompt[0] != '\0' ? ed->prompt : "*", stdout);
            (void)fflush(stdout);
        }
        r = lu_read_line(stdin, &lbuf, &lcap, &llen);
        if (r <= 0) {
            break;
        }
        if (llen > 0 && lbuf[llen - 1U] == '\n') {
            lbuf[llen - 1U] = '\0';
        }
        if (!ed_exec_cmd(ed, lbuf, stdin, false) && ed->exit_status == 0) {
            ed->exit_status = 1;
        }
    }
    free(lbuf);
    exit_rc = ed->exit_status;
    ed_free_lines(ed->lines, ed->count);
    ed_free_lines(ed->undo_lines, ed->undo_count);
    free(ed);
    return exit_rc;
}
