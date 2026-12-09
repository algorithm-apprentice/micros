#include "user/posix_ext_utils/xu_core.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum sed_addr_kind {
    SADDR_NONE = 0,
    SADDR_LINE,
    SADDR_LAST,
    SADDR_REGEX,
};

struct sed_addr {
    enum sed_addr_kind kind;
    uint64_t line_no;
    regex_t re;
    bool has_re;
    bool empty_re;
};

struct sed_wfile {
    char *path;
    FILE *fp;
};

struct sed_cmd {
    struct sed_addr a1;
    struct sed_addr a2;
    bool negate;
    bool in_range;
    char op; /* s, d, D, p, P, q, n, N, h, H, g, G, x, y, a, i, c, =, l, :, b, t, {, }, r, w */
    /* s/// data */
    regex_t sub_re;
    bool sub_has_re;
    bool sub_empty_re;
    char *sub_repl;
    bool sub_global;
    bool sub_print;
    int sub_nth; /* 0 = first (or all if global), >0 = Nth occurrence */
    int wfile_idx; /* -1 if none */
    /* y/// data */
    unsigned char y_map[256];
    /* text / label / filename */
    char *text;
    size_t jump_idx; /* for {, b, t */
};

struct sed_prog {
    struct sed_cmd *cmds;
    size_t count;
    size_t cap;
    struct sed_wfile *wfiles;
    size_t wfile_count;
    bool suppress_print;
    bool extended_re;
    bool error;
};

struct sed_queued {
    bool is_file;
    const char *text;
};

struct sed_rt {
    struct sed_prog *prog;
    struct xu_buf pat;
    struct xu_buf hold;
    struct xu_buf cur_in;
    struct xu_buf next_in;
    bool has_next;
    bool next_had_nl;
    bool cur_had_nl;
    uint64_t line_no;
    bool sub_made;
    bool quit_now;
    const regex_t *last_re;
    struct sed_queued *queue;
    size_t q_count;
    size_t q_cap;
    FILE **files;
    size_t file_count;
    size_t file_idx;
};

static void sed_prog_free(struct sed_prog *pr)
{
    for (size_t i = 0; i < pr->count; ++i) {
        if (pr->cmds[i].a1.has_re) regfree(&pr->cmds[i].a1.re);
        if (pr->cmds[i].a2.has_re) regfree(&pr->cmds[i].a2.re);
        if (pr->cmds[i].sub_has_re) regfree(&pr->cmds[i].sub_re);
        free(pr->cmds[i].sub_repl);
        free(pr->cmds[i].text);
    }
    free(pr->cmds);
    for (size_t i = 0; i < pr->wfile_count; ++i) {
        if (pr->wfiles[i].fp != NULL) (void)fclose(pr->wfiles[i].fp);
        free(pr->wfiles[i].path);
    }
    free(pr->wfiles);
    memset(pr, 0, sizeof(*pr));
}

static int sed_add_wfile(struct sed_prog *pr, const char *path)
{
    struct sed_wfile *nw;
    FILE *fp;

    for (size_t i = 0; i < pr->wfile_count; ++i) {
        if (strcmp(pr->wfiles[i].path, path) == 0) {
            return (int)i;
        }
    }
    fp = fopen(path, "w");
    if (fp == NULL) {
        (void)fprintf(stderr, "sed: %s: %s\n", path, strerror(errno));
        return -1;
    }
    nw = (struct sed_wfile *)realloc(pr->wfiles, (pr->wfile_count + 1U) * sizeof(*nw));
    if (nw == NULL) {
        (void)fclose(fp);
        return -1;
    }
    pr->wfiles = nw;
    pr->wfiles[pr->wfile_count].path = strdup(path);
    pr->wfiles[pr->wfile_count].fp = fp;
    if (pr->wfiles[pr->wfile_count].path == NULL) {
        (void)fclose(fp);
        return -1;
    }
    return (int)(pr->wfile_count++);
}

static struct sed_cmd *sed_push_cmd(struct sed_prog *pr)
{
    struct sed_cmd *nc;

    if (pr->count == pr->cap) {
        size_t ncap = pr->cap == 0 ? 16U : pr->cap * 2U;
        struct sed_cmd *arr = (struct sed_cmd *)realloc(pr->cmds, ncap * sizeof(*arr));

        if (arr == NULL) {
            pr->error = true;
            return NULL;
        }
        pr->cmds = arr;
        pr->cap = ncap;
    }
    nc = &pr->cmds[pr->count++];
    memset(nc, 0, sizeof(*nc));
    nc->wfile_idx = -1;
    return nc;
}

enum sed_scan_mode {
    SSCAN_REGEX = 0,
    SSCAN_REPL,
    SSCAN_Y,
};

static bool sed_scan_delim_str(const char **pp, char delim, enum sed_scan_mode mode, struct xu_buf *out)
{
    const char *p = *pp;
    bool in_brack = false;
    bool brack_first = false;

    xu_buf_clear(out);
    while (*p != '\0') {
        if (mode == SSCAN_REGEX && in_brack) {
            if (*p == '[' && (p[1] == ':' || p[1] == '.' || p[1] == '=')) {
                char kind = p[1];

                if (!xu_buf_push(out, p[0]) || !xu_buf_push(out, p[1])) return false;
                p += 2;
                while (*p != '\0') {
                    if (p[0] == kind && p[1] == ']') {
                        if (!xu_buf_push(out, p[0]) || !xu_buf_push(out, p[1])) return false;
                        p += 2;
                        break;
                    }
                    if (!xu_buf_push(out, *p++)) return false;
                }
                brack_first = false;
                continue;
            }
            if (*p == '^' && brack_first && out->len > 0 && out->data[out->len - 1U] == '[') {
                if (!xu_buf_push(out, *p++)) return false;
                continue;
            }
            if (*p == ']' && !brack_first) {
                in_brack = false;
                if (!xu_buf_push(out, *p++)) return false;
                continue;
            }
            brack_first = false;
            if (!xu_buf_push(out, *p++)) return false;
            continue;
        }
        if (*p == delim) {
            *pp = p + 1;
            if (!xu_buf_reserve(out, 0U)) return false;
            out->data[out->len] = '\0';
            return true;
        }
        if (*p == '\\' && p[1] != '\0') {
            if (p[1] == 'n') {
                if (!xu_buf_push(out, '\n')) return false;
                p += 2;
                continue;
            }
            if (mode == SSCAN_Y) {
                if (!xu_buf_push(out, p[1])) return false;
                p += 2;
                continue;
            }
            if (p[1] == delim) {
                if (mode == SSCAN_REPL && delim == '&') {
                    if (!xu_buf_push(out, '\\') || !xu_buf_push(out, '&')) return false;
                } else {
                    if (!xu_buf_push(out, delim)) return false;
                }
                p += 2;
                continue;
            }
            if (!xu_buf_push(out, '\\') || !xu_buf_push(out, p[1])) return false;
            p += 2;
            continue;
        }
        if (mode == SSCAN_REGEX && *p == '[') {
            in_brack = true;
            brack_first = true;
        }
        if (!xu_buf_push(out, *p++)) return false;
    }
    return false;
}

static bool sed_parse_addr(const char **pp, struct sed_prog *pr, struct sed_addr *addr)
{
    const char *p = *pp;

    memset(addr, 0, sizeof(*addr));
    while (*p == ' ' || *p == '\t') ++p;
    if (isdigit((unsigned char)*p)) {
        uint64_t num = 0;

        while (isdigit((unsigned char)*p)) {
            if (num > (UINT64_MAX - 9U) / 10U) return false;
            num = num * 10U + (uint64_t)(*p - '0');
            ++p;
        }
        addr->kind = SADDR_LINE;
        addr->line_no = num;
        *pp = p;
        return true;
    }
    if (*p == '$') {
        addr->kind = SADDR_LAST;
        *pp = p + 1;
        return true;
    }
    if (*p == '/' || (*p == '\\' && p[1] != '\0' && p[1] != '\n')) {
        char delim = (*p == '/') ? '/' : p[1];
        struct xu_buf re_buf;

        p += (*p == '/') ? 1 : 2;
        xu_buf_init(&re_buf);
        if (!sed_scan_delim_str(&p, delim, SSCAN_REGEX, &re_buf)) {
            xu_buf_free(&re_buf);
            pr->error = true;
            return false;
        }
        addr->kind = SADDR_REGEX;
        if (re_buf.len == 0) {
            addr->empty_re = true;
        } else {
            int cflags = pr->extended_re ? REG_EXTENDED : 0;

            if (regcomp(&addr->re, re_buf.data, cflags) != 0) {
                (void)fprintf(stderr, "sed: invalid regex '%s'\n", re_buf.data);
                xu_buf_free(&re_buf);
                pr->error = true;
                return false;
            }
            addr->has_re = true;
        }
        xu_buf_free(&re_buf);
        *pp = p;
        return true;
    }
    return false;
}

static char *sed_parse_text_block(const char **pp)
{
    const char *p = *pp;
    struct xu_buf b;

    xu_buf_init(&b);
    if (*p == '\\') {
        ++p;
        if (*p == '\n') ++p;
    } else {
        while (*p == ' ' || *p == '\t') ++p;
    }
    while (*p != '\0') {
        if (*p == '\\' && p[1] == '\n') {
            if (!xu_buf_push(&b, '\n')) {
                xu_buf_free(&b);
                return NULL;
            }
            p += 2;
            continue;
        }
        if (*p == '\n') {
            ++p;
            break;
        }
        if (*p == '\\' && p[1] != '\0') {
            char c = p[1] == 'n' ? '\n' : p[1];

            if (!xu_buf_push(&b, c)) {
                xu_buf_free(&b);
                return NULL;
            }
            p += 2;
            continue;
        }
        if (!xu_buf_push(&b, *p++)) {
            xu_buf_free(&b);
            return NULL;
        }
    }
    *pp = p;
    if (!xu_buf_reserve(&b, 0U)) {
        xu_buf_free(&b);
        return NULL;
    }
    b.data[b.len] = '\0';
    return b.data;
}

static char *sed_parse_arg_word(const char **pp)
{
    const char *p = *pp;
    const char *start;
    const char *end;

    while (*p == ' ' || *p == '\t') ++p;
    start = p;
    while (*p != '\0' && *p != '\n' && *p != ';' && *p != '}') ++p;
    end = p;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) --end;
    *pp = p;
    return strndup(start, (size_t)(end - start));
}

static __attribute__((noinline)) bool sed_compile_script(struct sed_prog *pr, const char *script)
{
    const char *p = script;
    size_t brace_stack[32];
    size_t brace_depth = 0;

    if (p[0] == '#' && p[1] == 'n') {
        pr->suppress_print = true;
    }
    while (*p != '\0') {
        struct sed_cmd *cmd;
        struct sed_addr a1;
        struct sed_addr a2;
        bool has_a1 = false;
        bool has_a2 = false;
        bool negate = false;
        char op;

        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ';') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        if (*p == '#') {
            while (*p != '\0' && *p != '\n') ++p;
            continue;
        }
        if (*p == '}') {
            if (brace_depth == 0) {
                (void)fprintf(stderr, "sed: unmatched '}'\n");
                pr->error = true;
                return false;
            }
            ++p;
            cmd = sed_push_cmd(pr);
            if (cmd == NULL) return false;
            cmd->op = '}';
            pr->cmds[brace_stack[--brace_depth]].jump_idx = pr->count - 1U;
            continue;
        }
        memset(&a1, 0, sizeof(a1));
        memset(&a2, 0, sizeof(a2));
        if (sed_parse_addr(&p, pr, &a1)) {
            has_a1 = true;
            while (*p == ' ' || *p == '\t') ++p;
            if (*p == ',') {
                ++p;
                if (!sed_parse_addr(&p, pr, &a2)) {
                    if (a1.has_re) regfree(&a1.re);
                    (void)fprintf(stderr, "sed: missing second address\n");
                    pr->error = true;
                    return false;
                }
                has_a2 = true;
            }
        } else if (pr->error) {
            return false;
        }
        while (*p == ' ' || *p == '\t') ++p;
        while (*p == '!') {
            negate = !negate;
            ++p;
            while (*p == ' ' || *p == '\t') ++p;
        }
        op = *p++;
        if (op == '\0') {
            if (a1.has_re) regfree(&a1.re);
            if (a2.has_re) regfree(&a2.re);
            (void)fprintf(stderr, "sed: missing command\n");
            pr->error = true;
            return false;
        }
        cmd = sed_push_cmd(pr);
        if (cmd == NULL) {
            if (a1.has_re) regfree(&a1.re);
            if (a2.has_re) regfree(&a2.re);
            return false;
        }
        if (has_a1) cmd->a1 = a1;
        if (has_a2) cmd->a2 = a2;
        cmd->negate = negate;
        cmd->op = op;

        switch (op) {
        case '{':
            if (brace_depth >= 32U) {
                (void)fprintf(stderr, "sed: brace nesting too deep\n");
                pr->error = true;
                return false;
            }
            brace_stack[brace_depth++] = pr->count - 1U;
            break;
        case 'd': case 'D': case 'p': case 'P': case 'q':
        case 'n': case 'N': case 'h': case 'H': case 'g':
        case 'G': case 'x': case '=': case 'l':
            break;
        case 's': {
            char delim = *p++;
            struct xu_buf re_b;
            struct xu_buf rep_b;
            bool icase = false;

            if (delim == '\0' || delim == '\n') {
                (void)fprintf(stderr, "sed: missing s delimiter\n");
                pr->error = true;
                return false;
            }
            xu_buf_init(&re_b);
            xu_buf_init(&rep_b);
            if (!sed_scan_delim_str(&p, delim, SSCAN_REGEX, &re_b) || !sed_scan_delim_str(&p, delim, SSCAN_REPL, &rep_b)) {
                xu_buf_free(&re_b);
                xu_buf_free(&rep_b);
                (void)fprintf(stderr, "sed: unterminated s command\n");
                pr->error = true;
                return false;
            }
            while (*p != '\0' && *p != '\n' && *p != ';' && *p != '}' && *p != '#') {
                if (*p == 'g') {
                    cmd->sub_global = true;
                    ++p;
                } else if (*p == 'p') {
                    cmd->sub_print = true;
                    ++p;
                } else if (*p == 'i' || *p == 'I') {
                    icase = true;
                    ++p;
                } else if (isdigit((unsigned char)*p)) {
                    int nth = 0;

                    while (isdigit((unsigned char)*p)) {
                        if (nth < 100000) nth = nth * 10 + (*p - '0');
                        ++p;
                    }
                    cmd->sub_nth = nth;
                } else if (*p == 'w') {
                    char *wf;

                    ++p;
                    wf = sed_parse_arg_word(&p);
                    if (wf == NULL || wf[0] == '\0') {
                        free(wf);
                        xu_buf_free(&re_b);
                        xu_buf_free(&rep_b);
                        pr->error = true;
                        return false;
                    }
                    cmd->wfile_idx = sed_add_wfile(pr, wf);
                    free(wf);
                    if (cmd->wfile_idx < 0) {
                        xu_buf_free(&re_b);
                        xu_buf_free(&rep_b);
                        pr->error = true;
                        return false;
                    }
                    break;
                } else if (*p == ' ' || *p == '\t' || *p == '\r') {
                    ++p;
                } else {
                    (void)fprintf(stderr, "sed: unknown s flag '%c'\n", *p);
                    xu_buf_free(&re_b);
                    xu_buf_free(&rep_b);
                    pr->error = true;
                    return false;
                }
            }
            if (re_b.len == 0) {
                cmd->sub_empty_re = true;
            } else {
                int cflags = (pr->extended_re ? REG_EXTENDED : 0) | (icase ? REG_ICASE : 0);

                if (regcomp(&cmd->sub_re, re_b.data, cflags) != 0) {
                    (void)fprintf(stderr, "sed: invalid s regex '%s'\n", re_b.data);
                    xu_buf_free(&re_b);
                    xu_buf_free(&rep_b);
                    pr->error = true;
                    return false;
                }
                cmd->sub_has_re = true;
            }
            cmd->sub_repl = rep_b.data != NULL ? rep_b.data : strdup("");
            xu_buf_free(&re_b);
            break;
        }
        case 'y': {
            char delim = *p++;
            struct xu_buf src_b;
            struct xu_buf dst_b;

            if (delim == '\0' || delim == '\n') {
                pr->error = true;
                return false;
            }
            xu_buf_init(&src_b);
            xu_buf_init(&dst_b);
            if (!sed_scan_delim_str(&p, delim, SSCAN_Y, &src_b) || !sed_scan_delim_str(&p, delim, SSCAN_Y, &dst_b)) {
                xu_buf_free(&src_b);
                xu_buf_free(&dst_b);
                pr->error = true;
                return false;
            }
            if (src_b.len != dst_b.len) {
                (void)fprintf(stderr, "sed: y transform strings have different lengths\n");
                xu_buf_free(&src_b);
                xu_buf_free(&dst_b);
                pr->error = true;
                return false;
            }
            for (int c = 0; c < 256; ++c) cmd->y_map[c] = (unsigned char)c;
            for (size_t i = 0; i < src_b.len; ++i) {
                cmd->y_map[(unsigned char)src_b.data[i]] = (unsigned char)dst_b.data[i];
            }
            xu_buf_free(&src_b);
            xu_buf_free(&dst_b);
            break;
        }
        case 'a': case 'i': case 'c':
            cmd->text = sed_parse_text_block(&p);
            if (cmd->text == NULL) {
                pr->error = true;
                return false;
            }
            break;
        case ':': case 'b': case 't':
            cmd->text = sed_parse_arg_word(&p);
            if (cmd->text == NULL) {
                pr->error = true;
                return false;
            }
            if (op == ':' && cmd->text[0] == '\0') {
                (void)fprintf(stderr, "sed: empty label\n");
                pr->error = true;
                return false;
            }
            break;
        case 'r': case 'w':
            cmd->text = sed_parse_arg_word(&p);
            if (cmd->text == NULL || cmd->text[0] == '\0') {
                (void)fprintf(stderr, "sed: missing filename for %c\n", op);
                pr->error = true;
                return false;
            }
            if (op == 'w') {
                cmd->wfile_idx = sed_add_wfile(pr, cmd->text);
                if (cmd->wfile_idx < 0) {
                    pr->error = true;
                    return false;
                }
            }
            break;
        default:
            (void)fprintf(stderr, "sed: unknown command '%c'\n", op);
            pr->error = true;
            return false;
        }
    }
    if (brace_depth != 0) {
        (void)fprintf(stderr, "sed: unmatched '{'\n");
        pr->error = true;
        return false;
    }
    return true;
}

static bool sed_resolve_labels(struct sed_prog *pr)
{
    for (size_t i = 0; i < pr->count; ++i) {
        if (pr->cmds[i].op == 'b' || pr->cmds[i].op == 't') {
            if (pr->cmds[i].text == NULL || pr->cmds[i].text[0] == '\0') {
                pr->cmds[i].jump_idx = pr->count;
            } else {
                bool found = false;

                for (size_t j = 0; j < pr->count; ++j) {
                    if (pr->cmds[j].op == ':' && strcmp(pr->cmds[j].text, pr->cmds[i].text) == 0) {
                        pr->cmds[i].jump_idx = j;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    (void)fprintf(stderr, "sed: undefined label '%s'\n", pr->cmds[i].text);
                    pr->error = true;
                    return false;
                }
            }
        }
    }
    return true;
}

static bool sed_read_next_raw(struct sed_rt *rt, struct xu_buf *dst, bool *had_nl)
{
    while (rt->file_idx < rt->file_count) {
        if (xu_read_line(rt->files[rt->file_idx], dst, had_nl)) {
            return true;
        }
        ++rt->file_idx;
    }
    return false;
}

static bool sed_fetch_line(struct sed_rt *rt, struct xu_buf *dst, bool *had_nl)
{
    if (!rt->has_next) {
        return false;
    }
    xu_buf_clear(dst);
    if (!xu_buf_append(dst, rt->next_in.data != NULL ? rt->next_in.data : "", rt->next_in.len)) {
        return false;
    }
    *had_nl = rt->next_had_nl;
    ++rt->line_no;
    rt->has_next = sed_read_next_raw(rt, &rt->next_in, &rt->next_had_nl);
    return true;
}

static bool sed_queue_add(struct sed_rt *rt, bool is_file, const char *text)
{
    if (rt->q_count == rt->q_cap) {
        size_t ncap = rt->q_cap == 0 ? 8U : rt->q_cap * 2U;
        struct sed_queued *nq = (struct sed_queued *)realloc(rt->queue, ncap * sizeof(*nq));

        if (nq == NULL) return false;
        rt->queue = nq;
        rt->q_cap = ncap;
    }
    rt->queue[rt->q_count].is_file = is_file;
    rt->queue[rt->q_count].text = text;
    ++rt->q_count;
    return true;
}

static void sed_flush_queue(struct sed_rt *rt)
{
    for (size_t i = 0; i < rt->q_count; ++i) {
        if (!rt->queue[i].is_file) {
            (void)printf("%s\n", rt->queue[i].text);
        } else {
            FILE *fp = fopen(rt->queue[i].text, "r");

            if (fp != NULL) {
                char buf[512];
                size_t n;

                while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
                    (void)fwrite(buf, 1, n, stdout);
                }
                (void)fclose(fp);
            }
        }
    }
    rt->q_count = 0;
}

static bool sed_addr_match(struct sed_rt *rt, const struct sed_addr *a)
{
    switch (a->kind) {
    case SADDR_NONE:
        return true;
    case SADDR_LINE:
        return rt->line_no == a->line_no;
    case SADDR_LAST:
        return !rt->has_next;
    case SADDR_REGEX: {
        const regex_t *re = a->empty_re ? rt->last_re : (a->has_re ? &a->re : NULL);

        if (re == NULL) return false;
        if (!a->empty_re) rt->last_re = re;
        return regexec(re, rt->pat.data != NULL ? rt->pat.data : "", 0, NULL, 0) == 0;
    }
    default:
        return false;
    }
}

static bool sed_cmd_selected(struct sed_rt *rt, struct sed_cmd *cmd, bool *ended_range)
{
    bool matched;

    *ended_range = true;
    if (cmd->a1.kind == SADDR_NONE) {
        matched = true;
    } else if (cmd->a2.kind == SADDR_NONE) {
        matched = sed_addr_match(rt, &cmd->a1);
    } else {
        if (!cmd->in_range) {
            if (sed_addr_match(rt, &cmd->a1)) {
                matched = true;
                if (cmd->a2.kind == SADDR_LINE && cmd->a2.line_no <= rt->line_no) {
                    cmd->in_range = false;
                    *ended_range = true;
                } else if (!rt->has_next) {
                    cmd->in_range = false;
                    *ended_range = true;
                } else {
                    cmd->in_range = true;
                    *ended_range = false;
                }
            } else {
                matched = false;
            }
        } else {
            matched = true;
            if (
                (cmd->a2.kind == SADDR_LINE && rt->line_no >= cmd->a2.line_no)
                || (cmd->a2.kind != SADDR_LINE && sed_addr_match(rt, &cmd->a2))
                || !rt->has_next
            ) {
                cmd->in_range = false;
                *ended_range = true;
            } else {
                *ended_range = false;
            }
        }
    }
    return cmd->negate ? !matched : matched;
}

static bool sed_do_subst(struct sed_rt *rt, const struct sed_cmd *cmd)
{
    const regex_t *re = cmd->sub_empty_re ? rt->last_re : (cmd->sub_has_re ? &cmd->sub_re : NULL);
    const char *src = rt->pat.data != NULL ? rt->pat.data : "";
    const char *p = src;
    struct xu_buf out;
    regmatch_t pm[10];
    int match_idx = 0;
    int target_nth = cmd->sub_nth > 0 ? cmd->sub_nth : 1;
    bool did_sub = false;
    bool prev_nonzero_end = false;

    if (re == NULL) {
        return false;
    }
    if (!cmd->sub_empty_re) {
        rt->last_re = re;
    }
    xu_buf_init(&out);
    for (;;) {
        int eflags = (p == src) ? 0 : REG_NOTBOL;

        if (regexec(re, p, 10, pm, eflags) != 0) {
            (void)xu_buf_append_str(&out, p);
            break;
        }
        if (pm[0].rm_so == 0 && pm[0].rm_eo == 0 && prev_nonzero_end) {
            if (*p == '\0') {
                break;
            }
            (void)xu_buf_push(&out, *p++);
            prev_nonzero_end = false;
            continue;
        }
        ++match_idx;
        (void)xu_buf_append(&out, p, (size_t)pm[0].rm_so);
        if ((cmd->sub_global && match_idx >= target_nth) || match_idx == target_nth) {
            did_sub = true;
            for (const char *r = cmd->sub_repl; *r != '\0'; ++r) {
                if (*r == '&') {
                    (void)xu_buf_append(&out, p + pm[0].rm_so, (size_t)(pm[0].rm_eo - pm[0].rm_so));
                } else if (*r == '\\' && r[1] != '\0') {
                    ++r;
                    if (*r >= '0' && *r <= '9') {
                        int gi = *r - '0';

                        if (pm[gi].rm_so >= 0 && pm[gi].rm_eo >= pm[gi].rm_so) {
                            (void)xu_buf_append(
                                &out, p + pm[gi].rm_so, (size_t)(pm[gi].rm_eo - pm[gi].rm_so)
                            );
                        }
                    } else if (*r == 'n') {
                        (void)xu_buf_push(&out, '\n');
                    } else {
                        (void)xu_buf_push(&out, *r);
                    }
                } else {
                    (void)xu_buf_push(&out, *r);
                }
            }
        } else {
            (void)xu_buf_append(&out, p + pm[0].rm_so, (size_t)(pm[0].rm_eo - pm[0].rm_so));
        }
        if (pm[0].rm_eo == 0) {
            if (*p == '\0') break;
            (void)xu_buf_push(&out, *p++);
            prev_nonzero_end = false;
        } else {
            p += pm[0].rm_eo;
            prev_nonzero_end = true;
        }
        if (!cmd->sub_global && match_idx >= target_nth) {
            (void)xu_buf_append_str(&out, p);
            break;
        }
        if (*p == '\0' && prev_nonzero_end) {
            break;
        }
    }
    if (did_sub) {
        xu_buf_free(&rt->pat);
        rt->pat = out;
        rt->sub_made = true;
    } else {
        xu_buf_free(&out);
    }
    return did_sub;
}

static void sed_print_pat(const struct sed_rt *rt)
{
    if (rt->pat.len > 0) {
        (void)fwrite(rt->pat.data, 1, rt->pat.len, stdout);
    }
    (void)putchar('\n');
}

static __attribute__((noinline)) void sed_run(struct sed_rt *rt)
{
    struct sed_prog *pr = rt->prog;

    rt->has_next = sed_read_next_raw(rt, &rt->next_in, &rt->next_had_nl);
    while (!rt->quit_now && sed_fetch_line(rt, &rt->pat, &rt->cur_had_nl)) {
restart_cycle:
        rt->sub_made = false;
        {
            size_t pc = 0;
            bool skip_default_print = false;
            size_t steps = 0;

            while (pc < pr->count && steps < 200000U) {
                struct sed_cmd *cmd = &pr->cmds[pc];
                bool ended_range = true;

                ++steps;
                if (cmd->op == ':' || cmd->op == '}') {
                    ++pc;
                    continue;
                }
                if (!sed_cmd_selected(rt, cmd, &ended_range)) {
                    if (cmd->op == '{') {
                        pc = cmd->jump_idx + 1U;
                    } else {
                        ++pc;
                    }
                    continue;
                }
                switch (cmd->op) {
                case '{':
                    ++pc;
                    break;
                case 'd':
                    xu_buf_clear(&rt->pat);
                    skip_default_print = true;
                    pc = pr->count;
                    break;
                case 'D': {
                    char *nl = rt->pat.data != NULL ? (char *)memchr(rt->pat.data, '\n', rt->pat.len) : NULL;

                    if (nl == NULL) {
                        xu_buf_clear(&rt->pat);
                        skip_default_print = true;
                        pc = pr->count;
                    } else {
                        size_t rem = rt->pat.len - (size_t)((nl + 1) - rt->pat.data);

                        memmove(rt->pat.data, nl + 1, rem);
                        rt->pat.len = rem;
                        rt->pat.data[rem] = '\0';
                        goto restart_cycle;
                    }
                    break;
                }
                case 'p':
                    sed_print_pat(rt);
                    ++pc;
                    break;
                case 'P': {
                    char *nl = rt->pat.data != NULL ? (char *)memchr(rt->pat.data, '\n', rt->pat.len) : NULL;
                    size_t n = nl != NULL ? (size_t)(nl - rt->pat.data) : rt->pat.len;

                    if (n > 0) (void)fwrite(rt->pat.data, 1, n, stdout);
                    (void)putchar('\n');
                    ++pc;
                    break;
                }
                case 'q':
                    if (!pr->suppress_print) {
                        sed_print_pat(rt);
                    }
                    sed_flush_queue(rt);
                    rt->quit_now = true;
                    skip_default_print = true;
                    pc = pr->count;
                    break;
                case 'n':
                    if (!pr->suppress_print) {
                        sed_print_pat(rt);
                    }
                    sed_flush_queue(rt);
                    if (!sed_fetch_line(rt, &rt->pat, &rt->cur_had_nl)) {
                        skip_default_print = true;
                        pc = pr->count;
                    } else {
                        rt->sub_made = false;
                        ++pc;
                    }
                    break;
                case 'N': {
                    bool had_nl = false;

                    if (!sed_fetch_line(rt, &rt->cur_in, &had_nl)) {
                        if (!pr->suppress_print) {
                            sed_print_pat(rt);
                        }
                        sed_flush_queue(rt);
                        skip_default_print = true;
                        pc = pr->count;
                    } else {
                        sed_flush_queue(rt);
                        (void)xu_buf_push(&rt->pat, '\n');
                        (void)xu_buf_append(&rt->pat, rt->cur_in.data != NULL ? rt->cur_in.data : "", rt->cur_in.len);
                        rt->sub_made = false;
                        ++pc;
                    }
                    break;
                }
                case 'h':
                    xu_buf_clear(&rt->hold);
                    (void)xu_buf_append(&rt->hold, rt->pat.data != NULL ? rt->pat.data : "", rt->pat.len);
                    ++pc;
                    break;
                case 'H':
                    (void)xu_buf_push(&rt->hold, '\n');
                    (void)xu_buf_append(&rt->hold, rt->pat.data != NULL ? rt->pat.data : "", rt->pat.len);
                    ++pc;
                    break;
                case 'g':
                    xu_buf_clear(&rt->pat);
                    (void)xu_buf_append(&rt->pat, rt->hold.data != NULL ? rt->hold.data : "", rt->hold.len);
                    ++pc;
                    break;
                case 'G':
                    (void)xu_buf_push(&rt->pat, '\n');
                    (void)xu_buf_append(&rt->pat, rt->hold.data != NULL ? rt->hold.data : "", rt->hold.len);
                    ++pc;
                    break;
                case 'x': {
                    struct xu_buf tmp = rt->pat;

                    rt->pat = rt->hold;
                    rt->hold = tmp;
                    ++pc;
                    break;
                }
                case 's':
                    if (sed_do_subst(rt, cmd)) {
                        if (cmd->sub_print) {
                            sed_print_pat(rt);
                        }
                        if (cmd->wfile_idx >= 0 && pr->wfiles[cmd->wfile_idx].fp != NULL) {
                            FILE *wf = pr->wfiles[cmd->wfile_idx].fp;

                            if (rt->pat.len > 0) (void)fwrite(rt->pat.data, 1, rt->pat.len, wf);
                            (void)fputc('\n', wf);
                        }
                    }
                    ++pc;
                    break;
                case 'y':
                    for (size_t i = 0; i < rt->pat.len; ++i) {
                        rt->pat.data[i] = (char)cmd->y_map[(unsigned char)rt->pat.data[i]];
                    }
                    ++pc;
                    break;
                case 'a':
                    (void)sed_queue_add(rt, false, cmd->text);
                    ++pc;
                    break;
                case 'i':
                    (void)printf("%s\n", cmd->text);
                    ++pc;
                    break;
                case 'c':
                    xu_buf_clear(&rt->pat);
                    if (ended_range) {
                        (void)printf("%s\n", cmd->text);
                    }
                    skip_default_print = true;
                    pc = pr->count;
                    break;
                case '=':
                    (void)printf("%llu\n", (unsigned long long)rt->line_no);
                    ++pc;
                    break;
                case 'l':
                    for (size_t i = 0; i < rt->pat.len; ++i) {
                        unsigned char ch = (unsigned char)rt->pat.data[i];

                        if (ch == '\\') (void)fputs("\\\\", stdout);
                        else if (ch == '\t') (void)fputs("\\t", stdout);
                        else if (ch == '\r') (void)fputs("\\r", stdout);
                        else if (ch == '\n') (void)fputs("\\n", stdout);
                        else if (ch >= 32 && ch < 127) (void)putchar((int)ch);
                        else (void)printf("\\%03o", (unsigned int)ch);
                    }
                    (void)fputs("$\n", stdout);
                    ++pc;
                    break;
                case 'b':
                    pc = cmd->jump_idx;
                    break;
                case 't':
                    if (rt->sub_made) {
                        rt->sub_made = false;
                        pc = cmd->jump_idx;
                    } else {
                        ++pc;
                    }
                    break;
                case 'r':
                    (void)sed_queue_add(rt, true, cmd->text);
                    ++pc;
                    break;
                case 'w':
                    if (cmd->wfile_idx >= 0 && pr->wfiles[cmd->wfile_idx].fp != NULL) {
                        FILE *wf = pr->wfiles[cmd->wfile_idx].fp;

                        if (rt->pat.len > 0) (void)fwrite(rt->pat.data, 1, rt->pat.len, wf);
                        (void)fputc('\n', wf);
                    }
                    ++pc;
                    break;
                default:
                    ++pc;
                    break;
                }
            }
            if (!skip_default_print && !pr->suppress_print) {
                sed_print_pat(rt);
            }
            sed_flush_queue(rt);
        }
    }
}

static __attribute__((noinline)) bool sed_load_script_file(const char *path, struct xu_buf *out)
{
    FILE *fp = fopen(path, "r");
    char buf[512];
    size_t n;

    if (fp == NULL) {
        (void)fprintf(stderr, "sed: %s: %s\n", path, strerror(errno));
        return false;
    }
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        if (!xu_buf_append(out, buf, n)) {
            (void)fclose(fp);
            return false;
        }
    }
    (void)fclose(fp);
    return xu_buf_push(out, '\n');
}

int xu_cmd_sed(int argc, char **argv)
{
    struct sed_prog pr;
    struct xu_buf combined;
    struct sed_rt rt;
    bool has_script_opt = false;
    int opt;
    int rc = 0;

    memset(&pr, 0, sizeof(pr));
    memset(&rt, 0, sizeof(rt));
    xu_buf_init(&combined);

    xu_reset_getopt();
    while ((opt = getopt(argc, argv,
#ifdef __GLIBC__
        "+"
#endif
        "e:Ef:nr")) != -1) {
        switch (opt) {
        case 'n': pr.suppress_print = true; break;
        case 'E':
        case 'r': pr.extended_re = true; break;
        case 'e':
            has_script_opt = true;
            if (!xu_buf_append_str(&combined, optarg) || !xu_buf_push(&combined, '\n')) {
                rc = 1;
                goto cleanup;
            }
            break;
        case 'f':
            has_script_opt = true;
            if (!sed_load_script_file(optarg, &combined)) {
                rc = 1;
                goto cleanup;
            }
            break;
        default:
            (void)fprintf(stderr, "sed: invalid option -%c\n", optopt);
            rc = 1;
            goto cleanup;
        }
    }
    if (!has_script_opt) {
        if (optind >= argc) {
            (void)fprintf(stderr, "sed: missing script\n");
            rc = 1;
            goto cleanup;
        }
        if (!xu_buf_append_str(&combined, argv[optind++]) || !xu_buf_push(&combined, '\n')) {
            rc = 1;
            goto cleanup;
        }
    }
    if (!sed_compile_script(&pr, combined.data != NULL ? combined.data : "") || !sed_resolve_labels(&pr)) {
        rc = 1;
        goto cleanup;
    }

    rt.prog = &pr;
    xu_buf_init(&rt.pat);
    xu_buf_init(&rt.hold);
    xu_buf_init(&rt.cur_in);
    xu_buf_init(&rt.next_in);

    if (optind >= argc) {
        FILE *only_stdin[1] = {stdin};

        rt.files = only_stdin;
        rt.file_count = 1U;
        sed_run(&rt);
    } else {
        size_t nf = (size_t)(argc - optind);
        FILE **fps = (FILE **)calloc(nf, sizeof(FILE *));
        bool *close_flags = (bool *)calloc(nf, sizeof(bool));

        if (fps == NULL || close_flags == NULL) {
            free(fps);
            free(close_flags);
            rc = 1;
            goto cleanup;
        }
        for (size_t i = 0; i < nf; ++i) {
            const char *path = argv[optind + (int)i];

            if (strcmp(path, "-") == 0) {
                fps[i] = stdin;
            } else {
                fps[i] = fopen(path, "r");
                if (fps[i] == NULL) {
                    (void)fprintf(stderr, "sed: %s: %s\n", path, strerror(errno));
                    rc = 1;
                    for (size_t k = 0; k < i; ++k) {
                        if (close_flags[k]) (void)fclose(fps[k]);
                    }
                    free(fps);
                    free(close_flags);
                    goto cleanup;
                }
                close_flags[i] = true;
            }
        }
        rt.files = fps;
        rt.file_count = nf;
        sed_run(&rt);
        for (size_t i = 0; i < nf; ++i) {
            if (close_flags[i]) (void)fclose(fps[i]);
        }
        free(fps);
        free(close_flags);
    }
    (void)fflush(stdout);

cleanup:
    xu_buf_free(&rt.pat);
    xu_buf_free(&rt.hold);
    xu_buf_free(&rt.cur_in);
    xu_buf_free(&rt.next_in);
    free(rt.queue);
    xu_buf_free(&combined);
    sed_prog_free(&pr);
    return rc;
}
