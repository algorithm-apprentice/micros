#include "user/posix_lang_utils/lu_core.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    M4_DIV_COUNT = 10,
    M4_MAX_EXPANSIONS = 50000,
    M4_MAX_DEPTH = 128,
};

struct m4_buf {
    char *data;
    size_t len;
    size_t cap;
};

struct m4_def_node {
    bool is_builtin;
    int builtin_id;
    char *body;
    struct m4_def_node *prev;
};

struct m4_macro {
    char *name;
    struct m4_def_node *top;
};

struct m4_state {
    struct m4_macro *macros;
    size_t macro_count;
    size_t macro_cap;

    struct m4_buf pushback; /* stack: pop from end */
    struct m4_buf divs[M4_DIV_COUNT];
    int cur_div;
    struct m4_buf wrap_buf;

    char lquote[16];
    char rquote[16];
    char bcom[16];
    char ecom[16];

    int last_sysval;
    int exit_code;
    bool exiting;
    bool error;
    size_t expansions;
    int depth;
};

enum m4_builtin_id {
    MB_DEFINE = 1,
    MB_UNDEFINE,
    MB_DEFN,
    MB_PUSHDEF,
    MB_POPDEF,
    MB_IFDEF,
    MB_IFELSE,
    MB_SHIFT,
    MB_DNL,
    MB_CHANGEQUOTE,
    MB_CHANGECOM,
    MB_DIVERT,
    MB_UNDIVERT,
    MB_DIVNUM,
    MB_EVAL,
    MB_INCR,
    MB_DECR,
    MB_LEN,
    MB_INDEX,
    MB_SUBSTR,
    MB_TRANSLIT,
    MB_INCLUDE,
    MB_SINCLUDE,
    MB_SYSCMD,
    MB_SYSVAL,
    MB_MAKETEMP,
    MB_ERRPRINT,
    MB_M4EXIT,
    MB_M4WRAP,
};

static bool m4_buf_append(struct m4_buf *b, const char *s, size_t len)
{
    if (len == 0) return true;
    if (b->len + len + 1U > b->cap) {
        size_t nc = b->cap == 0 ? 128U : b->cap;
        while (nc < b->len + len + 1U) nc *= 2U;
        char *nd = (char *)realloc(b->data, nc);
        if (nd == NULL) return false;
        b->data = nd;
        b->cap = nc;
    }
    memcpy(b->data + b->len, s, len);
    b->len += len;
    b->data[b->len] = '\0';
    return true;
}

static bool m4_buf_putc(struct m4_buf *b, char c)
{
    return m4_buf_append(b, &c, 1U);
}

static void m4_buf_free(struct m4_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static char *m4_strdup(const char *s, size_t len)
{
    char *p = (char *)malloc(len + 1U);
    if (p != NULL) {
        if (len > 0) memcpy(p, s, len);
        p[len] = '\0';
    }
    return p;
}

static void m4_pushback_char(struct m4_state *st, char c)
{
    (void)m4_buf_putc(&st->pushback, c);
}

static void m4_pushback_str(struct m4_state *st, const char *s, size_t len)
{
    for (size_t i = len; i > 0; --i) {
        m4_pushback_char(st, s[i - 1U]);
    }
}

static int m4_getc(struct m4_state *st, FILE *in)
{
    if (st->pushback.len > 0) {
        return (unsigned char)st->pushback.data[--st->pushback.len];
    }
    return in != NULL ? fgetc(in) : EOF;
}

static void m4_emit(struct m4_state *st, struct m4_buf *capture, const char *s, size_t len)
{
    if (len == 0) return;
    if (capture != NULL) {
        (void)m4_buf_append(capture, s, len);
        return;
    }
    if (st->cur_div < 0 || st->cur_div >= M4_DIV_COUNT) {
        return;
    }
    if (st->cur_div == 0) {
        (void)fwrite(s, 1U, len, stdout);
    } else {
        (void)m4_buf_append(&st->divs[st->cur_div], s, len);
    }
}

static struct m4_macro *m4_find_macro(struct m4_state *st, const char *name)
{
    for (size_t i = 0; i < st->macro_count; ++i) {
        if (strcmp(st->macros[i].name, name) == 0) {
            return &st->macros[i];
        }
    }
    return NULL;
}

static void m4_set_macro(
    struct m4_state *st,
    const char *name,
    bool is_builtin,
    int builtin_id,
    const char *body,
    bool push
)
{
    struct m4_macro *m = m4_find_macro(st, name);
    struct m4_def_node *node;

    if (m == NULL) {
        if (st->macro_count == st->macro_cap) {
            size_t nc = st->macro_cap == 0 ? 64U : st->macro_cap * 2U;
            struct m4_macro *nm = (struct m4_macro *)realloc(st->macros, nc * sizeof(*nm));
            if (nm == NULL) return;
            st->macros = nm;
            st->macro_cap = nc;
        }
        char *ndup = m4_strdup(name, strlen(name));
        if (ndup == NULL) return;
        m = &st->macros[st->macro_count++];
        m->name = ndup;
        m->top = NULL;
    }
    if (!push && m->top != NULL) {
        struct m4_def_node *old = m->top;
        m->top = old->prev;
        free(old->body);
        free(old);
    }
    node = (struct m4_def_node *)calloc(1U, sizeof(*node));
    if (node == NULL) return;
    node->is_builtin = is_builtin;
    node->builtin_id = builtin_id;
    node->body = body != NULL ? m4_strdup(body, strlen(body)) : NULL;
    node->prev = m->top;
    m->top = node;
}

static void m4_undefine(struct m4_state *st, const char *name, bool pop_only)
{
    struct m4_macro *m = m4_find_macro(st, name);

    if (m == NULL) return;
    while (m->top != NULL) {
        struct m4_def_node *old = m->top;
        m->top = old->prev;
        free(old->body);
        free(old);
        if (pop_only) break;
    }
}

/* ---- eval() integer expression parser ---- */

struct m4_eval_ctx {
    const char *p;
    bool err;
    bool suppress;
};

static int64_t m4_eval_or(struct m4_eval_ctx *c);

static void m4_eval_ws(struct m4_eval_ctx *c)
{
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\n') ++c->p;
}

static int64_t m4_eval_primary(struct m4_eval_ctx *c)
{
    m4_eval_ws(c);
    if (*c->p == '(') {
        ++c->p;
        int64_t v = m4_eval_or(c);
        m4_eval_ws(c);
        if (*c->p == ')') ++c->p;
        else c->err = true;
        return v;
    }
    if (*c->p == '+') { ++c->p; return m4_eval_primary(c); }
    if (*c->p == '-') {
        ++c->p;
        uint64_t uv = (uint64_t)m4_eval_primary(c);
        return (int64_t)(0ULL - uv);
    }
    if (*c->p == '~') { ++c->p; return (int64_t)(~(uint64_t)m4_eval_primary(c)); }
    if (*c->p == '!') { ++c->p; return m4_eval_primary(c) == 0 ? 1 : 0; }
    if (isdigit((unsigned char)*c->p)) {
        char *end = NULL;
        long long v = strtoll(c->p, &end, 0);
        c->p = end;
        return (int64_t)v;
    }
    c->err = true;
    return 0;
}

static int64_t m4_eval_mul(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_primary(c);

    for (;;) {
        m4_eval_ws(c);
        if (*c->p == '*' && c->p[1] != '*') {
            ++c->p;
            int64_t r = m4_eval_primary(c);
            v = (int64_t)((uint64_t)v * (uint64_t)r);
        } else if (*c->p == '/') {
            ++c->p;
            int64_t r = m4_eval_primary(c);
            if (!c->suppress) {
                if (r == 0 || (v == INT64_MIN && r == -1)) { c->err = true; return 0; }
                v /= r;
            }
        } else if (*c->p == '%') {
            ++c->p;
            int64_t r = m4_eval_primary(c);
            if (!c->suppress) {
                if (r == 0 || (v == INT64_MIN && r == -1)) { c->err = true; return 0; }
                v %= r;
            }
        } else {
            break;
        }
    }
    return v;
}

static int64_t m4_eval_add(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_mul(c);

    for (;;) {
        m4_eval_ws(c);
        if (*c->p == '+') {
            ++c->p;
            int64_t r = m4_eval_mul(c);
            v = (int64_t)((uint64_t)v + (uint64_t)r);
        } else if (*c->p == '-') {
            ++c->p;
            int64_t r = m4_eval_mul(c);
            v = (int64_t)((uint64_t)v - (uint64_t)r);
        } else {
            break;
        }
    }
    return v;
}

static int64_t m4_eval_shift(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_add(c);

    for (;;) {
        m4_eval_ws(c);
        if (c->p[0] == '<' && c->p[1] == '<') {
            c->p += 2;
            int64_t sh = m4_eval_add(c);
            v = (sh >= 0 && sh < 63) ? (int64_t)((uint64_t)v << sh) : 0;
        } else if (c->p[0] == '>' && c->p[1] == '>') {
            c->p += 2;
            int64_t sh = m4_eval_add(c);
            v = (sh >= 0 && sh < 63) ? (v >> sh) : 0;
        } else {
            break;
        }
    }
    return v;
}

static int64_t m4_eval_rel(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_shift(c);

    for (;;) {
        m4_eval_ws(c);
        if (c->p[0] == '<' && c->p[1] == '=') { c->p += 2; v = v <= m4_eval_shift(c) ? 1 : 0; }
        else if (c->p[0] == '>' && c->p[1] == '=') { c->p += 2; v = v >= m4_eval_shift(c) ? 1 : 0; }
        else if (c->p[0] == '<' && c->p[1] != '<') { ++c->p; v = v < m4_eval_shift(c) ? 1 : 0; }
        else if (c->p[0] == '>' && c->p[1] != '>') { ++c->p; v = v > m4_eval_shift(c) ? 1 : 0; }
        else break;
    }
    return v;
}

static int64_t m4_eval_eq(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_rel(c);

    for (;;) {
        m4_eval_ws(c);
        if (c->p[0] == '=' && c->p[1] == '=') { c->p += 2; v = v == m4_eval_rel(c) ? 1 : 0; }
        else if (c->p[0] == '=') { ++c->p; v = v == m4_eval_rel(c) ? 1 : 0; }
        else if (c->p[0] == '!' && c->p[1] == '=') { c->p += 2; v = v != m4_eval_rel(c) ? 1 : 0; }
        else break;
    }
    return v;
}

static int64_t m4_eval_bitand(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_eq(c);

    for (;;) {
        m4_eval_ws(c);
        if (c->p[0] == '&' && c->p[1] != '&') { ++c->p; v &= m4_eval_eq(c); }
        else break;
    }
    return v;
}

static int64_t m4_eval_bitxor(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_bitand(c);

    for (;;) {
        m4_eval_ws(c);
        if (*c->p == '^') { ++c->p; v ^= m4_eval_bitand(c); }
        else break;
    }
    return v;
}

static int64_t m4_eval_bitor(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_bitxor(c);

    for (;;) {
        m4_eval_ws(c);
        if (c->p[0] == '|' && c->p[1] != '|') { ++c->p; v |= m4_eval_bitxor(c); }
        else break;
    }
    return v;
}

static int64_t m4_eval_and(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_bitor(c);

    for (;;) {
        m4_eval_ws(c);
        if (c->p[0] == '&' && c->p[1] == '&') {
            bool prev_sup = c->suppress;
            c->p += 2;
            if (v == 0) c->suppress = true;
            int64_t r = m4_eval_bitor(c);
            c->suppress = prev_sup;
            v = (v != 0 && r != 0) ? 1 : 0;
        } else {
            break;
        }
    }
    return v;
}

static int64_t m4_eval_or(struct m4_eval_ctx *c)
{
    int64_t v = m4_eval_and(c);

    for (;;) {
        m4_eval_ws(c);
        if (c->p[0] == '|' && c->p[1] == '|') {
            bool prev_sup = c->suppress;
            c->p += 2;
            if (v != 0) c->suppress = true;
            int64_t r = m4_eval_and(c);
            c->suppress = prev_sup;
            v = (v != 0 || r != 0) ? 1 : 0;
        } else {
            break;
        }
    }
    return v;
}

static bool m4_match_prefix(struct m4_state *st, FILE *in, int first_ch, const char *tok)
{
    size_t len = strlen(tok);
    char saved[16];

    if (len == 0 || first_ch != (unsigned char)tok[0]) {
        return false;
    }
    for (size_t i = 1U; i < len; ++i) {
        int c = m4_getc(st, in);

        if (c != (unsigned char)tok[i]) {
            if (c != EOF) m4_pushback_char(st, (char)c);
            for (size_t j = i; j > 1U; --j) {
                m4_pushback_char(st, saved[j - 1U]);
            }
            return false;
        }
        saved[i] = (char)c;
    }
    return true;
}

static void m4_process_stream(struct m4_state *st, FILE *in, struct m4_buf *capture, bool stop_on_arg);

static void m4_invoke_builtin(
    struct m4_state *st,
    FILE *in,
    int bid,
    char **argv,
    size_t argc
)
{
    const char *a1 = argc > 1 ? argv[1] : "";
    const char *a2 = argc > 2 ? argv[2] : "";
    const char *a3 = argc > 3 ? argv[3] : "";
    char num[64];

    switch (bid) {
    case MB_DEFINE:
    case MB_PUSHDEF:
        if (argc >= 2 && a1[0] != '\0') {
            m4_set_macro(st, a1, false, 0, a2, bid == MB_PUSHDEF);
        }
        break;
    case MB_UNDEFINE:
    case MB_POPDEF:
        for (size_t i = 1; i < argc; ++i) {
            m4_undefine(st, argv[i], bid == MB_POPDEF);
        }
        break;
    case MB_DEFN:
        for (size_t i = argc; i > 1U; --i) {
            struct m4_macro *m = m4_find_macro(st, argv[i - 1U]);
            if (m != NULL && m->top != NULL && !m->top->is_builtin && m->top->body != NULL) {
                m4_pushback_str(st, st->rquote, strlen(st->rquote));
                m4_pushback_str(st, m->top->body, strlen(m->top->body));
                m4_pushback_str(st, st->lquote, strlen(st->lquote));
            }
        }
        break;
    case MB_IFDEF: {
        struct m4_macro *m = m4_find_macro(st, a1);
        const char *res = (m != NULL && m->top != NULL) ? a2 : a3;
        m4_pushback_str(st, res, strlen(res));
        break;
    }
    case MB_IFELSE: {
        size_t i = 1U;
        while (i + 2U < argc) {
            if (strcmp(argv[i], argv[i + 1U]) == 0) {
                m4_pushback_str(st, argv[i + 2U], strlen(argv[i + 2U]));
                return;
            }
            i += 3U;
        }
        if (i < argc) {
            m4_pushback_str(st, argv[i], strlen(argv[i]));
        }
        break;
    }
    case MB_SHIFT:
        if (argc > 2) {
            struct m4_buf tmp = {0};
            for (size_t i = 2; i < argc; ++i) {
                if (i > 2) (void)m4_buf_putc(&tmp, ',');
                (void)m4_buf_append(&tmp, st->lquote, strlen(st->lquote));
                (void)m4_buf_append(&tmp, argv[i], strlen(argv[i]));
                (void)m4_buf_append(&tmp, st->rquote, strlen(st->rquote));
            }
            m4_pushback_str(st, tmp.data, tmp.len);
            m4_buf_free(&tmp);
        }
        break;
    case MB_DNL: {
        int ch;
        while ((ch = m4_getc(st, in)) != EOF && ch != '\n') {}
        break;
    }
    case MB_CHANGEQUOTE:
        if (argc <= 1) {
            strcpy(st->lquote, "`");
            strcpy(st->rquote, "'");
        } else if (argc == 2) {
            size_t l = strlen(a1);
            if (l >= sizeof(st->lquote)) l = sizeof(st->lquote) - 1U;
            memcpy(st->lquote, a1, l);
            st->lquote[l] = '\0';
            strcpy(st->rquote, "'");
        } else {
            size_t l1 = strlen(a1);
            size_t l2 = strlen(a2);
            if (l1 >= sizeof(st->lquote)) l1 = sizeof(st->lquote) - 1U;
            if (l2 >= sizeof(st->rquote)) l2 = sizeof(st->rquote) - 1U;
            memcpy(st->lquote, a1, l1);
            st->lquote[l1] = '\0';
            memcpy(st->rquote, a2, l2);
            st->rquote[l2] = '\0';
        }
        break;
    case MB_CHANGECOM:
        if (argc <= 1) {
            st->bcom[0] = '\0';
            st->ecom[0] = '\0';
        } else {
            size_t l1 = strlen(a1);
            size_t l2 = argc >= 3 ? strlen(a2) : 1U;
            const char *ec = argc >= 3 ? a2 : "\n";
            if (l1 >= sizeof(st->bcom)) l1 = sizeof(st->bcom) - 1U;
            if (l2 >= sizeof(st->ecom)) l2 = sizeof(st->ecom) - 1U;
            memcpy(st->bcom, a1, l1);
            st->bcom[l1] = '\0';
            memcpy(st->ecom, ec, l2);
            st->ecom[l2] = '\0';
        }
        break;
    case MB_DIVERT:
        st->cur_div = (argc > 1 && a1[0] != '\0') ? atoi(a1) : 0;
        break;
    case MB_UNDIVERT:
        if (argc <= 1) {
            for (int d = 1; d < M4_DIV_COUNT; ++d) {
                if (st->divs[d].len > 0 && d != st->cur_div) {
                    m4_emit(st, NULL, st->divs[d].data, st->divs[d].len);
                    st->divs[d].len = 0;
                }
            }
        } else {
            for (size_t i = 1; i < argc; ++i) {
                int d = atoi(argv[i]);
                if (d >= 1 && d < M4_DIV_COUNT && d != st->cur_div && st->divs[d].len > 0) {
                    m4_emit(st, NULL, st->divs[d].data, st->divs[d].len);
                    st->divs[d].len = 0;
                }
            }
        }
        break;
    case MB_DIVNUM:
        (void)snprintf(num, sizeof(num), "%d", st->cur_div);
        m4_pushback_str(st, num, strlen(num));
        break;
    case MB_EVAL: {
        struct m4_eval_ctx ec = {.p = a1, .err = false, .suppress = false};
        int64_t v = m4_eval_or(&ec);
        int radix = (argc >= 3 && a2[0] != '\0') ? atoi(a2) : 10;
        int minw = (argc >= 4 && a3[0] != '\0') ? atoi(a3) : 1;

        m4_eval_ws(&ec);
        if (ec.err || *ec.p != '\0' || radix < 2 || radix > 36) {
            st->error = true;
            break;
        }
        {
            uint64_t mag = v < 0 ? (uint64_t)(-(v + 1)) + 1U : (uint64_t)v;
            char rev[68];
            int rn = 0;
            static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";

            if (mag == 0) rev[rn++] = '0';
            while (mag > 0 && rn < 64) {
                rev[rn++] = digits[mag % (uint64_t)radix];
                mag /= (uint64_t)radix;
            }
            while (rn < minw && rn < 64) rev[rn++] = '0';
            if (v < 0) rev[rn++] = '-';
            for (int k = 0; k < rn; ++k) {
                m4_pushback_char(st, rev[k]);
            }
        }
        break;
    }
    case MB_INCR:
    case MB_DECR: {
        long long v = strtoll(a1, NULL, 10) + (bid == MB_INCR ? 1LL : -1LL);
        (void)snprintf(num, sizeof(num), "%lld", v);
        m4_pushback_str(st, num, strlen(num));
        break;
    }
    case MB_LEN:
        (void)snprintf(num, sizeof(num), "%zu", strlen(a1));
        m4_pushback_str(st, num, strlen(num));
        break;
    case MB_INDEX: {
        const char *f = strstr(a1, a2);
        long pos = f != NULL ? (long)(f - a1) : -1L;
        (void)snprintf(num, sizeof(num), "%ld", pos);
        m4_pushback_str(st, num, strlen(num));
        break;
    }
    case MB_SUBSTR: {
        size_t slen = strlen(a1);
        long start = strtol(a2, NULL, 10);
        long count = argc >= 4 ? strtol(a3, NULL, 10) : (long)slen;

        if (start < 0) start = 0;
        if ((size_t)start < slen && count > 0) {
            size_t avail = slen - (size_t)start;
            size_t take = (size_t)count < avail ? (size_t)count : avail;
            m4_pushback_str(st, a1 + start, take);
        }
        break;
    }
    case MB_TRANSLIT: {
        struct m4_buf out = {0};
        struct m4_buf fexp = {0};
        struct m4_buf texp = {0};
        const char *sets[2] = {a2, a3};
        struct m4_buf *exps[2] = {&fexp, &texp};

        for (int s = 0; s < 2; ++s) {
            const char *q = sets[s];
            for (size_t i = 0; q[i] != '\0'; ++i) {
                if (i > 0 && q[i] == '-' && q[i + 1U] != '\0') {
                    unsigned char lo = (unsigned char)q[i - 1U];
                    unsigned char hi = (unsigned char)q[i + 1U];
                    if (lo <= hi) {
                        for (unsigned int c = (unsigned int)lo + 1U; c <= (unsigned int)hi; ++c) {
                            (void)m4_buf_putc(exps[s], (char)c);
                        }
                    } else {
                        for (int c = (int)lo - 1; c >= (int)hi; --c) {
                            (void)m4_buf_putc(exps[s], (char)c);
                        }
                    }
                    ++i;
                } else {
                    (void)m4_buf_putc(exps[s], q[i]);
                }
            }
        }
        for (const char *p = a1; *p != '\0'; ++p) {
            size_t hit_idx = SIZE_MAX;
            for (size_t i = 0; i < fexp.len; ++i) {
                if (fexp.data[i] == *p) {
                    hit_idx = i;
                    break;
                }
            }
            if (hit_idx == SIZE_MAX) {
                (void)m4_buf_putc(&out, *p);
            } else if (hit_idx < texp.len) {
                (void)m4_buf_putc(&out, texp.data[hit_idx]);
            }
        }
        m4_pushback_str(st, out.data, out.len);
        m4_buf_free(&fexp);
        m4_buf_free(&texp);
        m4_buf_free(&out);
        break;
    }
    case MB_INCLUDE:
    case MB_SINCLUDE: {
        FILE *fp = fopen(a1, "r");
        if (fp == NULL) {
            if (bid == MB_INCLUDE) {
                (void)fprintf(stderr, "m4: cannot open %s\n", a1);
                st->error = true;
            }
            break;
        }
        struct m4_buf fbuf = {0};
        int ch;
        while ((ch = fgetc(fp)) != EOF) (void)m4_buf_putc(&fbuf, (char)ch);
        (void)fclose(fp);
        m4_pushback_str(st, fbuf.data, fbuf.len);
        m4_buf_free(&fbuf);
        break;
    }
    case MB_SYSCMD:
        st->last_sysval = system(a1);
        break;
    case MB_SYSVAL: {
        int code = WIFEXITED(st->last_sysval) ? WEXITSTATUS(st->last_sysval) : st->last_sysval;
        (void)snprintf(num, sizeof(num), "%d", code);
        m4_pushback_str(st, num, strlen(num));
        break;
    }
    case MB_MAKETEMP: {
        char *t = m4_strdup(a1, strlen(a1));
        if (t != NULL) {
            size_t l = strlen(t);
            static unsigned int seq = 0;
            unsigned int v = (unsigned int)getpid() * 100U + (++seq);
            for (size_t i = l; i > 0 && t[i - 1U] == 'X'; --i) {
                t[i - 1U] = (char)('0' + (v % 10U));
                v /= 10U;
            }
            int fd = open(t, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0) (void)close(fd);
            m4_pushback_str(st, t, l);
            free(t);
        }
        break;
    }
    case MB_ERRPRINT:
        for (size_t i = 1; i < argc; ++i) {
            if (i > 1) (void)fputc(' ', stderr);
            (void)fputs(argv[i], stderr);
        }
        (void)fflush(stderr);
        break;
    case MB_M4EXIT:
        st->exit_code = argc > 1 ? atoi(a1) : 0;
        st->exiting = true;
        break;
    case MB_M4WRAP:
        if (argc > 1) {
            struct m4_buf nw = {0};
            (void)m4_buf_append(&nw, a1, strlen(a1));
            if (st->wrap_buf.len > 0) {
                (void)m4_buf_append(&nw, st->wrap_buf.data, st->wrap_buf.len);
            }
            m4_buf_free(&st->wrap_buf);
            st->wrap_buf = nw;
        }
        break;
    default:
        break;
    }
}

static void m4_expand_user(struct m4_state *st, const char *body, char **argv, size_t argc)
{
    struct m4_buf out = {0};

    for (const char *p = body; *p != '\0'; ++p) {
        if (*p == '$' && p[1] != '\0') {
            if (p[1] == '#') {
                char num[32];
                (void)snprintf(num, sizeof(num), "%zu", argc > 0 ? argc - 1U : 0U);
                (void)m4_buf_append(&out, num, strlen(num));
                ++p;
                continue;
            }
            if (p[1] == '*' || p[1] == '@') {
                bool quote = (p[1] == '@');
                for (size_t i = 1; i < argc; ++i) {
                    if (i > 1) (void)m4_buf_putc(&out, ',');
                    if (quote) (void)m4_buf_append(&out, st->lquote, strlen(st->lquote));
                    (void)m4_buf_append(&out, argv[i], strlen(argv[i]));
                    if (quote) (void)m4_buf_append(&out, st->rquote, strlen(st->rquote));
                }
                ++p;
                continue;
            }
            if (isdigit((unsigned char)p[1])) {
                size_t idx = (size_t)(p[1] - '0');
                if (idx < argc) {
                    (void)m4_buf_append(&out, argv[idx], strlen(argv[idx]));
                }
                ++p;
                continue;
            }
        }
        (void)m4_buf_putc(&out, *p);
    }
    m4_pushback_str(st, out.data, out.len);
    m4_buf_free(&out);
}

static bool m4_collect_args(struct m4_state *st, FILE *in, const char *name, char ***argv_out, size_t *argc_out)
{
    char **argv = (char **)calloc(1U, sizeof(*argv));
    size_t argc = 0;

    if (argv == NULL) return false;
    argv[argc++] = m4_strdup(name, strlen(name));
    int next = m4_getc(st, in);
    if (next != '(') {
        if (next != EOF) m4_pushback_char(st, (char)next);
        *argv_out = argv;
        *argc_out = argc;
        return true;
    }
    for (;;) {
        struct m4_buf arg = {0};
        int ch;

        while ((ch = m4_getc(st, in)) != EOF && (ch == ' ' || ch == '\t' || ch == '\n')) {}
        if (ch != EOF) m4_pushback_char(st, (char)ch);
        m4_process_stream(st, in, &arg, true);
        char **na = (char **)realloc(argv, (argc + 1U) * sizeof(*na));
        if (na == NULL) {
            m4_buf_free(&arg);
            for (size_t i = 0; i < argc; ++i) free(argv[i]);
            free(argv);
            return false;
        }
        argv = na;
        argv[argc++] = arg.data != NULL ? arg.data : m4_strdup("", 0);
        int sep = m4_getc(st, in);
        if (sep == ')') {
            break;
        }
        if (sep != ',') {
            break;
        }
    }
    *argv_out = argv;
    *argc_out = argc;
    return true;
}

static void m4_process_stream(struct m4_state *st, FILE *in, struct m4_buf *capture, bool stop_on_arg)
{
    int paren_depth = 0;

    if (st->depth >= M4_MAX_DEPTH) {
        st->error = true;
        return;
    }
    ++st->depth;
    while (!st->exiting) {
        int ch = m4_getc(st, in);

        if (ch == EOF) {
            break;
        }
        if (stop_on_arg && paren_depth == 0 && (ch == ',' || ch == ')')) {
            m4_pushback_char(st, (char)ch);
            --st->depth;
            return;
        }
        if (st->lquote[0] != '\0' && m4_match_prefix(st, in, ch, st->lquote)) {
            int depth = 1;

            while (depth > 0) {
                int qc = m4_getc(st, in);
                if (qc == EOF) break;
                if (st->lquote[0] != '\0' && strcmp(st->lquote, st->rquote) != 0
                    && m4_match_prefix(st, in, qc, st->lquote)) {
                    ++depth;
                    m4_emit(st, capture, st->lquote, strlen(st->lquote));
                } else if (st->rquote[0] != '\0' && m4_match_prefix(st, in, qc, st->rquote)) {
                    --depth;
                    if (depth > 0) {
                        m4_emit(st, capture, st->rquote, strlen(st->rquote));
                    }
                } else {
                    char c = (char)qc;
                    m4_emit(st, capture, &c, 1U);
                }
            }
            continue;
        }
        if (st->bcom[0] != '\0' && m4_match_prefix(st, in, ch, st->bcom)) {
            m4_emit(st, capture, st->bcom, strlen(st->bcom));
            for (;;) {
                int cc = m4_getc(st, in);
                if (cc == EOF) break;
                if (st->ecom[0] != '\0' && m4_match_prefix(st, in, cc, st->ecom)) {
                    m4_emit(st, capture, st->ecom, strlen(st->ecom));
                    break;
                }
                char c = (char)cc;
                m4_emit(st, capture, &c, 1U);
            }
            continue;
        }
        if (isalpha(ch) || ch == '_') {
            struct m4_buf ident = {0};
            (void)m4_buf_putc(&ident, (char)ch);
            for (;;) {
                int nc = m4_getc(st, in);
                if (nc == EOF) break;
                if (isalnum(nc) || nc == '_') {
                    (void)m4_buf_putc(&ident, (char)nc);
                } else {
                    m4_pushback_char(st, (char)nc);
                    break;
                }
            }
            struct m4_macro *m = m4_find_macro(st, ident.data);
            if (m != NULL && m->top != NULL && st->expansions < M4_MAX_EXPANSIONS) {
                /* Snapshot top before collecting args (args might redefine macros). */
                bool is_b = m->top->is_builtin;
                int bid = m->top->builtin_id;
                bool needs_paren = is_b && (
                    bid == MB_DEFINE || bid == MB_UNDEFINE || bid == MB_DEFN
                    || bid == MB_PUSHDEF || bid == MB_POPDEF || bid == MB_IFDEF
                    || bid == MB_IFELSE || bid == MB_SHIFT || bid == MB_EVAL
                    || bid == MB_INCR || bid == MB_DECR || bid == MB_LEN
                    || bid == MB_INDEX || bid == MB_SUBSTR || bid == MB_TRANSLIT
                    || bid == MB_INCLUDE || bid == MB_SINCLUDE || bid == MB_SYSCMD
                    || bid == MB_MAKETEMP || bid == MB_ERRPRINT || bid == MB_M4WRAP
                );
                if (needs_paren) {
                    int peek = m4_getc(st, in);
                    if (peek != EOF) m4_pushback_char(st, (char)peek);
                    if (peek != '(') {
                        m4_emit(st, capture, ident.data, ident.len);
                        m4_buf_free(&ident);
                        continue;
                    }
                }
                ++st->expansions;
                char *body_copy = (!is_b && m->top->body != NULL)
                    ? m4_strdup(m->top->body, strlen(m->top->body)) : NULL;
                char **argv = NULL;
                size_t argc = 0;

                if (m4_collect_args(st, in, ident.data, &argv, &argc)) {
                    if (is_b) {
                        m4_invoke_builtin(st, in, bid, argv, argc);
                    } else if (body_copy != NULL) {
                        m4_expand_user(st, body_copy, argv, argc);
                    }
                    for (size_t i = 0; i < argc; ++i) free(argv[i]);
                    free(argv);
                }
                free(body_copy);
            } else {
                m4_emit(st, capture, ident.data, ident.len);
            }
            m4_buf_free(&ident);
            continue;
        }
        if (stop_on_arg) {
            if (ch == '(') ++paren_depth;
            else if (ch == ')' && paren_depth > 0) --paren_depth;
        }
        {
            char c = (char)ch;
            m4_emit(st, capture, &c, 1U);
        }
    }
    --st->depth;
}

static void m4_register_builtins(struct m4_state *st)
{
    static const struct {
        const char *name;
        int id;
    } builtins[] = {
        {"define", MB_DEFINE},
        {"undefine", MB_UNDEFINE},
        {"defn", MB_DEFN},
        {"pushdef", MB_PUSHDEF},
        {"popdef", MB_POPDEF},
        {"ifdef", MB_IFDEF},
        {"ifelse", MB_IFELSE},
        {"shift", MB_SHIFT},
        {"dnl", MB_DNL},
        {"changequote", MB_CHANGEQUOTE},
        {"changecom", MB_CHANGECOM},
        {"divert", MB_DIVERT},
        {"undivert", MB_UNDIVERT},
        {"divnum", MB_DIVNUM},
        {"eval", MB_EVAL},
        {"incr", MB_INCR},
        {"decr", MB_DECR},
        {"len", MB_LEN},
        {"index", MB_INDEX},
        {"substr", MB_SUBSTR},
        {"translit", MB_TRANSLIT},
        {"include", MB_INCLUDE},
        {"sinclude", MB_SINCLUDE},
        {"syscmd", MB_SYSCMD},
        {"sysval", MB_SYSVAL},
        {"maketemp", MB_MAKETEMP},
        {"errprint", MB_ERRPRINT},
        {"m4exit", MB_M4EXIT},
        {"m4wrap", MB_M4WRAP},
    };

    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i) {
        m4_set_macro(st, builtins[i].name, true, builtins[i].id, NULL, false);
    }
}

int lu_cmd_m4(int argc, char **argv)
{
    struct m4_state *st = (struct m4_state *)calloc(1U, sizeof(*st));
    int i = 1;
    bool had_file = false;

    if (st == NULL) return 1;
    strcpy(st->lquote, "`");
    strcpy(st->rquote, "'");
    strcpy(st->bcom, "#");
    strcpy(st->ecom, "\n");
    m4_register_builtins(st);

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { ++i; break; }
        if (strncmp(argv[i], "-D", 2) == 0) {
            const char *spec = argv[i][2] != '\0' ? argv[i] + 2 : (i + 1 < argc ? argv[++i] : "");
            const char *eq = strchr(spec, '=');
            if (eq != NULL) {
                char *nm = m4_strdup(spec, (size_t)(eq - spec));
                if (nm != NULL) {
                    m4_set_macro(st, nm, false, 0, eq + 1, false);
                    free(nm);
                }
            } else if (spec[0] != '\0') {
                m4_set_macro(st, spec, false, 0, "", false);
            }
            ++i;
        } else if (strncmp(argv[i], "-U", 2) == 0) {
            const char *spec = argv[i][2] != '\0' ? argv[i] + 2 : (i + 1 < argc ? argv[++i] : "");
            m4_undefine(st, spec, false);
            ++i;
        } else if (strcmp(argv[i], "-s") == 0) {
            ++i;
        } else {
            (void)fprintf(stderr, "m4: unknown option %s\n", argv[i]);
            st->error = true;
            break;
        }
    }
    if (!st->error) {
        for (; i < argc && !st->exiting; ++i) {
            had_file = true;
            if (strcmp(argv[i], "-") == 0) {
                m4_process_stream(st, stdin, NULL, false);
            } else {
                FILE *fp = fopen(argv[i], "r");
                if (fp == NULL) {
                    (void)fprintf(stderr, "m4: cannot open %s\n", argv[i]);
                    st->error = true;
                    continue;
                }
                m4_process_stream(st, fp, NULL, false);
                (void)fclose(fp);
            }
        }
        if (!had_file && !st->exiting) {
            m4_process_stream(st, stdin, NULL, false);
        }
        while (!st->exiting && st->wrap_buf.len > 0) {
            struct m4_buf cur = st->wrap_buf;
            st->wrap_buf = (struct m4_buf){0};
            m4_pushback_str(st, cur.data, cur.len);
            m4_buf_free(&cur);
            m4_process_stream(st, NULL, NULL, false);
        }
        if (!st->exiting) {
            st->cur_div = 0;
            for (int d = 1; d < M4_DIV_COUNT; ++d) {
                if (st->divs[d].len > 0) {
                    m4_emit(st, NULL, st->divs[d].data, st->divs[d].len);
                }
            }
        }
    }
    (void)fflush(stdout);
    int rc = st->exiting ? st->exit_code : (st->error ? 1 : 0);
    for (size_t k = 0; k < st->macro_count; ++k) {
        free(st->macros[k].name);
        while (st->macros[k].top != NULL) {
            struct m4_def_node *old = st->macros[k].top;
            st->macros[k].top = old->prev;
            free(old->body);
            free(old);
        }
    }
    free(st->macros);
    m4_buf_free(&st->pushback);
    m4_buf_free(&st->wrap_buf);
    for (int d = 0; d < M4_DIV_COUNT; ++d) {
        m4_buf_free(&st->divs[d]);
    }
    free(st);
    return rc;
}
