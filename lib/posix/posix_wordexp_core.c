#include "lib/posix/posix_wordexp_core.h"

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    WE_CH_QUOTED = 0x01U,
    WE_CH_EXPANDED = 0x02U,
    WE_CH_EMPTY_QUOTE = 0x04U,
    WE_SPAN_IN_DQUOTE = 0x01U,
    WE_SPAN_OUTER_QUOTED = 0x02U,
    WE_SPAN_IN_EXPANSION = 0x04U,
    WE_SPAN_IN_BRACE = 0x08U,
    WE_SPAN_NO_SQUOTE = 0x10U,
    WE_MAX_DEPTH = 24,
    WE_ALL_FLAGS = MICROS_WRDE_APPEND | MICROS_WRDE_DOOFFS | MICROS_WRDE_NOCMD
        | MICROS_WRDE_REUSE | MICROS_WRDE_SHOWERR | MICROS_WRDE_UNDEF,
};

enum we_assign_op {
    WE_ASSIGN_NONE = 0,
    WE_ASSIGN_EQ,
    WE_ASSIGN_ADD,
    WE_ASSIGN_SUB,
    WE_ASSIGN_MUL,
    WE_ASSIGN_DIV,
    WE_ASSIGN_MOD,
    WE_ASSIGN_SHL,
    WE_ASSIGN_SHR,
    WE_ASSIGN_AND,
    WE_ASSIGN_XOR,
    WE_ASSIGN_OR,
};

struct we_buf {
    char *data;
    uint8_t *flags;
    size_t len;
    size_t cap;
};

struct we_list {
    char **items;
    size_t count;
    size_t cap;
};

struct we_ctx {
    const struct micros_wordexp_ops *ops;
    int flags;
    int depth;
};

static void we_buf_free(struct we_buf *b)
{
    free(b->data);
    free(b->flags);
    b->data = NULL;
    b->flags = NULL;
    b->len = 0;
    b->cap = 0;
}

static bool we_buf_reserve(struct we_buf *b, size_t extra)
{
    size_t need;
    size_t ncap;
    char *nd;
    uint8_t *nf;

    if (extra > SIZE_MAX - b->len - 1U) {
        return false;
    }
    need = b->len + extra + 1U;
    if (need <= b->cap) {
        return true;
    }
    ncap = b->cap == 0 ? 32U : b->cap;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    nd = (char *)realloc(b->data, ncap);
    if (nd == NULL) {
        return false;
    }
    b->data = nd;
    nf = (uint8_t *)realloc(b->flags, ncap);
    if (nf == NULL) {
        return false;
    }
    b->flags = nf;
    b->cap = ncap;
    return true;
}

static bool we_buf_push(struct we_buf *b, char ch, uint8_t fl)
{
    if (!we_buf_reserve(b, 1U)) {
        return false;
    }
    b->data[b->len] = ch;
    b->flags[b->len] = fl;
    ++b->len;
    b->data[b->len] = '\0';
    return true;
}

static bool we_buf_push_str(struct we_buf *b, const char *s, size_t n, uint8_t fl)
{
    if (n == 0) {
        return true;
    }
    if (!we_buf_reserve(b, n)) {
        return false;
    }
    memcpy(b->data + b->len, s, n);
    memset(b->flags + b->len, fl, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static char *we_buf_to_cstr(const struct we_buf *b, size_t *out_len)
{
    size_t n = 0;
    char *out;

    for (size_t i = 0; i < b->len; ++i) {
        if ((b->flags[i] & WE_CH_EMPTY_QUOTE) == 0) {
            ++n;
        }
    }
    out = (char *)malloc(n + 1U);
    if (out == NULL) {
        return NULL;
    }
    n = 0;
    for (size_t i = 0; i < b->len; ++i) {
        if ((b->flags[i] & WE_CH_EMPTY_QUOTE) == 0) {
            out[n++] = b->data[i];
        }
    }
    out[n] = '\0';
    if (out_len != NULL) {
        *out_len = n;
    }
    return out;
}

static void we_list_free(struct we_list *list)
{
    for (size_t i = 0; i < list->count; ++i) {
        free(list->items[i]);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static bool we_list_push(struct we_list *list, char *item)
{
    if (item == NULL) {
        return false;
    }
    if (list->count == list->cap) {
        size_t ncap;
        char **grown;

        if (list->cap > SIZE_MAX / (2U * sizeof(*grown))) {
            free(item);
            return false;
        }
        ncap = list->cap == 0 ? 8U : list->cap * 2U;
        grown = (char **)realloc(list->items, ncap * sizeof(*grown));
        if (grown == NULL) {
            free(item);
            return false;
        }
        list->items = grown;
        list->cap = ncap;
    }
    list->items[list->count++] = item;
    return true;
}

static char *we_strdup_n(const char *s, size_t n)
{
    char *out = (char *)malloc(n + 1U);

    if (out == NULL) {
        return NULL;
    }
    if (n != 0) {
        memcpy(out, s, n);
    }
    out[n] = '\0';
    return out;
}

static bool we_is_badchar(char c)
{
    return c == '\n' || c == '|' || c == '&' || c == ';'
        || c == '<' || c == '>' || c == '(' || c == ')'
        || c == '{' || c == '}';
}

static bool we_is_name_start(char c)
{
    return isalpha((unsigned char)c) || c == '_';
}

static bool we_is_name_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

static bool we_is_fnmatch_meta(char c)
{
    return c == '*' || c == '?' || c == '[' || c == ']'
        || c == '-' || c == '!' || c == '^' || c == '\\';
}

static const char *we_getenv(const struct we_ctx *wc, const char *name)
{
    if (wc->ops != NULL && wc->ops->get_env != NULL) {
        return wc->ops->get_env(wc->ops->ctx, name);
    }
    return NULL;
}

/* Forward declarations for mutually recursive span and tilde expansion. */
static int we_expand_span(
    struct we_ctx *wc, const char *src, size_t len, unsigned int span_flags, struct we_buf *out
);
static int we_expand_word_with_tilde(
    struct we_ctx *wc, const char *word, size_t wlen, unsigned int span_flags, struct we_buf *out
);

/* ---- Arithmetic evaluator for $((...)) (64-bit signed, UB-safe) ---- */

struct we_arith {
    struct we_ctx *wc;
    const char *p;
    int depth;
    int err;
};

static void wa_skip(struct we_arith *a)
{
    while (*a->p == ' ' || *a->p == '\t' || *a->p == '\n' || *a->p == '\r') {
        ++a->p;
    }
}

static bool wa_parse_lit(const char *s, const char **end_out, int64_t *val_out)
{
    uint64_t acc = 0;
    unsigned int base = 10;
    const char *p = s;
    bool neg = false;

    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        ++p;
    }
    if (*p == '+') {
        ++p;
    } else if (*p == '-') {
        neg = true;
        ++p;
    }
    if (!isdigit((unsigned char)*p)) {
        return false;
    }
    if (*p == '0') {
        if (p[1] == 'x' || p[1] == 'X') {
            base = 16;
            p += 2;
            if (!isxdigit((unsigned char)*p)) {
                return false;
            }
        } else {
            base = 8;
        }
    }
    while (*p != '\0') {
        unsigned int d;

        if (*p >= '0' && *p <= '9') {
            d = (unsigned int)(*p - '0');
        } else if (base == 16 && *p >= 'a' && *p <= 'f') {
            d = (unsigned int)(10 + (*p - 'a'));
        } else if (base == 16 && *p >= 'A' && *p <= 'F') {
            d = (unsigned int)(10 + (*p - 'A'));
        } else {
            break;
        }
        if (d >= base) {
            return false;
        }
        acc = acc * base + d;
        ++p;
    }
    if (we_is_name_char(*p)) {
        return false;
    }
    *val_out = neg ? (int64_t)(UINT64_C(0) - acc) : (int64_t)acc;
    if (end_out != NULL) {
        *end_out = p;
    }
    return true;
}

static int64_t wa_divmod(int64_t lhs, int64_t rhs, bool is_mod, int *err)
{
    if (rhs == 0) {
        *err = MICROS_WRDE_SYNTAX;
        return 0;
    }
    if (lhs == INT64_MIN && rhs == -1) {
        return is_mod ? 0 : INT64_MIN;
    }
    return is_mod ? (lhs % rhs) : (lhs / rhs);
}

static int64_t wa_lshift(int64_t lhs, int64_t rhs, int *err)
{
    if (rhs < 0 || rhs >= 64) {
        *err = MICROS_WRDE_SYNTAX;
        return 0;
    }
    return (int64_t)((uint64_t)lhs << (unsigned int)rhs);
}

static int64_t wa_rshift(int64_t lhs, int64_t rhs, int *err)
{
    if (rhs < 0 || rhs >= 64) {
        *err = MICROS_WRDE_SYNTAX;
        return 0;
    }
    if (lhs >= 0) {
        return (int64_t)((uint64_t)lhs >> (unsigned int)rhs);
    }
    return (int64_t)(~((~(uint64_t)lhs) >> (unsigned int)rhs));
}

static int64_t wa_expr(struct we_arith *a, bool eval);
static int64_t wa_assign(struct we_arith *a, bool eval);

static int64_t wa_unary(struct we_arith *a, bool eval)
{
    wa_skip(a);
    if (a->err != 0) {
        return 0;
    }
    if (*a->p == '+' || *a->p == '-' || *a->p == '~' || *a->p == '!') {
        char op = *a->p++;
        int64_t v;

        if (++a->depth > WE_MAX_DEPTH) {
            a->err = MICROS_WRDE_SYNTAX;
            return 0;
        }
        v = wa_unary(a, eval);
        --a->depth;
        if (op == '+') {
            return v;
        }
        if (op == '-') {
            return (int64_t)(UINT64_C(0) - (uint64_t)v);
        }
        if (op == '~') {
            return (int64_t)(~(uint64_t)v);
        }
        return v == 0 ? 1 : 0;
    }
    if (*a->p == '(') {
        int64_t v;

        if (++a->depth > WE_MAX_DEPTH) {
            a->err = MICROS_WRDE_SYNTAX;
            return 0;
        }
        ++a->p;
        v = wa_expr(a, eval);
        --a->depth;
        wa_skip(a);
        if (*a->p != ')') {
            a->err = MICROS_WRDE_SYNTAX;
            return 0;
        }
        ++a->p;
        return v;
    }
    if (isdigit((unsigned char)*a->p)) {
        const char *end = NULL;
        int64_t v = 0;

        if (!wa_parse_lit(a->p, &end, &v)) {
            a->err = MICROS_WRDE_SYNTAX;
            return 0;
        }
        a->p = end;
        return v;
    }
    if (we_is_name_start(*a->p)) {
        const char *start = a->p;
        char *name;
        const char *raw;
        int64_t v = 0;

        while (we_is_name_char(*a->p)) {
            ++a->p;
        }
        if (!eval) {
            return 0;
        }
        name = we_strdup_n(start, (size_t)(a->p - start));
        if (name == NULL) {
            a->err = MICROS_WRDE_NOSPACE;
            return 0;
        }
        raw = we_getenv(a->wc, name);
        free(name);
        if (raw == NULL) {
            if ((a->wc->flags & MICROS_WRDE_UNDEF) != 0) {
                a->err = MICROS_WRDE_BADVAL;
            }
            return 0;
        }
        if (*raw == '\0') {
            return 0;
        }
        {
            const char *end = NULL;

            if (!wa_parse_lit(raw, &end, &v)) {
                a->err = MICROS_WRDE_SYNTAX;
                return 0;
            }
            while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r') {
                ++end;
            }
            if (*end != '\0') {
                a->err = MICROS_WRDE_SYNTAX;
                return 0;
            }
        }
        return v;
    }
    a->err = MICROS_WRDE_SYNTAX;
    return 0;
}

static int64_t wa_mul(struct we_arith *a, bool eval)
{
    int64_t v = wa_unary(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0 || (*a->p != '*' && *a->p != '/' && *a->p != '%') || a->p[1] == '=') {
            return v;
        }
        {
            char op = *a->p++;
            int64_t r = wa_unary(a, eval);

            if (a->err != 0 || !eval) {
                continue;
            }
            if (op == '*') {
                v = (int64_t)((uint64_t)v * (uint64_t)r);
            } else {
                v = wa_divmod(v, r, op == '%', &a->err);
            }
        }
    }
}

static int64_t wa_add(struct we_arith *a, bool eval)
{
    int64_t v = wa_mul(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0 || (*a->p != '+' && *a->p != '-') || a->p[1] == '=') {
            return v;
        }
        {
            char op = *a->p++;
            int64_t r = wa_mul(a, eval);

            if (eval) {
                v = op == '+'
                    ? (int64_t)((uint64_t)v + (uint64_t)r)
                    : (int64_t)((uint64_t)v - (uint64_t)r);
            }
        }
    }
}

static int64_t wa_shift(struct we_arith *a, bool eval)
{
    int64_t v = wa_add(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0) {
            return v;
        }
        if (a->p[0] == '<' && a->p[1] == '<' && a->p[2] != '=') {
            int64_t r;

            a->p += 2;
            r = wa_add(a, eval);
            if (eval && a->err == 0) {
                v = wa_lshift(v, r, &a->err);
            }
        } else if (a->p[0] == '>' && a->p[1] == '>' && a->p[2] != '=') {
            int64_t r;

            a->p += 2;
            r = wa_add(a, eval);
            if (eval && a->err == 0) {
                v = wa_rshift(v, r, &a->err);
            }
        } else {
            return v;
        }
    }
}

static int64_t wa_rel(struct we_arith *a, bool eval)
{
    int64_t v = wa_shift(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0) {
            return v;
        }
        if (a->p[0] == '<' && a->p[1] == '=') {
            a->p += 2;
            {
                int64_t r = wa_shift(a, eval);
                if (eval) {
                    v = v <= r ? 1 : 0;
                }
            }
        } else if (a->p[0] == '>' && a->p[1] == '=') {
            a->p += 2;
            {
                int64_t r = wa_shift(a, eval);
                if (eval) {
                    v = v >= r ? 1 : 0;
                }
            }
        } else if (a->p[0] == '<' && a->p[1] != '<') {
            ++a->p;
            {
                int64_t r = wa_shift(a, eval);
                if (eval) {
                    v = v < r ? 1 : 0;
                }
            }
        } else if (a->p[0] == '>' && a->p[1] != '>') {
            ++a->p;
            {
                int64_t r = wa_shift(a, eval);
                if (eval) {
                    v = v > r ? 1 : 0;
                }
            }
        } else {
            return v;
        }
    }
}

static int64_t wa_eq(struct we_arith *a, bool eval)
{
    int64_t v = wa_rel(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0) {
            return v;
        }
        if (a->p[0] == '=' && a->p[1] == '=') {
            a->p += 2;
            {
                int64_t r = wa_rel(a, eval);
                if (eval) {
                    v = v == r ? 1 : 0;
                }
            }
        } else if (a->p[0] == '!' && a->p[1] == '=') {
            a->p += 2;
            {
                int64_t r = wa_rel(a, eval);
                if (eval) {
                    v = v != r ? 1 : 0;
                }
            }
        } else {
            return v;
        }
    }
}

static int64_t wa_bitand(struct we_arith *a, bool eval)
{
    int64_t v = wa_eq(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0 || a->p[0] != '&' || a->p[1] == '&' || a->p[1] == '=') {
            return v;
        }
        ++a->p;
        {
            int64_t r = wa_eq(a, eval);
            if (eval) {
                v = (int64_t)((uint64_t)v & (uint64_t)r);
            }
        }
    }
}

static int64_t wa_bitxor(struct we_arith *a, bool eval)
{
    int64_t v = wa_bitand(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0 || a->p[0] != '^' || a->p[1] == '=') {
            return v;
        }
        ++a->p;
        {
            int64_t r = wa_bitand(a, eval);
            if (eval) {
                v = (int64_t)((uint64_t)v ^ (uint64_t)r);
            }
        }
    }
}

static int64_t wa_bitor(struct we_arith *a, bool eval)
{
    int64_t v = wa_bitxor(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0 || a->p[0] != '|' || a->p[1] == '|' || a->p[1] == '=') {
            return v;
        }
        ++a->p;
        {
            int64_t r = wa_bitxor(a, eval);
            if (eval) {
                v = (int64_t)((uint64_t)v | (uint64_t)r);
            }
        }
    }
}

static int64_t wa_logand(struct we_arith *a, bool eval)
{
    int64_t v = wa_bitor(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0 || a->p[0] != '&' || a->p[1] != '&') {
            return v;
        }
        a->p += 2;
        {
            bool r_eval = eval && v != 0;
            int64_t r = wa_bitor(a, r_eval);
            if (eval) {
                v = (v != 0 && r != 0) ? 1 : 0;
            }
        }
    }
}

static int64_t wa_logor(struct we_arith *a, bool eval)
{
    int64_t v = wa_logand(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0 || a->p[0] != '|' || a->p[1] != '|') {
            return v;
        }
        a->p += 2;
        {
            bool r_eval = eval && v == 0;
            int64_t r = wa_logand(a, r_eval);
            if (eval) {
                v = (v != 0 || r != 0) ? 1 : 0;
            }
        }
    }
}

static int64_t wa_ternary(struct we_arith *a, bool eval)
{
    int64_t cond = wa_logor(a, eval);

    wa_skip(a);
    if (a->err != 0 || *a->p != '?') {
        return cond;
    }
    if (++a->depth > WE_MAX_DEPTH) {
        a->err = MICROS_WRDE_SYNTAX;
        return 0;
    }
    ++a->p;
    {
        int64_t tval = wa_expr(a, eval && cond != 0);

        wa_skip(a);
        if (a->err != 0 || *a->p != ':') {
            --a->depth;
            if (a->err == 0) {
                a->err = MICROS_WRDE_SYNTAX;
            }
            return 0;
        }
        ++a->p;
        {
            int64_t fval = wa_assign(a, eval && cond == 0);
            --a->depth;
            return cond != 0 ? tval : fval;
        }
    }
}

static enum we_assign_op wa_match_assign_op(const char **p)
{
    const char *s = *p;

    if (s[0] == '\0') {
        return WE_ASSIGN_NONE;
    }
    if (s[0] == '=' && s[1] != '=') {
        *p = s + 1;
        return WE_ASSIGN_EQ;
    }
    if (s[0] == '<' && s[1] == '<' && s[2] == '=') {
        *p = s + 3;
        return WE_ASSIGN_SHL;
    }
    if (s[0] == '>' && s[1] == '>' && s[2] == '=') {
        *p = s + 3;
        return WE_ASSIGN_SHR;
    }
    if (s[1] == '=') {
        enum we_assign_op op = WE_ASSIGN_NONE;

        switch (s[0]) {
        case '+': op = WE_ASSIGN_ADD; break;
        case '-': op = WE_ASSIGN_SUB; break;
        case '*': op = WE_ASSIGN_MUL; break;
        case '/': op = WE_ASSIGN_DIV; break;
        case '%': op = WE_ASSIGN_MOD; break;
        case '&': op = WE_ASSIGN_AND; break;
        case '^': op = WE_ASSIGN_XOR; break;
        case '|': op = WE_ASSIGN_OR; break;
        default: break;
        }
        if (op != WE_ASSIGN_NONE) {
            *p = s + 2;
            return op;
        }
    }
    return WE_ASSIGN_NONE;
}

static int64_t wa_assign(struct we_arith *a, bool eval)
{
    const char *save;

    wa_skip(a);
    save = a->p;
    if (we_is_name_start(*a->p)) {
        const char *id_end = a->p;
        enum we_assign_op op;

        while (we_is_name_char(*id_end)) {
            ++id_end;
        }
        a->p = id_end;
        wa_skip(a);
        op = wa_match_assign_op(&a->p);
        if (op != WE_ASSIGN_NONE) {
            int64_t cur = 0;
            int64_t rhs;
            int64_t res = 0;
            char *name;

            if (++a->depth > WE_MAX_DEPTH) {
                a->err = MICROS_WRDE_SYNTAX;
                return 0;
            }
            name = we_strdup_n(save, (size_t)(id_end - save));
            if (name == NULL) {
                --a->depth;
                a->err = MICROS_WRDE_NOSPACE;
                return 0;
            }
            if (op != WE_ASSIGN_EQ && eval) {
                struct we_arith probe = {.wc = a->wc, .p = name, .depth = a->depth, .err = 0};

                cur = wa_unary(&probe, true);
                if (probe.err != 0) {
                    free(name);
                    --a->depth;
                    a->err = probe.err;
                    return 0;
                }
            }
            rhs = wa_assign(a, eval);
            --a->depth;
            if (a->err != 0 || !eval) {
                free(name);
                return rhs;
            }
            switch (op) {
            case WE_ASSIGN_EQ: res = rhs; break;
            case WE_ASSIGN_ADD: res = (int64_t)((uint64_t)cur + (uint64_t)rhs); break;
            case WE_ASSIGN_SUB: res = (int64_t)((uint64_t)cur - (uint64_t)rhs); break;
            case WE_ASSIGN_MUL: res = (int64_t)((uint64_t)cur * (uint64_t)rhs); break;
            case WE_ASSIGN_DIV: res = wa_divmod(cur, rhs, false, &a->err); break;
            case WE_ASSIGN_MOD: res = wa_divmod(cur, rhs, true, &a->err); break;
            case WE_ASSIGN_SHL: res = wa_lshift(cur, rhs, &a->err); break;
            case WE_ASSIGN_SHR: res = wa_rshift(cur, rhs, &a->err); break;
            case WE_ASSIGN_AND: res = (int64_t)((uint64_t)cur & (uint64_t)rhs); break;
            case WE_ASSIGN_XOR: res = (int64_t)((uint64_t)cur ^ (uint64_t)rhs); break;
            case WE_ASSIGN_OR: res = (int64_t)((uint64_t)cur | (uint64_t)rhs); break;
            case WE_ASSIGN_NONE: break;
            }
            if (a->err == 0 && a->wc->ops != NULL && a->wc->ops->set_env != NULL) {
                char nbuf[32];

                (void)snprintf(nbuf, sizeof(nbuf), "%" PRId64, res);
                if (a->wc->ops->set_env(a->wc->ops->ctx, name, nbuf) != 0) {
                    a->err = MICROS_WRDE_NOSPACE;
                }
            }
            free(name);
            return res;
        }
        a->p = save;
    }
    return wa_ternary(a, eval);
}

static int64_t wa_expr(struct we_arith *a, bool eval)
{
    int64_t v = wa_assign(a, eval);

    for (;;) {
        wa_skip(a);
        if (a->err != 0 || *a->p != ',') {
            return v;
        }
        ++a->p;
        v = wa_assign(a, eval);
    }
}

/* ---- Depth-bounded scanning helpers for balanced $(...), $((...)), ${...}, `...` ---- */

static bool we_scan_dollar_paren(
    const char *src, size_t len, size_t start, int depth, size_t *end_out
);
static bool we_scan_backtick(
    const char *src, size_t len, size_t start, size_t *end_out
);
static bool we_scan_brace(
    const char *src, size_t len, size_t start, bool in_dquote, int depth, size_t *end_out
);

static bool we_scan_squote(const char *src, size_t len, size_t start, size_t *end_out)
{
    for (size_t i = start + 1U; i < len; ++i) {
        if (src[i] == '\'') {
            *end_out = i;
            return true;
        }
    }
    return false;
}

static bool we_scan_dquote(
    const char *src, size_t len, size_t start, int depth, size_t *end_out
)
{
    size_t i = start + 1U;

    if (depth > WE_MAX_DEPTH) {
        return false;
    }
    while (i < len) {
        if (src[i] == '\\') {
            if (i + 1U >= len) {
                return false;
            }
            i += 2U;
            continue;
        }
        if (src[i] == '"') {
            *end_out = i;
            return true;
        }
        if (src[i] == '`') {
            size_t bt_end = 0;

            if (!we_scan_backtick(src, len, i, &bt_end)) {
                return false;
            }
            i = bt_end + 1U;
            continue;
        }
        if (src[i] == '$' && i + 1U < len) {
            size_t sub_end = 0;

            if (src[i + 1U] == '{') {
                if (!we_scan_brace(src, len, i + 1U, true, depth + 1, &sub_end)) {
                    return false;
                }
                i = sub_end + 1U;
                continue;
            }
            if (src[i + 1U] == '(') {
                if (!we_scan_dollar_paren(src, len, i + 1U, depth + 1, &sub_end)) {
                    return false;
                }
                i = sub_end + 1U;
                continue;
            }
        }
        ++i;
    }
    return false;
}

static bool we_scan_backtick(const char *src, size_t len, size_t start, size_t *end_out)
{
    size_t i = start + 1U;

    while (i < len) {
        if (src[i] == '\\') {
            if (i + 1U >= len) {
                return false;
            }
            i += 2U;
            continue;
        }
        if (src[i] == '`') {
            *end_out = i;
            return true;
        }
        ++i;
    }
    return false;
}

static bool we_scan_brace(
    const char *src, size_t len, size_t start, bool in_dquote, int depth, size_t *end_out
)
{
    size_t i = start + 1U;

    if (depth > WE_MAX_DEPTH) {
        return false;
    }
    while (i < len) {
        if (src[i] == '\\') {
            if (i + 1U >= len) {
                return false;
            }
            i += 2U;
            continue;
        }
        if (src[i] == '}') {
            *end_out = i;
            return true;
        }
        if (!in_dquote && src[i] == '\'') {
            size_t sq_end = 0;

            if (!we_scan_squote(src, len, i, &sq_end)) {
                return false;
            }
            i = sq_end + 1U;
            continue;
        }
        if (src[i] == '"') {
            size_t dq_end = 0;

            if (!we_scan_dquote(src, len, i, depth + 1, &dq_end)) {
                return false;
            }
            i = dq_end + 1U;
            continue;
        }
        if (src[i] == '`') {
            size_t bt_end = 0;

            if (!we_scan_backtick(src, len, i, &bt_end)) {
                return false;
            }
            i = bt_end + 1U;
            continue;
        }
        if (src[i] == '$' && i + 1U < len) {
            size_t sub_end = 0;

            if (src[i + 1U] == '{') {
                if (!we_scan_brace(src, len, i + 1U, in_dquote, depth + 1, &sub_end)) {
                    return false;
                }
                i = sub_end + 1U;
                continue;
            }
            if (src[i + 1U] == '(') {
                if (!we_scan_dollar_paren(src, len, i + 1U, depth + 1, &sub_end)) {
                    return false;
                }
                i = sub_end + 1U;
                continue;
            }
        }
        ++i;
    }
    return false;
}

/* Scans either $((...)) (when start+1 is '(') or $(...) starting at the first '('. */
static bool we_scan_dollar_paren(
    const char *src, size_t len, size_t start, int depth, size_t *end_out
)
{
    bool arith = (start + 1U < len && src[start + 1U] == '(');
    size_t i = arith ? start + 2U : start + 1U;
    size_t paren_depth = 0;

    if (depth > WE_MAX_DEPTH) {
        return false;
    }
    while (i < len) {
        if (src[i] == '\\') {
            if (i + 1U >= len) {
                return false;
            }
            i += 2U;
            continue;
        }
        if (src[i] == '\'') {
            size_t sq_end = 0;

            if (!we_scan_squote(src, len, i, &sq_end)) {
                return false;
            }
            i = sq_end + 1U;
            continue;
        }
        if (src[i] == '"') {
            size_t dq_end = 0;

            if (!we_scan_dquote(src, len, i, depth + 1, &dq_end)) {
                return false;
            }
            i = dq_end + 1U;
            continue;
        }
        if (src[i] == '`') {
            size_t bt_end = 0;

            if (!we_scan_backtick(src, len, i, &bt_end)) {
                return false;
            }
            i = bt_end + 1U;
            continue;
        }
        if (src[i] == '$' && i + 1U < len) {
            size_t sub_end = 0;

            if (src[i + 1U] == '{') {
                if (!we_scan_brace(src, len, i + 1U, false, depth + 1, &sub_end)) {
                    return false;
                }
                i = sub_end + 1U;
                continue;
            }
            if (src[i + 1U] == '(') {
                if (!we_scan_dollar_paren(src, len, i + 1U, depth + 1, &sub_end)) {
                    return false;
                }
                i = sub_end + 1U;
                continue;
            }
        }
        if (src[i] == '(') {
            ++paren_depth;
            ++i;
            continue;
        }
        if (src[i] == ')') {
            if (paren_depth > 0) {
                --paren_depth;
                ++i;
                continue;
            }
            if (arith) {
                if (i + 1U < len && src[i + 1U] == ')') {
                    *end_out = i + 1U;
                    return true;
                }
                return false;
            }
            *end_out = i;
            return true;
        }
        ++i;
    }
    return false;
}

/* ---- Pattern trimming (${var#pat}, ${var##pat}, ${var%pat}, ${var%%pat}) ---- */

static int we_pattern_trim(
    const struct we_ctx *wc, const char *val, const char *pat,
    bool is_prefix, bool longest, char **out_str
)
{
    size_t vlen = strlen(val);

    if (wc->ops == NULL || wc->ops->fnmatch_fn == NULL) {
        *out_str = we_strdup_n(val, vlen);
        return *out_str == NULL ? MICROS_WRDE_NOSPACE : 0;
    }
    if (is_prefix) {
        size_t start = longest ? vlen : 0U;

        for (;;) {
            char *sub = we_strdup_n(val, start);

            if (sub == NULL) {
                return MICROS_WRDE_NOSPACE;
            }
            if (wc->ops->fnmatch_fn(pat, sub) == 0) {
                free(sub);
                *out_str = we_strdup_n(val + start, vlen - start);
                return *out_str == NULL ? MICROS_WRDE_NOSPACE : 0;
            }
            free(sub);
            if (longest) {
                if (start == 0) {
                    break;
                }
                --start;
            } else {
                if (start == vlen) {
                    break;
                }
                ++start;
            }
        }
    } else {
        size_t pos = longest ? 0U : vlen;

        for (;;) {
            if (wc->ops->fnmatch_fn(pat, val + pos) == 0) {
                *out_str = we_strdup_n(val, pos);
                return *out_str == NULL ? MICROS_WRDE_NOSPACE : 0;
            }
            if (longest) {
                if (pos == vlen) {
                    break;
                }
                ++pos;
            } else {
                if (pos == 0) {
                    break;
                }
                --pos;
            }
        }
    }
    *out_str = we_strdup_n(val, vlen);
    return *out_str == NULL ? MICROS_WRDE_NOSPACE : 0;
}

/* ---- Command substitution & arithmetic expansion helpers ---- */

static int we_run_cmdsub(
    struct we_ctx *wc, const char *cmd, size_t cmd_len, bool outer_quoted, struct we_buf *out
)
{
    char *copy;
    char *res = NULL;
    size_t res_len = 0;
    int rc;

    if ((wc->flags & MICROS_WRDE_NOCMD) != 0) {
        return MICROS_WRDE_CMDSUB;
    }
    if (wc->ops == NULL || wc->ops->run_cmd == NULL) {
        return MICROS_WRDE_CMDSUB;
    }
    copy = we_strdup_n(cmd, cmd_len);
    if (copy == NULL) {
        return MICROS_WRDE_NOSPACE;
    }
    rc = wc->ops->run_cmd(
        wc->ops->ctx, copy, (wc->flags & MICROS_WRDE_SHOWERR) != 0, &res, &res_len
    );
    free(copy);
    if (rc != 0) {
        free(res);
        return rc;
    }
    while (res_len > 0 && res[res_len - 1U] == '\n') {
        --res_len;
    }
    if (!we_buf_push_str(out, res != NULL ? res : "", res_len,
                         (uint8_t)(WE_CH_EXPANDED | (outer_quoted ? WE_CH_QUOTED : 0U)))) {
        free(res);
        return MICROS_WRDE_NOSPACE;
    }
    free(res);
    return 0;
}

static int we_expand_arith(
    struct we_ctx *wc, const char *expr, size_t expr_len, bool outer_quoted, struct we_buf *out
)
{
    struct we_buf expanded = {0};
    char *expr_cstr;
    struct we_arith a;
    int64_t val;
    char nbuf[32];
    int rc;

    if (wc->depth >= WE_MAX_DEPTH) {
        return MICROS_WRDE_SYNTAX;
    }
    ++wc->depth;
    rc = we_expand_span(
        wc, expr, expr_len,
        WE_SPAN_IN_DQUOTE | WE_SPAN_OUTER_QUOTED | WE_SPAN_NO_SQUOTE, &expanded
    );
    --wc->depth;
    if (rc != 0) {
        we_buf_free(&expanded);
        return rc;
    }
    expr_cstr = we_buf_to_cstr(&expanded, NULL);
    we_buf_free(&expanded);
    if (expr_cstr == NULL) {
        return MICROS_WRDE_NOSPACE;
    }
    a = (struct we_arith){
        .wc = wc,
        .p = expr_cstr,
        .depth = 0,
        .err = 0,
    };
    wa_skip(&a);
    if (*a.p == '\0') {
        val = 0;
    } else {
        val = wa_expr(&a, true);
        wa_skip(&a);
        if (a.err == 0 && *a.p != '\0') {
            a.err = MICROS_WRDE_SYNTAX;
        }
    }
    free(expr_cstr);
    if (a.err != 0) {
        return a.err;
    }
    (void)snprintf(nbuf, sizeof(nbuf), "%" PRId64, val);
    return we_buf_push_str(
        out, nbuf, strlen(nbuf),
        (uint8_t)(WE_CH_EXPANDED | (outer_quoted ? WE_CH_QUOTED : 0U))
    ) ? 0 : MICROS_WRDE_NOSPACE;
}

/* ---- Braced parameter expansion ${...} ---- */

static int we_expand_brace_word(
    struct we_ctx *wc, const char *word, size_t wlen, bool outer_quoted, struct we_buf *out
)
{
    unsigned int sub_flags = WE_SPAN_IN_EXPANSION | WE_SPAN_IN_BRACE;

    if (outer_quoted) {
        sub_flags |= WE_SPAN_OUTER_QUOTED | WE_SPAN_NO_SQUOTE;
        return we_expand_span(wc, word, wlen, sub_flags, out);
    }
    return we_expand_word_with_tilde(wc, word, wlen, sub_flags, out);
}

static int we_expand_brace(
    struct we_ctx *wc, const char *body, size_t blen, bool outer_quoted, struct we_buf *out
)
{
    uint8_t out_fl = (uint8_t)(WE_CH_EXPANDED | (outer_quoted ? WE_CH_QUOTED : 0U));
    size_t pos = 0;
    bool is_len = false;
    char *name;
    const char *val;

    if (blen == 0) {
        return MICROS_WRDE_SYNTAX;
    }
    if (body[0] == '#' && blen > 1U) {
        is_len = true;
        pos = 1U;
    }
    if (!we_is_name_start(body[pos])) {
        return MICROS_WRDE_SYNTAX;
    }
    {
        size_t nstart = pos;

        while (pos < blen && we_is_name_char(body[pos])) {
            ++pos;
        }
        name = we_strdup_n(body + nstart, pos - nstart);
        if (name == NULL) {
            return MICROS_WRDE_NOSPACE;
        }
    }
    val = we_getenv(wc, name);
    if (is_len) {
        char nbuf[32];

        free(name);
        if (pos != blen) {
            return MICROS_WRDE_SYNTAX;
        }
        if (val == NULL && (wc->flags & MICROS_WRDE_UNDEF) != 0) {
            return MICROS_WRDE_BADVAL;
        }
        (void)snprintf(nbuf, sizeof(nbuf), "%zu", val != NULL ? strlen(val) : (size_t)0);
        return we_buf_push_str(out, nbuf, strlen(nbuf), out_fl) ? 0 : MICROS_WRDE_NOSPACE;
    }
    if (pos == blen) {
        free(name);
        if (val == NULL) {
            if ((wc->flags & MICROS_WRDE_UNDEF) != 0) {
                return MICROS_WRDE_BADVAL;
            }
            return 0;
        }
        return we_buf_push_str(out, val, strlen(val), out_fl) ? 0 : MICROS_WRDE_NOSPACE;
    }
    if (body[pos] == '#' || body[pos] == '%') {
        bool is_prefix = body[pos] == '#';
        bool longest = false;
        struct we_buf pat_buf = {0};
        char *trimmed = NULL;
        int rc;

        ++pos;
        if (pos < blen && body[pos] == (is_prefix ? '#' : '%')) {
            longest = true;
            ++pos;
        }
        free(name);
        if (val == NULL) {
            if ((wc->flags & MICROS_WRDE_UNDEF) != 0) {
                return MICROS_WRDE_BADVAL;
            }
            return 0;
        }
        if (wc->depth >= WE_MAX_DEPTH) {
            return MICROS_WRDE_SYNTAX;
        }
        ++wc->depth;
        if (outer_quoted) {
            rc = we_expand_span(
                wc, body + pos, blen - pos, WE_SPAN_IN_BRACE | WE_SPAN_NO_SQUOTE, &pat_buf
            );
        } else {
            rc = we_expand_word_with_tilde(
                wc, body + pos, blen - pos, WE_SPAN_IN_BRACE, &pat_buf
            );
        }
        --wc->depth;
        if (rc != 0) {
            we_buf_free(&pat_buf);
            return rc;
        }
        {
            struct we_buf escaped_pat = {0};

            for (size_t k = 0; k < pat_buf.len; ++k) {
                char ch;

                if ((pat_buf.flags[k] & WE_CH_EMPTY_QUOTE) != 0) {
                    continue;
                }
                ch = pat_buf.data[k];
                if ((pat_buf.flags[k] & WE_CH_QUOTED) != 0 && we_is_fnmatch_meta(ch)) {
                    if (!we_buf_push(&escaped_pat, '\\', 0)) {
                        we_buf_free(&escaped_pat);
                        we_buf_free(&pat_buf);
                        return MICROS_WRDE_NOSPACE;
                    }
                }
                if (!we_buf_push(&escaped_pat, ch, 0)) {
                    we_buf_free(&escaped_pat);
                    we_buf_free(&pat_buf);
                    return MICROS_WRDE_NOSPACE;
                }
            }
            we_buf_free(&pat_buf);
            rc = we_pattern_trim(
                wc, val, escaped_pat.data != NULL ? escaped_pat.data : "",
                is_prefix, longest, &trimmed
            );
            we_buf_free(&escaped_pat);
        }
        if (rc != 0) {
            return rc;
        }
        rc = we_buf_push_str(out, trimmed, strlen(trimmed), out_fl) ? 0 : MICROS_WRDE_NOSPACE;
        free(trimmed);
        return rc;
    }
    {
        bool check_null = false;
        char op;
        bool unset_or_null;

        if (body[pos] == ':') {
            check_null = true;
            ++pos;
        }
        if (pos >= blen || (body[pos] != '-' && body[pos] != '='
                            && body[pos] != '?' && body[pos] != '+')) {
            free(name);
            return MICROS_WRDE_SYNTAX;
        }
        op = body[pos++];
        unset_or_null = (val == NULL) || (check_null && *val == '\0');
        if (op == '+') {
            free(name);
            if (unset_or_null) {
                return 0;
            }
            if (wc->depth >= WE_MAX_DEPTH) {
                return MICROS_WRDE_SYNTAX;
            }
            ++wc->depth;
            {
                int rc = we_expand_brace_word(wc, body + pos, blen - pos, outer_quoted, out);
                --wc->depth;
                return rc;
            }
        }
        if (!unset_or_null) {
            free(name);
            return we_buf_push_str(out, val, strlen(val), out_fl) ? 0 : MICROS_WRDE_NOSPACE;
        }
        if (op == '?') {
            free(name);
            return MICROS_WRDE_BADVAL;
        }
        if (op == '-') {
            free(name);
            if (wc->depth >= WE_MAX_DEPTH) {
                return MICROS_WRDE_SYNTAX;
            }
            ++wc->depth;
            {
                int rc = we_expand_brace_word(wc, body + pos, blen - pos, outer_quoted, out);
                --wc->depth;
                return rc;
            }
        }
        /* op == '=': expand word, assign to env, and emit. */
        {
            struct we_buf assigned = {0};
            char *assigned_cstr;
            size_t assigned_len = 0;
            int rc;

            if (wc->depth >= WE_MAX_DEPTH) {
                free(name);
                return MICROS_WRDE_SYNTAX;
            }
            ++wc->depth;
            rc = we_expand_brace_word(wc, body + pos, blen - pos, outer_quoted, &assigned);
            --wc->depth;
            if (rc != 0) {
                we_buf_free(&assigned);
                free(name);
                return rc;
            }
            assigned_cstr = we_buf_to_cstr(&assigned, &assigned_len);
            we_buf_free(&assigned);
            if (assigned_cstr == NULL) {
                free(name);
                return MICROS_WRDE_NOSPACE;
            }
            if (wc->ops != NULL && wc->ops->set_env != NULL) {
                if (wc->ops->set_env(wc->ops->ctx, name, assigned_cstr) != 0) {
                    free(assigned_cstr);
                    free(name);
                    return MICROS_WRDE_NOSPACE;
                }
            }
            free(name);
            rc = we_buf_push_str(out, assigned_cstr, assigned_len, out_fl)
                ? 0 : MICROS_WRDE_NOSPACE;
            free(assigned_cstr);
            return rc;
        }
    }
}

/* ---- Core span expansion (quotes, backslashes, $, backticks) ---- */

static int we_expand_backtick_body(
    struct we_ctx *wc, const char *src, size_t len, bool outer_quoted, struct we_buf *out
)
{
    struct we_buf cmd = {0};
    int rc;

    for (size_t i = 0; i < len; ++i) {
        if (src[i] == '\\' && i + 1U < len) {
            char next = src[i + 1U];

            if (next == '$' || next == '`' || next == '\\' || (outer_quoted && next == '"')) {
                ++i;
                if (!we_buf_push(&cmd, next, 0)) {
                    we_buf_free(&cmd);
                    return MICROS_WRDE_NOSPACE;
                }
                continue;
            }
        }
        if (!we_buf_push(&cmd, src[i], 0)) {
            we_buf_free(&cmd);
            return MICROS_WRDE_NOSPACE;
        }
    }
    rc = we_run_cmdsub(wc, cmd.data != NULL ? cmd.data : "", cmd.len, outer_quoted, out);
    we_buf_free(&cmd);
    return rc;
}

static int we_expand_span(
    struct we_ctx *wc, const char *src, size_t len, unsigned int span_flags, struct we_buf *out
)
{
    bool in_dquote = (span_flags & WE_SPAN_IN_DQUOTE) != 0;
    bool outer_quoted = (span_flags & WE_SPAN_OUTER_QUOTED) != 0;
    bool in_expansion = (span_flags & WE_SPAN_IN_EXPANSION) != 0;
    bool in_brace = (span_flags & WE_SPAN_IN_BRACE) != 0;
    bool no_squote = (span_flags & WE_SPAN_NO_SQUOTE) != 0;
    size_t i = 0;

    while (i < len) {
        char c = src[i];

        if (!in_dquote && !no_squote && c == '\'') {
            size_t sq_end = 0;
            size_t n;

            if (!we_scan_squote(src, len, i, &sq_end)) {
                return MICROS_WRDE_SYNTAX;
            }
            n = sq_end - i - 1U;
            if (n == 0) {
                if (!we_buf_push(out, '\0', WE_CH_QUOTED | WE_CH_EMPTY_QUOTE)) {
                    return MICROS_WRDE_NOSPACE;
                }
            } else if (!we_buf_push_str(out, src + i + 1U, n, WE_CH_QUOTED)) {
                return MICROS_WRDE_NOSPACE;
            }
            i = sq_end + 1U;
            continue;
        }
        if (!in_dquote && c == '"') {
            size_t dq_end = 0;
            size_t before_len = out->len;
            int rc;

            if (!we_scan_dquote(src, len, i, wc->depth, &dq_end)) {
                return MICROS_WRDE_SYNTAX;
            }
            if (wc->depth >= WE_MAX_DEPTH) {
                return MICROS_WRDE_SYNTAX;
            }
            ++wc->depth;
            rc = we_expand_span(
                wc, src + i + 1U, dq_end - i - 1U,
                WE_SPAN_IN_DQUOTE | WE_SPAN_OUTER_QUOTED | WE_SPAN_NO_SQUOTE
                    | (in_expansion ? WE_SPAN_IN_EXPANSION : 0U),
                out
            );
            --wc->depth;
            if (rc != 0) {
                return rc;
            }
            if (out->len == before_len) {
                if (!we_buf_push(out, '\0', WE_CH_QUOTED | WE_CH_EMPTY_QUOTE)) {
                    return MICROS_WRDE_NOSPACE;
                }
            }
            i = dq_end + 1U;
            continue;
        }
        if (c == '\\') {
            if (i + 1U >= len) {
                return MICROS_WRDE_SYNTAX;
            }
            {
                char next = src[i + 1U];

                if (next == '\n') {
                    i += 2U;
                    continue;
                }
                if (!outer_quoted || next == '$' || next == '`' || next == '"' || next == '\\'
                    || (in_brace && next == '}')) {
                    if (!we_buf_push(out, next, WE_CH_QUOTED)) {
                        return MICROS_WRDE_NOSPACE;
                    }
                    i += 2U;
                    continue;
                }
                if (!we_buf_push(out, '\\', WE_CH_QUOTED)) {
                    return MICROS_WRDE_NOSPACE;
                }
                ++i;
                continue;
            }
        }
        if (c == '`') {
            size_t bt_end = 0;
            int rc;

            if (!we_scan_backtick(src, len, i, &bt_end)) {
                return MICROS_WRDE_SYNTAX;
            }
            rc = we_expand_backtick_body(wc, src + i + 1U, bt_end - i - 1U, outer_quoted, out);
            if (rc != 0) {
                return rc;
            }
            i = bt_end + 1U;
            continue;
        }
        if (c == '$' && i + 1U < len) {
            char next = src[i + 1U];

            if (next == '{') {
                size_t br_end = 0;
                int rc;

                if (!we_scan_brace(src, len, i + 1U, outer_quoted || no_squote, wc->depth,
                                   &br_end)) {
                    return MICROS_WRDE_SYNTAX;
                }
                rc = we_expand_brace(wc, src + i + 2U, br_end - i - 2U, outer_quoted, out);
                if (rc != 0) {
                    return rc;
                }
                i = br_end + 1U;
                continue;
            }
            if (next == '(') {
                size_t p_end = 0;
                int rc;

                if (!we_scan_dollar_paren(src, len, i + 1U, wc->depth, &p_end)) {
                    return MICROS_WRDE_SYNTAX;
                }
                if (i + 2U < len && src[i + 2U] == '(') {
                    rc = we_expand_arith(wc, src + i + 3U, p_end - i - 4U, outer_quoted, out);
                } else {
                    rc = we_run_cmdsub(wc, src + i + 2U, p_end - i - 2U, outer_quoted, out);
                }
                if (rc != 0) {
                    return rc;
                }
                i = p_end + 1U;
                continue;
            }
            if (we_is_name_start(next)) {
                size_t nstart = i + 1U;
                size_t nend = nstart;
                char *name;
                const char *val;

                while (nend < len && we_is_name_char(src[nend])) {
                    ++nend;
                }
                name = we_strdup_n(src + nstart, nend - nstart);
                if (name == NULL) {
                    return MICROS_WRDE_NOSPACE;
                }
                val = we_getenv(wc, name);
                free(name);
                if (val == NULL) {
                    if ((wc->flags & MICROS_WRDE_UNDEF) != 0) {
                        return MICROS_WRDE_BADVAL;
                    }
                } else if (!we_buf_push_str(
                    out, val, strlen(val),
                    (uint8_t)(WE_CH_EXPANDED | (outer_quoted ? WE_CH_QUOTED : 0U))
                )) {
                    return MICROS_WRDE_NOSPACE;
                }
                i = nend;
                continue;
            }
        }
        if (!we_buf_push(
                out, c,
                (uint8_t)((outer_quoted ? WE_CH_QUOTED : 0U)
                          | (in_expansion ? WE_CH_EXPANDED : 0U))
            )) {
            return MICROS_WRDE_NOSPACE;
        }
        ++i;
    }
    return 0;
}

/* ---- Tilde expansion at word start (and unquoted ${...} words/patterns) ---- */

static int we_expand_word_with_tilde(
    struct we_ctx *wc, const char *word, size_t wlen, unsigned int span_flags, struct we_buf *out
)
{
    if (wlen > 0 && word[0] == '~') {
        size_t prefix_end = 1U;
        bool has_quote = false;

        while (prefix_end < wlen && word[prefix_end] != '/') {
            char ch = word[prefix_end];

            if (ch == '\'' || ch == '"' || ch == '\\' || ch == '$' || ch == '`') {
                has_quote = true;
                break;
            }
            ++prefix_end;
        }
        if (!has_quote) {
            if (prefix_end == 1U) {
                const char *home = we_getenv(wc, "HOME");

                if (home != NULL && *home != '\0') {
                    if (!we_buf_push_str(out, home, strlen(home), WE_CH_QUOTED)) {
                        return MICROS_WRDE_NOSPACE;
                    }
                    return we_expand_span(wc, word + 1U, wlen - 1U, span_flags, out);
                }
            } else if (wc->ops != NULL && wc->ops->get_user_home != NULL) {
                char *user = we_strdup_n(word + 1U, prefix_end - 1U);
                char *home = NULL;
                int hrc;

                if (user == NULL) {
                    return MICROS_WRDE_NOSPACE;
                }
                hrc = wc->ops->get_user_home(wc->ops->ctx, user, &home);
                free(user);
                if (hrc == MICROS_WRDE_NOSPACE) {
                    free(home);
                    return MICROS_WRDE_NOSPACE;
                }
                if (hrc == 0 && home != NULL) {
                    bool pushed = we_buf_push_str(out, home, strlen(home), WE_CH_QUOTED);

                    free(home);
                    if (!pushed) {
                        return MICROS_WRDE_NOSPACE;
                    }
                    return we_expand_span(
                        wc, word + prefix_end, wlen - prefix_end, span_flags, out
                    );
                }
                free(home);
            }
        }
    }
    return we_expand_span(wc, word, wlen, span_flags, out);
}

/* ---- Field splitting + pathname expansion + quote removal ---- */

static bool we_ch_in_str(char c, const char *s)
{
    for (const char *p = s; *p != '\0'; ++p) {
        if (*p == c) {
            return true;
        }
    }
    return false;
}

static bool we_is_ifs_ws(char c, const char *ifs)
{
    return (c == ' ' || c == '\t' || c == '\n') && we_ch_in_str(c, ifs);
}

static bool we_is_ifs_nonws(char c, const char *ifs)
{
    return !we_is_ifs_ws(c, ifs) && we_ch_in_str(c, ifs);
}

static int we_emit_field(
    const struct we_ctx *wc, const char *data, const uint8_t *fl, size_t len, struct we_list *out
)
{
    bool has_glob = false;

    for (size_t i = 0; i < len; ++i) {
        if ((fl[i] & (WE_CH_QUOTED | WE_CH_EMPTY_QUOTE)) == 0
            && (data[i] == '*' || data[i] == '?' || data[i] == '[')) {
            has_glob = true;
            break;
        }
    }
    if (has_glob && wc->ops != NULL && wc->ops->glob_match != NULL) {
        struct we_buf pat = {0};
        char **matches = NULL;
        size_t mcount = 0;
        int grc;

        for (size_t i = 0; i < len; ++i) {
            char c;

            if ((fl[i] & WE_CH_EMPTY_QUOTE) != 0) {
                continue;
            }
            c = data[i];
            if ((fl[i] & WE_CH_QUOTED) != 0 && we_is_fnmatch_meta(c)) {
                if (!we_buf_push(&pat, '\\', 0)) {
                    we_buf_free(&pat);
                    return MICROS_WRDE_NOSPACE;
                }
            }
            if (!we_buf_push(&pat, c, 0)) {
                we_buf_free(&pat);
                return MICROS_WRDE_NOSPACE;
            }
        }
        grc = wc->ops->glob_match(
            wc->ops->ctx, pat.data != NULL ? pat.data : "", &matches, &mcount
        );
        we_buf_free(&pat);
        if (grc == MICROS_WRDE_NOSPACE) {
            return MICROS_WRDE_NOSPACE;
        }
        if (grc == 0 && mcount > 0 && matches != NULL) {
            for (size_t i = 0; i < mcount; ++i) {
                if (!we_list_push(out, matches[i])) {
                    for (size_t j = i + 1U; j < mcount; ++j) {
                        free(matches[j]);
                    }
                    free(matches);
                    return MICROS_WRDE_NOSPACE;
                }
            }
            free(matches);
            return 0;
        }
        if (matches != NULL) {
            for (size_t i = 0; i < mcount; ++i) {
                free(matches[i]);
            }
            free(matches);
        }
    }
    {
        struct we_buf clean = {0};
        char *copy;

        for (size_t i = 0; i < len; ++i) {
            if ((fl[i] & WE_CH_EMPTY_QUOTE) != 0) {
                continue;
            }
            if (!we_buf_push(&clean, data[i], 0)) {
                we_buf_free(&clean);
                return MICROS_WRDE_NOSPACE;
            }
        }
        copy = we_strdup_n(clean.data != NULL ? clean.data : "", clean.len);
        we_buf_free(&clean);
        if (!we_list_push(out, copy)) {
            return MICROS_WRDE_NOSPACE;
        }
    }
    return 0;
}

static bool we_ch_is_splittable(const struct we_buf *b, size_t idx)
{
    return (b->flags[idx] & WE_CH_EXPANDED) != 0
        && (b->flags[idx] & (WE_CH_QUOTED | WE_CH_EMPTY_QUOTE)) == 0;
}

static int we_split_and_emit(
    const struct we_ctx *wc, const struct we_buf *b, struct we_list *out
)
{
    const char *ifs = we_getenv(wc, "IFS");
    size_t i = 0;
    struct we_buf cur = {0};
    bool cur_active = false;

    if (ifs == NULL) {
        ifs = " \t\n";
    }
    if (b->len == 0) {
        return 0;
    }
    if (*ifs == '\0') {
        return we_emit_field(wc, b->data, b->flags, b->len, out);
    }
    /* Skip leading unquoted IFS whitespace before any quoted or non-IFS token. */
    while (i < b->len && we_ch_is_splittable(b, i) && we_is_ifs_ws(b->data[i], ifs)) {
        ++i;
    }
    if (i == b->len) {
        return 0;
    }
    while (i < b->len) {
        if ((b->flags[i] & WE_CH_EMPTY_QUOTE) != 0) {
            cur_active = true;
            ++i;
            continue;
        }
        if (we_ch_is_splittable(b, i) && we_ch_in_str(b->data[i], ifs)) {
            bool saw_nonws = false;

            while (i < b->len && we_ch_is_splittable(b, i) && we_is_ifs_ws(b->data[i], ifs)) {
                ++i;
            }
            if (i < b->len && we_ch_is_splittable(b, i) && we_is_ifs_nonws(b->data[i], ifs)) {
                saw_nonws = true;
                ++i;
                while (i < b->len && we_ch_is_splittable(b, i) && we_is_ifs_ws(b->data[i], ifs)) {
                    ++i;
                }
            }
            if (cur_active || saw_nonws) {
                int rc = we_emit_field(wc, cur.data, cur.flags, cur.len, out);

                we_buf_free(&cur);
                cur_active = false;
                if (rc != 0) {
                    return rc;
                }
            }
            if (saw_nonws && i < b->len && we_ch_is_splittable(b, i)
                && we_is_ifs_nonws(b->data[i], ifs)) {
                cur_active = true;
            }
            continue;
        }
        if (!we_buf_push(&cur, b->data[i], b->flags[i])) {
            we_buf_free(&cur);
            return MICROS_WRDE_NOSPACE;
        }
        cur_active = true;
        ++i;
    }
    if (cur_active) {
        int rc = we_emit_field(wc, cur.data, cur.flags, cur.len, out);

        we_buf_free(&cur);
        return rc;
    }
    we_buf_free(&cur);
    return 0;
}

/* ---- Two-pass top-level tokenizer (pre-validates ALL words before expanding) ---- */

static int we_scan_next_word(
    const char *words, size_t len, size_t *pos, size_t *wstart_out, size_t *wend_out
)
{
    size_t i = *pos;

    while (i < len && (words[i] == ' ' || words[i] == '\t')) {
        ++i;
    }
    if (i >= len) {
        *pos = i;
        *wstart_out = i;
        *wend_out = i;
        return 0;
    }
    if (we_is_badchar(words[i])) {
        return MICROS_WRDE_BADCHAR;
    }
    *wstart_out = i;
    while (i < len && words[i] != ' ' && words[i] != '\t') {
        char c = words[i];

        if (c == '\\') {
            if (i + 1U >= len) {
                return MICROS_WRDE_SYNTAX;
            }
            i += 2U;
            continue;
        }
        if (c == '\'') {
            size_t sq_end = 0;

            if (!we_scan_squote(words, len, i, &sq_end)) {
                return MICROS_WRDE_SYNTAX;
            }
            i = sq_end + 1U;
            continue;
        }
        if (c == '"') {
            size_t dq_end = 0;

            if (!we_scan_dquote(words, len, i, 1, &dq_end)) {
                return MICROS_WRDE_SYNTAX;
            }
            i = dq_end + 1U;
            continue;
        }
        if (c == '`') {
            size_t bt_end = 0;

            if (!we_scan_backtick(words, len, i, &bt_end)) {
                return MICROS_WRDE_SYNTAX;
            }
            i = bt_end + 1U;
            continue;
        }
        if (c == '$' && i + 1U < len) {
            size_t sub_end = 0;

            if (words[i + 1U] == '{') {
                if (!we_scan_brace(words, len, i + 1U, false, 1, &sub_end)) {
                    return MICROS_WRDE_SYNTAX;
                }
                i = sub_end + 1U;
                continue;
            }
            if (words[i + 1U] == '(') {
                if (!we_scan_dollar_paren(words, len, i + 1U, 1, &sub_end)) {
                    return MICROS_WRDE_SYNTAX;
                }
                i = sub_end + 1U;
                continue;
            }
        }
        if (we_is_badchar(c)) {
            return MICROS_WRDE_BADCHAR;
        }
        ++i;
    }
    *wend_out = i;
    *pos = i;
    return 0;
}

static int we_tokenize_and_expand(struct we_ctx *wc, const char *words, struct we_list *out)
{
    size_t len = strlen(words);
    size_t pos = 0;

    /* Pass 1: validate entire input for WRDE_BADCHAR / WRDE_SYNTAX before any side effects. */
    while (pos < len) {
        size_t ws = 0;
        size_t we = 0;
        int rc = we_scan_next_word(words, len, &pos, &ws, &we);

        if (rc != 0) {
            return rc;
        }
    }
    /* Pass 2: expand each validated word in order. */
    pos = 0;
    while (pos < len) {
        size_t ws = 0;
        size_t we = 0;
        struct we_buf expanded = {0};
        int rc = we_scan_next_word(words, len, &pos, &ws, &we);

        if (rc != 0) {
            return rc;
        }
        if (ws == we) {
            break;
        }
        rc = we_expand_word_with_tilde(wc, words + ws, we - ws, 0U, &expanded);
        if (rc == 0) {
            rc = we_split_and_emit(wc, &expanded, out);
        }
        we_buf_free(&expanded);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

/*
 * Allocation layout for we_wordv:
 *   raw[0]                       = (char *)(uintptr_t)active_offs
 *   raw[1 .. active_offs]        = caller-owned WRDE_DOOFFS slots (initialized to NULL)
 *   raw[1 + active_offs .. +c-1] = wordexp-owned expanded words
 *   raw[1 + active_offs + c]     = NULL terminator
 * Exposed pointer is pwordexp->we_wordv = raw + 1.
 */
void micros_wordfree_run(micros_wordexp_t *pwordexp)
{
    char **raw;
    size_t offs;

    if (pwordexp == NULL || pwordexp->we_wordv == NULL) {
        return;
    }
    raw = pwordexp->we_wordv - 1;
    offs = (size_t)(uintptr_t)raw[0];
    for (size_t k = 0; k < pwordexp->we_wordc; ++k) {
        free(pwordexp->we_wordv[offs + k]);
    }
    free(raw);
    pwordexp->we_wordv = NULL;
    pwordexp->we_wordc = 0;
}

int micros_wordexp_run(
    const char *words,
    micros_wordexp_t *pwordexp,
    int flags,
    const struct micros_wordexp_ops *ops
)
{
    struct we_ctx wc = {.ops = ops, .flags = flags, .depth = 0};
    struct we_list staged = {0};
    bool append = (flags & MICROS_WRDE_APPEND) != 0;
    bool reuse = (flags & MICROS_WRDE_REUSE) != 0;
    size_t offs = (flags & MICROS_WRDE_DOOFFS) != 0 && pwordexp != NULL ? pwordexp->we_offs : 0U;
    int rc;

    if (words == NULL || pwordexp == NULL || (flags & ~WE_ALL_FLAGS) != 0) {
        return MICROS_WRDE_SYNTAX;
    }
    if (reuse) {
        micros_wordfree_run(pwordexp);
        append = false;
    } else if (!append) {
        pwordexp->we_wordc = 0;
        pwordexp->we_wordv = NULL;
    }
    rc = we_tokenize_and_expand(&wc, words, &staged);
    if (rc != 0) {
        we_list_free(&staged);
        return rc;
    }
    if (append && pwordexp->we_wordv != NULL) {
        char **raw = pwordexp->we_wordv - 1;
        size_t existing_offs = (size_t)(uintptr_t)raw[0];
        size_t old_count = pwordexp->we_wordc;
        size_t total;
        char **grown;

        if (existing_offs > SIZE_MAX - old_count
            || existing_offs + old_count > SIZE_MAX - staged.count - 2U) {
            we_list_free(&staged);
            return MICROS_WRDE_NOSPACE;
        }
        total = 1U + existing_offs + old_count + staged.count + 1U;
        if (total > SIZE_MAX / sizeof(*grown)) {
            we_list_free(&staged);
            return MICROS_WRDE_NOSPACE;
        }
        grown = (char **)realloc(raw, total * sizeof(*grown));
        if (grown == NULL) {
            we_list_free(&staged);
            return MICROS_WRDE_NOSPACE;
        }
        for (size_t i = 0; i < staged.count; ++i) {
            grown[1U + existing_offs + old_count + i] = staged.items[i];
        }
        grown[1U + existing_offs + old_count + staged.count] = NULL;
        free(staged.items);
        pwordexp->we_wordv = grown + 1;
        pwordexp->we_wordc = old_count + staged.count;
        return 0;
    }
    {
        size_t total;
        char **raw;

        if (offs > SIZE_MAX - staged.count - 2U) {
            we_list_free(&staged);
            return MICROS_WRDE_NOSPACE;
        }
        total = 1U + offs + staged.count + 1U;
        if (total > SIZE_MAX / sizeof(*raw)) {
            we_list_free(&staged);
            return MICROS_WRDE_NOSPACE;
        }
        raw = (char **)calloc(total, sizeof(*raw));
        if (raw == NULL) {
            we_list_free(&staged);
            return MICROS_WRDE_NOSPACE;
        }
        raw[0] = (char *)(uintptr_t)offs;
        for (size_t i = 0; i < staged.count; ++i) {
            raw[1U + offs + i] = staged.items[i];
        }
        raw[1U + offs + staged.count] = NULL;
        free(staged.items);
        pwordexp->we_wordv = raw + 1;
        pwordexp->we_wordc = staged.count;
        return 0;
    }
}
