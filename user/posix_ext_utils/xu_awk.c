#include "user/posix_ext_utils/xu_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

/* Fixed-point decimal numeric engine: scale = 10^6, zero float/double/soft-float. */
enum {
    AWK_SCALE = 1000000,
    AWK_MAX_PARSE_DEPTH = 48,
    AWK_MAX_CALL_DEPTH = 48,
};

typedef int64_t awk_num_t;

static awk_num_t awk_num_from_i64(int64_t v)
{
    int64_t lim = INT64_MAX / AWK_SCALE;

    if (v > lim) return lim * AWK_SCALE;
    if (v < -lim) return -lim * AWK_SCALE;
    return v * AWK_SCALE;
}

static int64_t awk_num_to_i64(awk_num_t v)
{
    return v / AWK_SCALE;
}

static awk_num_t awk_num_add(awk_num_t a, awk_num_t b)
{
    return (awk_num_t)((uint64_t)a + (uint64_t)b);
}

static awk_num_t awk_num_sub(awk_num_t a, awk_num_t b)
{
    return (awk_num_t)((uint64_t)a - (uint64_t)b);
}

static awk_num_t awk_num_mul(awk_num_t a, awk_num_t b)
{
    bool neg = (a < 0) != (b < 0);
    uint64_t ua = a < 0 ? (UINT64_C(0) - (uint64_t)a) : (uint64_t)a;
    uint64_t ub = b < 0 ? (UINT64_C(0) - (uint64_t)b) : (uint64_t)b;
    uint64_t ai = ua / AWK_SCALE;
    uint64_t af = ua % AWK_SCALE;
    uint64_t bi = ub / AWK_SCALE;
    uint64_t bf = ub % AWK_SCALE;
    uint64_t res = (ai * bi) * AWK_SCALE + ai * bf + bi * af + (af * bf) / AWK_SCALE;

    return neg ? (awk_num_t)(UINT64_C(0) - res) : (awk_num_t)res;
}

static bool awk_num_div(awk_num_t a, awk_num_t b, awk_num_t *out)
{
    bool neg;
    uint64_t ua;
    uint64_t ub;
    uint64_t q;
    uint64_t r;
    uint64_t frac = 0;

    if (b == 0) {
        return false;
    }
    neg = (a < 0) != (b < 0);
    ua = a < 0 ? (UINT64_C(0) - (uint64_t)a) : (uint64_t)a;
    ub = b < 0 ? (UINT64_C(0) - (uint64_t)b) : (uint64_t)b;
    q = ua / ub;
    r = ua % ub;
    while (ub > UINT64_MAX / 10U) {
        ub >>= 1;
        r >>= 1;
    }
    if (ub == 0) ub = 1;
    for (int d = 0; d < 6; ++d) {
        r *= 10U;
        frac = frac * 10U + (r / ub);
        r %= ub;
    }
    {
        uint64_t res = q * AWK_SCALE + frac;

        *out = neg ? (awk_num_t)(UINT64_C(0) - res) : (awk_num_t)res;
    }
    return true;
}

static bool awk_num_mod(awk_num_t a, awk_num_t b, awk_num_t *out)
{
    if (b == 0) {
        return false;
    }
    if (a == INT64_MIN && b == -1) {
        *out = 0;
        return true;
    }
    *out = a % b;
    return true;
}

static awk_num_t awk_num_parse(const char *s, bool *is_pure_num)
{
    const char *p = s;
    const uint64_t max_ip = (uint64_t)(INT64_MAX / AWK_SCALE);
    bool neg = false;
    bool overflow = false;
    uint64_t ip = 0;
    uint64_t fp = 0;
    int fdigits = 0;
    bool saw_digit = false;
    uint64_t res;

    if (is_pure_num != NULL) *is_pure_num = false;
    if (p == NULL) return 0;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    if (*p == '+') {
        ++p;
    } else if (*p == '-') {
        neg = true;
        ++p;
    }
    while (isdigit((unsigned char)*p)) {
        uint64_t d = (uint64_t)(*p - '0');

        saw_digit = true;
        if (overflow || ip > (max_ip - d) / 10U) {
            overflow = true;
            ip = max_ip;
        } else {
            ip = ip * 10U + d;
        }
        ++p;
    }
    if (*p == '.') {
        ++p;
        while (isdigit((unsigned char)*p)) {
            saw_digit = true;
            if (!overflow && fdigits < 6) {
                fp = fp * 10U + (uint64_t)(*p - '0');
                ++fdigits;
            }
            ++p;
        }
    }
    if (!saw_digit) {
        return 0;
    }
    if (overflow) {
        fp = 0;
    } else {
        while (fdigits < 6) {
            fp *= 10U;
            ++fdigits;
        }
    }
    res = ip * AWK_SCALE + fp;
    if (res > (uint64_t)INT64_MAX) {
        res = (uint64_t)INT64_MAX;
    }
    if (*p == 'e' || *p == 'E') {
        const char *ep = p + 1;
        bool eneg = false;
        int expv = 0;
        bool esaw = false;

        if (*ep == '+') ++ep;
        else if (*ep == '-') { eneg = true; ++ep; }
        while (isdigit((unsigned char)*ep)) {
            esaw = true;
            if (expv < 20) expv = expv * 10 + (*ep - '0');
            ++ep;
        }
        if (esaw) {
            p = ep;
            for (int i = 0; i < expv; ++i) {
                if (eneg) res /= 10U;
                else if (res <= (uint64_t)INT64_MAX / 10U) res *= 10U;
                else res = (uint64_t)INT64_MAX;
            }
        }
    }
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    if (is_pure_num != NULL && *p == '\0') {
        *is_pure_num = true;
    }
    return neg ? (awk_num_t)(UINT64_C(0) - res) : (awk_num_t)res;
}

static void awk_num_format(awk_num_t v, char *buf, size_t cap, int fixed_prec)
{
    bool neg = (v < 0);
    uint64_t mag = neg ? (UINT64_C(0) - (uint64_t)v) : (uint64_t)v;
    uint64_t ip = mag / AWK_SCALE;
    uint64_t fp = mag % AWK_SCALE;

    if (fixed_prec >= 0) {
        int prec = fixed_prec > 6 ? 6 : fixed_prec;
        char fbuf[8];

        (void)snprintf(fbuf, sizeof(fbuf), "%06" PRIu64, fp);
        if (prec == 0) {
            (void)snprintf(buf, cap, "%s%" PRIu64, neg ? "-" : "", ip);
        } else {
            fbuf[prec] = '\0';
            (void)snprintf(buf, cap, "%s%" PRIu64 ".%s", neg ? "-" : "", ip, fbuf);
        }
        return;
    }
    if (fp == 0) {
        (void)snprintf(buf, cap, "%s%" PRIu64, neg ? "-" : "", ip);
        return;
    }
    {
        char fbuf[8];
        int len = 6;

        (void)snprintf(fbuf, sizeof(fbuf), "%06" PRIu64, fp);
        while (len > 1 && fbuf[len - 1] == '0') {
            --len;
        }
        fbuf[len] = '\0';
        (void)snprintf(buf, cap, "%s%" PRIu64 ".%s", neg ? "-" : "", ip, fbuf);
    }
}

/* ---------- Values ---------- */

enum awk_vkind {
    AV_UNDEF = 0,
    AV_NUM,
    AV_STR,
    AV_NUMSTR,
};

struct awk_val {
    enum awk_vkind kind;
    awk_num_t num;
    char *str;
};

static struct awk_val av_undef(void)
{
    struct awk_val v = {AV_UNDEF, 0, NULL};

    return v;
}

static struct awk_val av_num(awk_num_t n)
{
    struct awk_val v = {AV_NUM, n, NULL};

    return v;
}

static struct awk_val av_str(const char *s)
{
    struct awk_val v = {AV_STR, 0, strdup(s != NULL ? s : "")};

    return v;
}

static struct awk_val av_numstr(const char *s)
{
    bool pure = false;
    awk_num_t n = awk_num_parse(s, &pure);
    struct awk_val v;

    v.kind = pure ? AV_NUMSTR : AV_STR;
    v.num = n;
    v.str = strdup(s != NULL ? s : "");
    return v;
}

static struct awk_val av_copy(const struct awk_val *src)
{
    struct awk_val dst = *src;

    if (src->str != NULL) {
        dst.str = strdup(src->str);
    }
    return dst;
}

static void av_free(struct awk_val *v)
{
    free(v->str);
    v->str = NULL;
    v->kind = AV_UNDEF;
    v->num = 0;
}

static awk_num_t av_to_num(const struct awk_val *v)
{
    if (v->kind == AV_NUM || v->kind == AV_NUMSTR) {
        return v->num;
    }
    if (v->kind == AV_STR && v->str != NULL) {
        return awk_num_parse(v->str, NULL);
    }
    return 0;
}

static char *av_to_str_alloc(const struct awk_val *v)
{
    char buf[48];

    if (v->kind == AV_UNDEF) {
        return strdup("");
    }
    if ((v->kind == AV_STR || v->kind == AV_NUMSTR) && v->str != NULL) {
        return strdup(v->str);
    }
    awk_num_format(v->num, buf, sizeof(buf), -1);
    return strdup(buf);
}

static bool av_is_true(const struct awk_val *v)
{
    if (v->kind == AV_UNDEF) return false;
    if (v->kind == AV_NUM || v->kind == AV_NUMSTR) return v->num != 0;
    return v->str != NULL && v->str[0] != '\0';
}

static int av_compare(const struct awk_val *a, const struct awk_val *b)
{
    bool a_num = (a->kind == AV_NUM || a->kind == AV_NUMSTR || a->kind == AV_UNDEF);
    bool b_num = (b->kind == AV_NUM || b->kind == AV_NUMSTR || b->kind == AV_UNDEF);

    if (a_num && b_num && !(a->kind == AV_UNDEF && b->kind == AV_STR) && !(b->kind == AV_UNDEF && a->kind == AV_STR)) {
        awk_num_t na = av_to_num(a);
        awk_num_t nb = av_to_num(b);

        return na < nb ? -1 : (na > nb ? 1 : 0);
    }
    {
        char *sa = av_to_str_alloc(a);
        char *sb = av_to_str_alloc(b);
        int c = strcmp(sa != NULL ? sa : "", sb != NULL ? sb : "");

        free(sa);
        free(sb);
        return c;
    }
}

/* ---------- Lexer & AST ---------- */

enum awk_tok_kind {
    AT_EOF = 0,
    AT_NL,
    AT_SEMI,
    AT_IDENT,
    AT_NUM,
    AT_STR,
    AT_REGEX,
    AT_BEGIN,
    AT_END,
    AT_IF,
    AT_ELSE,
    AT_WHILE,
    AT_DO,
    AT_FOR,
    AT_IN,
    AT_BREAK,
    AT_CONTINUE,
    AT_NEXT,
    AT_EXIT,
    AT_RETURN,
    AT_DELETE,
    AT_PRINT,
    AT_PRINTF,
    AT_GETLINE,
    AT_FUNC,
    AT_LBRACE,
    AT_RBRACE,
    AT_LPAREN,
    AT_RPAREN,
    AT_LBRACK,
    AT_RBRACK,
    AT_COMMA,
    AT_QUEST,
    AT_COLON,
    AT_DOLLAR,
    AT_OR,
    AT_AND,
    AT_TILDE,
    AT_NTILDE,
    AT_EQ,
    AT_NE,
    AT_LT,
    AT_LE,
    AT_GT,
    AT_GE,
    AT_APPEND,
    AT_PIPE,
    AT_ASSIGN,
    AT_ADD_EQ,
    AT_SUB_EQ,
    AT_MUL_EQ,
    AT_DIV_EQ,
    AT_MOD_EQ,
    AT_PLUS,
    AT_MINUS,
    AT_STAR,
    AT_SLASH,
    AT_PERCENT,
    AT_BANG,
    AT_INC,
    AT_DEC,
};

struct awk_tok {
    enum awk_tok_kind kind;
    char *text;
    awk_num_t num;
};

struct awk_lexer {
    const char *src;
    const char *p;
    struct awk_tok cur;
    bool has_cur;
    bool expect_regex;
    bool error;
};

static bool awk_token_allows_regex(enum awk_tok_kind k)
{
    switch (k) {
    case AT_IDENT: case AT_NUM: case AT_STR: case AT_REGEX:
    case AT_RPAREN: case AT_RBRACK: case AT_INC: case AT_DEC:
        return false;
    default:
        return true;
    }
}

static void awk_lex_next(struct awk_lexer *lx)
{
    const char *p = lx->p;

    free(lx->cur.text);
    lx->cur.text = NULL;
    lx->cur.num = 0;

    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r') ++p;
        if (*p == '\\' && p[1] == '\n') {
            p += 2;
            continue;
        }
        if (*p == '#') {
            while (*p != '\0' && *p != '\n') ++p;
            continue;
        }
        break;
    }
    if (*p == '\0') {
        lx->cur.kind = AT_EOF;
        lx->p = p;
        return;
    }
    if (*p == '\n') {
        lx->cur.kind = AT_NL;
        lx->p = p + 1;
        lx->expect_regex = true;
        return;
    }
    if (*p == '"') {
        struct xu_buf b;

        xu_buf_init(&b);
        ++p;
        while (*p != '\0' && *p != '"') {
            if (*p == '\\' && p[1] != '\0') {
                ++p;
                if (*p == 'n') (void)xu_buf_push(&b, '\n');
                else if (*p == 't') (void)xu_buf_push(&b, '\t');
                else if (*p == 'r') (void)xu_buf_push(&b, '\r');
                else if (*p == 'b') (void)xu_buf_push(&b, '\b');
                else if (*p == 'f') (void)xu_buf_push(&b, '\f');
                else if (*p >= '0' && *p <= '7') {
                    int ov = 0;

                    for (int d = 0; d < 3 && *p >= '0' && *p <= '7'; ++d) {
                        ov = ov * 8 + (*p++ - '0');
                    }
                    (void)xu_buf_push(&b, (char)ov);
                    continue;
                } else {
                    (void)xu_buf_push(&b, *p);
                }
                ++p;
            } else {
                (void)xu_buf_push(&b, *p++);
            }
        }
        if (*p != '"') {
            xu_buf_free(&b);
            lx->error = true;
            lx->cur.kind = AT_EOF;
            return;
        }
        ++p;
        lx->cur.kind = AT_STR;
        lx->cur.text = b.data != NULL ? b.data : strdup("");
        lx->p = p;
        lx->expect_regex = false;
        return;
    }
    if (*p == '/' && lx->expect_regex) {
        struct xu_buf b;
        bool in_brack = false;

        xu_buf_init(&b);
        ++p;
        while (*p != '\0' && (*p != '/' || in_brack)) {
            if (*p == '\\' && p[1] != '\0') {
                if (p[1] == '/') {
                    (void)xu_buf_push(&b, '/');
                } else if (p[1] == 'n') {
                    (void)xu_buf_push(&b, '\n');
                } else if (p[1] == 't') {
                    (void)xu_buf_push(&b, '\t');
                } else {
                    (void)xu_buf_push(&b, '\\');
                    (void)xu_buf_push(&b, p[1]);
                }
                p += 2;
                continue;
            }
            if (*p == '[') in_brack = true;
            else if (*p == ']') in_brack = false;
            (void)xu_buf_push(&b, *p++);
        }
        if (*p != '/') {
            xu_buf_free(&b);
            lx->error = true;
            lx->cur.kind = AT_EOF;
            return;
        }
        ++p;
        lx->cur.kind = AT_REGEX;
        lx->cur.text = b.data != NULL ? b.data : strdup("");
        lx->p = p;
        lx->expect_regex = false;
        return;
    }
    if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) {
        const char *start = p;
        char *tmp;

        while (isdigit((unsigned char)*p)) ++p;
        if (*p == '.') {
            ++p;
            while (isdigit((unsigned char)*p)) ++p;
        }
        if ((*p == 'e' || *p == 'E') && (isdigit((unsigned char)p[1]) || ((p[1] == '+' || p[1] == '-') && isdigit((unsigned char)p[2])))) {
            ++p;
            if (*p == '+' || *p == '-') ++p;
            while (isdigit((unsigned char)*p)) ++p;
        }
        tmp = strndup(start, (size_t)(p - start));
        lx->cur.kind = AT_NUM;
        lx->cur.num = awk_num_parse(tmp != NULL ? tmp : "0", NULL);
        free(tmp);
        lx->p = p;
        lx->expect_regex = false;
        return;
    }
    if (isalpha((unsigned char)*p) || *p == '_') {
        const char *start = p;
        size_t len;

        while (isalnum((unsigned char)*p) || *p == '_') ++p;
        len = (size_t)(p - start);
        lx->p = p;
        if (len == 5 && memcmp(start, "BEGIN", 5) == 0) lx->cur.kind = AT_BEGIN;
        else if (len == 3 && memcmp(start, "END", 3) == 0) lx->cur.kind = AT_END;
        else if (len == 2 && memcmp(start, "if", 2) == 0) lx->cur.kind = AT_IF;
        else if (len == 4 && memcmp(start, "else", 4) == 0) lx->cur.kind = AT_ELSE;
        else if (len == 5 && memcmp(start, "while", 5) == 0) lx->cur.kind = AT_WHILE;
        else if (len == 2 && memcmp(start, "do", 2) == 0) lx->cur.kind = AT_DO;
        else if (len == 3 && memcmp(start, "for", 3) == 0) lx->cur.kind = AT_FOR;
        else if (len == 2 && memcmp(start, "in", 2) == 0) lx->cur.kind = AT_IN;
        else if (len == 5 && memcmp(start, "break", 5) == 0) lx->cur.kind = AT_BREAK;
        else if (len == 8 && memcmp(start, "continue", 8) == 0) lx->cur.kind = AT_CONTINUE;
        else if (len == 4 && memcmp(start, "next", 4) == 0) lx->cur.kind = AT_NEXT;
        else if (len == 4 && memcmp(start, "exit", 4) == 0) lx->cur.kind = AT_EXIT;
        else if (len == 6 && memcmp(start, "return", 6) == 0) lx->cur.kind = AT_RETURN;
        else if (len == 6 && memcmp(start, "delete", 6) == 0) lx->cur.kind = AT_DELETE;
        else if (len == 5 && memcmp(start, "print", 5) == 0) lx->cur.kind = AT_PRINT;
        else if (len == 6 && memcmp(start, "printf", 6) == 0) lx->cur.kind = AT_PRINTF;
        else if (len == 7 && memcmp(start, "getline", 7) == 0) lx->cur.kind = AT_GETLINE;
        else if (len == 8 && memcmp(start, "function", 8) == 0) lx->cur.kind = AT_FUNC;
        else {
            lx->cur.kind = AT_IDENT;
            lx->cur.text = strndup(start, len);
        }
        lx->expect_regex = awk_token_allows_regex(lx->cur.kind);
        return;
    }
    /* Two-character operators */
    if (p[0] == '|' && p[1] == '|') { lx->cur.kind = AT_OR; p += 2; }
    else if (p[0] == '&' && p[1] == '&') { lx->cur.kind = AT_AND; p += 2; }
    else if (p[0] == '!' && p[1] == '~') { lx->cur.kind = AT_NTILDE; p += 2; }
    else if (p[0] == '=' && p[1] == '=') { lx->cur.kind = AT_EQ; p += 2; }
    else if (p[0] == '!' && p[1] == '=') { lx->cur.kind = AT_NE; p += 2; }
    else if (p[0] == '<' && p[1] == '=') { lx->cur.kind = AT_LE; p += 2; }
    else if (p[0] == '>' && p[1] == '=') { lx->cur.kind = AT_GE; p += 2; }
    else if (p[0] == '>' && p[1] == '>') { lx->cur.kind = AT_APPEND; p += 2; }
    else if (p[0] == '+' && p[1] == '=') { lx->cur.kind = AT_ADD_EQ; p += 2; }
    else if (p[0] == '-' && p[1] == '=') { lx->cur.kind = AT_SUB_EQ; p += 2; }
    else if (p[0] == '*' && p[1] == '=') { lx->cur.kind = AT_MUL_EQ; p += 2; }
    else if (p[0] == '/' && p[1] == '=') { lx->cur.kind = AT_DIV_EQ; p += 2; }
    else if (p[0] == '%' && p[1] == '=') { lx->cur.kind = AT_MOD_EQ; p += 2; }
    else if (p[0] == '+' && p[1] == '+') { lx->cur.kind = AT_INC; p += 2; }
    else if (p[0] == '-' && p[1] == '-') { lx->cur.kind = AT_DEC; p += 2; }
    else {
        switch (*p++) {
        case ';': lx->cur.kind = AT_SEMI; break;
        case '{': lx->cur.kind = AT_LBRACE; break;
        case '}': lx->cur.kind = AT_RBRACE; break;
        case '(': lx->cur.kind = AT_LPAREN; break;
        case ')': lx->cur.kind = AT_RPAREN; break;
        case '[': lx->cur.kind = AT_LBRACK; break;
        case ']': lx->cur.kind = AT_RBRACK; break;
        case ',': lx->cur.kind = AT_COMMA; break;
        case '?': lx->cur.kind = AT_QUEST; break;
        case ':': lx->cur.kind = AT_COLON; break;
        case '$': lx->cur.kind = AT_DOLLAR; break;
        case '~': lx->cur.kind = AT_TILDE; break;
        case '<': lx->cur.kind = AT_LT; break;
        case '>': lx->cur.kind = AT_GT; break;
        case '|': lx->cur.kind = AT_PIPE; break;
        case '=': lx->cur.kind = AT_ASSIGN; break;
        case '+': lx->cur.kind = AT_PLUS; break;
        case '-': lx->cur.kind = AT_MINUS; break;
        case '*': lx->cur.kind = AT_STAR; break;
        case '/': lx->cur.kind = AT_SLASH; break;
        case '%': lx->cur.kind = AT_PERCENT; break;
        case '!': lx->cur.kind = AT_BANG; break;
        default:
            lx->error = true;
            lx->cur.kind = AT_EOF;
            return;
        }
    }
    lx->p = p;
    lx->expect_regex = awk_token_allows_regex(lx->cur.kind);
}

enum awk_node_kind {
    AN_NUM = 0,
    AN_STR,
    AN_REGEX,
    AN_VAR,
    AN_ARRAY_REF,
    AN_FIELD,
    AN_UNARY,
    AN_BIN,
    AN_CONCAT,
    AN_TERNARY,
    AN_ASSIGN,
    AN_INCDEC,
    AN_IN,
    AN_CALL,
    AN_GETLINE,
    AN_BLOCK,
    AN_EXPR_STMT,
    AN_IF,
    AN_WHILE,
    AN_DO_WHILE,
    AN_FOR,
    AN_FOR_IN,
    AN_BREAK,
    AN_CONTINUE,
    AN_NEXT,
    AN_EXIT,
    AN_RETURN,
    AN_DELETE,
    AN_PRINT,
    AN_PRINTF,
};

struct awk_node {
    enum awk_node_kind kind;
    int op;
    bool postfix;
    awk_num_t num;
    char *name;
    struct awk_node *a;
    struct awk_node *b;
    struct awk_node *c;
    struct awk_node *d;
    struct awk_node **list;
    size_t list_len;
    size_t list_cap;
    int redir_op; /* 0, AT_GT, AT_APPEND, AT_PIPE */
    struct awk_node *redir_expr;
};

struct awk_rule {
    enum { AR_MAIN = 0, AR_BEGIN, AR_END } kind;
    struct awk_node *pat1;
    struct awk_node *pat2;
    bool in_range;
    struct awk_node *body;
};

struct awk_func {
    char *name;
    char **params;
    size_t param_count;
    struct awk_node *body;
};

struct awk_prog {
    struct awk_rule *rules;
    size_t rule_count;
    size_t rule_cap;
    struct awk_func *funcs;
    size_t func_count;
    size_t func_cap;
    bool error;
};

static struct awk_node *an_new(enum awk_node_kind k)
{
    struct awk_node *n = (struct awk_node *)calloc(1, sizeof(*n));

    if (n != NULL) n->kind = k;
    return n;
}

static bool an_list_push(struct awk_node *n, struct awk_node *item)
{
    if (n->list_len == n->list_cap) {
        size_t ncap = n->list_cap == 0 ? 4U : n->list_cap * 2U;
        struct awk_node **nl = (struct awk_node **)realloc(n->list, ncap * sizeof(*nl));

        if (nl == NULL) return false;
        n->list = nl;
        n->list_cap = ncap;
    }
    n->list[n->list_len++] = item;
    return true;
}

static void an_free(struct awk_node *n)
{
    if (n == NULL) return;
    free(n->name);
    an_free(n->a);
    an_free(n->b);
    an_free(n->c);
    an_free(n->d);
    an_free(n->redir_expr);
    for (size_t i = 0; i < n->list_len; ++i) {
        an_free(n->list[i]);
    }
    free(n->list);
    free(n);
}

static void awk_prog_free(struct awk_prog *pr)
{
    for (size_t i = 0; i < pr->rule_count; ++i) {
        an_free(pr->rules[i].pat1);
        an_free(pr->rules[i].pat2);
        an_free(pr->rules[i].body);
    }
    free(pr->rules);
    for (size_t i = 0; i < pr->func_count; ++i) {
        free(pr->funcs[i].name);
        for (size_t j = 0; j < pr->funcs[i].param_count; ++j) {
            free(pr->funcs[i].params[j]);
        }
        free(pr->funcs[i].params);
        an_free(pr->funcs[i].body);
    }
    free(pr->funcs);
    memset(pr, 0, sizeof(*pr));
}

/* ---------- Recursive-Descent Parser ---------- */

struct awk_parser {
    struct awk_lexer lx;
    struct awk_prog *pr;
    int depth;
};

static void ap_skip_nl(struct awk_parser *ap)
{
    while (ap->lx.cur.kind == AT_NL) {
        awk_lex_next(&ap->lx);
    }
}

static void ap_skip_sep(struct awk_parser *ap)
{
    while (ap->lx.cur.kind == AT_NL || ap->lx.cur.kind == AT_SEMI) {
        awk_lex_next(&ap->lx);
    }
}

static struct awk_node *ap_parse_expr(struct awk_parser *ap, bool in_print);
static struct awk_node *ap_parse_stmt(struct awk_parser *ap);

static struct awk_node *ap_parse_subscript(struct awk_parser *ap, const char *arr_name)
{
    struct awk_node *n = an_new(AN_ARRAY_REF);

    if (n == NULL) { ap->pr->error = true; return NULL; }
    n->name = strdup(arr_name);
    awk_lex_next(&ap->lx); /* '[' */
    for (;;) {
        struct awk_node *idx = ap_parse_expr(ap, false);

        if (idx == NULL || !an_list_push(n, idx)) {
            an_free(idx);
            an_free(n);
            ap->pr->error = true;
            return NULL;
        }
        if (ap->lx.cur.kind == AT_COMMA) {
            awk_lex_next(&ap->lx);
            continue;
        }
        break;
    }
    if (ap->lx.cur.kind != AT_RBRACK) {
        an_free(n);
        ap->pr->error = true;
        return NULL;
    }
    awk_lex_next(&ap->lx);
    return n;
}

static struct awk_node *ap_parse_primary(struct awk_parser *ap)
{
    enum awk_tok_kind k = ap->lx.cur.kind;

    if (ap->depth >= AWK_MAX_PARSE_DEPTH) {
        ap->pr->error = true;
        return NULL;
    }
    ++ap->depth;
    if (k == AT_NUM) {
        struct awk_node *n = an_new(AN_NUM);

        if (n != NULL) n->num = ap->lx.cur.num;
        awk_lex_next(&ap->lx);
        --ap->depth;
        return n;
    }
    if (k == AT_STR) {
        struct awk_node *n = an_new(AN_STR);

        if (n != NULL) n->name = strdup(ap->lx.cur.text != NULL ? ap->lx.cur.text : "");
        awk_lex_next(&ap->lx);
        --ap->depth;
        return n;
    }
    if (k == AT_REGEX) {
        struct awk_node *n = an_new(AN_REGEX);

        if (n != NULL) n->name = strdup(ap->lx.cur.text != NULL ? ap->lx.cur.text : "");
        awk_lex_next(&ap->lx);
        --ap->depth;
        return n;
    }
    if (k == AT_LPAREN) {
        struct awk_node *first;

        awk_lex_next(&ap->lx);
        first = ap_parse_expr(ap, false);
        if (first == NULL) { --ap->depth; return NULL; }
        if (ap->lx.cur.kind == AT_COMMA) {
            /* Multi-dim `(i, j) in arr` */
            struct awk_node *tup = an_new(AN_IN);

            if (tup == NULL || !an_list_push(tup, first)) {
                an_free(first);
                an_free(tup);
                ap->pr->error = true;
                --ap->depth;
                return NULL;
            }
            while (ap->lx.cur.kind == AT_COMMA) {
                struct awk_node *e;

                awk_lex_next(&ap->lx);
                e = ap_parse_expr(ap, false);
                if (e == NULL || !an_list_push(tup, e)) {
                    an_free(e);
                    an_free(tup);
                    ap->pr->error = true;
                    --ap->depth;
                    return NULL;
                }
            }
            if (ap->lx.cur.kind != AT_RPAREN) {
                an_free(tup);
                ap->pr->error = true;
                --ap->depth;
                return NULL;
            }
            awk_lex_next(&ap->lx);
            if (ap->lx.cur.kind != AT_IN) {
                an_free(tup);
                ap->pr->error = true;
                --ap->depth;
                return NULL;
            }
            awk_lex_next(&ap->lx);
            if (ap->lx.cur.kind != AT_IDENT) {
                an_free(tup);
                ap->pr->error = true;
                --ap->depth;
                return NULL;
            }
            tup->name = strdup(ap->lx.cur.text);
            awk_lex_next(&ap->lx);
            --ap->depth;
            return tup;
        }
        if (ap->lx.cur.kind != AT_RPAREN) {
            an_free(first);
            ap->pr->error = true;
            --ap->depth;
            return NULL;
        }
        awk_lex_next(&ap->lx);
        --ap->depth;
        return first;
    }
    if (k == AT_GETLINE) {
        struct awk_node *n = an_new(AN_GETLINE);

        awk_lex_next(&ap->lx);
        if (n == NULL) { ap->pr->error = true; --ap->depth; return NULL; }
        if (ap->lx.cur.kind == AT_IDENT) {
            n->name = strdup(ap->lx.cur.text);
            awk_lex_next(&ap->lx);
        }
        if (ap->lx.cur.kind == AT_LT) {
            awk_lex_next(&ap->lx);
            n->redir_expr = ap_parse_primary(ap);
            if (n->redir_expr == NULL) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        }
        --ap->depth;
        return n;
    }
    if (k == AT_IDENT) {
        char *id = strdup(ap->lx.cur.text != NULL ? ap->lx.cur.text : "");
        struct awk_node *n;

        awk_lex_next(&ap->lx);
        if (id == NULL) { ap->pr->error = true; --ap->depth; return NULL; }
        if (ap->lx.cur.kind == AT_LPAREN) {
            n = an_new(AN_CALL);
            if (n == NULL) { free(id); ap->pr->error = true; --ap->depth; return NULL; }
            n->name = id;
            awk_lex_next(&ap->lx);
            if (ap->lx.cur.kind != AT_RPAREN) {
                for (;;) {
                    struct awk_node *arg = ap_parse_expr(ap, false);

                    if (arg == NULL || !an_list_push(n, arg)) {
                        an_free(arg);
                        an_free(n);
                        ap->pr->error = true;
                        --ap->depth;
                        return NULL;
                    }
                    if (ap->lx.cur.kind == AT_COMMA) {
                        awk_lex_next(&ap->lx);
                        continue;
                    }
                    break;
                }
            }
            if (ap->lx.cur.kind != AT_RPAREN) {
                an_free(n);
                ap->pr->error = true;
                --ap->depth;
                return NULL;
            }
            awk_lex_next(&ap->lx);
            --ap->depth;
            return n;
        }
        if (ap->lx.cur.kind == AT_LBRACK) {
            n = ap_parse_subscript(ap, id);
            free(id);
            --ap->depth;
            return n;
        }
        if (strcmp(id, "length") == 0 && ap->lx.cur.kind != AT_ASSIGN) {
            n = an_new(AN_CALL);
            if (n == NULL) { free(id); ap->pr->error = true; --ap->depth; return NULL; }
            n->name = id;
            --ap->depth;
            return n;
        }
        n = an_new(AN_VAR);
        if (n == NULL) { free(id); ap->pr->error = true; --ap->depth; return NULL; }
        n->name = id;
        --ap->depth;
        return n;
    }
    ap->pr->error = true;
    --ap->depth;
    return NULL;
}

static struct awk_node *ap_parse_field(struct awk_parser *ap)
{
    if (ap->depth >= AWK_MAX_PARSE_DEPTH) { ap->pr->error = true; return NULL; }
    if (ap->lx.cur.kind == AT_DOLLAR) {
        struct awk_node *n = an_new(AN_FIELD);

        awk_lex_next(&ap->lx);
        if (n == NULL) { ap->pr->error = true; return NULL; }
        ++ap->depth;
        n->a = ap_parse_field(ap);
        --ap->depth;
        if (n->a == NULL) { an_free(n); return NULL; }
        return n;
    }
    return ap_parse_primary(ap);
}

static struct awk_node *ap_parse_unary(struct awk_parser *ap)
{
    enum awk_tok_kind k = ap->lx.cur.kind;
    struct awk_node *n;

    if (ap->depth >= AWK_MAX_PARSE_DEPTH) { ap->pr->error = true; return NULL; }
    if (k == AT_PLUS || k == AT_MINUS || k == AT_BANG) {
        awk_lex_next(&ap->lx);
        n = an_new(AN_UNARY);
        if (n == NULL) { ap->pr->error = true; return NULL; }
        n->op = (int)k;
        ++ap->depth;
        n->a = ap_parse_unary(ap);
        --ap->depth;
        if (n->a == NULL) { an_free(n); return NULL; }
        return n;
    }
    if (k == AT_INC || k == AT_DEC) {
        awk_lex_next(&ap->lx);
        n = an_new(AN_INCDEC);
        if (n == NULL) { ap->pr->error = true; return NULL; }
        n->op = (int)k;
        n->postfix = false;
        ++ap->depth;
        n->a = ap_parse_unary(ap);
        --ap->depth;
        if (n->a == NULL) { an_free(n); return NULL; }
        return n;
    }
    n = ap_parse_field(ap);
    if (n != NULL && (ap->lx.cur.kind == AT_INC || ap->lx.cur.kind == AT_DEC)) {
        struct awk_node *p = an_new(AN_INCDEC);

        if (p == NULL) { an_free(n); ap->pr->error = true; return NULL; }
        p->op = (int)ap->lx.cur.kind;
        p->postfix = true;
        p->a = n;
        awk_lex_next(&ap->lx);
        return p;
    }
    return n;
}

static struct awk_node *ap_parse_mul(struct awk_parser *ap)
{
    struct awk_node *left = ap_parse_unary(ap);

    while (left != NULL && (ap->lx.cur.kind == AT_STAR || ap->lx.cur.kind == AT_SLASH || ap->lx.cur.kind == AT_PERCENT)) {
        struct awk_node *b = an_new(AN_BIN);

        if (b == NULL) { an_free(left); ap->pr->error = true; return NULL; }
        b->op = (int)ap->lx.cur.kind;
        awk_lex_next(&ap->lx);
        b->a = left;
        b->b = ap_parse_unary(ap);
        if (b->b == NULL) { an_free(b); return NULL; }
        left = b;
    }
    return left;
}

static struct awk_node *ap_parse_add(struct awk_parser *ap)
{
    struct awk_node *left = ap_parse_mul(ap);

    while (left != NULL && (ap->lx.cur.kind == AT_PLUS || ap->lx.cur.kind == AT_MINUS)) {
        struct awk_node *b = an_new(AN_BIN);

        if (b == NULL) { an_free(left); ap->pr->error = true; return NULL; }
        b->op = (int)ap->lx.cur.kind;
        awk_lex_next(&ap->lx);
        b->a = left;
        b->b = ap_parse_mul(ap);
        if (b->b == NULL) { an_free(b); return NULL; }
        left = b;
    }
    return left;
}

static bool ap_starts_concat(enum awk_tok_kind k)
{
    return k == AT_IDENT || k == AT_NUM || k == AT_STR || k == AT_LPAREN
        || k == AT_DOLLAR || k == AT_BANG || k == AT_INC || k == AT_DEC || k == AT_GETLINE;
}

static struct awk_node *ap_parse_concat(struct awk_parser *ap)
{
    struct awk_node *left = ap_parse_add(ap);

    while (left != NULL && ap_starts_concat(ap->lx.cur.kind)) {
        struct awk_node *c = an_new(AN_CONCAT);

        if (c == NULL) { an_free(left); ap->pr->error = true; return NULL; }
        c->a = left;
        c->b = ap_parse_add(ap);
        if (c->b == NULL) { an_free(c); return NULL; }
        left = c;
    }
    return left;
}

static struct awk_node *ap_parse_match_op(struct awk_parser *ap)
{
    struct awk_node *left = ap_parse_concat(ap);

    while (left != NULL && (ap->lx.cur.kind == AT_TILDE || ap->lx.cur.kind == AT_NTILDE)) {
        struct awk_node *b = an_new(AN_BIN);

        if (b == NULL) { an_free(left); ap->pr->error = true; return NULL; }
        b->op = (int)ap->lx.cur.kind;
        awk_lex_next(&ap->lx);
        b->a = left;
        b->b = ap_parse_concat(ap);
        if (b->b == NULL) { an_free(b); return NULL; }
        left = b;
    }
    return left;
}

static struct awk_node *ap_parse_match(struct awk_parser *ap, bool in_print)
{
    struct awk_node *left = ap_parse_match_op(ap);

    while (left != NULL) {
        enum awk_tok_kind k = ap->lx.cur.kind;

        if (k == AT_GT && in_print) {
            break;
        }
        if (k == AT_LT || k == AT_LE || k == AT_GT || k == AT_GE || k == AT_EQ || k == AT_NE) {
            struct awk_node *b = an_new(AN_BIN);

            if (b == NULL) { an_free(left); ap->pr->error = true; return NULL; }
            b->op = (int)k;
            awk_lex_next(&ap->lx);
            b->a = left;
            b->b = ap_parse_match_op(ap);
            if (b->b == NULL) { an_free(b); return NULL; }
            left = b;
        } else {
            break;
        }
    }
    if (left != NULL && ap->lx.cur.kind == AT_IN) {
        struct awk_node *in_n = an_new(AN_IN);

        awk_lex_next(&ap->lx);
        if (in_n == NULL || ap->lx.cur.kind != AT_IDENT || !an_list_push(in_n, left)) {
            an_free(left);
            an_free(in_n);
            ap->pr->error = true;
            return NULL;
        }
        in_n->name = strdup(ap->lx.cur.text);
        awk_lex_next(&ap->lx);
        return in_n;
    }
    return left;
}

static struct awk_node *ap_parse_and(struct awk_parser *ap, bool in_print)
{
    struct awk_node *left = ap_parse_match(ap, in_print);

    while (left != NULL && ap->lx.cur.kind == AT_AND) {
        struct awk_node *b = an_new(AN_BIN);

        if (b == NULL) { an_free(left); ap->pr->error = true; return NULL; }
        b->op = (int)AT_AND;
        awk_lex_next(&ap->lx);
        ap_skip_nl(ap);
        b->a = left;
        b->b = ap_parse_match(ap, in_print);
        if (b->b == NULL) { an_free(b); return NULL; }
        left = b;
    }
    return left;
}

static struct awk_node *ap_parse_or(struct awk_parser *ap, bool in_print)
{
    struct awk_node *left = ap_parse_and(ap, in_print);

    while (left != NULL && ap->lx.cur.kind == AT_OR) {
        struct awk_node *b = an_new(AN_BIN);

        if (b == NULL) { an_free(left); ap->pr->error = true; return NULL; }
        b->op = (int)AT_OR;
        awk_lex_next(&ap->lx);
        ap_skip_nl(ap);
        b->a = left;
        b->b = ap_parse_and(ap, in_print);
        if (b->b == NULL) { an_free(b); return NULL; }
        left = b;
    }
    return left;
}

static struct awk_node *ap_parse_expr(struct awk_parser *ap, bool in_print)
{
    struct awk_node *left = ap_parse_or(ap, in_print);

    if (left == NULL) return NULL;
    if (ap->lx.cur.kind == AT_QUEST) {
        struct awk_node *t = an_new(AN_TERNARY);

        if (t == NULL) { an_free(left); ap->pr->error = true; return NULL; }
        awk_lex_next(&ap->lx);
        t->a = left;
        t->b = ap_parse_expr(ap, in_print);
        if (t->b == NULL || ap->lx.cur.kind != AT_COLON) {
            an_free(t);
            ap->pr->error = true;
            return NULL;
        }
        awk_lex_next(&ap->lx);
        t->c = ap_parse_expr(ap, in_print);
        if (t->c == NULL) { an_free(t); return NULL; }
        return t;
    }
    if (
        ap->lx.cur.kind == AT_ASSIGN || ap->lx.cur.kind == AT_ADD_EQ
        || ap->lx.cur.kind == AT_SUB_EQ || ap->lx.cur.kind == AT_MUL_EQ
        || ap->lx.cur.kind == AT_DIV_EQ || ap->lx.cur.kind == AT_MOD_EQ
    ) {
        struct awk_node *as = an_new(AN_ASSIGN);

        if (as == NULL) { an_free(left); ap->pr->error = true; return NULL; }
        as->op = (int)ap->lx.cur.kind;
        awk_lex_next(&ap->lx);
        as->a = left;
        as->b = ap_parse_expr(ap, in_print);
        if (as->b == NULL) { an_free(as); return NULL; }
        return as;
    }
    return left;
}

static struct awk_node *ap_parse_block(struct awk_parser *ap)
{
    struct awk_node *blk = an_new(AN_BLOCK);

    if (blk == NULL || ap->lx.cur.kind != AT_LBRACE) {
        an_free(blk);
        ap->pr->error = true;
        return NULL;
    }
    awk_lex_next(&ap->lx);
    ap_skip_sep(ap);
    while (ap->lx.cur.kind != AT_RBRACE && ap->lx.cur.kind != AT_EOF) {
        struct awk_node *st = ap_parse_stmt(ap);

        if (st == NULL || !an_list_push(blk, st)) {
            an_free(st);
            an_free(blk);
            ap->pr->error = true;
            return NULL;
        }
        ap_skip_sep(ap);
    }
    if (ap->lx.cur.kind != AT_RBRACE) {
        an_free(blk);
        ap->pr->error = true;
        return NULL;
    }
    awk_lex_next(&ap->lx);
    return blk;
}

struct awk_lex_mark {
    const char *p;
    enum awk_tok_kind kind;
    char *text;
    awk_num_t num;
    bool expect_regex;
    bool error;
};

static struct awk_lex_mark ap_lex_save(const struct awk_lexer *lx)
{
    struct awk_lex_mark m;

    m.p = lx->p;
    m.kind = lx->cur.kind;
    m.text = lx->cur.text != NULL ? strdup(lx->cur.text) : NULL;
    m.num = lx->cur.num;
    m.expect_regex = lx->expect_regex;
    m.error = lx->error;
    return m;
}

static void ap_lex_restore(struct awk_lexer *lx, struct awk_lex_mark *m)
{
    free(lx->cur.text);
    lx->p = m->p;
    lx->cur.kind = m->kind;
    lx->cur.text = m->text;
    m->text = NULL;
    lx->cur.num = m->num;
    lx->expect_regex = m->expect_regex;
    lx->error = m->error;
}

static struct awk_node *ap_parse_stmt(struct awk_parser *ap)
{
    enum awk_tok_kind k;

    ap_skip_nl(ap);
    k = ap->lx.cur.kind;
    if (ap->depth >= AWK_MAX_PARSE_DEPTH) { ap->pr->error = true; return NULL; }
    if (k == AT_SEMI) {
        awk_lex_next(&ap->lx);
        return an_new(AN_BLOCK);
    }
    ++ap->depth;

    if (k == AT_LBRACE) {
        struct awk_node *n = ap_parse_block(ap);

        --ap->depth;
        return n;
    }
    if (k == AT_IF) {
        struct awk_node *n = an_new(AN_IF);

        awk_lex_next(&ap->lx);
        if (n == NULL || ap->lx.cur.kind != AT_LPAREN) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        n->a = ap_parse_expr(ap, false);
        if (n->a == NULL || ap->lx.cur.kind != AT_RPAREN) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        ap_skip_nl(ap);
        n->b = ap_parse_stmt(ap);
        if (n->b == NULL) { an_free(n); --ap->depth; return NULL; }
        ap_skip_sep(ap);
        if (ap->lx.cur.kind == AT_ELSE) {
            awk_lex_next(&ap->lx);
            ap_skip_nl(ap);
            n->c = ap_parse_stmt(ap);
            if (n->c == NULL) { an_free(n); --ap->depth; return NULL; }
        }
        --ap->depth;
        return n;
    }
    if (k == AT_WHILE) {
        struct awk_node *n = an_new(AN_WHILE);

        awk_lex_next(&ap->lx);
        if (n == NULL || ap->lx.cur.kind != AT_LPAREN) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        n->a = ap_parse_expr(ap, false);
        if (n->a == NULL || ap->lx.cur.kind != AT_RPAREN) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        ap_skip_nl(ap);
        n->b = ap_parse_stmt(ap);
        if (n->b == NULL) { an_free(n); --ap->depth; return NULL; }
        --ap->depth;
        return n;
    }
    if (k == AT_DO) {
        struct awk_node *n = an_new(AN_DO_WHILE);

        awk_lex_next(&ap->lx);
        ap_skip_nl(ap);
        if (n == NULL) { ap->pr->error = true; --ap->depth; return NULL; }
        n->b = ap_parse_stmt(ap);
        ap_skip_sep(ap);
        if (n->b == NULL || ap->lx.cur.kind != AT_WHILE) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        if (ap->lx.cur.kind != AT_LPAREN) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        n->a = ap_parse_expr(ap, false);
        if (n->a == NULL || ap->lx.cur.kind != AT_RPAREN) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        --ap->depth;
        return n;
    }
    if (k == AT_FOR) {
        struct awk_node *first = NULL;

        awk_lex_next(&ap->lx);
        if (ap->lx.cur.kind != AT_LPAREN) { ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        if (ap->lx.cur.kind != AT_SEMI) {
            first = ap_parse_expr(ap, false);
            if (first == NULL) { --ap->depth; return NULL; }
        }
        if (first != NULL && first->kind == AN_IN && ap->lx.cur.kind == AT_RPAREN && first->list_len == 1U && first->list[0]->kind == AN_VAR) {
            /* for (k in arr) */
            struct awk_node *n = an_new(AN_FOR_IN);

            awk_lex_next(&ap->lx);
            ap_skip_nl(ap);
            if (n == NULL) { an_free(first); ap->pr->error = true; --ap->depth; return NULL; }
            n->name = strdup(first->list[0]->name);
            n->a = an_new(AN_VAR);
            if (n->a != NULL) n->a->name = strdup(first->name);
            an_free(first);
            n->b = ap_parse_stmt(ap);
            if (n->b == NULL || n->name == NULL || n->a == NULL || n->a->name == NULL) {
                an_free(n);
                ap->pr->error = true;
                --ap->depth;
                return NULL;
            }
            --ap->depth;
            return n;
        }
        if (ap->lx.cur.kind != AT_SEMI) { an_free(first); ap->pr->error = true; --ap->depth; return NULL; }
        awk_lex_next(&ap->lx);
        {
            struct awk_node *n = an_new(AN_FOR);

            if (n == NULL) { an_free(first); ap->pr->error = true; --ap->depth; return NULL; }
            n->a = first;
            if (ap->lx.cur.kind != AT_SEMI) {
                n->b = ap_parse_expr(ap, false);
                if (n->b == NULL) { an_free(n); --ap->depth; return NULL; }
            }
            if (ap->lx.cur.kind != AT_SEMI) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
            awk_lex_next(&ap->lx);
            if (ap->lx.cur.kind != AT_RPAREN) {
                n->c = ap_parse_expr(ap, false);
                if (n->c == NULL) { an_free(n); --ap->depth; return NULL; }
            }
            if (ap->lx.cur.kind != AT_RPAREN) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
            awk_lex_next(&ap->lx);
            ap_skip_nl(ap);
            n->d = ap_parse_stmt(ap);
            if (n->d == NULL) { an_free(n); --ap->depth; return NULL; }
            --ap->depth;
            return n;
        }
    }
    if (k == AT_BREAK || k == AT_CONTINUE || k == AT_NEXT) {
        struct awk_node *n = an_new(k == AT_BREAK ? AN_BREAK : (k == AT_CONTINUE ? AN_CONTINUE : AN_NEXT));

        awk_lex_next(&ap->lx);
        --ap->depth;
        return n;
    }
    if (k == AT_EXIT || k == AT_RETURN) {
        struct awk_node *n = an_new(k == AT_EXIT ? AN_EXIT : AN_RETURN);

        awk_lex_next(&ap->lx);
        if (n == NULL) { ap->pr->error = true; --ap->depth; return NULL; }
        if (ap->lx.cur.kind != AT_NL && ap->lx.cur.kind != AT_SEMI && ap->lx.cur.kind != AT_RBRACE && ap->lx.cur.kind != AT_EOF) {
            n->a = ap_parse_expr(ap, false);
            if (n->a == NULL) { an_free(n); --ap->depth; return NULL; }
        }
        --ap->depth;
        return n;
    }
    if (k == AT_DELETE) {
        struct awk_node *n = an_new(AN_DELETE);

        awk_lex_next(&ap->lx);
        if (n == NULL || ap->lx.cur.kind != AT_IDENT) { an_free(n); ap->pr->error = true; --ap->depth; return NULL; }
        n->name = strdup(ap->lx.cur.text);
        awk_lex_next(&ap->lx);
        if (ap->lx.cur.kind == AT_LBRACK) {
            n->a = ap_parse_subscript(ap, n->name);
            if (n->a == NULL) { an_free(n); --ap->depth; return NULL; }
        }
        --ap->depth;
        return n;
    }
    if (k == AT_PRINT || k == AT_PRINTF) {
        struct awk_node *n = an_new(k == AT_PRINT ? AN_PRINT : AN_PRINTF);
        bool parsed_paren_list = false;

        awk_lex_next(&ap->lx);
        if (n == NULL) { ap->pr->error = true; --ap->depth; return NULL; }
        if (ap->lx.cur.kind == AT_LPAREN) {
            struct awk_lex_mark mark = ap_lex_save(&ap->lx);
            bool saved_err = ap->pr->error;
            bool ok = true;

            awk_lex_next(&ap->lx);
            if (ap->lx.cur.kind != AT_RPAREN) {
                for (;;) {
                    struct awk_node *arg = ap_parse_expr(ap, false);

                    if (arg == NULL || !an_list_push(n, arg)) {
                        an_free(arg);
                        ok = false;
                        break;
                    }
                    if (ap->lx.cur.kind == AT_COMMA) {
                        awk_lex_next(&ap->lx);
                        ap_skip_nl(ap);
                        continue;
                    }
                    break;
                }
            }
            if (ok && ap->lx.cur.kind == AT_RPAREN) {
                awk_lex_next(&ap->lx);
                if (
                    ap->lx.cur.kind == AT_NL || ap->lx.cur.kind == AT_SEMI
                    || ap->lx.cur.kind == AT_RBRACE || ap->lx.cur.kind == AT_EOF
                    || ap->lx.cur.kind == AT_GT || ap->lx.cur.kind == AT_APPEND
                    || ap->lx.cur.kind == AT_PIPE
                ) {
                    parsed_paren_list = true;
                }
            }
            if (!parsed_paren_list) {
                for (size_t i = 0; i < n->list_len; ++i) an_free(n->list[i]);
                free(n->list);
                n->list = NULL;
                n->list_len = 0;
                n->list_cap = 0;
                ap->pr->error = saved_err;
                ap_lex_restore(&ap->lx, &mark);
            }
            free(mark.text);
        }
        if (
            !parsed_paren_list
            && ap->lx.cur.kind != AT_NL && ap->lx.cur.kind != AT_SEMI && ap->lx.cur.kind != AT_RBRACE
            && ap->lx.cur.kind != AT_EOF && ap->lx.cur.kind != AT_GT && ap->lx.cur.kind != AT_APPEND
            && ap->lx.cur.kind != AT_PIPE
        ) {
            for (;;) {
                struct awk_node *arg = ap_parse_expr(ap, true);

                if (arg == NULL || !an_list_push(n, arg)) {
                    an_free(arg);
                    an_free(n);
                    ap->pr->error = true;
                    --ap->depth;
                    return NULL;
                }
                if (ap->lx.cur.kind == AT_COMMA) {
                    awk_lex_next(&ap->lx);
                    ap_skip_nl(ap);
                    continue;
                }
                break;
            }
        }
        if (ap->lx.cur.kind == AT_GT || ap->lx.cur.kind == AT_APPEND || ap->lx.cur.kind == AT_PIPE) {
            n->redir_op = (int)ap->lx.cur.kind;
            awk_lex_next(&ap->lx);
            n->redir_expr = ap_parse_expr(ap, false);
            if (n->redir_expr == NULL) { an_free(n); --ap->depth; return NULL; }
        }
        --ap->depth;
        return n;
    }
    {
        struct awk_node *n = an_new(AN_EXPR_STMT);

        if (n == NULL) { ap->pr->error = true; --ap->depth; return NULL; }
        n->a = ap_parse_expr(ap, false);
        if (n->a == NULL) { an_free(n); --ap->depth; return NULL; }
        --ap->depth;
        return n;
    }
}

static __attribute__((noinline)) bool awk_parse_program(struct awk_prog *pr, const char *src)
{
    struct awk_parser ap;

    memset(&ap, 0, sizeof(ap));
    ap.lx.src = src;
    ap.lx.p = src;
    ap.lx.expect_regex = true;
    ap.pr = pr;
    awk_lex_next(&ap.lx);

    for (;;) {
        ap_skip_sep(&ap);
        if (ap.lx.error || pr->error) {
            pr->error = true;
            break;
        }
        if (ap.lx.cur.kind == AT_EOF) {
            break;
        }
        if (ap.lx.cur.kind == AT_FUNC) {
            struct awk_func fn;
            struct awk_func *nf;

            memset(&fn, 0, sizeof(fn));
            awk_lex_next(&ap.lx);
            if (ap.lx.cur.kind != AT_IDENT) { pr->error = true; break; }
            fn.name = strdup(ap.lx.cur.text);
            awk_lex_next(&ap.lx);
            if (ap.lx.cur.kind != AT_LPAREN) { free(fn.name); pr->error = true; break; }
            awk_lex_next(&ap.lx);
            if (ap.lx.cur.kind != AT_RPAREN) {
                for (;;) {
                    char **np;

                    if (ap.lx.cur.kind != AT_IDENT) { pr->error = true; break; }
                    np = (char **)realloc(fn.params, (fn.param_count + 1U) * sizeof(char *));
                    if (np == NULL) { pr->error = true; break; }
                    fn.params = np;
                    fn.params[fn.param_count++] = strdup(ap.lx.cur.text);
                    awk_lex_next(&ap.lx);
                    if (ap.lx.cur.kind == AT_COMMA) {
                        awk_lex_next(&ap.lx);
                        ap_skip_nl(&ap);
                        continue;
                    }
                    break;
                }
            }
            if (pr->error || ap.lx.cur.kind != AT_RPAREN) {
                free(fn.name);
                for (size_t i = 0; i < fn.param_count; ++i) free(fn.params[i]);
                free(fn.params);
                pr->error = true;
                break;
            }
            awk_lex_next(&ap.lx);
            ap_skip_nl(&ap);
            fn.body = ap_parse_block(&ap);
            if (fn.body == NULL) {
                free(fn.name);
                for (size_t i = 0; i < fn.param_count; ++i) free(fn.params[i]);
                free(fn.params);
                pr->error = true;
                break;
            }
            if (pr->func_count == pr->func_cap) {
                size_t ncap = pr->func_cap == 0 ? 4U : pr->func_cap * 2U;

                nf = (struct awk_func *)realloc(pr->funcs, ncap * sizeof(*nf));
                if (nf == NULL) {
                    free(fn.name);
                    for (size_t i = 0; i < fn.param_count; ++i) free(fn.params[i]);
                    free(fn.params);
                    an_free(fn.body);
                    pr->error = true;
                    break;
                }
                pr->funcs = nf;
                pr->func_cap = ncap;
            }
            pr->funcs[pr->func_count++] = fn;
            continue;
        }
        {
            struct awk_rule rl;
            struct awk_rule *nr;

            memset(&rl, 0, sizeof(rl));
            if (ap.lx.cur.kind == AT_BEGIN) {
                rl.kind = AR_BEGIN;
                awk_lex_next(&ap.lx);
                ap_skip_nl(&ap);
                rl.body = ap_parse_block(&ap);
            } else if (ap.lx.cur.kind == AT_END) {
                rl.kind = AR_END;
                awk_lex_next(&ap.lx);
                ap_skip_nl(&ap);
                rl.body = ap_parse_block(&ap);
            } else {
                rl.kind = AR_MAIN;
                if (ap.lx.cur.kind != AT_LBRACE) {
                    rl.pat1 = ap_parse_expr(&ap, false);
                    if (rl.pat1 == NULL) { pr->error = true; break; }
                    if (ap.lx.cur.kind == AT_COMMA) {
                        awk_lex_next(&ap.lx);
                        ap_skip_nl(&ap);
                        rl.pat2 = ap_parse_expr(&ap, false);
                        if (rl.pat2 == NULL) { an_free(rl.pat1); pr->error = true; break; }
                    }
                }
                if (ap.lx.cur.kind == AT_LBRACE) {
                    rl.body = ap_parse_block(&ap);
                } else {
                    /* Default action: { print $0 } */
                    rl.body = an_new(AN_PRINT);
                }
            }
            if (rl.body == NULL || pr->error || ap.lx.error) {
                an_free(rl.pat1);
                an_free(rl.pat2);
                an_free(rl.body);
                pr->error = true;
                break;
            }
            if (pr->rule_count == pr->rule_cap) {
                size_t ncap = pr->rule_cap == 0 ? 8U : pr->rule_cap * 2U;

                nr = (struct awk_rule *)realloc(pr->rules, ncap * sizeof(*nr));
                if (nr == NULL) {
                    an_free(rl.pat1);
                    an_free(rl.pat2);
                    an_free(rl.body);
                    pr->error = true;
                    break;
                }
                pr->rules = nr;
                pr->rule_cap = ncap;
            }
            pr->rules[pr->rule_count++] = rl;
        }
    }
    free(ap.lx.cur.text);
    return !pr->error;
}

/* ---------- Runtime Environment ---------- */

struct awk_arr_ent {
    char *key;
    struct awk_val val;
};

struct awk_var {
    char *name;
    struct awk_val val;
    struct awk_arr_ent *elems;
    size_t elem_count;
    size_t elem_cap;
};

struct awk_stream {
    char *name;
    int kind; /* AT_GT, AT_APPEND, AT_PIPE, AT_LT */
    FILE *fp;
    pid_t child_pid;
};

enum awk_flow {
    AF_NONE = 0,
    AF_BREAK,
    AF_CONTINUE,
    AF_NEXT,
    AF_RETURN,
    AF_EXIT,
};

struct awk_rt {
    struct awk_prog *prog;
    struct awk_var *vars;
    size_t var_count;
    size_t var_cap;
    char *rec;
    char **fields;
    size_t nf;
    size_t nf_cap;
    struct awk_stream *streams;
    size_t stream_count;
    FILE *cur_fp;
    enum awk_flow flow;
    struct awk_val ret_val;
    int exit_code;
    bool exit_requested;
    bool runtime_error;
    int call_depth;
};

static struct awk_var *awk_var_find(struct awk_rt *rt, const char *name, bool create)
{
    for (size_t i = 0; i < rt->var_count; ++i) {
        if (strcmp(rt->vars[i].name, name) == 0) {
            return &rt->vars[i];
        }
    }
    if (!create) return NULL;
    if (rt->var_count == rt->var_cap) {
        size_t ncap = rt->var_cap == 0 ? 16U : rt->var_cap * 2U;
        struct awk_var *nv = (struct awk_var *)realloc(rt->vars, ncap * sizeof(*nv));

        if (nv == NULL) return NULL;
        rt->vars = nv;
        rt->var_cap = ncap;
    }
    {
        char *dup = strdup(name);
        struct awk_var *v;

        if (dup == NULL) return NULL;
        v = &rt->vars[rt->var_count++];
        memset(v, 0, sizeof(*v));
        v->name = dup;
        return v;
    }
}

static struct awk_val awk_get_var(struct awk_rt *rt, const char *name)
{
    struct awk_var *v = awk_var_find(rt, name, false);

    return v != NULL ? av_copy(&v->val) : av_undef();
}

static char *awk_get_var_str(struct awk_rt *rt, const char *name, const char *def)
{
    struct awk_var *v = awk_var_find(rt, name, false);

    if (v == NULL || v->val.kind == AV_UNDEF) {
        return strdup(def);
    }
    return av_to_str_alloc(&v->val);
}

static void awk_set_var(struct awk_rt *rt, const char *name, struct awk_val val)
{
    struct awk_var *v = awk_var_find(rt, name, true);

    if (v == NULL) {
        av_free(&val);
        return;
    }
    av_free(&v->val);
    v->val = val;
}

static struct awk_val *awk_arr_slot(struct awk_var *arr, const char *key, bool create)
{
    for (size_t i = 0; i < arr->elem_count; ++i) {
        if (strcmp(arr->elems[i].key, key) == 0) {
            return &arr->elems[i].val;
        }
    }
    if (!create) return NULL;
    if (arr->elem_count == arr->elem_cap) {
        size_t ncap = arr->elem_cap == 0 ? 8U : arr->elem_cap * 2U;
        struct awk_arr_ent *ne = (struct awk_arr_ent *)realloc(arr->elems, ncap * sizeof(*ne));

        if (ne == NULL) return NULL;
        arr->elems = ne;
        arr->elem_cap = ncap;
    }
    {
        char *kdup = strdup(key);

        if (kdup == NULL) return NULL;
        arr->elems[arr->elem_count].key = kdup;
        arr->elems[arr->elem_count].val = av_undef();
        return &arr->elems[arr->elem_count++].val;
    }
}

static void awk_arr_delete_key(struct awk_var *arr, const char *key)
{
    if (arr == NULL) return;
    for (size_t i = 0; i < arr->elem_count; ++i) {
        if (strcmp(arr->elems[i].key, key) == 0) {
            free(arr->elems[i].key);
            av_free(&arr->elems[i].val);
            for (size_t j = i + 1U; j < arr->elem_count; ++j) {
                arr->elems[j - 1U] = arr->elems[j];
            }
            --arr->elem_count;
            return;
        }
    }
}

static void awk_arr_clear(struct awk_var *arr)
{
    if (arr == NULL) return;
    for (size_t i = 0; i < arr->elem_count; ++i) {
        free(arr->elems[i].key);
        av_free(&arr->elems[i].val);
    }
    free(arr->elems);
    arr->elems = NULL;
    arr->elem_count = 0;
    arr->elem_cap = 0;
}

static void awk_close_all_streams(struct awk_rt *rt)
{
    for (size_t i = 0; i < rt->stream_count; ++i) {
        if (rt->streams[i].fp != NULL) {
            (void)fclose(rt->streams[i].fp);
        }
        if (rt->streams[i].child_pid > 0) {
            int st = 0;

            while (waitpid(rt->streams[i].child_pid, &st, 0) < 0 && errno == EINTR) {}
        }
        free(rt->streams[i].name);
    }
    free(rt->streams);
    rt->streams = NULL;
    rt->stream_count = 0;
}

static FILE *awk_open_stream(struct awk_rt *rt, const char *name, int kind)
{
    for (size_t i = 0; i < rt->stream_count; ++i) {
        if (rt->streams[i].kind == kind && strcmp(rt->streams[i].name, name) == 0) {
            return rt->streams[i].fp;
        }
    }
    {
        FILE *fp = NULL;
        pid_t cpid = -1;

        if (kind == AT_PIPE) {
            int pfd[2];

            if (pipe(pfd) != 0) return NULL;
            (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
            (void)fflush(stdout);
            (void)fflush(stderr);
            for (size_t i = 0; i < rt->stream_count; ++i) {
                if (rt->streams[i].fp != NULL) (void)fflush(rt->streams[i].fp);
            }
            cpid = fork();
            if (cpid < 0) {
                (void)close(pfd[0]);
                (void)close(pfd[1]);
                return NULL;
            }
            if (cpid == 0) {
                (void)close(pfd[1]);
                for (size_t i = 0; i < rt->stream_count; ++i) {
                    if (rt->streams[i].fp != NULL) {
                        int sfd = fileno(rt->streams[i].fp);

                        if (sfd > STDERR_FILENO) (void)close(sfd);
                    }
                }
                if (pfd[0] != STDIN_FILENO) {
                    (void)dup2(pfd[0], STDIN_FILENO);
                    (void)close(pfd[0]);
                }
                (void)execl("/bin/sh", "sh", "-c", name, (char *)NULL);
                _exit(127);
            }
            (void)close(pfd[0]);
            fp = fdopen(pfd[1], "w");
            if (fp == NULL) {
                int st = 0;

                (void)close(pfd[1]);
                while (waitpid(cpid, &st, 0) < 0 && errno == EINTR) {}
                return NULL;
            }
        } else {
            const char *mode = kind == AT_LT ? "r" : (kind == AT_APPEND ? "a" : "w");

            fp = fopen(name, mode);
            if (fp == NULL) return NULL;
            (void)fcntl(fileno(fp), F_SETFD, FD_CLOEXEC);
        }
        {
            char *ndup = strdup(name);
            struct awk_stream *ns = ndup != NULL
                ? (struct awk_stream *)realloc(rt->streams, (rt->stream_count + 1U) * sizeof(*ns))
                : NULL;

            if (ndup == NULL || ns == NULL) {
                free(ndup);
                (void)fclose(fp);
                if (cpid > 0) {
                    int st = 0;

                    while (waitpid(cpid, &st, 0) < 0 && errno == EINTR) {}
                }
                return NULL;
            }
            rt->streams = ns;
            rt->streams[rt->stream_count].name = ndup;
            rt->streams[rt->stream_count].kind = kind;
            rt->streams[rt->stream_count].fp = fp;
            rt->streams[rt->stream_count].child_pid = cpid;
            ++rt->stream_count;
            return fp;
        }
    }
}

static int awk_close_stream_by_name(struct awk_rt *rt, const char *name)
{
    for (size_t i = 0; i < rt->stream_count; ++i) {
        if (strcmp(rt->streams[i].name, name) == 0) {
            int rc = 0;

            if (rt->streams[i].fp != NULL) {
                if (fclose(rt->streams[i].fp) != 0) rc = -1;
            }
            if (rt->streams[i].child_pid > 0) {
                int st = 0;

                while (waitpid(rt->streams[i].child_pid, &st, 0) < 0 && errno == EINTR) {}
                if (WIFEXITED(st)) rc = WEXITSTATUS(st);
            }
            free(rt->streams[i].name);
            for (size_t j = i + 1U; j < rt->stream_count; ++j) {
                rt->streams[j - 1U] = rt->streams[j];
            }
            --rt->stream_count;
            return rc;
        }
    }
    return -1;
}

static size_t awk_split_into_vec(const char *s, const char *fs, char ***vec_out, size_t *cap_out)
{
    size_t count = 0;
    const char *p = s != NULL ? s : "";

    if (fs == NULL || (fs[0] == ' ' && fs[1] == '\0')) {
        while (*p != '\0') {
            const char *start;

            while (*p == ' ' || *p == '\t' || *p == '\n') ++p;
            if (*p == '\0') break;
            start = p;
            while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n') ++p;
            if (count == *cap_out) {
                size_t ncap = *cap_out == 0 ? 16U : *cap_out * 2U;
                char **nv = (char **)realloc(*vec_out, ncap * sizeof(*nv));

                if (nv == NULL) break;
                *vec_out = nv;
                *cap_out = ncap;
            }
            (*vec_out)[count++] = strndup(start, (size_t)(p - start));
        }
        return count;
    }
    if (p[0] == '\0') {
        return 0;
    }
    if (fs[0] != '\0' && fs[1] == '\0') {
        char sep = fs[0];

        for (;;) {
            const char *hit = strchr(p, sep);
            size_t len = hit != NULL ? (size_t)(hit - p) : strlen(p);

            if (count == *cap_out) {
                size_t ncap = *cap_out == 0 ? 16U : *cap_out * 2U;
                char **nv = (char **)realloc(*vec_out, ncap * sizeof(*nv));

                if (nv == NULL) break;
                *vec_out = nv;
                *cap_out = ncap;
            }
            (*vec_out)[count++] = strndup(p, len);
            if (hit == NULL) break;
            p = hit + 1;
        }
        return count;
    }
    {
        regex_t re;
        regmatch_t pm;

        if (regcomp(&re, fs, REG_EXTENDED) != 0) {
            return 0;
        }
        for (;;) {
            if (regexec(&re, p, 1, &pm, 0) != 0) {
                if (count == *cap_out) {
                    size_t ncap = *cap_out == 0 ? 16U : *cap_out * 2U;
                    char **nv = (char **)realloc(*vec_out, ncap * sizeof(*nv));

                    if (nv == NULL) break;
                    *vec_out = nv;
                    *cap_out = ncap;
                }
                (*vec_out)[count++] = strdup(p);
                break;
            }
            if (count == *cap_out) {
                size_t ncap = *cap_out == 0 ? 16U : *cap_out * 2U;
                char **nv = (char **)realloc(*vec_out, ncap * sizeof(*nv));

                if (nv == NULL) break;
                *vec_out = nv;
                *cap_out = ncap;
            }
            if (pm.rm_eo == 0) {
                if (*p == '\0') break;
                (*vec_out)[count++] = strndup(p, 1U);
                ++p;
                if (*p == '\0') break;
            } else {
                (*vec_out)[count++] = strndup(p, (size_t)pm.rm_so);
                p += pm.rm_eo;
            }
        }
        regfree(&re);
        return count;
    }
}

static void awk_set_record(struct awk_rt *rt, const char *line)
{
    char *fs;

    free(rt->rec);
    rt->rec = strdup(line != NULL ? line : "");
    for (size_t i = 0; i < rt->nf; ++i) {
        free(rt->fields[i]);
    }
    fs = awk_get_var_str(rt, "FS", " ");
    rt->nf = awk_split_into_vec(rt->rec, fs, &rt->fields, &rt->nf_cap);
    free(fs);
    awk_set_var(rt, "NF", av_num(awk_num_from_i64((int64_t)rt->nf)));
}

static void awk_rebuild_record(struct awk_rt *rt)
{
    struct xu_buf b;
    char *ofs = awk_get_var_str(rt, "OFS", " ");

    xu_buf_init(&b);
    for (size_t i = 0; i < rt->nf; ++i) {
        if (i > 0) (void)xu_buf_append_str(&b, ofs != NULL ? ofs : " ");
        (void)xu_buf_append_str(&b, rt->fields[i] != NULL ? rt->fields[i] : "");
    }
    free(ofs);
    free(rt->rec);
    rt->rec = b.data != NULL ? b.data : strdup("");
}

static void awk_set_field(struct awk_rt *rt, int64_t idx, const char *val)
{
    if (idx <= 0) {
        awk_set_record(rt, val);
        return;
    }
    if ((size_t)idx > rt->nf) {
        size_t need = (size_t)idx;

        if (need > 4096U) return;
        if (need > rt->nf_cap) {
            char **nf = (char **)realloc(rt->fields, need * sizeof(*nf));

            if (nf == NULL) return;
            rt->fields = nf;
            rt->nf_cap = need;
        }
        for (size_t i = rt->nf; i < need; ++i) {
            rt->fields[i] = strdup("");
        }
        rt->nf = need;
        awk_set_var(rt, "NF", av_num(awk_num_from_i64((int64_t)rt->nf)));
    }
    free(rt->fields[idx - 1]);
    rt->fields[idx - 1] = strdup(val != NULL ? val : "");
    awk_rebuild_record(rt);
}

static bool awk_read_record(struct awk_rt *rt, FILE *fp, struct xu_buf *out)
{
    char *rs = awk_get_var_str(rt, "RS", "\n");
    bool ok = false;

    xu_buf_clear(out);
    if (rs == NULL || (rs[0] == '\n' && rs[1] == '\0')) {
        ok = xu_read_line(fp, out, NULL);
    } else if (rs[0] == '\0') {
        /* Paragraph mode: records separated by blank lines */
        struct xu_buf line;
        bool had_nl = false;
        bool started = false;

        xu_buf_init(&line);
        while (xu_read_line(fp, &line, &had_nl)) {
            if (line.len == 0) {
                if (started) break;
                continue;
            }
            if (started) (void)xu_buf_push(out, '\n');
            (void)xu_buf_append(out, line.data, line.len);
            started = true;
        }
        xu_buf_free(&line);
        ok = started;
    } else {
        int sep = (unsigned char)rs[0];
        int ch = fgetc(fp);

        if (ch != EOF) {
            ok = true;
            while (ch != EOF && ch != sep) {
                (void)xu_buf_push(out, (char)ch);
                ch = fgetc(fp);
            }
            if (xu_buf_reserve(out, 0U)) {
                out->data[out->len] = '\0';
            }
        }
    }
    free(rs);
    return ok;
}

static struct awk_val awk_eval(struct awk_rt *rt, const struct awk_node *n);
static void awk_exec(struct awk_rt *rt, const struct awk_node *n);

static char *awk_join_subscripts(struct awk_rt *rt, struct awk_node *const *list, size_t len)
{
    struct xu_buf b;
    char *subsep = awk_get_var_str(rt, "SUBSEP", "\034");

    xu_buf_init(&b);
    for (size_t i = 0; i < len; ++i) {
        struct awk_val v = awk_eval(rt, list[i]);
        char *s = av_to_str_alloc(&v);

        if (i > 0) (void)xu_buf_append_str(&b, subsep != NULL ? subsep : "\034");
        (void)xu_buf_append_str(&b, s != NULL ? s : "");
        free(s);
        av_free(&v);
    }
    free(subsep);
    return b.data != NULL ? b.data : strdup("");
}

static bool awk_regex_match(const char *str, const char *pat, int64_t *rstart, int64_t *rlen)
{
    regex_t re;
    regmatch_t pm;
    bool ok;

    if (regcomp(&re, pat != NULL ? pat : "", REG_EXTENDED) != 0) {
        return false;
    }
    ok = (regexec(&re, str != NULL ? str : "", 1, &pm, 0) == 0);
    if (rstart != NULL && rlen != NULL) {
        if (ok) {
            *rstart = (int64_t)pm.rm_so + 1;
            *rlen = (int64_t)(pm.rm_eo - pm.rm_so);
        } else {
            *rstart = 0;
            *rlen = -1;
        }
    }
    regfree(&re);
    return ok;
}

static int64_t awk_do_sub_str(const char *ere, const char *repl, const char *src, bool global, char **out_str)
{
    regex_t re;
    regmatch_t pm;
    struct xu_buf out;
    const char *p = src != NULL ? src : "";
    int64_t count = 0;
    bool prev_nonzero = false;

    *out_str = NULL;
    if (regcomp(&re, ere != NULL ? ere : "", REG_EXTENDED) != 0) {
        return 0;
    }
    xu_buf_init(&out);
    for (;;) {
        if (regexec(&re, p, 1, &pm, p == src ? 0 : REG_NOTBOL) != 0) {
            (void)xu_buf_append_str(&out, p);
            break;
        }
        if (pm.rm_so == 0 && pm.rm_eo == 0 && prev_nonzero) {
            if (*p == '\0') break;
            (void)xu_buf_push(&out, *p++);
            prev_nonzero = false;
            continue;
        }
        ++count;
        (void)xu_buf_append(&out, p, (size_t)pm.rm_so);
        for (const char *r = repl != NULL ? repl : ""; *r != '\0'; ++r) {
            if (*r == '&') {
                (void)xu_buf_append(&out, p + pm.rm_so, (size_t)(pm.rm_eo - pm.rm_so));
            } else if (*r == '\\' && (r[1] == '&' || r[1] == '\\')) {
                (void)xu_buf_push(&out, r[1]);
                ++r;
            } else {
                (void)xu_buf_push(&out, *r);
            }
        }
        if (pm.rm_eo == 0) {
            if (*p == '\0') break;
            (void)xu_buf_push(&out, *p++);
            prev_nonzero = false;
        } else {
            p += pm.rm_eo;
            prev_nonzero = true;
        }
        if (!global || (*p == '\0' && prev_nonzero)) {
            (void)xu_buf_append_str(&out, p);
            break;
        }
    }
    regfree(&re);
    *out_str = out.data != NULL ? out.data : strdup("");
    return count;
}

static char *awk_format_printf(struct awk_rt *rt, struct awk_node *const *args, size_t argc)
{
    struct xu_buf out;
    struct awk_val fv;
    char *fmt;
    const char *p;
    size_t ai = 1U;

    xu_buf_init(&out);
    if (argc == 0) return strdup("");
    fv = awk_eval(rt, args[0]);
    fmt = av_to_str_alloc(&fv);
    av_free(&fv);
    p = fmt != NULL ? fmt : "";

    while (*p != '\0') {
        if (*p != '%') {
            (void)xu_buf_push(&out, *p++);
            continue;
        }
        ++p;
        if (*p == '%') {
            (void)xu_buf_push(&out, '%');
            ++p;
            continue;
        }
        {
            bool left = false;
            bool zero = false;
            bool plus = false;
            bool space = false;
            int width = 0;
            int prec = -1;
            char spec;
            struct awk_val av = av_undef();
            char tmp[64];
            char *sval = NULL;
            const char *content = tmp;
            size_t clen;

            while (*p == '-' || *p == '0' || *p == '+' || *p == ' ' || *p == '#') {
                if (*p == '-') left = true;
                else if (*p == '0') zero = true;
                else if (*p == '+') plus = true;
                else if (*p == ' ') space = true;
                ++p;
            }
            if (*p == '*') {
                if (ai < argc) {
                    struct awk_val wv = awk_eval(rt, args[ai++]);
                    int64_t wi = awk_num_to_i64(av_to_num(&wv));

                    av_free(&wv);
                    if (wi < 0) {
                        left = true;
                        width = wi < -10000 ? 10000 : (int)(-wi);
                    } else {
                        width = wi > 10000 ? 10000 : (int)wi;
                    }
                }
                ++p;
            } else {
                while (isdigit((unsigned char)*p)) {
                    if (width < 10000) width = width * 10 + (*p - '0');
                    ++p;
                }
            }
            if (*p == '.') {
                ++p;
                prec = 0;
                if (*p == '*') {
                    if (ai < argc) {
                        struct awk_val pv = awk_eval(rt, args[ai++]);
                        int64_t pi = awk_num_to_i64(av_to_num(&pv));

                        av_free(&pv);
                        prec = pi < 0 ? -1 : (pi > 10000 ? 10000 : (int)pi);
                    }
                    ++p;
                } else {
                    while (isdigit((unsigned char)*p)) {
                        if (prec < 10000) prec = prec * 10 + (*p - '0');
                        ++p;
                    }
                }
            }
            if (*p == '\0') break;
            spec = *p++;
            if (ai < argc) {
                av = awk_eval(rt, args[ai++]);
            }
            if (spec == 'd' || spec == 'i') {
                int64_t iv = awk_num_to_i64(av_to_num(&av));

                (void)snprintf(
                    tmp, sizeof(tmp), "%s%" PRId64,
                    iv >= 0 ? (plus ? "+" : (space ? " " : "")) : "",
                    iv
                );
            } else if (spec == 'u' || spec == 'o' || spec == 'x' || spec == 'X') {
                uint64_t uv = (uint64_t)awk_num_to_i64(av_to_num(&av));

                if (spec == 'u') (void)snprintf(tmp, sizeof(tmp), "%" PRIu64, uv);
                else if (spec == 'o') (void)snprintf(tmp, sizeof(tmp), "%" PRIo64, uv);
                else if (spec == 'x') (void)snprintf(tmp, sizeof(tmp), "%" PRIx64, uv);
                else (void)snprintf(tmp, sizeof(tmp), "%" PRIX64, uv);
            } else if (spec == 'f' || spec == 'g' || spec == 'G' || spec == 'e' || spec == 'E') {
                awk_num_t nv = av_to_num(&av);
                char num_only[64];

                awk_num_format(nv, num_only, sizeof(num_only), spec == 'f' ? (prec >= 0 ? prec : 6) : -1);
                (void)snprintf(
                    tmp, sizeof(tmp), "%s%s",
                    nv >= 0 ? (plus ? "+" : (space ? " " : "")) : "",
                    num_only
                );
            } else if (spec == 'c') {
                if (av.kind == AV_STR && av.str != NULL && av.str[0] != '\0') {
                    tmp[0] = av.str[0];
                } else {
                    tmp[0] = (char)awk_num_to_i64(av_to_num(&av));
                }
                tmp[1] = '\0';
            } else {
                sval = av_to_str_alloc(&av);
                content = sval != NULL ? sval : "";
                if (prec >= 0 && (size_t)prec < strlen(content)) {
                    sval[prec] = '\0';
                }
            }
            clen = (spec == 'c') ? 1U : strlen(content);
            if (!left && width > (int)clen) {
                char pad = (zero && spec != 's' && spec != 'c') ? '0' : ' ';
                size_t sign_len = 0;

                if (pad == '0' && clen > 0 && (content[0] == '-' || content[0] == '+' || content[0] == ' ')) {
                    sign_len = 1U;
                    (void)xu_buf_push(&out, content[0]);
                }
                for (int k = 0; k < width - (int)clen; ++k) (void)xu_buf_push(&out, pad);
                (void)xu_buf_append(&out, content + sign_len, clen - sign_len);
            } else {
                (void)xu_buf_append(&out, content, clen);
            }
            if (left && width > (int)clen) {
                for (int k = 0; k < width - (int)clen; ++k) (void)xu_buf_push(&out, ' ');
            }
            free(sval);
            av_free(&av);
        }
    }
    free(fmt);
    return out.data != NULL ? out.data : strdup("");
}

struct awk_lval_ref {
    enum { ALV_NONE = 0, ALV_VAR, ALV_ARRAY, ALV_FIELD } kind;
    const char *name;
    char *key;
    int64_t field_idx;
};

static void awk_resolve_lval(struct awk_rt *rt, const struct awk_node *lhs, struct awk_lval_ref *ref)
{
    memset(ref, 0, sizeof(*ref));
    if (lhs == NULL) return;
    if (lhs->kind == AN_VAR) {
        ref->kind = ALV_VAR;
        ref->name = lhs->name;
    } else if (lhs->kind == AN_ARRAY_REF) {
        ref->kind = ALV_ARRAY;
        ref->name = lhs->name;
        ref->key = awk_join_subscripts(rt, lhs->list, lhs->list_len);
    } else if (lhs->kind == AN_FIELD) {
        struct awk_val iv = awk_eval(rt, lhs->a);

        ref->kind = ALV_FIELD;
        ref->field_idx = awk_num_to_i64(av_to_num(&iv));
        av_free(&iv);
    }
}

static struct awk_val awk_read_lval(struct awk_rt *rt, const struct awk_lval_ref *ref)
{
    if (ref->kind == ALV_VAR) {
        return awk_get_var(rt, ref->name);
    }
    if (ref->kind == ALV_ARRAY) {
        struct awk_var *arr = awk_var_find(rt, ref->name, true);
        struct awk_val *slot = (arr != NULL && ref->key != NULL) ? awk_arr_slot(arr, ref->key, true) : NULL;

        return slot != NULL ? av_copy(slot) : av_undef();
    }
    if (ref->kind == ALV_FIELD) {
        if (ref->field_idx <= 0) {
            return av_numstr(rt->rec != NULL ? rt->rec : "");
        }
        if ((size_t)ref->field_idx <= rt->nf && rt->fields[ref->field_idx - 1] != NULL) {
            return av_numstr(rt->fields[ref->field_idx - 1]);
        }
        return av_str("");
    }
    return av_undef();
}

static void awk_write_lval(struct awk_rt *rt, const struct awk_lval_ref *ref, struct awk_val val)
{
    if (ref->kind == ALV_VAR) {
        awk_set_var(rt, ref->name, val);
    } else if (ref->kind == ALV_ARRAY) {
        struct awk_var *arr = awk_var_find(rt, ref->name, true);
        struct awk_val *slot = (arr != NULL && ref->key != NULL) ? awk_arr_slot(arr, ref->key, true) : NULL;

        if (slot != NULL) {
            av_free(slot);
            *slot = val;
        } else {
            av_free(&val);
        }
    } else if (ref->kind == ALV_FIELD) {
        char *s = av_to_str_alloc(&val);

        awk_set_field(rt, ref->field_idx, s != NULL ? s : "");
        free(s);
        av_free(&val);
    } else {
        av_free(&val);
    }
}

static void awk_free_lval(struct awk_lval_ref *ref)
{
    free(ref->key);
    ref->key = NULL;
}

static void awk_assign_lvalue(struct awk_rt *rt, const struct awk_node *lhs, struct awk_val val)
{
    struct awk_lval_ref ref;

    awk_resolve_lval(rt, lhs, &ref);
    awk_write_lval(rt, &ref, val);
    awk_free_lval(&ref);
}

static struct awk_val awk_eval_call(struct awk_rt *rt, const struct awk_node *n)
{
    const char *fn = n->name;
    size_t ac = n->list_len;

    if (strcmp(fn, "length") == 0) {
        if (ac == 0) {
            return av_num(awk_num_from_i64((int64_t)strlen(rt->rec != NULL ? rt->rec : "")));
        }
        if (n->list[0]->kind == AN_VAR) {
            struct awk_var *v = awk_var_find(rt, n->list[0]->name, false);

            if (v != NULL && v->elem_count > 0 && v->val.kind == AV_UNDEF) {
                return av_num(awk_num_from_i64((int64_t)v->elem_count));
            }
        }
        {
            struct awk_val a = awk_eval(rt, n->list[0]);
            char *s = av_to_str_alloc(&a);
            size_t len = s != NULL ? strlen(s) : 0U;

            free(s);
            av_free(&a);
            return av_num(awk_num_from_i64((int64_t)len));
        }
    }
    if (strcmp(fn, "substr") == 0 && ac >= 2U) {
        struct awk_val sv = awk_eval(rt, n->list[0]);
        struct awk_val mv = awk_eval(rt, n->list[1]);
        char *s = av_to_str_alloc(&sv);
        size_t slen = s != NULL ? strlen(s) : 0U;
        int64_t m = awk_num_to_i64(av_to_num(&mv));
        size_t start;
        size_t count;
        struct awk_val res;

        av_free(&sv);
        av_free(&mv);
        if (m < 1) m = 1;
        start = (size_t)(m - 1);
        if (start >= slen) {
            free(s);
            return av_str("");
        }
        count = slen - start;
        if (ac >= 3U) {
            struct awk_val lv = awk_eval(rt, n->list[2]);
            int64_t l = awk_num_to_i64(av_to_num(&lv));

            av_free(&lv);
            if (l <= 0) {
                free(s);
                return av_str("");
            }
            if ((size_t)l < count) count = (size_t)l;
        }
        {
            char *sub = strndup(s + start, count);

            res = av_str(sub != NULL ? sub : "");
            free(sub);
        }
        free(s);
        return res;
    }
    if (strcmp(fn, "index") == 0 && ac >= 2U) {
        struct awk_val sv = awk_eval(rt, n->list[0]);
        struct awk_val tv = awk_eval(rt, n->list[1]);
        char *s = av_to_str_alloc(&sv);
        char *t = av_to_str_alloc(&tv);
        const char *hit = (s != NULL && t != NULL) ? strstr(s, t) : NULL;
        int64_t pos = hit != NULL ? (int64_t)(hit - s) + 1 : 0;

        free(s);
        free(t);
        av_free(&sv);
        av_free(&tv);
        return av_num(awk_num_from_i64(pos));
    }
    if ((strcmp(fn, "tolower") == 0 || strcmp(fn, "toupper") == 0) && ac >= 1U) {
        bool up = (fn[2] == 'u');
        struct awk_val sv = awk_eval(rt, n->list[0]);
        char *s = av_to_str_alloc(&sv);
        struct awk_val res;

        av_free(&sv);
        if (s != NULL) {
            for (char *p = s; *p != '\0'; ++p) {
                *p = (char)(up ? toupper((unsigned char)*p) : tolower((unsigned char)*p));
            }
        }
        res = av_str(s != NULL ? s : "");
        free(s);
        return res;
    }
    if (strcmp(fn, "int") == 0 && ac >= 1U) {
        struct awk_val v = awk_eval(rt, n->list[0]);
        awk_num_t iv = awk_num_from_i64(awk_num_to_i64(av_to_num(&v)));

        av_free(&v);
        return av_num(iv);
    }
    if (strcmp(fn, "sprintf") == 0) {
        char *formatted = awk_format_printf(rt, n->list, ac);
        struct awk_val res = av_str(formatted != NULL ? formatted : "");

        free(formatted);
        return res;
    }
    if (strcmp(fn, "split") == 0 && ac >= 2U && n->list[1]->kind == AN_VAR) {
        struct awk_val sv = awk_eval(rt, n->list[0]);
        char *s = av_to_str_alloc(&sv);
        char *fs;
        char **vec = NULL;
        size_t cap = 0;
        size_t cnt;
        struct awk_var *arr;

        av_free(&sv);
        if (ac >= 3U) {
            struct awk_val fsv = awk_eval(rt, n->list[2]);

            fs = av_to_str_alloc(&fsv);
            av_free(&fsv);
        } else {
            fs = awk_get_var_str(rt, "FS", " ");
        }
        /* Resolve array variable AFTER evaluating all arguments so rt->vars cannot reallocate under arr. */
        arr = awk_var_find(rt, n->list[1]->name, true);
        if (arr != NULL) awk_arr_clear(arr);
        cnt = awk_split_into_vec(s, fs, &vec, &cap);
        for (size_t i = 0; i < cnt; ++i) {
            char kbuf[32];
            struct awk_val *slot;

            (void)snprintf(kbuf, sizeof(kbuf), "%zu", i + 1U);
            slot = arr != NULL ? awk_arr_slot(arr, kbuf, true) : NULL;
            if (slot != NULL) {
                av_free(slot);
                *slot = av_numstr(vec[i]);
            }
            free(vec[i]);
        }
        free(vec);
        free(fs);
        free(s);
        return av_num(awk_num_from_i64((int64_t)cnt));
    }
    if ((strcmp(fn, "sub") == 0 || strcmp(fn, "gsub") == 0) && ac >= 2U) {
        bool global = (fn[0] == 'g');
        struct awk_val rev = n->list[0]->kind == AN_REGEX ? av_str(n->list[0]->name) : awk_eval(rt, n->list[0]);
        struct awk_val repv = awk_eval(rt, n->list[1]);
        char *ere = av_to_str_alloc(&rev);
        char *repl = av_to_str_alloc(&repv);
        char *orig = NULL;
        char *updated = NULL;
        struct awk_lval_ref target_ref;
        int64_t cnt;

        memset(&target_ref, 0, sizeof(target_ref));
        av_free(&rev);
        av_free(&repv);
        if (ac >= 3U) {
            struct awk_val tv;

            awk_resolve_lval(rt, n->list[2], &target_ref);
            tv = awk_read_lval(rt, &target_ref);
            orig = av_to_str_alloc(&tv);
            av_free(&tv);
        } else {
            orig = strdup(rt->rec != NULL ? rt->rec : "");
        }
        cnt = awk_do_sub_str(ere, repl, orig, global, &updated);
        if (cnt > 0 && updated != NULL) {
            if (ac >= 3U) {
                awk_write_lval(rt, &target_ref, av_str(updated));
            } else {
                awk_set_record(rt, updated);
            }
        }
        awk_free_lval(&target_ref);
        free(ere);
        free(repl);
        free(orig);
        free(updated);
        return av_num(awk_num_from_i64(cnt));
    }
    if (strcmp(fn, "match") == 0 && ac >= 2U) {
        struct awk_val sv = awk_eval(rt, n->list[0]);
        struct awk_val rev = n->list[1]->kind == AN_REGEX ? av_str(n->list[1]->name) : awk_eval(rt, n->list[1]);
        char *s = av_to_str_alloc(&sv);
        char *pat = av_to_str_alloc(&rev);
        int64_t rstart = 0;
        int64_t rlen = -1;

        (void)awk_regex_match(s, pat, &rstart, &rlen);
        awk_set_var(rt, "RSTART", av_num(awk_num_from_i64(rstart)));
        awk_set_var(rt, "RLENGTH", av_num(awk_num_from_i64(rlen)));
        free(s);
        free(pat);
        av_free(&sv);
        av_free(&rev);
        return av_num(awk_num_from_i64(rstart));
    }
    if (strcmp(fn, "system") == 0 && ac >= 1U) {
        struct awk_val cv = awk_eval(rt, n->list[0]);
        char *cmd = av_to_str_alloc(&cv);
        char *sargv[4];
        int st = 0;
        int eerr = 0;
        int rc = 127;

        av_free(&cv);
        sargv[0] = "/bin/sh";
        sargv[1] = "-c";
        sargv[2] = cmd != NULL ? cmd : "";
        sargv[3] = NULL;
        if (xu_spawn_and_wait(sargv, &st, &eerr) == 0 && eerr == 0) {
            rc = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
        }
        free(cmd);
        return av_num(awk_num_from_i64(rc));
    }
    if (strcmp(fn, "close") == 0 && ac >= 1U) {
        struct awk_val nv = awk_eval(rt, n->list[0]);
        char *name = av_to_str_alloc(&nv);
        int rc = awk_close_stream_by_name(rt, name != NULL ? name : "");

        free(name);
        av_free(&nv);
        return av_num(awk_num_from_i64(rc));
    }
    /* User-defined function */
    for (size_t i = 0; i < rt->prog->func_count; ++i) {
        const struct awk_func *uf = &rt->prog->funcs[i];

        if (strcmp(uf->name, fn) == 0) {
            struct awk_arr_tmp {
                struct awk_arr_ent *elems;
                size_t count;
                size_t cap;
            };
            struct awk_val *arg_vals = NULL;
            struct awk_var *saved = NULL;
            const char **caller_arr = NULL;
            struct awk_arr_tmp *tmp_arr = NULL;
            bool *aliased = NULL;
            struct awk_val ret = av_undef();

            if (rt->call_depth >= AWK_MAX_CALL_DEPTH) {
                (void)fprintf(stderr, "awk: function recursion limit exceeded\n");
                rt->runtime_error = true;
                return av_undef();
            }
            if (uf->param_count > 0) {
                arg_vals = (struct awk_val *)calloc(uf->param_count, sizeof(*arg_vals));
                saved = (struct awk_var *)calloc(uf->param_count, sizeof(*saved));
                caller_arr = (const char **)calloc(uf->param_count, sizeof(*caller_arr));
                tmp_arr = (struct awk_arr_tmp *)calloc(uf->param_count, sizeof(*tmp_arr));
                aliased = (bool *)calloc(uf->param_count, sizeof(*aliased));
                if (
                    arg_vals == NULL || saved == NULL || caller_arr == NULL
                    || tmp_arr == NULL || aliased == NULL
                ) {
                    free(arg_vals);
                    free(saved);
                    free(caller_arr);
                    free(tmp_arr);
                    free(aliased);
                    return av_undef();
                }
                for (size_t p = 0; p < uf->param_count; ++p) {
                    if (p < ac && n->list[p]->kind == AN_VAR) {
                        caller_arr[p] = n->list[p]->name;
                    }
                    arg_vals[p] = p < ac ? awk_eval(rt, n->list[p]) : av_undef();
                }
                /* Enter Phase 1: detach all non-duplicate caller arrays before touching any formal. */
                for (size_t p = 0; p < uf->param_count; ++p) {
                    bool dup_caller = false;
                    struct awk_var *cv;

                    if (caller_arr[p] == NULL) continue;
                    for (size_t q = 0; q < p; ++q) {
                        if (caller_arr[q] != NULL && strcmp(caller_arr[q], caller_arr[p]) == 0) {
                            dup_caller = true;
                            break;
                        }
                    }
                    if (dup_caller) continue;
                    cv = awk_var_find(rt, caller_arr[p], true);
                    if (cv != NULL && (cv->elems != NULL || cv->val.kind == AV_UNDEF)) {
                        aliased[p] = true;
                        tmp_arr[p].elems = cv->elems;
                        tmp_arr[p].count = cv->elem_count;
                        tmp_arr[p].cap = cv->elem_cap;
                        cv->elems = NULL;
                        cv->elem_count = 0;
                        cv->elem_cap = 0;
                    }
                }
                /* Enter Phase 2: save each formal variable and bind scalar value + detached array. */
                for (size_t p = 0; p < uf->param_count; ++p) {
                    struct awk_var *v = awk_var_find(rt, uf->params[p], true);

                    if (v != NULL) {
                        saved[p] = *v;
                        v->val = arg_vals[p];
                        if (aliased[p]) {
                            v->elems = tmp_arr[p].elems;
                            v->elem_count = tmp_arr[p].count;
                            v->elem_cap = tmp_arr[p].cap;
                            tmp_arr[p].elems = NULL;
                            tmp_arr[p].count = 0;
                            tmp_arr[p].cap = 0;
                        } else {
                            v->elems = NULL;
                            v->elem_count = 0;
                            v->elem_cap = 0;
                        }
                    } else {
                        av_free(&arg_vals[p]);
                    }
                }
                free(arg_vals);
            }
            ++rt->call_depth;
            awk_exec(rt, uf->body);
            --rt->call_depth;
            if (rt->flow == AF_RETURN) {
                ret = rt->ret_val;
                rt->ret_val = av_undef();
                rt->flow = AF_NONE;
            }
            if (saved != NULL) {
                /* Exit Phase 1: detach updated aliased arrays from formals and restore saved formals. */
                for (size_t p = uf->param_count; p > 0; --p) {
                    size_t idx = p - 1U;
                    struct awk_var *v = awk_var_find(rt, uf->params[idx], false);

                    if (v != NULL) {
                        if (aliased[idx]) {
                            tmp_arr[idx].elems = v->elems;
                            tmp_arr[idx].count = v->elem_count;
                            tmp_arr[idx].cap = v->elem_cap;
                        } else {
                            awk_arr_clear(v);
                        }
                        av_free(&v->val);
                        v->val = saved[idx].val;
                        v->elems = saved[idx].elems;
                        v->elem_count = saved[idx].elem_count;
                        v->elem_cap = saved[idx].elem_cap;
                    }
                }
                /* Exit Phase 2: install detached updated arrays back into caller variables. */
                for (size_t idx = 0; idx < uf->param_count; ++idx) {
                    if (aliased[idx]) {
                        struct awk_var *cv = awk_var_find(rt, caller_arr[idx], true);

                        if (cv != NULL) {
                            awk_arr_clear(cv);
                            cv->elems = tmp_arr[idx].elems;
                            cv->elem_count = tmp_arr[idx].count;
                            cv->elem_cap = tmp_arr[idx].cap;
                        } else {
                            struct awk_var dummy;

                            memset(&dummy, 0, sizeof(dummy));
                            dummy.elems = tmp_arr[idx].elems;
                            dummy.elem_count = tmp_arr[idx].count;
                            dummy.elem_cap = tmp_arr[idx].cap;
                            awk_arr_clear(&dummy);
                        }
                    }
                }
                free(saved);
                free(caller_arr);
                free(tmp_arr);
                free(aliased);
            }
            return ret;
        }
    }
    (void)fprintf(stderr, "awk: undefined function '%s'\n", fn);
    rt->runtime_error = true;
    return av_undef();
}

static struct awk_val awk_eval(struct awk_rt *rt, const struct awk_node *n)
{
    if (n == NULL || rt->runtime_error) {
        return av_undef();
    }
    switch (n->kind) {
    case AN_NUM:
        return av_num(n->num);
    case AN_STR:
        return av_str(n->name);
    case AN_REGEX:
        return av_num(awk_num_from_i64(awk_regex_match(rt->rec != NULL ? rt->rec : "", n->name, NULL, NULL) ? 1 : 0));
    case AN_VAR:
        return awk_get_var(rt, n->name);
    case AN_ARRAY_REF: {
        char *key = awk_join_subscripts(rt, n->list, n->list_len);
        struct awk_var *arr = awk_var_find(rt, n->name, true);
        struct awk_val *slot = (arr != NULL && key != NULL) ? awk_arr_slot(arr, key, true) : NULL;

        free(key);
        return slot != NULL ? av_copy(slot) : av_undef();
    }
    case AN_FIELD: {
        struct awk_val iv = awk_eval(rt, n->a);
        int64_t idx = awk_num_to_i64(av_to_num(&iv));

        av_free(&iv);
        if (idx <= 0) {
            return av_numstr(rt->rec != NULL ? rt->rec : "");
        }
        if ((size_t)idx <= rt->nf && rt->fields[idx - 1] != NULL) {
            return av_numstr(rt->fields[idx - 1]);
        }
        return av_str("");
    }
    case AN_UNARY: {
        struct awk_val v = awk_eval(rt, n->a);
        awk_num_t res;

        if (n->op == AT_BANG) {
            res = awk_num_from_i64(av_is_true(&v) ? 0 : 1);
        } else if (n->op == AT_MINUS) {
            res = awk_num_sub(0, av_to_num(&v));
        } else {
            res = av_to_num(&v);
        }
        av_free(&v);
        return av_num(res);
    }
    case AN_INCDEC: {
        struct awk_lval_ref ref;
        struct awk_val cur;
        awk_num_t old_n;
        awk_num_t new_n;

        awk_resolve_lval(rt, n->a, &ref);
        cur = awk_read_lval(rt, &ref);
        old_n = av_to_num(&cur);
        new_n = n->op == AT_INC ? awk_num_add(old_n, AWK_SCALE) : awk_num_sub(old_n, AWK_SCALE);
        av_free(&cur);
        awk_write_lval(rt, &ref, av_num(new_n));
        awk_free_lval(&ref);
        return av_num(n->postfix ? old_n : new_n);
    }
    case AN_CONCAT: {
        struct awk_val lv = awk_eval(rt, n->a);
        struct awk_val rv = awk_eval(rt, n->b);
        char *ls = av_to_str_alloc(&lv);
        char *rs = av_to_str_alloc(&rv);
        struct xu_buf b;
        struct awk_val res;

        xu_buf_init(&b);
        (void)xu_buf_append_str(&b, ls != NULL ? ls : "");
        (void)xu_buf_append_str(&b, rs != NULL ? rs : "");
        res = av_str(b.data != NULL ? b.data : "");
        xu_buf_free(&b);
        free(ls);
        free(rs);
        av_free(&lv);
        av_free(&rv);
        return res;
    }
    case AN_IN: {
        char *key = awk_join_subscripts(rt, n->list, n->list_len);
        struct awk_var *arr = awk_var_find(rt, n->name, false);
        bool found = arr != NULL && key != NULL && awk_arr_slot(arr, key, false) != NULL;

        free(key);
        return av_num(awk_num_from_i64(found ? 1 : 0));
    }
    case AN_BIN: {
        if (n->op == AT_AND) {
            struct awk_val lv = awk_eval(rt, n->a);
            bool ok = av_is_true(&lv);

            av_free(&lv);
            if (!ok) return av_num(0);
            {
                struct awk_val rv = awk_eval(rt, n->b);

                ok = av_is_true(&rv);
                av_free(&rv);
            }
            return av_num(awk_num_from_i64(ok ? 1 : 0));
        }
        if (n->op == AT_OR) {
            struct awk_val lv = awk_eval(rt, n->a);
            bool ok = av_is_true(&lv);

            av_free(&lv);
            if (ok) return av_num(awk_num_from_i64(1));
            {
                struct awk_val rv = awk_eval(rt, n->b);

                ok = av_is_true(&rv);
                av_free(&rv);
            }
            return av_num(awk_num_from_i64(ok ? 1 : 0));
        }
        if (n->op == AT_TILDE || n->op == AT_NTILDE) {
            struct awk_val lv = awk_eval(rt, n->a);
            struct awk_val rv = n->b->kind == AN_REGEX ? av_str(n->b->name) : awk_eval(rt, n->b);
            char *ls = av_to_str_alloc(&lv);
            char *rs = av_to_str_alloc(&rv);
            bool matched = awk_regex_match(ls, rs, NULL, NULL);

            free(ls);
            free(rs);
            av_free(&lv);
            av_free(&rv);
            if (n->op == AT_NTILDE) matched = !matched;
            return av_num(awk_num_from_i64(matched ? 1 : 0));
        }
        {
            struct awk_val lv = awk_eval(rt, n->a);
            struct awk_val rv = awk_eval(rt, n->b);
            awk_num_t res = 0;

            if (n->op == AT_EQ || n->op == AT_NE || n->op == AT_LT || n->op == AT_LE || n->op == AT_GT || n->op == AT_GE) {
                int c = av_compare(&lv, &rv);
                bool b = false;

                if (n->op == AT_EQ) b = (c == 0);
                else if (n->op == AT_NE) b = (c != 0);
                else if (n->op == AT_LT) b = (c < 0);
                else if (n->op == AT_LE) b = (c <= 0);
                else if (n->op == AT_GT) b = (c > 0);
                else b = (c >= 0);
                res = awk_num_from_i64(b ? 1 : 0);
            } else {
                awk_num_t na = av_to_num(&lv);
                awk_num_t nb = av_to_num(&rv);

                if (n->op == AT_PLUS) res = awk_num_add(na, nb);
                else if (n->op == AT_MINUS) res = awk_num_sub(na, nb);
                else if (n->op == AT_STAR) res = awk_num_mul(na, nb);
                else if (n->op == AT_SLASH) {
                    if (!awk_num_div(na, nb, &res)) {
                        (void)fprintf(stderr, "awk: division by zero\n");
                        rt->runtime_error = true;
                    }
                } else if (n->op == AT_PERCENT) {
                    if (!awk_num_mod(na, nb, &res)) {
                        (void)fprintf(stderr, "awk: modulo by zero\n");
                        rt->runtime_error = true;
                    }
                }
            }
            av_free(&lv);
            av_free(&rv);
            return av_num(res);
        }
    }
    case AN_TERNARY: {
        struct awk_val cond = awk_eval(rt, n->a);
        bool ok = av_is_true(&cond);

        av_free(&cond);
        return awk_eval(rt, ok ? n->b : n->c);
    }
    case AN_ASSIGN: {
        if (n->op == AT_ASSIGN) {
            struct awk_val rv = awk_eval(rt, n->b);

            awk_assign_lvalue(rt, n->a, av_copy(&rv));
            return rv;
        }
        {
            struct awk_lval_ref ref;
            struct awk_val lv;
            struct awk_val rv;
            awk_num_t na;
            awk_num_t nb;
            awk_num_t res = 0;

            awk_resolve_lval(rt, n->a, &ref);
            lv = awk_read_lval(rt, &ref);
            rv = awk_eval(rt, n->b);
            na = av_to_num(&lv);
            nb = av_to_num(&rv);
            av_free(&lv);
            av_free(&rv);
            if (n->op == AT_ADD_EQ) res = awk_num_add(na, nb);
            else if (n->op == AT_SUB_EQ) res = awk_num_sub(na, nb);
            else if (n->op == AT_MUL_EQ) res = awk_num_mul(na, nb);
            else if (n->op == AT_DIV_EQ) {
                if (!awk_num_div(na, nb, &res)) {
                    (void)fprintf(stderr, "awk: division by zero\n");
                    rt->runtime_error = true;
                }
            } else if (n->op == AT_MOD_EQ) {
                if (!awk_num_mod(na, nb, &res)) {
                    (void)fprintf(stderr, "awk: modulo by zero\n");
                    rt->runtime_error = true;
                }
            }
            awk_write_lval(rt, &ref, av_num(res));
            awk_free_lval(&ref);
            return av_num(res);
        }
    }
    case AN_CALL:
        return awk_eval_call(rt, n);
    case AN_GETLINE: {
        FILE *fp = rt->cur_fp;
        struct xu_buf line;
        bool ok;

        xu_buf_init(&line);
        if (n->redir_expr != NULL) {
            struct awk_val fv = awk_eval(rt, n->redir_expr);
            char *fname = av_to_str_alloc(&fv);

            av_free(&fv);
            fp = awk_open_stream(rt, fname != NULL ? fname : "", AT_LT);
            free(fname);
            if (fp == NULL) {
                xu_buf_free(&line);
                return av_num(awk_num_from_i64(-1));
            }
        }
        if (fp == NULL) {
            xu_buf_free(&line);
            return av_num(0);
        }
        ok = awk_read_record(rt, fp, &line);
        if (ok) {
            if (n->name != NULL) {
                awk_set_var(rt, n->name, av_numstr(line.data != NULL ? line.data : ""));
            } else {
                awk_set_record(rt, line.data != NULL ? line.data : "");
            }
            if (n->redir_expr == NULL) {
                struct awk_val nr = awk_get_var(rt, "NR");
                struct awk_val fnr = awk_get_var(rt, "FNR");

                awk_set_var(rt, "NR", av_num(awk_num_add(av_to_num(&nr), AWK_SCALE)));
                awk_set_var(rt, "FNR", av_num(awk_num_add(av_to_num(&fnr), AWK_SCALE)));
                av_free(&nr);
                av_free(&fnr);
            }
        }
        xu_buf_free(&line);
        return av_num(awk_num_from_i64(ok ? 1 : 0));
    }
    default:
        return av_undef();
    }
}

static void awk_exec(struct awk_rt *rt, const struct awk_node *n)
{
    if (n == NULL || rt->flow != AF_NONE || rt->runtime_error) {
        return;
    }
    switch (n->kind) {
    case AN_BLOCK:
        for (size_t i = 0; i < n->list_len && rt->flow == AF_NONE && !rt->runtime_error; ++i) {
            awk_exec(rt, n->list[i]);
        }
        break;
    case AN_EXPR_STMT: {
        struct awk_val v = awk_eval(rt, n->a);

        av_free(&v);
        break;
    }
    case AN_IF: {
        struct awk_val cond = awk_eval(rt, n->a);
        bool ok = av_is_true(&cond);

        av_free(&cond);
        awk_exec(rt, ok ? n->b : n->c);
        break;
    }
    case AN_WHILE:
        while (rt->flow == AF_NONE && !rt->runtime_error) {
            struct awk_val cond = awk_eval(rt, n->a);
            bool ok = av_is_true(&cond);

            av_free(&cond);
            if (!ok) break;
            awk_exec(rt, n->b);
            if (rt->flow == AF_BREAK) { rt->flow = AF_NONE; break; }
            if (rt->flow == AF_CONTINUE) { rt->flow = AF_NONE; }
        }
        break;
    case AN_DO_WHILE:
        while (rt->flow == AF_NONE && !rt->runtime_error) {
            struct awk_val cond;
            bool ok;

            awk_exec(rt, n->b);
            if (rt->flow == AF_BREAK) { rt->flow = AF_NONE; break; }
            if (rt->flow == AF_CONTINUE) { rt->flow = AF_NONE; }
            if (rt->flow != AF_NONE) break;
            cond = awk_eval(rt, n->a);
            ok = av_is_true(&cond);
            av_free(&cond);
            if (!ok) break;
        }
        break;
    case AN_FOR:
        if (n->a != NULL) {
            struct awk_val v = awk_eval(rt, n->a);

            av_free(&v);
        }
        while (rt->flow == AF_NONE && !rt->runtime_error) {
            if (n->b != NULL) {
                struct awk_val cond = awk_eval(rt, n->b);
                bool ok = av_is_true(&cond);

                av_free(&cond);
                if (!ok) break;
            }
            awk_exec(rt, n->d);
            if (rt->flow == AF_BREAK) { rt->flow = AF_NONE; break; }
            if (rt->flow == AF_CONTINUE) { rt->flow = AF_NONE; }
            if (rt->flow != AF_NONE) break;
            if (n->c != NULL) {
                struct awk_val step = awk_eval(rt, n->c);

                av_free(&step);
            }
        }
        break;
    case AN_FOR_IN: {
        struct awk_var *arr = awk_var_find(rt, n->a->name, false);
        char **keys = NULL;
        size_t kcnt = 0;

        if (arr == NULL || arr->elem_count == 0) break;
        kcnt = arr->elem_count;
        keys = (char **)malloc(kcnt * sizeof(char *));
        if (keys == NULL) break;
        for (size_t i = 0; i < kcnt; ++i) {
            keys[i] = strdup(arr->elems[i].key);
        }
        for (size_t i = 0; i < kcnt && rt->flow == AF_NONE && !rt->runtime_error; ++i) {
            awk_set_var(rt, n->name, av_str(keys[i] != NULL ? keys[i] : ""));
            awk_exec(rt, n->b);
            if (rt->flow == AF_BREAK) { rt->flow = AF_NONE; break; }
            if (rt->flow == AF_CONTINUE) { rt->flow = AF_NONE; }
        }
        for (size_t i = 0; i < kcnt; ++i) free(keys[i]);
        free(keys);
        break;
    }
    case AN_BREAK:
        rt->flow = AF_BREAK;
        break;
    case AN_CONTINUE:
        rt->flow = AF_CONTINUE;
        break;
    case AN_NEXT:
        rt->flow = AF_NEXT;
        break;
    case AN_RETURN:
        av_free(&rt->ret_val);
        rt->ret_val = n->a != NULL ? awk_eval(rt, n->a) : av_undef();
        rt->flow = AF_RETURN;
        break;
    case AN_EXIT:
        if (n->a != NULL) {
            struct awk_val ev = awk_eval(rt, n->a);

            rt->exit_code = (int)awk_num_to_i64(av_to_num(&ev));
            av_free(&ev);
        }
        rt->exit_requested = true;
        rt->flow = AF_EXIT;
        break;
    case AN_DELETE: {
        if (n->a != NULL) {
            char *key = awk_join_subscripts(rt, n->a->list, n->a->list_len);
            struct awk_var *arr = awk_var_find(rt, n->name, false);

            if (arr != NULL && key != NULL) {
                awk_arr_delete_key(arr, key);
            }
            free(key);
        } else {
            struct awk_var *arr = awk_var_find(rt, n->name, false);

            if (arr != NULL) {
                awk_arr_clear(arr);
            }
        }
        break;
    }
    case AN_PRINT:
    case AN_PRINTF: {
        FILE *out = stdout;

        if (n->redir_op != 0 && n->redir_expr != NULL) {
            struct awk_val fv = awk_eval(rt, n->redir_expr);
            char *fname = av_to_str_alloc(&fv);

            av_free(&fv);
            out = awk_open_stream(rt, fname != NULL ? fname : "", n->redir_op);
            free(fname);
            if (out == NULL) {
                rt->runtime_error = true;
                break;
            }
        }
        if (n->kind == AN_PRINTF) {
            char *s = awk_format_printf(rt, n->list, n->list_len);

            if (s != NULL) {
                (void)fputs(s, out);
                free(s);
            }
        } else {
            char *ofs = awk_get_var_str(rt, "OFS", " ");
            char *ors = awk_get_var_str(rt, "ORS", "\n");

            if (n->list_len == 0) {
                (void)fputs(rt->rec != NULL ? rt->rec : "", out);
            } else {
                for (size_t i = 0; i < n->list_len; ++i) {
                    struct awk_val v = awk_eval(rt, n->list[i]);
                    char *s = av_to_str_alloc(&v);

                    if (i > 0) (void)fputs(ofs != NULL ? ofs : " ", out);
                    (void)fputs(s != NULL ? s : "", out);
                    free(s);
                    av_free(&v);
                }
            }
            (void)fputs(ors != NULL ? ors : "\n", out);
            free(ofs);
            free(ors);
        }
        break;
    }
    default:
        break;
    }
}

static bool awk_eval_pattern(struct awk_rt *rt, struct awk_rule *rl)
{
    if (rl->pat1 == NULL) {
        return true;
    }
    if (rl->pat2 == NULL) {
        struct awk_val v = awk_eval(rt, rl->pat1);
        bool ok = av_is_true(&v);

        av_free(&v);
        return ok;
    }
    if (!rl->in_range) {
        struct awk_val v1 = awk_eval(rt, rl->pat1);
        bool m1 = av_is_true(&v1);

        av_free(&v1);
        if (!m1) return false;
        {
            struct awk_val v2 = awk_eval(rt, rl->pat2);
            bool m2 = av_is_true(&v2);

            av_free(&v2);
            rl->in_range = !m2;
            return true;
        }
    } else {
        struct awk_val v2 = awk_eval(rt, rl->pat2);
        bool m2 = av_is_true(&v2);

        av_free(&v2);
        if (m2) rl->in_range = false;
        return true;
    }
}

static bool awk_apply_var_assign(struct awk_rt *rt, const char *spec)
{
    const char *eq = strchr(spec, '=');
    char *name;

    if (eq == NULL || eq == spec) return false;
    for (const char *p = spec; p < eq; ++p) {
        if (p == spec ? (!isalpha((unsigned char)*p) && *p != '_') : (!isalnum((unsigned char)*p) && *p != '_')) {
            return false;
        }
    }
    name = strndup(spec, (size_t)(eq - spec));
    if (name == NULL) return false;
    awk_set_var(rt, name, av_numstr(eq + 1));
    free(name);
    return true;
}

static __attribute__((noinline)) void awk_run_file(struct awk_rt *rt, FILE *fp, const char *filename)
{
    struct xu_buf line;

    xu_buf_init(&line);
    rt->cur_fp = fp;
    awk_set_var(rt, "FILENAME", av_str(filename));
    awk_set_var(rt, "FNR", av_num(0));

    while (!rt->exit_requested && !rt->runtime_error && awk_read_record(rt, fp, &line)) {
        struct awk_val nrv = awk_get_var(rt, "NR");
        struct awk_val fnrv = awk_get_var(rt, "FNR");
        int64_t nr = awk_num_to_i64(av_to_num(&nrv)) + 1;
        int64_t fnr = awk_num_to_i64(av_to_num(&fnrv)) + 1;

        av_free(&nrv);
        av_free(&fnrv);
        awk_set_var(rt, "NR", av_num(awk_num_from_i64(nr)));
        awk_set_var(rt, "FNR", av_num(awk_num_from_i64(fnr)));
        awk_set_record(rt, line.data != NULL ? line.data : "");

        for (size_t i = 0; i < rt->prog->rule_count; ++i) {
            struct awk_rule *rl = &rt->prog->rules[i];

            if (rl->kind != AR_MAIN) continue;
            if (awk_eval_pattern(rt, rl)) {
                awk_exec(rt, rl->body);
                if (rt->flow == AF_NEXT) {
                    rt->flow = AF_NONE;
                    break;
                }
                if (rt->flow == AF_EXIT || rt->runtime_error) {
                    break;
                }
            }
        }
    }
    rt->cur_fp = NULL;
    xu_buf_free(&line);
}

static __attribute__((noinline)) bool awk_load_file(const char *path, struct xu_buf *out)
{
    FILE *fp = fopen(path, "r");
    char buf[512];
    size_t n;

    if (fp == NULL) {
        (void)fprintf(stderr, "awk: %s: %s\n", path, strerror(errno));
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

int xu_cmd_awk(int argc, char **argv)
{
    struct awk_prog pr;
    struct awk_rt rt;
    struct xu_buf src;
    char **v_assigns = NULL;
    size_t v_count = 0;
    const char *fs_opt = NULL;
    bool has_progfile = false;
    bool has_main_or_end = false;
    int opt;
    int rc = 0;

    memset(&pr, 0, sizeof(pr));
    memset(&rt, 0, sizeof(rt));
    xu_buf_init(&src);

    xu_reset_getopt();
    while ((opt = getopt(argc, argv,
#ifdef __GLIBC__
        "+"
#endif
        "F:f:v:")) != -1) {
        switch (opt) {
        case 'F':
            fs_opt = optarg;
            break;
        case 'f':
            has_progfile = true;
            if (!awk_load_file(optarg, &src)) {
                rc = 1;
                goto cleanup;
            }
            break;
        case 'v': {
            char **nv = (char **)realloc(v_assigns, (v_count + 1U) * sizeof(char *));

            if (nv == NULL) { rc = 1; goto cleanup; }
            v_assigns = nv;
            v_assigns[v_count++] = optarg;
            break;
        }
        default:
            (void)fprintf(stderr, "awk: invalid option -%c\n", optopt);
            rc = 1;
            goto cleanup;
        }
    }
    if (!has_progfile) {
        if (optind >= argc) {
            (void)fprintf(stderr, "awk: missing program\n");
            rc = 1;
            goto cleanup;
        }
        if (!xu_buf_append_str(&src, argv[optind++])) {
            rc = 1;
            goto cleanup;
        }
    }
    if (!awk_parse_program(&pr, src.data != NULL ? src.data : "")) {
        (void)fprintf(stderr, "awk: syntax error\n");
        rc = 1;
        goto cleanup;
    }

    rt.prog = &pr;
    awk_set_var(&rt, "FS", av_str(fs_opt != NULL ? fs_opt : " "));
    awk_set_var(&rt, "OFS", av_str(" "));
    awk_set_var(&rt, "ORS", av_str("\n"));
    awk_set_var(&rt, "RS", av_str("\n"));
    awk_set_var(&rt, "SUBSEP", av_str("\034"));
    awk_set_var(&rt, "NR", av_num(0));
    awk_set_var(&rt, "FNR", av_num(0));
    awk_set_var(&rt, "NF", av_num(0));
    awk_set_var(&rt, "RSTART", av_num(0));
    awk_set_var(&rt, "RLENGTH", av_num(0));
    awk_set_var(&rt, "FILENAME", av_str(""));

    /* Populate ARGC / ARGV and ENVIRON */
    {
        struct awk_var *argv_arr = awk_var_find(&rt, "ARGV", true);
        int awk_argc = 1 + (argc - optind);

        awk_set_var(&rt, "ARGC", av_num(awk_num_from_i64(awk_argc)));
        if (argv_arr != NULL) {
            struct awk_val *s0 = awk_arr_slot(argv_arr, "0", true);

            if (s0 != NULL) { av_free(s0); *s0 = av_str("awk"); }
            for (int i = optind; i < argc; ++i) {
                char kbuf[32];
                struct awk_val *sl;

                (void)snprintf(kbuf, sizeof(kbuf), "%d", 1 + (i - optind));
                sl = awk_arr_slot(argv_arr, kbuf, true);
                if (sl != NULL) { av_free(sl); *sl = av_str(argv[i]); }
            }
        }
    }
    if (environ != NULL) {
        struct awk_var *env_arr = awk_var_find(&rt, "ENVIRON", true);

        for (size_t i = 0; env_arr != NULL && environ[i] != NULL; ++i) {
            const char *eq = strchr(environ[i], '=');

            if (eq != NULL && eq > environ[i]) {
                char *k = strndup(environ[i], (size_t)(eq - environ[i]));

                if (k != NULL) {
                    struct awk_val *sl = awk_arr_slot(env_arr, k, true);

                    if (sl != NULL) { av_free(sl); *sl = av_numstr(eq + 1); }
                    free(k);
                }
            }
        }
    }
    for (size_t i = 0; i < v_count; ++i) {
        if (!awk_apply_var_assign(&rt, v_assigns[i])) {
            (void)fprintf(stderr, "awk: invalid -v assignment '%s'\n", v_assigns[i]);
            rc = 1;
            goto cleanup;
        }
    }

    for (size_t i = 0; i < pr.rule_count; ++i) {
        if (pr.rules[i].kind == AR_BEGIN) {
            awk_exec(&rt, pr.rules[i].body);
            if (rt.flow == AF_EXIT || rt.runtime_error) break;
        } else {
            has_main_or_end = true;
        }
    }

    if (!rt.exit_requested && !rt.runtime_error && has_main_or_end) {
        bool read_any_file = false;

        for (int i = optind; i < argc && !rt.exit_requested && !rt.runtime_error; ++i) {
            if (strchr(argv[i], '=') != NULL && awk_apply_var_assign(&rt, argv[i])) {
                continue;
            }
            read_any_file = true;
            if (strcmp(argv[i], "-") == 0) {
                awk_run_file(&rt, stdin, "-");
            } else {
                FILE *fp = fopen(argv[i], "r");

                if (fp == NULL) {
                    (void)fprintf(stderr, "awk: %s: %s\n", argv[i], strerror(errno));
                    rt.runtime_error = true;
                    break;
                }
                awk_run_file(&rt, fp, argv[i]);
                (void)fclose(fp);
            }
        }
        if (!read_any_file && !rt.exit_requested && !rt.runtime_error) {
            awk_run_file(&rt, stdin, "");
        }
    }

    /* Run END rules (even if exit was called from BEGIN or MAIN, unless exit called inside END) */
    if (!rt.runtime_error) {
        rt.flow = AF_NONE;
        rt.exit_requested = false;
        for (size_t i = 0; i < pr.rule_count; ++i) {
            if (pr.rules[i].kind == AR_END) {
                awk_exec(&rt, pr.rules[i].body);
                if (rt.flow == AF_EXIT || rt.runtime_error) break;
            }
        }
    }
    (void)fflush(stdout);
    rc = rt.runtime_error ? 1 : rt.exit_code;

cleanup:
    awk_close_all_streams(&rt);
    free(rt.rec);
    for (size_t i = 0; i < rt.nf; ++i) free(rt.fields[i]);
    free(rt.fields);
    av_free(&rt.ret_val);
    for (size_t i = 0; i < rt.var_count; ++i) {
        free(rt.vars[i].name);
        av_free(&rt.vars[i].val);
        awk_arr_clear(&rt.vars[i]);
    }
    free(rt.vars);
    free(v_assigns);
    xu_buf_free(&src);
    awk_prog_free(&pr);
    return rc;
}
