#include "user/posix_lex_yacc/ly_core.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * POSIX.1-2024 lex: ERE -> AST -> Thompson NFA -> Byte EC -> DFA -> C17
 * ========================================================================= */

struct lex_ccl {
    uint64_t w[4]; /* 256-bit set for bytes 0..255 */
};

static void ccl_clear(struct lex_ccl *c)
{
    c->w[0] = c->w[1] = c->w[2] = c->w[3] = 0U;
}

static void ccl_set(struct lex_ccl *c, unsigned char ch)
{
    c->w[ch >> 6] |= (UINT64_C(1) << (ch & 63U));
}

static bool ccl_get(const struct lex_ccl *c, unsigned char ch)
{
    return (c->w[ch >> 6] & (UINT64_C(1) << (ch & 63U))) != 0U;
}

static void ccl_invert(struct lex_ccl *c)
{
    c->w[0] = ~c->w[0];
    c->w[1] = ~c->w[1];
    c->w[2] = ~c->w[2];
    c->w[3] = ~c->w[3];
    /* Byte 0 (NUL) is never matched by negated classes in POSIX lex. */
    c->w[0] &= ~UINT64_C(1);
}

enum re_kind {
    RE_EMPTY = 0,
    RE_CCL,
    RE_CAT,
    RE_ALT,
    RE_STAR,
    RE_PLUS,
    RE_OPT,
    RE_REP
};

struct re_node {
    enum re_kind kind;
    struct lex_ccl ccl;
    struct re_node *lhs;
    struct re_node *rhs;
    int rep_min;
    int rep_max; /* -1 means unbounded */
};

struct lex_def {
    char *name;
    char *expr;
};

struct lex_sc {
    char *name;
    bool is_exclusive;
};

struct lex_rule {
    char *head_pat;
    char *tail_pat;
    char *action;
    int line_no;
    bool bol;
    bool is_eof;
    bool fallthrough;
    bool has_trailing;
    int fixed_tail_len; /* >=0 if tail is fixed length (e.g. $ -> 1), else -1 */
    bool *sc_active;    /* length = sc_count */
    int head_dfa;
    int tail_dfa;
};

enum nfa_kind {
    NFA_EPS = 0,
    NFA_CCL,
    NFA_ACCEPT
};

struct nfa_state {
    enum nfa_kind kind;
    struct lex_ccl ccl;
    int out1;
    int out2;
    int accept_id; /* 1..rule_count for main rules, >rule_count for head/tail */
};

struct dfa_state {
    uint64_t *nfa_bits;
    int *trans;       /* length = num_ec */
    int accept;       /* lowest accept_id, or 0 */
    int *all_accepts; /* sorted unique rule indices (0-based), used if REJECT */
    int all_acc_cnt;
    int hash_next;
};

struct lex_ctx {
    struct ly_buf top_code;
    struct ly_buf prolog_code;
    struct ly_buf user_code;

    struct lex_def *defs;
    size_t def_count;
    size_t def_cap;

    struct lex_sc *scs;
    size_t sc_count;
    size_t sc_cap;

    struct lex_rule *rules;
    size_t rule_count;
    size_t rule_cap;

    bool use_pointer;
    bool uses_reject;
    bool has_eof_rule;
    bool has_error;
    char err_msg[256];

    struct nfa_state *nfa;
    int nfa_count;
    int nfa_cap;
    int nfa_words;

    int num_ec;
    uint8_t byte_to_ec[256];
    uint8_t ec_rep[256];

    struct dfa_state *dfa;
    int dfa_count;
    int dfa_cap;
    int *dfa_buckets;
    int dfa_bucket_count;

    int *dfa_bol;
    int *dfa_nobol;
};

static void lex_err(struct lex_ctx *lx, int line, const char *msg)
{
    if (!lx->has_error) {
        lx->has_error = true;
        if (line > 0) {
            (void)snprintf(lx->err_msg, sizeof(lx->err_msg), "lex: line %d: %s", line, msg);
        } else {
            (void)snprintf(lx->err_msg, sizeof(lx->err_msg), "lex: %s", msg);
        }
    }
}

static void re_free(struct re_node *n)
{
    if (n == NULL) {
        return;
    }
    re_free(n->lhs);
    re_free(n->rhs);
    free(n);
}

static struct re_node *re_new(struct lex_ctx *lx, enum re_kind kind)
{
    struct re_node *n = (struct re_node *)calloc(1U, sizeof(*n));
    if (n == NULL) {
        lex_err(lx, 0, "out of memory");
        return NULL;
    }
    n->kind = kind;
    return n;
}

static int lex_find_sc(const struct lex_ctx *lx, const char *name, size_t len)
{
    for (size_t i = 0U; i < lx->sc_count; ++i) {
        if (strlen(lx->scs[i].name) == len && memcmp(lx->scs[i].name, name, len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool lex_add_sc(struct lex_ctx *lx, const char *name, size_t len, bool is_exclusive, int line)
{
    if (len == 0U) {
        return true;
    }
    if (lex_find_sc(lx, name, len) >= 0) {
        lex_err(lx, line, "duplicate start condition");
        return false;
    }
    if (lx->sc_count >= lx->sc_cap) {
        size_t nc = lx->sc_cap == 0U ? 16U : lx->sc_cap * 2U;
        struct lex_sc *ns = (struct lex_sc *)realloc(lx->scs, nc * sizeof(*ns));
        if (ns == NULL) {
            lex_err(lx, line, "out of memory");
            return false;
        }
        lx->scs = ns;
        lx->sc_cap = nc;
    }
    char *dup = ly_strndup(name, len);
    if (dup == NULL) {
        lex_err(lx, line, "out of memory");
        return false;
    }
    lx->scs[lx->sc_count].name = dup;
    lx->scs[lx->sc_count].is_exclusive = is_exclusive;
    ++lx->sc_count;
    return true;
}

static int lex_find_def_idx(const struct lex_ctx *lx, const char *name, size_t len)
{
    for (size_t i = 0U; i < lx->def_count; ++i) {
        if (strlen(lx->defs[i].name) == len && memcmp(lx->defs[i].name, name, len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool lex_add_def(struct lex_ctx *lx, const char *name, size_t nlen, const char *expr, size_t elen, int line)
{
    char *ndup = ly_strndup(name, nlen);
    char *edup = ly_strndup(expr, elen);
    if (ndup == NULL || edup == NULL) {
        free(ndup);
        free(edup);
        lex_err(lx, line, "out of memory");
        return false;
    }
    for (size_t i = 0U; i < lx->def_count; ++i) {
        if (strcmp(lx->defs[i].name, ndup) == 0) {
            free(lx->defs[i].expr);
            free(ndup);
            lx->defs[i].expr = edup;
            return true;
        }
    }
    if (lx->def_count >= lx->def_cap) {
        size_t nc = lx->def_cap == 0U ? 32U : lx->def_cap * 2U;
        struct lex_def *nd = (struct lex_def *)realloc(lx->defs, nc * sizeof(*nd));
        if (nd == NULL) {
            free(ndup);
            free(edup);
            lex_err(lx, line, "out of memory");
            return false;
        }
        lx->defs = nd;
        lx->def_cap = nc;
    }
    lx->defs[lx->def_count].name = ndup;
    lx->defs[lx->def_count].expr = edup;
    ++lx->def_count;
    return true;
}

static bool is_name_start(char c)
{
    return isalpha((unsigned char)c) || c == '_';
}

static bool is_name_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static char *lex_expand_defs_rec(
    struct lex_ctx *lx,
    const char *pat,
    bool *expanding,
    int depth,
    int line
)
{
    if (depth > 32) {
        lex_err(lx, line, "named definition nesting depth exceeded");
        return NULL;
    }
    struct ly_buf out;
    ly_buf_init(&out);
    if (!ly_buf_reserve(&out, strlen(pat) + 16U)) {
        lex_err(lx, line, "out of memory");
        return NULL;
    }
    bool in_quote = false;
    bool in_ccl = false;
    size_t i = 0U;
    size_t len = strlen(pat);

    while (i < len) {
        if (out.len > 65536U) {
            ly_buf_free(&out);
            lex_err(lx, line, "expanded regular expression too large");
            return NULL;
        }
        char c = pat[i];
        if (c == '\\' && i + 1U < len) {
            (void)ly_buf_putc(&out, pat[i]);
            (void)ly_buf_putc(&out, pat[i + 1U]);
            i += 2U;
            continue;
        }
        if (in_quote) {
            if (c == '"') {
                in_quote = false;
            }
            (void)ly_buf_putc(&out, c);
            ++i;
            continue;
        }
        if (in_ccl) {
            if (c == '[' && i + 1U < len && pat[i + 1U] == ':') {
                const char *end = strstr(pat + i + 2U, ":]");
                if (end != NULL) {
                    size_t chunk = (size_t)(end - (pat + i)) + 2U;
                    (void)ly_buf_append(&out, pat + i, chunk);
                    i += chunk;
                    continue;
                }
            }
            if (c == ']') {
                in_ccl = false;
            }
            (void)ly_buf_putc(&out, c);
            ++i;
            continue;
        }
        if (c == '"') {
            in_quote = true;
            (void)ly_buf_putc(&out, c);
            ++i;
            continue;
        }
        if (c == '[') {
            in_ccl = true;
            (void)ly_buf_putc(&out, c);
            ++i;
            if (i < len && pat[i] == '^') {
                (void)ly_buf_putc(&out, pat[i++]);
            }
            if (i < len && pat[i] == ']') {
                (void)ly_buf_putc(&out, pat[i++]);
            }
            continue;
        }
        if (c == '{' && i + 1U < len && is_name_start(pat[i + 1U])) {
            size_t j = i + 1U;
            while (j < len && is_name_char(pat[j])) {
                ++j;
            }
            if (j < len && pat[j] == '}') {
                int did = lex_find_def_idx(lx, pat + i + 1U, j - (i + 1U));
                if (did < 0) {
                    lex_err(lx, line, "undefined named definition");
                    ly_buf_free(&out);
                    return NULL;
                }
                if (expanding[did]) {
                    lex_err(lx, line, "recursive macro definition expansion");
                    ly_buf_free(&out);
                    return NULL;
                }
                expanding[did] = true;
                char *exp = lex_expand_defs_rec(lx, lx->defs[did].expr, expanding, depth + 1, line);
                expanding[did] = false;
                if (exp == NULL) {
                    ly_buf_free(&out);
                    return NULL;
                }
                (void)ly_buf_putc(&out, '(');
                (void)ly_buf_puts(&out, exp);
                (void)ly_buf_putc(&out, ')');
                free(exp);
                i = j + 1U;
                continue;
            }
        }
        (void)ly_buf_putc(&out, c);
        ++i;
    }
    if (out.oom || out.len > 65536U) {
        ly_buf_free(&out);
        lex_err(lx, line, out.oom ? "out of memory" : "expanded regular expression too large");
        return NULL;
    }
    return out.data;
}

static char *lex_expand_defs(struct lex_ctx *lx, const char *pat, int line)
{
    bool *expanding = (bool *)calloc(lx->def_count > 0U ? lx->def_count : 1U, sizeof(bool));
    if (expanding == NULL) {
        lex_err(lx, line, "out of memory");
        return NULL;
    }
    char *res = lex_expand_defs_rec(lx, pat, expanding, 0, line);
    free(expanding);
    return res;
}

/* -------- Regex Parser (Expanded ERE -> AST) -------- */

struct re_parser {
    struct lex_ctx *lx;
    const char *p;
    int line;
};

static unsigned char parse_escape(struct re_parser *rp)
{
    char c = *rp->p;
    if (c == '\0') {
        return '\\';
    }
    ++rp->p;
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return '\v';
    case 'b': return '\b';
    case 'a': return '\a';
    case 'x': {
        unsigned int v = 0U;
        int cnt = 0;
        while (cnt < 2 && isxdigit((unsigned char)*rp->p)) {
            char h = *rp->p++;
            unsigned int d = (unsigned int)(isdigit((unsigned char)h)
                ? (h - '0') : (tolower((unsigned char)h) - 'a' + 10));
            v = (v << 4) | d;
            ++cnt;
        }
        return cnt > 0 ? (unsigned char)v : (unsigned char)c;
    }
    default:
        if (c >= '0' && c <= '7') {
            unsigned int v = (unsigned int)(c - '0');
            for (int k = 0; k < 2 && *rp->p >= '0' && *rp->p <= '7'; ++k) {
                v = (v << 3) | (unsigned int)(*rp->p++ - '0');
            }
            return (unsigned char)(v & 0xffU);
        }
        return (unsigned char)c;
    }
}

static void ccl_add_posix_class(struct lex_ccl *ccl, const char *name, size_t len)
{
    for (int ch = 1; ch < 256; ++ch) {
        bool match = false;
        if (len == 5U && memcmp(name, "alpha", 5U) == 0) match = isalpha(ch) != 0;
        else if (len == 5U && memcmp(name, "digit", 5U) == 0) match = isdigit(ch) != 0;
        else if (len == 5U && memcmp(name, "alnum", 5U) == 0) match = isalnum(ch) != 0;
        else if (len == 5U && memcmp(name, "space", 5U) == 0) match = isspace(ch) != 0;
        else if (len == 5U && memcmp(name, "blank", 5U) == 0) match = (ch == ' ' || ch == '\t');
        else if (len == 5U && memcmp(name, "lower", 5U) == 0) match = islower(ch) != 0;
        else if (len == 5U && memcmp(name, "upper", 5U) == 0) match = isupper(ch) != 0;
        else if (len == 6U && memcmp(name, "xdigit", 6U) == 0) match = isxdigit(ch) != 0;
        else if (len == 5U && memcmp(name, "punct", 5U) == 0) match = ispunct(ch) != 0;
        else if (len == 5U && memcmp(name, "print", 5U) == 0) match = isprint(ch) != 0;
        else if (len == 5U && memcmp(name, "graph", 5U) == 0) match = isgraph(ch) != 0;
        else if (len == 5U && memcmp(name, "cntrl", 5U) == 0) match = iscntrl(ch) != 0;
        if (match) {
            ccl_set(ccl, (unsigned char)ch);
        }
    }
}

static struct re_node *parse_re_alt(struct re_parser *rp);

static struct re_node *parse_re_ccl(struct re_parser *rp)
{
    struct re_node *n = re_new(rp->lx, RE_CCL);
    if (n == NULL) {
        return NULL;
    }
    bool neg = false;
    if (*rp->p == '^') {
        neg = true;
        ++rp->p;
    }
    bool first = true;
    while (*rp->p != '\0' && (*rp->p != ']' || first)) {
        first = false;
        if (*rp->p == '[' && rp->p[1] == ':') {
            const char *end = strstr(rp->p + 2, ":]");
            if (end != NULL) {
                ccl_add_posix_class(&n->ccl, rp->p + 2, (size_t)(end - (rp->p + 2)));
                rp->p = end + 2;
                continue;
            }
        }
        unsigned char c1;
        if (*rp->p == '\\') {
            ++rp->p;
            c1 = parse_escape(rp);
        } else {
            c1 = (unsigned char)*rp->p++;
        }
        if (*rp->p == '-' && rp->p[1] != '\0' && rp->p[1] != ']') {
            ++rp->p;
            unsigned char c2;
            if (*rp->p == '\\') {
                ++rp->p;
                c2 = parse_escape(rp);
            } else {
                c2 = (unsigned char)*rp->p++;
            }
            if (c1 > c2) {
                lex_err(rp->lx, rp->line, "invalid character class range");
                re_free(n);
                return NULL;
            }
            for (unsigned int ch = c1; ch <= c2; ++ch) {
                ccl_set(&n->ccl, (unsigned char)ch);
            }
        } else {
            ccl_set(&n->ccl, c1);
        }
    }
    if (*rp->p != ']') {
        lex_err(rp->lx, rp->line, "unterminated character class");
        re_free(n);
        return NULL;
    }
    ++rp->p;
    if (neg) {
        ccl_invert(&n->ccl);
    }
    return n;
}

static struct re_node *parse_re_atom(struct re_parser *rp)
{
    if (*rp->p == '(') {
        ++rp->p;
        struct re_node *inner = parse_re_alt(rp);
        if (inner == NULL) {
            return NULL;
        }
        if (*rp->p != ')') {
            lex_err(rp->lx, rp->line, "unmatched '(' in pattern");
            re_free(inner);
            return NULL;
        }
        ++rp->p;
        return inner;
    }
    if (*rp->p == '[') {
        ++rp->p;
        return parse_re_ccl(rp);
    }
    if (*rp->p == '"') {
        ++rp->p;
        struct re_node *seq = NULL;
        while (*rp->p != '\0' && *rp->p != '"') {
            unsigned char ch;
            if (*rp->p == '\\') {
                ++rp->p;
                ch = parse_escape(rp);
            } else {
                ch = (unsigned char)*rp->p++;
            }
            struct re_node *lit = re_new(rp->lx, RE_CCL);
            if (lit == NULL) {
                re_free(seq);
                return NULL;
            }
            ccl_set(&lit->ccl, ch);
            if (seq == NULL) {
                seq = lit;
            } else {
                struct re_node *cat = re_new(rp->lx, RE_CAT);
                if (cat == NULL) {
                    re_free(seq);
                    re_free(lit);
                    return NULL;
                }
                cat->lhs = seq;
                cat->rhs = lit;
                seq = cat;
            }
        }
        if (*rp->p != '"') {
            lex_err(rp->lx, rp->line, "unterminated string literal in pattern");
            re_free(seq);
            return NULL;
        }
        ++rp->p;
        return seq != NULL ? seq : re_new(rp->lx, RE_EMPTY);
    }
    if (*rp->p == '.') {
        ++rp->p;
        struct re_node *n = re_new(rp->lx, RE_CCL);
        if (n == NULL) {
            return NULL;
        }
        ccl_set(&n->ccl, '\n');
        ccl_invert(&n->ccl);
        return n;
    }
    unsigned char ch;
    if (*rp->p == '\\') {
        ++rp->p;
        ch = parse_escape(rp);
    } else {
        ch = (unsigned char)*rp->p++;
    }
    struct re_node *n = re_new(rp->lx, RE_CCL);
    if (n == NULL) {
        return NULL;
    }
    ccl_set(&n->ccl, ch);
    return n;
}

static struct re_node *parse_re_repeat(struct re_parser *rp)
{
    struct re_node *n = parse_re_atom(rp);
    if (n == NULL) {
        return NULL;
    }
    for (;;) {
        if (*rp->p == '*' || *rp->p == '+' || *rp->p == '?') {
            char op = *rp->p++;
            struct re_node *w = re_new(rp->lx, op == '*' ? RE_STAR : (op == '+' ? RE_PLUS : RE_OPT));
            if (w == NULL) {
                re_free(n);
                return NULL;
            }
            w->lhs = n;
            n = w;
        } else if (*rp->p == '{' && isdigit((unsigned char)rp->p[1])) {
            ++rp->p;
            int rmin = 0;
            while (isdigit((unsigned char)*rp->p)) {
                if (rmin < 1000) {
                    rmin = rmin * 10 + (*rp->p - '0');
                }
                ++rp->p;
            }
            int rmax = rmin;
            if (*rp->p == ',') {
                ++rp->p;
                if (*rp->p == '}') {
                    rmax = -1;
                } else if (isdigit((unsigned char)*rp->p)) {
                    rmax = 0;
                    while (isdigit((unsigned char)*rp->p)) {
                        if (rmax < 1000) {
                            rmax = rmax * 10 + (*rp->p - '0');
                        }
                        ++rp->p;
                    }
                } else {
                    lex_err(rp->lx, rp->line, "malformed repetition count");
                    re_free(n);
                    return NULL;
                }
            }
            if (*rp->p != '}') {
                lex_err(rp->lx, rp->line, "unterminated '{m,n}' repetition");
                re_free(n);
                return NULL;
            }
            ++rp->p;
            if (rmin > 255 || (rmax >= 0 && (rmax > 255 || rmax < rmin))) {
                lex_err(rp->lx, rp->line, "invalid repetition bounds");
                re_free(n);
                return NULL;
            }
            struct re_node *w = re_new(rp->lx, RE_REP);
            if (w == NULL) {
                re_free(n);
                return NULL;
            }
            w->lhs = n;
            w->rep_min = rmin;
            w->rep_max = rmax;
            n = w;
        } else {
            break;
        }
    }
    return n;
}

static struct re_node *parse_re_concat(struct re_parser *rp)
{
    struct re_node *seq = NULL;
    while (*rp->p != '\0' && *rp->p != '|' && *rp->p != ')') {
        struct re_node *item = parse_re_repeat(rp);
        if (item == NULL) {
            re_free(seq);
            return NULL;
        }
        if (seq == NULL) {
            seq = item;
        } else {
            struct re_node *cat = re_new(rp->lx, RE_CAT);
            if (cat == NULL) {
                re_free(seq);
                re_free(item);
                return NULL;
            }
            cat->lhs = seq;
            cat->rhs = item;
            seq = cat;
        }
    }
    return seq != NULL ? seq : re_new(rp->lx, RE_EMPTY);
}

static struct re_node *parse_re_alt(struct re_parser *rp)
{
    struct re_node *lhs = parse_re_concat(rp);
    if (lhs == NULL) {
        return NULL;
    }
    while (*rp->p == '|') {
        ++rp->p;
        struct re_node *rhs = parse_re_concat(rp);
        if (rhs == NULL) {
            re_free(lhs);
            return NULL;
        }
        struct re_node *alt = re_new(rp->lx, RE_ALT);
        if (alt == NULL) {
            re_free(lhs);
            re_free(rhs);
            return NULL;
        }
        alt->lhs = lhs;
        alt->rhs = rhs;
        lhs = alt;
    }
    return lhs;
}

static int re_fixed_length(const struct re_node *n)
{
    if (n == NULL) {
        return -1;
    }
    switch (n->kind) {
    case RE_EMPTY: return 0;
    case RE_CCL: return 1;
    case RE_CAT: {
        int l = re_fixed_length(n->lhs);
        int r = re_fixed_length(n->rhs);
        return (l >= 0 && r >= 0) ? (l + r) : -1;
    }
    case RE_ALT: {
        int l = re_fixed_length(n->lhs);
        int r = re_fixed_length(n->rhs);
        return (l >= 0 && l == r) ? l : -1;
    }
    case RE_REP: {
        if (n->rep_max == n->rep_min) {
            int l = re_fixed_length(n->lhs);
            return l >= 0 ? (l * n->rep_min) : -1;
        }
        return -1;
    }
    default:
        return -1;
    }
}

/* -------- Thompson NFA Construction -------- */

struct nfa_frag {
    int start;
    int end;
};

static int nfa_add(struct lex_ctx *lx, enum nfa_kind kind, int out1, int out2)
{
    if (lx->nfa_count >= lx->nfa_cap) {
        int nc = lx->nfa_cap == 0 ? 256 : lx->nfa_cap * 2;
        if (nc > 65536) {
            lex_err(lx, 0, "NFA state limit exceeded");
            return -1;
        }
        struct nfa_state *ns = (struct nfa_state *)realloc(lx->nfa, (size_t)nc * sizeof(*ns));
        if (ns == NULL) {
            lex_err(lx, 0, "out of memory");
            return -1;
        }
        lx->nfa = ns;
        lx->nfa_cap = nc;
    }
    int id = lx->nfa_count++;
    lx->nfa[id].kind = kind;
    ccl_clear(&lx->nfa[id].ccl);
    lx->nfa[id].out1 = out1;
    lx->nfa[id].out2 = out2;
    lx->nfa[id].accept_id = 0;
    return id;
}

static struct nfa_frag nfa_compile(struct lex_ctx *lx, const struct re_node *n)
{
    struct nfa_frag fail = {-1, -1};
    if (n == NULL || lx->has_error) {
        return fail;
    }
    switch (n->kind) {
    case RE_EMPTY: {
        int s = nfa_add(lx, NFA_EPS, -1, -1);
        return (struct nfa_frag){s, s};
    }
    case RE_CCL: {
        int e = nfa_add(lx, NFA_EPS, -1, -1);
        int s = nfa_add(lx, NFA_CCL, e, -1);
        if (s < 0 || e < 0) return fail;
        lx->nfa[s].ccl = n->ccl;
        return (struct nfa_frag){s, e};
    }
    case RE_CAT: {
        struct nfa_frag l = nfa_compile(lx, n->lhs);
        struct nfa_frag r = nfa_compile(lx, n->rhs);
        if (l.start < 0 || r.start < 0) return fail;
        lx->nfa[l.end].out1 = r.start;
        return (struct nfa_frag){l.start, r.end};
    }
    case RE_ALT: {
        struct nfa_frag l = nfa_compile(lx, n->lhs);
        struct nfa_frag r = nfa_compile(lx, n->rhs);
        if (l.start < 0 || r.start < 0) return fail;
        int s = nfa_add(lx, NFA_EPS, l.start, r.start);
        int e = nfa_add(lx, NFA_EPS, -1, -1);
        if (s < 0 || e < 0) return fail;
        lx->nfa[l.end].out1 = e;
        lx->nfa[r.end].out1 = e;
        return (struct nfa_frag){s, e};
    }
    case RE_STAR: {
        struct nfa_frag f = nfa_compile(lx, n->lhs);
        if (f.start < 0) return fail;
        int e = nfa_add(lx, NFA_EPS, -1, -1);
        int s = nfa_add(lx, NFA_EPS, f.start, e);
        if (s < 0 || e < 0) return fail;
        lx->nfa[f.end].out1 = f.start;
        lx->nfa[f.end].out2 = e;
        return (struct nfa_frag){s, e};
    }
    case RE_PLUS: {
        struct nfa_frag f = nfa_compile(lx, n->lhs);
        if (f.start < 0) return fail;
        int e = nfa_add(lx, NFA_EPS, -1, -1);
        int s = nfa_add(lx, NFA_EPS, f.start, -1);
        if (s < 0 || e < 0) return fail;
        lx->nfa[f.end].out1 = f.start;
        lx->nfa[f.end].out2 = e;
        return (struct nfa_frag){s, e};
    }
    case RE_OPT: {
        struct nfa_frag f = nfa_compile(lx, n->lhs);
        if (f.start < 0) return fail;
        int e = nfa_add(lx, NFA_EPS, -1, -1);
        int s = nfa_add(lx, NFA_EPS, f.start, e);
        if (s < 0 || e < 0) return fail;
        lx->nfa[f.end].out1 = e;
        return (struct nfa_frag){s, e};
    }
    case RE_REP: {
        int s0 = nfa_add(lx, NFA_EPS, -1, -1);
        if (s0 < 0) return fail;
        int cur_end = s0;
        for (int i = 0; i < n->rep_min; ++i) {
            struct nfa_frag f = nfa_compile(lx, n->lhs);
            if (f.start < 0) return fail;
            lx->nfa[cur_end].out1 = f.start;
            cur_end = f.end;
        }
        if (n->rep_max < 0) {
            struct nfa_frag f = nfa_compile(lx, n->lhs);
            if (f.start < 0) return fail;
            int e = nfa_add(lx, NFA_EPS, -1, -1);
            if (e < 0) return fail;
            lx->nfa[cur_end].out1 = f.start;
            lx->nfa[cur_end].out2 = e;
            lx->nfa[f.end].out1 = f.start;
            lx->nfa[f.end].out2 = e;
            cur_end = e;
        } else {
            for (int i = n->rep_min; i < n->rep_max; ++i) {
                struct nfa_frag f = nfa_compile(lx, n->lhs);
                if (f.start < 0) return fail;
                int e = nfa_add(lx, NFA_EPS, -1, -1);
                if (e < 0) return fail;
                lx->nfa[cur_end].out1 = f.start;
                lx->nfa[cur_end].out2 = e;
                lx->nfa[f.end].out1 = e;
                cur_end = e;
            }
        }
        return (struct nfa_frag){s0, cur_end};
    }
    }
    return fail;
}

/* -------- Byte Equivalence Classes & Subset Construction -------- */

static void build_equiv_classes(struct lex_ctx *lx)
{
    int *cls = (int *)malloc(256U * sizeof(int));
    int *split_map = (int *)malloc(256U * sizeof(int));
    bool *seen_in = (bool *)malloc(256U * sizeof(bool));
    bool *seen_out = (bool *)malloc(256U * sizeof(bool));
    if (cls == NULL || split_map == NULL || seen_in == NULL || seen_out == NULL) {
        free(cls); free(split_map); free(seen_in); free(seen_out);
        lex_err(lx, 0, "out of memory");
        return;
    }
    cls[0] = 0;
    for (int b = 1; b < 256; ++b) {
        cls[b] = 1;
    }
    int ncls = 2;

    for (int i = 0; i < lx->nfa_count; ++i) {
        if (lx->nfa[i].kind != NFA_CCL) {
            continue;
        }
        const struct lex_ccl *ccl = &lx->nfa[i].ccl;
        for (int c = 0; c < ncls; ++c) {
            split_map[c] = -1;
        }
        memset(seen_in, 0, (size_t)ncls * sizeof(bool));
        memset(seen_out, 0, (size_t)ncls * sizeof(bool));
        for (int b = 0; b < 256; ++b) {
            if (ccl_get(ccl, (unsigned char)b)) {
                seen_in[cls[b]] = true;
            } else {
                seen_out[cls[b]] = true;
            }
        }
        for (int b = 0; b < 256; ++b) {
            int c = cls[b];
            if (seen_in[c] && seen_out[c] && ccl_get(ccl, (unsigned char)b)) {
                if (split_map[c] < 0) {
                    split_map[c] = ncls++;
                }
                cls[b] = split_map[c];
            }
        }
    }
    lx->num_ec = ncls;
    for (int c = 0; c < ncls; ++c) {
        lx->ec_rep[c] = 0U;
    }
    for (int b = 255; b >= 0; --b) {
        lx->byte_to_ec[b] = (uint8_t)cls[b];
        lx->ec_rep[cls[b]] = (uint8_t)b;
    }
    free(cls);
    free(split_map);
    free(seen_in);
    free(seen_out);
}

static uint64_t hash_bits(const uint64_t *bits, int nwords)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (int i = 0; i < nwords; ++i) {
        h ^= bits[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static bool bits_empty(const uint64_t *bits, int nwords)
{
    for (int i = 0; i < nwords; ++i) {
        if (bits[i] != 0U) return false;
    }
    return true;
}

static void eps_closure(struct lex_ctx *lx, uint64_t *bits, int *stack)
{
    int sp = 0;
    for (int w = 0; w < lx->nfa_words; ++w) {
        uint64_t m = bits[w];
        while (m != 0U) {
            int bit = 0;
            uint64_t lsb = m & (~m + 1U);
            uint64_t t = lsb;
            while (t > 1U) {
                t >>= 1;
                ++bit;
            }
            stack[sp++] = w * 64 + bit;
            m &= m - 1U;
        }
    }
    while (sp > 0) {
        int s = stack[--sp];
        if (lx->nfa[s].kind != NFA_EPS) {
            continue;
        }
        int outs[2] = {lx->nfa[s].out1, lx->nfa[s].out2};
        for (int k = 0; k < 2; ++k) {
            int dst = outs[k];
            if (dst >= 0) {
                uint64_t mask = UINT64_C(1) << (dst & 63);
                if ((bits[dst >> 6] & mask) == 0U) {
                    bits[dst >> 6] |= mask;
                    stack[sp++] = dst;
                }
            }
        }
    }
}

static int dfa_intern(struct lex_ctx *lx, const uint64_t *bits)
{
    if (bits_empty(bits, lx->nfa_words)) {
        return -1;
    }
    uint64_t h = hash_bits(bits, lx->nfa_words);
    int bkt = (int)(h & (uint64_t)(lx->dfa_bucket_count - 1));
    for (int id = lx->dfa_buckets[bkt]; id >= 0; id = lx->dfa[id].hash_next) {
        if (memcmp(lx->dfa[id].nfa_bits, bits, (size_t)lx->nfa_words * sizeof(uint64_t)) == 0) {
            return id;
        }
    }
    if (lx->dfa_count >= lx->dfa_cap) {
        int nc = lx->dfa_cap == 0 ? 128 : lx->dfa_cap * 2;
        if (nc > 16384) {
            lex_err(lx, 0, "DFA state limit exceeded");
            return -1;
        }
        struct dfa_state *nd = (struct dfa_state *)realloc(lx->dfa, (size_t)nc * sizeof(*nd));
        if (nd == NULL) {
            lex_err(lx, 0, "out of memory");
            return -1;
        }
        lx->dfa = nd;
        lx->dfa_cap = nc;
    }
    int id = lx->dfa_count++;
    struct dfa_state *st = &lx->dfa[id];
    memset(st, 0, sizeof(*st));
    st->nfa_bits = (uint64_t *)malloc((size_t)lx->nfa_words * sizeof(uint64_t));
    st->trans = (int *)malloc((size_t)lx->num_ec * sizeof(int));
    if (st->nfa_bits == NULL || st->trans == NULL) {
        lex_err(lx, 0, "out of memory");
        return -1;
    }
    memcpy(st->nfa_bits, bits, (size_t)lx->nfa_words * sizeof(uint64_t));
    for (int c = 0; c < lx->num_ec; ++c) {
        st->trans[c] = -1;
    }
    st->hash_next = lx->dfa_buckets[bkt];
    lx->dfa_buckets[bkt] = id;

    int best = 0;
    int acc_cnt = 0;
    for (int i = 0; i < lx->nfa_count; ++i) {
        if ((bits[i >> 6] & (UINT64_C(1) << (i & 63))) != 0U && lx->nfa[i].kind == NFA_ACCEPT) {
            int aid = lx->nfa[i].accept_id;
            if (aid > 0 && (best == 0 || aid < best)) {
                best = aid;
            }
            if (lx->uses_reject && aid > 0 && aid <= (int)lx->rule_count) {
                ++acc_cnt;
            }
        }
    }
    st->accept = best;
    if (lx->uses_reject && acc_cnt > 0) {
        st->all_accepts = (int *)malloc((size_t)acc_cnt * sizeof(int));
        if (st->all_accepts == NULL) {
            lex_err(lx, 0, "out of memory");
            return -1;
        }
        int k = 0;
        for (int i = 0; i < lx->nfa_count; ++i) {
            if ((bits[i >> 6] & (UINT64_C(1) << (i & 63))) != 0U && lx->nfa[i].kind == NFA_ACCEPT) {
                int aid = lx->nfa[i].accept_id;
                if (aid > 0 && aid <= (int)lx->rule_count) {
                    int ridx = aid - 1;
                    bool dup = false;
                    for (int j = 0; j < k; ++j) {
                        if (st->all_accepts[j] == ridx) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) {
                        st->all_accepts[k++] = ridx;
                    }
                }
            }
        }
        /* Insertion sort by ascending rule index (POSIX priority order). */
        for (int i = 1; i < k; ++i) {
            int v = st->all_accepts[i];
            int j = i - 1;
            while (j >= 0 && st->all_accepts[j] > v) {
                st->all_accepts[j + 1] = st->all_accepts[j];
                --j;
            }
            st->all_accepts[j + 1] = v;
        }
        st->all_acc_cnt = k;
    }
    return id;
}

static bool build_dfa(struct lex_ctx *lx, const int *rule_nfa_starts, const int *head_nfa_starts, const int *tail_nfa_starts)
{
    lx->nfa_words = (lx->nfa_count + 63) / 64;
    if (lx->nfa_words == 0) {
        lx->nfa_words = 1;
    }
    build_equiv_classes(lx);
    if (lx->has_error) {
        return false;
    }

    lx->dfa_bucket_count = 4096;
    lx->dfa_buckets = (int *)malloc((size_t)lx->dfa_bucket_count * sizeof(int));
    lx->dfa_bol = (int *)malloc(lx->sc_count * sizeof(int));
    lx->dfa_nobol = (int *)malloc(lx->sc_count * sizeof(int));
    uint64_t *tmp_bits = (uint64_t *)calloc((size_t)lx->nfa_words, sizeof(uint64_t));
    int *stack = (int *)malloc((size_t)(lx->nfa_count + 1) * sizeof(int));
    if (lx->dfa_buckets == NULL || lx->dfa_bol == NULL || lx->dfa_nobol == NULL
        || tmp_bits == NULL || stack == NULL) {
        free(tmp_bits);
        free(stack);
        lex_err(lx, 0, "out of memory");
        return false;
    }
    for (int i = 0; i < lx->dfa_bucket_count; ++i) {
        lx->dfa_buckets[i] = -1;
    }

    /* Create start states for each (start_condition, bol) pair. */
    for (size_t sc = 0U; sc < lx->sc_count; ++sc) {
        memset(tmp_bits, 0, (size_t)lx->nfa_words * sizeof(uint64_t));
        for (size_t r = 0U; r < lx->rule_count; ++r) {
            if (!lx->rules[r].is_eof && lx->rules[r].sc_active[sc] && rule_nfa_starts[r] >= 0) {
                int ns = rule_nfa_starts[r];
                tmp_bits[ns >> 6] |= (UINT64_C(1) << (ns & 63));
            }
        }
        eps_closure(lx, tmp_bits, stack);
        lx->dfa_bol[sc] = dfa_intern(lx, tmp_bits);

        memset(tmp_bits, 0, (size_t)lx->nfa_words * sizeof(uint64_t));
        for (size_t r = 0U; r < lx->rule_count; ++r) {
            if (!lx->rules[r].is_eof && !lx->rules[r].bol && lx->rules[r].sc_active[sc]
                && rule_nfa_starts[r] >= 0) {
                int ns = rule_nfa_starts[r];
                tmp_bits[ns >> 6] |= (UINT64_C(1) << (ns & 63));
            }
        }
        eps_closure(lx, tmp_bits, stack);
        lx->dfa_nobol[sc] = dfa_intern(lx, tmp_bits);
    }

    /* Create sub-DFA start states for variable-length trailing context rules. */
    for (size_t r = 0U; r < lx->rule_count; ++r) {
        lx->rules[r].head_dfa = -1;
        lx->rules[r].tail_dfa = -1;
        if (head_nfa_starts[r] >= 0 && tail_nfa_starts[r] >= 0) {
            memset(tmp_bits, 0, (size_t)lx->nfa_words * sizeof(uint64_t));
            tmp_bits[head_nfa_starts[r] >> 6] |= (UINT64_C(1) << (head_nfa_starts[r] & 63));
            eps_closure(lx, tmp_bits, stack);
            lx->rules[r].head_dfa = dfa_intern(lx, tmp_bits);

            memset(tmp_bits, 0, (size_t)lx->nfa_words * sizeof(uint64_t));
            tmp_bits[tail_nfa_starts[r] >> 6] |= (UINT64_C(1) << (tail_nfa_starts[r] & 63));
            eps_closure(lx, tmp_bits, stack);
            lx->rules[r].tail_dfa = dfa_intern(lx, tmp_bits);
        }
    }

    /* Expand DFA states by BFS. */
    for (int d = 0; d < lx->dfa_count && !lx->has_error; ++d) {
        for (int c = 0; c < lx->num_ec && !lx->has_error; ++c) {
            unsigned char rep = lx->ec_rep[c];
            memset(tmp_bits, 0, (size_t)lx->nfa_words * sizeof(uint64_t));
            const uint64_t *src = lx->dfa[d].nfa_bits;
            bool any = false;
            for (int w = 0; w < lx->nfa_words; ++w) {
                uint64_t m = src[w];
                while (m != 0U) {
                    int bit = 0;
                    uint64_t t = m & (~m + 1U);
                    while (t > 1U) {
                        t >>= 1;
                        ++bit;
                    }
                    int ns = w * 64 + bit;
                    if (lx->nfa[ns].kind == NFA_CCL && ccl_get(&lx->nfa[ns].ccl, rep)) {
                        int dst = lx->nfa[ns].out1;
                        if (dst >= 0) {
                            tmp_bits[dst >> 6] |= (UINT64_C(1) << (dst & 63));
                            any = true;
                        }
                    }
                    m &= m - 1U;
                }
            }
            if (any) {
                eps_closure(lx, tmp_bits, stack);
                int target = dfa_intern(lx, tmp_bits);
                lx->dfa[d].trans[c] = target;
            }
        }
    }

    free(tmp_bits);
    free(stack);
    return !lx->has_error;
}

/* -------- Lex Input Specification Parser -------- */

static bool scan_c_action_block(const char *src, size_t len, size_t *pos_io, int *line_io, struct ly_buf *out)
{
    size_t i = *pos_io;
    int depth = 0;
    while (i < len) {
        char c = src[i];
        if (c == '\n') {
            ++(*line_io);
        }
        if (c == '"' || c == '\'') {
            char q = c;
            (void)ly_buf_putc(out, src[i++]);
            while (i < len) {
                char sc = src[i];
                if (sc == '\n') ++(*line_io);
                (void)ly_buf_putc(out, src[i++]);
                if (sc == '\\' && i < len) {
                    if (src[i] == '\n') ++(*line_io);
                    (void)ly_buf_putc(out, src[i++]);
                } else if (sc == q) {
                    break;
                }
            }
            continue;
        }
        if (c == '/' && i + 1U < len && src[i + 1U] == '*') {
            (void)ly_buf_append(out, "/*", 2U);
            i += 2U;
            while (i < len) {
                if (src[i] == '\n') ++(*line_io);
                if (src[i] == '*' && i + 1U < len && src[i + 1U] == '/') {
                    (void)ly_buf_append(out, "*/", 2U);
                    i += 2U;
                    break;
                }
                (void)ly_buf_putc(out, src[i++]);
            }
            continue;
        }
        if (c == '/' && i + 1U < len && src[i + 1U] == '/') {
            while (i < len && src[i] != '\n') {
                (void)ly_buf_putc(out, src[i++]);
            }
            continue;
        }
        if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
        }
        (void)ly_buf_putc(out, src[i++]);
        if (depth == 0) {
            *pos_io = i;
            return true;
        }
    }
    return false;
}

static bool action_has_ident(const char *action, const char *ident)
{
    if (action == NULL) {
        return false;
    }
    size_t ilen = strlen(ident);
    const char *p = action;
    while (*p != '\0') {
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            while (*p != '\0' && *p != q) {
                if (*p == '\\' && p[1] != '\0') ++p;
                ++p;
            }
            if (*p == q) ++p;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p != '\0' && !(p[0] == '*' && p[1] == '/')) ++p;
            if (*p != '\0') p += 2;
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            while (*p != '\0' && *p != '\n') ++p;
            continue;
        }
        if (strncmp(p, ident, ilen) == 0) {
            bool prev_ok = (p == action) || !(isalnum((unsigned char)p[-1]) || p[-1] == '_');
            bool next_ok = !(isalnum((unsigned char)p[ilen]) || p[ilen] == '_');
            if (prev_ok && next_ok) {
                return true;
            }
        }
        ++p;
    }
    return false;
}

static bool parse_lex_input(struct lex_ctx *lx, const char *src, size_t len)
{
    size_t pos = 0U;
    int line = 1;
    bool found_sec2 = false;

    /* Always add INITIAL as start condition 0. */
    if (!lex_add_sc(lx, "INITIAL", 7U, false, 1)) {
        return false;
    }

    /* Section 1: Definitions */
    while (pos < len) {
        size_t lstart = pos;
        size_t lend = pos;
        while (lend < len && src[lend] != '\n') {
            ++lend;
        }
        size_t next_pos = lend < len ? lend + 1U : lend;
        size_t llen = lend - lstart;
        if (llen > 0U && src[lstart + llen - 1U] == '\r') {
            --llen;
        }

        if (llen >= 2U && src[lstart] == '%' && src[lstart + 1U] == '%') {
            pos = next_pos;
            ++line;
            found_sec2 = true;
            break;
        }
        if (llen >= 2U && src[lstart] == '%' && src[lstart + 1U] == '{') {
            pos = next_pos;
            ++line;
            bool closed = false;
            while (pos < len) {
                size_t bs = pos;
                size_t be = pos;
                while (be < len && src[be] != '\n') ++be;
                size_t bn = be < len ? be + 1U : be;
                size_t bl = be - bs;
                if (bl > 0U && src[bs + bl - 1U] == '\r') --bl;
                if (bl >= 2U && src[bs] == '%' && src[bs + 1U] == '}') {
                    pos = bn;
                    ++line;
                    closed = true;
                    break;
                }
                (void)ly_buf_append(&lx->top_code, src + bs, bl);
                (void)ly_buf_putc(&lx->top_code, '\n');
                pos = bn;
                ++line;
            }
            if (!closed) {
                lex_err(lx, line, "unterminated %{ block in definitions");
                return false;
            }
            continue;
        }
        if (llen == 0U) {
            pos = next_pos;
            ++line;
            continue;
        }
        if (src[lstart] == ' ' || src[lstart] == '\t') {
            (void)ly_buf_append(&lx->top_code, src + lstart, llen);
            (void)ly_buf_putc(&lx->top_code, '\n');
            pos = next_pos;
            ++line;
            continue;
        }
        if (llen >= 2U && src[lstart] == '/' && src[lstart + 1U] == '*') {
            size_t cp = lstart + 2U;
            while (cp < len) {
                if (src[cp] == '\n') ++line;
                if (src[cp] == '*' && cp + 1U < len && src[cp + 1U] == '/') {
                    cp += 2U;
                    break;
                }
                ++cp;
            }
            while (cp < len && src[cp] != '\n') ++cp;
            if (cp < len) {
                ++cp;
                ++line;
            }
            pos = cp;
            continue;
        }
        if (src[lstart] == '%') {
            const char *p = src + lstart + 1U;
            const char *end = src + lstart + llen;
            if (p < end && (*p == 's' || *p == 'S' || *p == 'x' || *p == 'X')
                && (p + 1 == end || isspace((unsigned char)p[1]))) {
                bool is_ex = (*p == 'x' || *p == 'X');
                ++p;
                while (p < end) {
                    while (p < end && isspace((unsigned char)*p)) ++p;
                    const char *ns = p;
                    while (p < end && !isspace((unsigned char)*p)) ++p;
                    if (p > ns && !lex_add_sc(lx, ns, (size_t)(p - ns), is_ex, line)) {
                        return false;
                    }
                }
            } else if ((size_t)(end - p) >= 5U && memcmp(p, "array", 5U) == 0) {
                lx->use_pointer = false;
            } else if ((size_t)(end - p) >= 7U && memcmp(p, "pointer", 7U) == 0) {
                lx->use_pointer = true;
            } else if ((size_t)(end - p) >= 6U && memcmp(p, "option", 6U) == 0) {
                /* Accept harmless %option lines (e.g., noyywrap). */
            } else if (p < end && (*p == 'p' || *p == 'n' || *p == 'a' || *p == 'e' || *p == 'o' || *p == 'k')) {
                /* POSIX table size directives: accepted and ignored (dynamic tables). */
            } else {
                lex_err(lx, line, "unknown % directive in definitions section");
                return false;
            }
            pos = next_pos;
            ++line;
            continue;
        }
        if (is_name_start(src[lstart])) {
            size_t j = lstart;
            while (j < lstart + llen && is_name_char(src[j])) ++j;
            size_t nlen = j - lstart;
            if (j >= lstart + llen || (src[j] != ' ' && src[j] != '\t')) {
                lex_err(lx, line, "definition requires whitespace between name and expression");
                return false;
            }
            while (j < lstart + llen && (src[j] == ' ' || src[j] == '\t')) ++j;
            size_t eend = lstart + llen;
            while (eend > j && (src[eend - 1U] == ' ' || src[eend - 1U] == '\t')) {
                size_t bs = 0U;
                size_t k = eend - 1U;
                while (k > j && src[k - 1U] == '\\') {
                    ++bs;
                    --k;
                }
                if ((bs & 1U) != 0U) break; /* escaped trailing space */
                --eend;
            }
            size_t elen = eend - j;
            if (elen == 0U) {
                lex_err(lx, line, "definition missing regular expression");
                return false;
            }
            if (!lex_add_def(lx, src + lstart, nlen, src + j, elen, line)) {
                return false;
            }
            pos = next_pos;
            ++line;
            continue;
        }
        lex_err(lx, line, "syntax error in definitions section");
        return false;
    }

    if (!found_sec2) {
        lex_err(lx, line, "missing %% separator before rules section");
        return false;
    }

    /* Section 2: Rules */
    bool seen_rule = false;
    while (pos < len) {
        size_t lstart = pos;
        size_t lend = pos;
        while (lend < len && src[lend] != '\n') ++lend;
        size_t next_pos = lend < len ? lend + 1U : lend;
        size_t llen = lend - lstart;
        if (llen > 0U && src[lstart + llen - 1U] == '\r') --llen;

        if (llen >= 2U && src[lstart] == '%' && src[lstart + 1U] == '%') {
            pos = next_pos;
            ++line;
            /* Section 3: User Subroutines */
            if (pos < len) {
                (void)ly_buf_append(&lx->user_code, src + pos, len - pos);
            }
            break;
        }
        if (llen == 0U) {
            pos = next_pos;
            ++line;
            continue;
        }
        if (!seen_rule && llen >= 2U && src[lstart] == '%' && src[lstart + 1U] == '{') {
            pos = next_pos;
            ++line;
            bool closed = false;
            while (pos < len) {
                size_t bs = pos;
                size_t be = pos;
                while (be < len && src[be] != '\n') ++be;
                size_t bn = be < len ? be + 1U : be;
                size_t bl = be - bs;
                if (bl > 0U && src[bs + bl - 1U] == '\r') --bl;
                if (bl >= 2U && src[bs] == '%' && src[bs + 1U] == '}') {
                    pos = bn;
                    ++line;
                    closed = true;
                    break;
                }
                (void)ly_buf_append(&lx->prolog_code, src + bs, bl);
                (void)ly_buf_putc(&lx->prolog_code, '\n');
                pos = bn;
                ++line;
            }
            if (!closed) {
                lex_err(lx, line, "unterminated %{ block in rules section");
                return false;
            }
            continue;
        }
        if (!seen_rule && (src[lstart] == ' ' || src[lstart] == '\t')) {
            (void)ly_buf_append(&lx->prolog_code, src + lstart, llen);
            (void)ly_buf_putc(&lx->prolog_code, '\n');
            pos = next_pos;
            ++line;
            continue;
        }
        if (src[lstart] == ' ' || src[lstart] == '\t') {
            /* Skip whitespace-only lines or standalone C comments in rules section. */
            size_t k = lstart;
            while (k < lstart + llen && (src[k] == ' ' || src[k] == '\t')) ++k;
            if (k == lstart + llen) {
                pos = next_pos;
                ++line;
                continue;
            }
            if (k + 1U < lstart + llen && src[k] == '/' && src[k + 1U] == '*') {
                size_t cp = k + 2U;
                while (cp < len) {
                    if (src[cp] == '\n') ++line;
                    if (src[cp] == '*' && cp + 1U < len && src[cp + 1U] == '/') {
                        cp += 2U;
                        break;
                    }
                    ++cp;
                }
                while (cp < len && src[cp] != '\n') ++cp;
                if (cp < len) { ++cp; ++line; }
                pos = cp;
                continue;
            }
            lex_err(lx, line, "indented code not allowed after first rule");
            return false;
        }
        if (llen >= 2U && src[lstart] == '/' && src[lstart + 1U] == '*') {
            size_t cp = lstart + 2U;
            while (cp < len) {
                if (src[cp] == '\n') ++line;
                if (src[cp] == '*' && cp + 1U < len && src[cp + 1U] == '/') {
                    cp += 2U;
                    break;
                }
                ++cp;
            }
            while (cp < len && src[cp] != '\n') ++cp;
            if (cp < len) { ++cp; ++line; }
            pos = cp;
            continue;
        }

        seen_rule = true;
        int rule_line = line;
        size_t p = lstart;
        size_t end = lstart + llen;

        bool *sc_act = (bool *)calloc(lx->sc_count, sizeof(bool));
        if (sc_act == NULL) {
            lex_err(lx, rule_line, "out of memory");
            return false;
        }
        /* Optional start condition prefix <SC1,SC2> or <*>. */
        if (p < end && src[p] == '<'
            && !(end - p >= 7U && memcmp(src + p, "<<EOF>>", 7U) == 0)) {
            ++p;
            if (p < end && src[p] == '*' && p + 1U < end && src[p + 1U] == '>') {
                for (size_t s = 0U; s < lx->sc_count; ++s) sc_act[s] = true;
                p += 2U;
            } else {
                while (p < end && src[p] != '>') {
                    size_t ns = p;
                    while (p < end && src[p] != ',' && src[p] != '>') ++p;
                    int sid = lex_find_sc(lx, src + ns, p - ns);
                    if (sid < 0) {
                        free(sc_act);
                        lex_err(lx, rule_line, "undeclared start condition in rule");
                        return false;
                    }
                    sc_act[sid] = true;
                    if (p < end && src[p] == ',') ++p;
                }
                if (p >= end || src[p] != '>') {
                    free(sc_act);
                    lex_err(lx, rule_line, "unterminated start condition list");
                    return false;
                }
                ++p;
            }
        } else {
            for (size_t s = 0U; s < lx->sc_count; ++s) {
                if (!lx->scs[s].is_exclusive) {
                    sc_act[s] = true;
                }
            }
        }

        bool is_eof = false;
        bool bol = false;
        struct ly_buf head_b;
        struct ly_buf tail_b;
        ly_buf_init(&head_b);
        ly_buf_init(&tail_b);
        bool has_slash = false;

        if (end - p >= 7U && memcmp(src + p, "<<EOF>>", 7U) == 0) {
            is_eof = true;
            lx->has_eof_rule = true;
            p += 7U;
        } else {
            if (p < end && src[p] == '^') {
                bol = true;
                ++p;
            }
            bool in_q = false;
            bool in_ccl = false;
            struct ly_buf *cur_b = &head_b;
            while (p < end) {
                char c = src[p];
                if (!in_q && !in_ccl && (c == ' ' || c == '\t')) {
                    break;
                }
                if (c == '\\' && p + 1U < end) {
                    (void)ly_buf_putc(cur_b, src[p]);
                    (void)ly_buf_putc(cur_b, src[p + 1U]);
                    p += 2U;
                    continue;
                }
                if (in_q) {
                    if (c == '"') in_q = false;
                    (void)ly_buf_putc(cur_b, c);
                    ++p;
                    continue;
                }
                if (in_ccl) {
                    if (c == '[' && p + 1U < end && src[p + 1U] == ':') {
                        const char *ce = strstr(src + p + 2U, ":]");
                        if (ce != NULL && ce < src + end) {
                            size_t chunk = (size_t)(ce - (src + p)) + 2U;
                            (void)ly_buf_append(cur_b, src + p, chunk);
                            p += chunk;
                            continue;
                        }
                    }
                    if (c == ']') in_ccl = false;
                    (void)ly_buf_putc(cur_b, c);
                    ++p;
                    continue;
                }
                if (c == '"') {
                    in_q = true;
                    (void)ly_buf_putc(cur_b, c);
                    ++p;
                    continue;
                }
                if (c == '[') {
                    in_ccl = true;
                    (void)ly_buf_putc(cur_b, c);
                    ++p;
                    if (p < end && src[p] == '^') (void)ly_buf_putc(cur_b, src[p++]);
                    if (p < end && src[p] == ']') (void)ly_buf_putc(cur_b, src[p++]);
                    continue;
                }
                if (c == '/') {
                    if (has_slash) {
                        free(sc_act);
                        ly_buf_free(&head_b);
                        ly_buf_free(&tail_b);
                        lex_err(lx, rule_line, "multiple trailing context '/' operators in rule");
                        return false;
                    }
                    has_slash = true;
                    cur_b = &tail_b;
                    ++p;
                    continue;
                }
                if (c == '$' && (p + 1U == end || src[p + 1U] == ' ' || src[p + 1U] == '\t')) {
                    if (has_slash) {
                        free(sc_act);
                        ly_buf_free(&head_b);
                        ly_buf_free(&tail_b);
                        lex_err(lx, rule_line, "multiple trailing context operators ('/' and '$') in rule");
                        return false;
                    }
                    has_slash = true;
                    (void)ly_buf_puts(&tail_b, "\\n");
                    ++p;
                    continue;
                }
                (void)ly_buf_putc(cur_b, c);
                ++p;
            }
        }

        /* Skip horizontal whitespace before action. */
        while (p < end && (src[p] == ' ' || src[p] == '\t')) {
            ++p;
        }
        struct ly_buf act_b;
        ly_buf_init(&act_b);
        bool fallthrough = false;

        if (p < end && src[p] == '|' && (p + 1U == end || src[p + 1U] == ' ' || src[p + 1U] == '\t')) {
            fallthrough = true;
            pos = next_pos;
            ++line;
        } else if (p < end && src[p] == '{') {
            pos = p;
            if (!scan_c_action_block(src, len, &pos, &line, &act_b)) {
                free(sc_act);
                ly_buf_free(&head_b);
                ly_buf_free(&tail_b);
                ly_buf_free(&act_b);
                lex_err(lx, rule_line, "unterminated '{' action block");
                return false;
            }
            while (pos < len && src[pos] != '\n') ++pos;
            if (pos < len) {
                ++pos;
                ++line;
            }
        } else {
            if (p < end) {
                (void)ly_buf_append(&act_b, src + p, end - p);
            }
            pos = next_pos;
            ++line;
        }

        if (head_b.oom || tail_b.oom || act_b.oom) {
            free(sc_act);
            ly_buf_free(&head_b);
            ly_buf_free(&tail_b);
            ly_buf_free(&act_b);
            lex_err(lx, rule_line, "out of memory");
            return false;
        }
        char *hpat = head_b.data != NULL ? head_b.data : ly_strdup("");
        char *tpat = has_slash ? (tail_b.data != NULL ? tail_b.data : ly_strdup("")) : NULL;
        char *act = act_b.data != NULL ? act_b.data : ly_strdup("");
        if (!has_slash) ly_buf_free(&tail_b);
        if (hpat == NULL || (has_slash && tpat == NULL) || act == NULL) {
            free(sc_act);
            free(hpat);
            free(tpat);
            free(act);
            lex_err(lx, rule_line, "out of memory");
            return false;
        }
        if (lx->rule_count >= lx->rule_cap) {
            size_t nc = lx->rule_cap == 0U ? 32U : lx->rule_cap * 2U;
            struct lex_rule *nr = (struct lex_rule *)realloc(lx->rules, nc * sizeof(*nr));
            if (nr == NULL) {
                free(sc_act);
                free(hpat);
                free(tpat);
                free(act);
                lex_err(lx, rule_line, "out of memory");
                return false;
            }
            lx->rules = nr;
            lx->rule_cap = nc;
        }
        struct lex_rule *rl = &lx->rules[lx->rule_count++];
        memset(rl, 0, sizeof(*rl));
        rl->head_pat = hpat;
        rl->tail_pat = tpat;
        rl->action = act;
        rl->line_no = rule_line;
        rl->bol = bol;
        rl->is_eof = is_eof;
        rl->fallthrough = fallthrough;
        rl->has_trailing = has_slash;
        rl->fixed_tail_len = -1;
        rl->sc_active = sc_act;
        rl->head_dfa = -1;
        rl->tail_dfa = -1;

        if (action_has_ident(rl->action, "REJECT")) {
            lx->uses_reject = true;
        }
    }
    if (lx->top_code.oom || lx->prolog_code.oom || lx->user_code.oom) {
        lex_err(lx, 0, "out of memory");
        return false;
    }
    if (lx->rule_count > 0U && lx->rules[lx->rule_count - 1U].fallthrough) {
        lex_err(lx, lx->rules[lx->rule_count - 1U].line_no, "dangling '|' action on final rule");
        return false;
    }
    return !lx->has_error;
}

static bool compile_lex_rules(struct lex_ctx *lx)
{
    size_t nrules = lx->rule_count;
    int *rule_starts = (int *)malloc((nrules > 0U ? nrules : 1U) * sizeof(int));
    int *head_starts = (int *)malloc((nrules > 0U ? nrules : 1U) * sizeof(int));
    int *tail_starts = (int *)malloc((nrules > 0U ? nrules : 1U) * sizeof(int));
    if (rule_starts == NULL || head_starts == NULL || tail_starts == NULL) {
        free(rule_starts);
        free(head_starts);
        free(tail_starts);
        lex_err(lx, 0, "out of memory");
        return false;
    }
    for (size_t r = 0U; r < nrules; ++r) {
        rule_starts[r] = -1;
        head_starts[r] = -1;
        tail_starts[r] = -1;
    }

    for (size_t r = 0U; r < nrules && !lx->has_error; ++r) {
        struct lex_rule *rl = &lx->rules[r];
        if (rl->is_eof) {
            continue;
        }
        char *hexp = lex_expand_defs(lx, rl->head_pat, rl->line_no);
        if (hexp == NULL) {
            break;
        }
        struct re_parser rp = {.lx = lx, .p = hexp, .line = rl->line_no};
        struct re_node *hast = parse_re_alt(&rp);
        if (hast == NULL || *rp.p != '\0') {
            lex_err(lx, rl->line_no, "invalid regular expression in rule");
            re_free(hast);
            free(hexp);
            break;
        }
        free(hexp);

        struct re_node *full_ast = hast;
        struct re_node *tast = NULL;
        if (rl->has_trailing) {
            char *texp = lex_expand_defs(lx, rl->tail_pat, rl->line_no);
            if (texp == NULL) {
                re_free(hast);
                break;
            }
            struct re_parser trp = {.lx = lx, .p = texp, .line = rl->line_no};
            tast = parse_re_alt(&trp);
            if (tast == NULL || *trp.p != '\0') {
                lex_err(lx, rl->line_no, "invalid trailing context expression");
                re_free(hast);
                re_free(tast);
                free(texp);
                break;
            }
            free(texp);
            rl->fixed_tail_len = re_fixed_length(tast);
            struct re_node *cat = re_new(lx, RE_CAT);
            if (cat == NULL) {
                re_free(hast);
                re_free(tast);
                break;
            }
            cat->lhs = hast;
            cat->rhs = tast;
            full_ast = cat;
        }

        struct nfa_frag ff = nfa_compile(lx, full_ast);
        if (ff.start >= 0) {
            int acc = nfa_add(lx, NFA_ACCEPT, -1, -1);
            if (acc >= 0) {
                lx->nfa[acc].accept_id = (int)r + 1;
                lx->nfa[ff.end].out1 = acc;
                rule_starts[r] = ff.start;
            }
        }

        if (rl->has_trailing && rl->fixed_tail_len < 0 && !lx->has_error) {
            struct nfa_frag hf = nfa_compile(lx, hast);
            struct nfa_frag tf = nfa_compile(lx, tast);
            if (hf.start >= 0 && tf.start >= 0) {
                int hacc = nfa_add(lx, NFA_ACCEPT, -1, -1);
                int tacc = nfa_add(lx, NFA_ACCEPT, -1, -1);
                if (hacc >= 0 && tacc >= 0) {
                    lx->nfa[hacc].accept_id = (int)nrules + 1;
                    lx->nfa[tacc].accept_id = (int)nrules + 2;
                    lx->nfa[hf.end].out1 = hacc;
                    lx->nfa[tf.end].out1 = tacc;
                    head_starts[r] = hf.start;
                    tail_starts[r] = tf.start;
                }
            }
        }
        re_free(full_ast);
    }

    bool ok = !lx->has_error && build_dfa(lx, rule_starts, head_starts, tail_starts);
    free(rule_starts);
    free(head_starts);
    free(tail_starts);
    return ok;
}

/* -------- C17 Scanner Code Emission -------- */

static void emit_lex_c(const struct lex_ctx *lx, struct ly_buf *out)
{
    (void)ly_buf_puts(out,
        "/* Generated by micros POSIX lex */\n"
        "#include <stdio.h>\n"
        "#include <stdlib.h>\n"
        "#include <string.h>\n\n"
    );
    /* User section 1 verbatim C code (may define YYLMAX, yywrap macro, or headers). */
    if (lx->top_code.len > 0U) {
        (void)ly_buf_append(out, lx->top_code.data, lx->top_code.len);
        (void)ly_buf_putc(out, '\n');
    }
    (void)ly_buf_puts(out,
        "#ifndef YYLMAX\n"
        "#define YYLMAX 8192\n"
        "#endif\n\n"
        "FILE *yyin = NULL;\n"
        "FILE *yyout = NULL;\n"
        "int yyleng = 0;\n"
        "int yylineno = 1;\n"
    );
    if (lx->use_pointer) {
        (void)ly_buf_puts(out,
            "static char yy_text_buf[YYLMAX + 2];\n"
            "char *yytext = yy_text_buf;\n"
        );
    } else {
        (void)ly_buf_puts(out, "char yytext[YYLMAX + 2];\n");
    }

    for (size_t sc = 0U; sc < lx->sc_count; ++sc) {
        (void)ly_buf_printf(out, "#define %s %zu\n", lx->scs[sc].name, sc);
    }
    (void)ly_buf_puts(out,
        "\nstatic int yy_start = 0;\n"
        "static int yy_bol = 1;\n"
        "static int yy_prev_bol = 1;\n"
        "static unsigned char yy_pb[YYLMAX + 2];\n"
        "static int yy_pb_len = 0;\n"
        "static int yy_more_flag = 0;\n"
        "\n#define BEGIN yy_start =\n"
        "#define ECHO (void)fwrite(yytext, 1U, (size_t)yyleng, yyout)\n"
        "#define output(c) fputc((c), yyout)\n"
        "#define yymore() (yy_more_flag = 1)\n\n"
        "static int yy_getc_raw(void)\n"
        "{\n"
        "    if (yyin == NULL) yyin = stdin;\n"
        "    if (yy_pb_len > 0) return (int)yy_pb[--yy_pb_len];\n"
        "    return fgetc(yyin);\n"
        "}\n\n"
        "static void yy_ungetc_raw(int c)\n"
        "{\n"
        "    if (c >= 0 && yy_pb_len < (int)sizeof(yy_pb)) {\n"
        "        yy_pb[yy_pb_len++] = (unsigned char)c;\n"
        "    }\n"
        "}\n\n"
        "static int input(void)\n"
        "{\n"
        "    int c = yy_getc_raw();\n"
        "    if (c == EOF) return 0;\n"
        "    if (c == '\\n') { ++yylineno; yy_bol = 1; } else { yy_bol = 0; }\n"
        "    return c;\n"
        "}\n\n"
        "static void unput(int c)\n"
        "{\n"
        "    if (c <= 0) return;\n"
        "    if (c == '\\n' && yylineno > 1) --yylineno;\n"
        "    yy_ungetc_raw(c & 0xff);\n"
        "}\n\n"
        "static void yyless(int n)\n"
        "{\n"
        "    if (n < 0) n = 0;\n"
        "    if (n > yyleng) n = yyleng;\n"
        "    for (int i = yyleng - 1; i >= n; --i) {\n"
        "        unsigned char ch = (unsigned char)yytext[i];\n"
        "        if (ch == '\\n' && yylineno > 1) --yylineno;\n"
        "        yy_ungetc_raw((int)ch);\n"
        "    }\n"
        "    yyleng = n;\n"
        "    yytext[yyleng] = '\\0';\n"
        "    yy_bol = (yyleng > 0) ? (yytext[yyleng - 1] == '\\n') : yy_prev_bol;\n"
        "}\n\n"
        "#ifndef yywrap\n"
        "extern int yywrap(void);\n"
        "#endif\n\n"
    );

    /* DFA Tables */
    (void)ly_buf_printf(out, "#define YY_NUM_EC %d\n", lx->num_ec);
    (void)ly_buf_printf(out, "#define YY_NUM_STATES %d\n\n", lx->dfa_count);

    (void)ly_buf_puts(out, "static const unsigned char yy_ec[256] = {\n");
    for (int i = 0; i < 256; ++i) {
        (void)ly_buf_printf(out, "%3u%s%s",
            (unsigned int)lx->byte_to_ec[i],
            i < 255 ? "," : "",
            (i % 16 == 15) ? "\n" : "");
    }
    (void)ly_buf_puts(out, "};\n\n");

    (void)ly_buf_printf(out, "static const short yy_start_bol[%zu] = {", lx->sc_count);
    for (size_t sc = 0U; sc < lx->sc_count; ++sc) {
        (void)ly_buf_printf(out, "%s%d", sc > 0U ? ", " : "", lx->dfa_bol[sc]);
    }
    (void)ly_buf_puts(out, "};\n");

    (void)ly_buf_printf(out, "static const short yy_start_nobol[%zu] = {", lx->sc_count);
    for (size_t sc = 0U; sc < lx->sc_count; ++sc) {
        (void)ly_buf_printf(out, "%s%d", sc > 0U ? ", " : "", lx->dfa_nobol[sc]);
    }
    (void)ly_buf_puts(out, "};\n\n");

    int dcnt = lx->dfa_count > 0 ? lx->dfa_count : 1;
    (void)ly_buf_printf(out, "static const short yy_accept[%d] = {\n", dcnt);
    if (lx->dfa_count == 0) {
        (void)ly_buf_puts(out, "  0\n");
    } else {
        for (int d = 0; d < lx->dfa_count; ++d) {
            (void)ly_buf_printf(out, "%5d%s%s",
                lx->dfa[d].accept,
                d + 1 < lx->dfa_count ? "," : "",
                (d % 12 == 11 || d + 1 == lx->dfa_count) ? "\n" : "");
        }
    }
    (void)ly_buf_puts(out, "};\n\n");

    int tsz = lx->dfa_count > 0 ? lx->dfa_count * lx->num_ec : 1;
    (void)ly_buf_printf(out, "static const short yy_trans[%d] = {\n", tsz);
    if (lx->dfa_count == 0) {
        (void)ly_buf_puts(out, "  -1\n");
    } else {
        int idx = 0;
        for (int d = 0; d < lx->dfa_count; ++d) {
            for (int c = 0; c < lx->num_ec; ++c) {
                ++idx;
                (void)ly_buf_printf(out, "%5d%s%s",
                    lx->dfa[d].trans[c],
                    idx < tsz ? "," : "",
                    (idx % 12 == 0 || idx == tsz) ? "\n" : "");
            }
        }
    }
    (void)ly_buf_puts(out, "};\n\n");

    bool any_var_trail = false;
    bool any_fixed_trail = false;
    for (size_t r = 0U; r < lx->rule_count; ++r) {
        if (lx->rules[r].has_trailing) {
            if (lx->rules[r].fixed_tail_len >= 0) any_fixed_trail = true;
            else any_var_trail = true;
        }
    }
    if (any_fixed_trail) {
        size_t rn = lx->rule_count > 0U ? lx->rule_count : 1U;
        (void)ly_buf_printf(out, "static const short yy_fixed_tail[%zu] = {", rn);
        for (size_t r = 0U; r < rn; ++r) {
            int ft = (r < lx->rule_count && lx->rules[r].has_trailing && lx->rules[r].fixed_tail_len >= 0)
                ? lx->rules[r].fixed_tail_len : -1;
            (void)ly_buf_printf(out, "%s%d", r > 0U ? ", " : "", ft);
        }
        (void)ly_buf_puts(out, "};\n");
    }
    if (any_var_trail) {
        size_t rn = lx->rule_count > 0U ? lx->rule_count : 1U;
        (void)ly_buf_printf(out, "static const short yy_head_dfa[%zu] = {", rn);
        for (size_t r = 0U; r < rn; ++r) {
            (void)ly_buf_printf(out, "%s%d", r > 0U ? ", " : "",
                r < lx->rule_count ? lx->rules[r].head_dfa : -1);
        }
        (void)ly_buf_puts(out, "};\n");
        (void)ly_buf_printf(out, "static const short yy_tail_dfa[%zu] = {", rn);
        for (size_t r = 0U; r < rn; ++r) {
            (void)ly_buf_printf(out, "%s%d", r > 0U ? ", " : "",
                r < lx->rule_count ? lx->rules[r].tail_dfa : -1);
        }
        (void)ly_buf_puts(out, "};\n\n");
        (void)ly_buf_puts(out,
            "static int yy_split_trail(const unsigned char *buf, int mlen, int hstart, int tstart)\n"
            "{\n"
            "    static unsigned char ok[YYLMAX + 2];\n"
            "    int st = hstart;\n"
            "    for (int i = 0; i <= mlen; ++i) ok[i] = 0;\n"
            "    if (st >= 0 && yy_accept[st] != 0) ok[0] = 1;\n"
            "    for (int i = 0; i < mlen && st >= 0; ++i) {\n"
            "        st = yy_trans[st * YY_NUM_EC + yy_ec[buf[i]]];\n"
            "        if (st >= 0 && yy_accept[st] != 0) ok[i + 1] = 1;\n"
            "    }\n"
            "    for (int k = mlen; k >= 0; --k) {\n"
            "        if (!ok[k]) continue;\n"
            "        int ts = tstart;\n"
            "        for (int j = k; j < mlen && ts >= 0; ++j) {\n"
            "            ts = yy_trans[ts * YY_NUM_EC + yy_ec[buf[j]]];\n"
            "        }\n"
            "        if (ts >= 0 && yy_accept[ts] != 0) return k;\n"
            "    }\n"
            "    return mlen;\n"
            "}\n\n"
        );
    }

    if (lx->uses_reject) {
        int total_acc = 0;
        for (int d = 0; d < lx->dfa_count; ++d) {
            total_acc += lx->dfa[d].all_acc_cnt;
        }
        (void)ly_buf_printf(out, "static const int yy_acc_off[%d] = {", dcnt);
        int cur = 0;
        for (int d = 0; d < dcnt; ++d) {
            (void)ly_buf_printf(out, "%s%d", d > 0 ? ", " : "", cur);
            if (d < lx->dfa_count) cur += lx->dfa[d].all_acc_cnt;
        }
        (void)ly_buf_puts(out, "};\n");
        (void)ly_buf_printf(out, "static const short yy_acc_cnt[%d] = {", dcnt);
        for (int d = 0; d < dcnt; ++d) {
            (void)ly_buf_printf(out, "%s%d", d > 0 ? ", " : "",
                d < lx->dfa_count ? lx->dfa[d].all_acc_cnt : 0);
        }
        (void)ly_buf_puts(out, "};\n");
        (void)ly_buf_printf(out, "static const short yy_acc_list[%d] = {", total_acc > 0 ? total_acc : 1);
        if (total_acc == 0) {
            (void)ly_buf_puts(out, "0");
        } else {
            bool first = true;
            for (int d = 0; d < lx->dfa_count; ++d) {
                for (int k = 0; k < lx->dfa[d].all_acc_cnt; ++k) {
                    (void)ly_buf_printf(out, "%s%d", first ? "" : ", ", lx->dfa[d].all_accepts[k]);
                    first = false;
                }
            }
        }
        (void)ly_buf_puts(out, "};\n\n");
    }

    /* Emit yylex() */
    (void)ly_buf_puts(out,
        "int yylex(void)\n"
        "{\n"
        "    static unsigned char yy_match[YYLMAX + 2];\n"
    );
    if (lx->uses_reject) {
        (void)ly_buf_puts(out,
            "    static int yy_rej_len[YYLMAX + 2];\n"
            "    static short yy_rej_rule[YYLMAX + 2];\n"
            "    int yy_rej_top = 0;\n"
            "    int yy_saved_leng = 0;\n"
            "    int yy_saved_lineno = 1;\n"
            "    int yy_saved_bol = 1;\n"
            "    int yy_saved_more = 0;\n"
        );
    }
    if (lx->prolog_code.len > 0U) {
        (void)ly_buf_append(out, lx->prolog_code.data, lx->prolog_code.len);
        (void)ly_buf_putc(out, '\n');
    }
    (void)ly_buf_puts(out,
        "    if (yyin == NULL) yyin = stdin;\n"
        "    if (yyout == NULL) yyout = stdout;\n"
        "    (void)input;\n"
        "    (void)unput;\n"
        "    (void)yyless;\n"
        "    for (;;) {\n"
        "        int yy_base_leng = yy_more_flag ? yyleng : 0;\n"
        "        yy_more_flag = 0;\n"
        "        int yy_st = yy_bol ? yy_start_bol[yy_start] : yy_start_nobol[yy_start];\n"
        "        int yy_mlen = 0;\n"
        "        int yy_best_len = -1;\n"
        "        int yy_best_rule = -1;\n"
    );
    if (lx->uses_reject) {
        (void)ly_buf_puts(out,
            "        yy_rej_top = 0;\n"
            "        yy_saved_leng = yy_base_leng;\n"
            "        yy_saved_lineno = yylineno;\n"
            "        yy_saved_bol = yy_bol;\n"
            "        yy_saved_more = 0;\n"
        );
    }
    (void)ly_buf_puts(out,
        "        while (yy_st >= 0 && yy_mlen < YYLMAX - yy_base_leng) {\n"
        "            int yy_ch = yy_getc_raw();\n"
        "            if (yy_ch == EOF) break;\n"
        "            yy_match[yy_mlen++] = (unsigned char)yy_ch;\n"
        "            yy_st = yy_trans[yy_st * YY_NUM_EC + yy_ec[(unsigned char)yy_ch]];\n"
        "            if (yy_st >= 0 && yy_accept[yy_st] > 0) {\n"
    );
    if (lx->uses_reject) {
        (void)ly_buf_puts(out,
            "                int yy_ao = yy_acc_off[yy_st];\n"
            "                int yy_ac = yy_acc_cnt[yy_st];\n"
            "                for (int yy_k = yy_ac - 1; yy_k >= 0; --yy_k) {\n"
            "                    if (yy_rej_top < YYLMAX) {\n"
            "                        yy_rej_len[yy_rej_top] = yy_mlen;\n"
            "                        yy_rej_rule[yy_rej_top] = yy_acc_list[yy_ao + yy_k];\n"
            "                        ++yy_rej_top;\n"
            "                    }\n"
            "                }\n"
        );
    }
    (void)ly_buf_puts(out,
        "                yy_best_len = yy_mlen;\n"
        "                yy_best_rule = yy_accept[yy_st] - 1;\n"
        "            }\n"
        "        }\n"
        "        if (yy_best_rule < 0 && yy_mlen == 0) {\n"
        "            int yy_c0 = yy_getc_raw();\n"
        "            if (yy_c0 != EOF) {\n"
        "                yy_match[yy_mlen++] = (unsigned char)yy_c0;\n"
        "            }\n"
        "        }\n"
        "        if (yy_best_rule < 0) {\n"
        "            if (yy_mlen == 0) {\n"
    );
    if (lx->has_eof_rule) {
        (void)ly_buf_puts(out,
            "                yyleng = yy_base_leng;\n"
            "                yytext[yyleng] = '\\0';\n"
        );
        for (size_t r = 0U; r < lx->rule_count; ++r) {
            if (!lx->rules[r].is_eof) continue;
            size_t act_r = r;
            while (act_r + 1U < lx->rule_count && lx->rules[act_r].fallthrough) {
                ++act_r;
            }
            (void)ly_buf_puts(out, "                if (");
            bool first = true;
            for (size_t sc = 0U; sc < lx->sc_count; ++sc) {
                if (lx->rules[r].sc_active[sc]) {
                    (void)ly_buf_printf(out, "%syy_start == %zu", first ? "" : " || ", sc);
                    first = false;
                }
            }
            if (first) (void)ly_buf_puts(out, "0");
            (void)ly_buf_printf(out, ") {\n                    %s\n                    continue;\n                }\n",
                lx->rules[act_r].action);
        }
    }
    (void)ly_buf_puts(out,
        "                if (yywrap() != 0) return 0;\n"
        "                yy_bol = 1;\n"
        "                continue;\n"
        "            }\n"
        "            for (int yy_i = yy_mlen - 1; yy_i >= 1; --yy_i) {\n"
        "                yy_ungetc_raw((int)yy_match[yy_i]);\n"
        "            }\n"
        "            yy_prev_bol = yy_bol;\n"
        "            yytext[yy_base_leng] = (char)yy_match[0];\n"
        "            yyleng = yy_base_leng + 1;\n"
        "            yytext[yyleng] = '\\0';\n"
        "            if (yy_match[0] == '\\n') { ++yylineno; yy_bol = 1; } else { yy_bol = 0; }\n"
        "            ECHO;\n"
        "            continue;\n"
        "        }\n"
        "        for (int yy_i = yy_mlen - 1; yy_i >= yy_best_len; --yy_i) {\n"
        "            yy_ungetc_raw((int)yy_match[yy_i]);\n"
        "        }\n"
    );
    if (lx->uses_reject) {
        (void)ly_buf_puts(out,
            "        if (yy_rej_top > 0 && yy_rej_len[yy_rej_top - 1] == yy_best_len && yy_rej_rule[yy_rej_top - 1] == yy_best_rule) --yy_rej_top;\n"
            "yy_do_action:\n"
            "        {\n"
        );
    } else {
        (void)ly_buf_puts(out, "        {\n");
    }
    (void)ly_buf_puts(out, "            int yy_keep = yy_best_len;\n");
    if (any_fixed_trail) {
        (void)ly_buf_puts(out,
            "            if (yy_fixed_tail[yy_best_rule] >= 0) {\n"
            "                yy_keep = yy_best_len - yy_fixed_tail[yy_best_rule];\n"
            "                if (yy_keep < 0) yy_keep = 0;\n"
            "            }\n"
        );
    }
    if (any_var_trail) {
        (void)ly_buf_puts(out,
            "            if (yy_head_dfa[yy_best_rule] >= 0) {\n"
            "                yy_keep = yy_split_trail(yy_match, yy_best_len, yy_head_dfa[yy_best_rule], yy_tail_dfa[yy_best_rule]);\n"
            "            }\n"
        );
    }
    (void)ly_buf_puts(out,
        "            for (int yy_i = yy_best_len - 1; yy_i >= yy_keep; --yy_i) {\n"
        "                yy_ungetc_raw((int)yy_match[yy_i]);\n"
        "            }\n"
        "            yy_prev_bol = yy_bol;\n"
        "            if (yy_keep > 0) {\n"
        "                memcpy(yytext + yy_base_leng, yy_match, (size_t)yy_keep);\n"
        "            }\n"
        "            yyleng = yy_base_leng + yy_keep;\n"
        "            yytext[yyleng] = '\\0';\n"
        "            for (int yy_i = 0; yy_i < yy_keep; ++yy_i) {\n"
        "                if (yy_match[yy_i] == '\\n') ++yylineno;\n"
        "            }\n"
        "            if (yy_keep > 0) {\n"
        "                yy_bol = (yy_match[yy_keep - 1] == '\\n') ? 1 : 0;\n"
        "            }\n"
        "        }\n"
    );
    if (lx->uses_reject) {
        (void)ly_buf_puts(out,
            "#define REJECT do { \\\n"
            "    int yy_ri = yyleng - yy_saved_leng; \\\n"
            "    for (int yy_k = yy_ri - 1; yy_k >= 0; --yy_k) yy_ungetc_raw((unsigned char)yytext[yy_saved_leng + yy_k]); \\\n"
            "    yyleng = yy_saved_leng; yytext[yyleng] = '\\0'; \\\n"
            "    yylineno = yy_saved_lineno; yy_bol = yy_saved_bol; yy_more_flag = yy_saved_more; \\\n"
            "    if (yy_rej_top > 0) { \\\n"
            "        --yy_rej_top; \\\n"
            "        int yy_nl = yy_rej_len[yy_rej_top]; \\\n"
            "        yy_best_rule = yy_rej_rule[yy_rej_top]; \\\n"
            "        for (int yy_k = 0; yy_k < yy_nl; ++yy_k) yy_match[yy_k] = (unsigned char)yy_getc_raw(); \\\n"
            "        yy_best_len = yy_nl; \\\n"
            "        goto yy_do_action; \\\n"
            "    } else { \\\n"
            "        int yy_c1 = yy_getc_raw(); \\\n"
            "        if (yy_c1 != EOF) { \\\n"
            "            yytext[yyleng++] = (char)yy_c1; yytext[yyleng] = '\\0'; \\\n"
            "            if (yy_c1 == '\\n') { ++yylineno; yy_bol = 1; } else { yy_bol = 0; } \\\n"
            "            ECHO; \\\n"
            "        } \\\n"
            "        goto yy_next_token; \\\n"
            "    } \\\n"
            "} while (0)\n"
        );
    }

    (void)ly_buf_puts(out, "        switch (yy_best_rule) {\n");
    for (size_t r = 0U; r < lx->rule_count; ++r) {
        if (lx->rules[r].is_eof) continue;
        (void)ly_buf_printf(out, "        case %zu:\n", r);
        if (!lx->rules[r].fallthrough) {
            if (lx->rules[r].action[0] != '\0') {
                (void)ly_buf_printf(out, "            %s\n", lx->rules[r].action);
            }
            (void)ly_buf_puts(out, "            break;\n");
        }
    }
    (void)ly_buf_puts(out,
        "        default:\n"
        "            ECHO;\n"
        "            break;\n"
        "        }\n"
    );
    if (lx->uses_reject) {
        (void)ly_buf_puts(out, "#undef REJECT\nyy_next_token: ;\n");
    }
    (void)ly_buf_puts(out, "    }\n}\n\n");

    if (lx->user_code.len > 0U) {
        (void)ly_buf_append(out, lx->user_code.data, lx->user_code.len);
        (void)ly_buf_putc(out, '\n');
    }
}

static void lex_ctx_free(struct lex_ctx *lx)
{
    ly_buf_free(&lx->top_code);
    ly_buf_free(&lx->prolog_code);
    ly_buf_free(&lx->user_code);
    for (size_t i = 0U; i < lx->def_count; ++i) {
        free(lx->defs[i].name);
        free(lx->defs[i].expr);
    }
    free(lx->defs);
    for (size_t i = 0U; i < lx->sc_count; ++i) {
        free(lx->scs[i].name);
    }
    free(lx->scs);
    for (size_t i = 0U; i < lx->rule_count; ++i) {
        free(lx->rules[i].head_pat);
        free(lx->rules[i].tail_pat);
        free(lx->rules[i].action);
        free(lx->rules[i].sc_active);
    }
    free(lx->rules);
    free(lx->nfa);
    for (int d = 0; d < lx->dfa_count; ++d) {
        free(lx->dfa[d].nfa_bits);
        free(lx->dfa[d].trans);
        free(lx->dfa[d].all_accepts);
    }
    free(lx->dfa);
    free(lx->dfa_buckets);
    free(lx->dfa_bol);
    free(lx->dfa_nobol);
}

int ly_cmd_lex(int argc, char **argv)
{
    bool opt_stdout = false;
    bool opt_verbose = false;
    int first_file = argc;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0) {
            first_file = i + 1;
            break;
        }
        if (a[0] != '-' || a[1] == '\0') {
            first_file = i;
            break;
        }
        for (size_t j = 1U; a[j] != '\0'; ++j) {
            if (a[j] == 't') {
                opt_stdout = true;
            } else if (a[j] == 'n') {
                opt_verbose = false;
            } else if (a[j] == 'v') {
                opt_verbose = true;
            } else {
                (void)fprintf(stderr, "lex: invalid option -- '%c'\n", a[j]);
                return 1;
            }
        }
    }

    struct ly_buf input;
    ly_buf_init(&input);
    if (first_file >= argc) {
        size_t len = 0U;
        char *data = ly_read_stream(stdin, &len);
        if (data == NULL) {
            (void)fprintf(stderr, "lex: failed to read stdin\n");
            return 1;
        }
        (void)ly_buf_append(&input, data, len);
        free(data);
    } else {
        for (int i = first_file; i < argc; ++i) {
            size_t len = 0U;
            char *data = ly_read_file(argv[i], &len);
            if (data == NULL) {
                (void)fprintf(stderr, "lex: cannot open '%s'\n", argv[i]);
                ly_buf_free(&input);
                return 1;
            }
            (void)ly_buf_append(&input, data, len);
            free(data);
        }
    }
    if (input.oom) {
        (void)fprintf(stderr, "lex: out of memory\n");
        ly_buf_free(&input);
        return 1;
    }

    struct lex_ctx *lx = (struct lex_ctx *)calloc(1U, sizeof(*lx));
    if (lx == NULL) {
        (void)fprintf(stderr, "lex: out of memory\n");
        ly_buf_free(&input);
        return 1;
    }
    ly_buf_init(&lx->top_code);
    ly_buf_init(&lx->prolog_code);
    ly_buf_init(&lx->user_code);

    bool ok = parse_lex_input(lx, input.data != NULL ? input.data : "", input.len);
    ly_buf_free(&input);
    if (ok) {
        ok = compile_lex_rules(lx);
    }
    if (!ok) {
        (void)fprintf(stderr, "%s\n", lx->err_msg[0] != '\0' ? lx->err_msg : "lex: compilation failed");
        lex_ctx_free(lx);
        free(lx);
        return 1;
    }

    struct ly_buf out;
    ly_buf_init(&out);
    emit_lex_c(lx, &out);
    if (out.oom) {
        (void)fprintf(stderr, "lex: out of memory generating output\n");
        ly_buf_free(&out);
        lex_ctx_free(lx);
        free(lx);
        return 1;
    }

    int rc = 0;
    if (opt_stdout) {
        if (out.len > 0U && fwrite(out.data, 1U, out.len, stdout) != out.len) {
            (void)fprintf(stderr, "lex: write error on stdout\n");
            rc = 1;
        }
    } else {
        if (!ly_write_file("lex.yy.c", out.data, out.len)) {
            (void)fprintf(stderr, "lex: cannot write 'lex.yy.c'\n");
            rc = 1;
        }
    }

    if (rc == 0 && opt_verbose) {
        (void)fprintf(stderr,
            "lex: %zu rules, %d NFA states, %d DFA states, %d equivalence classes, %zu start conditions\n",
            lx->rule_count, lx->nfa_count, lx->dfa_count, lx->num_ec, lx->sc_count);
    }

    ly_buf_free(&out);
    lex_ctx_free(lx);
    free(lx);
    return rc;
}
