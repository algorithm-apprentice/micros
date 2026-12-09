#include "user/posix_sh/psh_core.h"

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct arith_parser {
    const char *p;
    struct psh_expand_env *env;
    int depth;
    enum psh_arith_status err;
};

static void arith_skip_ws(struct arith_parser *st)
{
    while (*st->p == ' ' || *st->p == '\t' || *st->p == '\n' || *st->p == '\r') {
        ++st->p;
    }
}

static bool arith_match(struct arith_parser *st, const char *op)
{
    size_t len = strlen(op);

    arith_skip_ws(st);
    if (strncmp(st->p, op, len) != 0) {
        return false;
    }
    st->p += len;
    return true;
}

static bool arith_set_var_i64(struct arith_parser *st, const char *name, int64_t val)
{
    char nbuf[32];

    if (st->env == NULL || st->env->set_var == NULL) {
        return true;
    }
    (void)snprintf(nbuf, sizeof(nbuf), "%" PRId64, val);
    if (!st->env->set_var(st->env->ctx, name, nbuf)) {
        st->err = PSH_ARITH_SYNTAX;
        return false;
    }
    return true;
}

static bool arith_parse_i64_literal(const char *s, const char **end_out, int64_t *val_out)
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
    if (isalnum((unsigned char)*p) || *p == '_') {
        return false;
    }
    *val_out = neg ? (int64_t)(UINT64_C(0) - acc) : (int64_t)acc;
    if (end_out != NULL) {
        *end_out = p;
    }
    return true;
}

static int64_t arith_parse_comma(struct arith_parser *st, bool eval);
static int64_t arith_parse_assign(struct arith_parser *st, bool eval);
static int64_t arith_parse_unary(struct arith_parser *st, bool eval);

static int64_t arith_read_var(struct arith_parser *st, const char *name)
{
    const char *raw;
    const char *end = NULL;
    int64_t val = 0;

    if (st->env == NULL || st->env->get_var == NULL) {
        return 0;
    }
    raw = st->env->get_var(st->env->ctx, name);
    if (raw == NULL) {
        if (st->env->nounset) {
            st->err = PSH_ARITH_UNBOUND;
        }
        return 0;
    }
    while (*raw == ' ' || *raw == '\t' || *raw == '\n' || *raw == '\r') {
        ++raw;
    }
    if (*raw == '\0') {
        return 0;
    }
    if (arith_parse_i64_literal(raw, &end, &val)) {
        while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r') {
            ++end;
        }
        if (*end == '\0') {
            return val;
        }
    }
    if (st->depth >= PSH_MAX_ARITH_DEPTH) {
        st->err = PSH_ARITH_SYNTAX;
        return 0;
    }
    {
        struct arith_parser sub = {
            .p = raw,
            .env = st->env,
            .depth = st->depth + 1,
            .err = PSH_ARITH_OK,
        };
        int64_t sub_val = arith_parse_comma(&sub, true);

        arith_skip_ws(&sub);
        if (sub.err != PSH_ARITH_OK || *sub.p != '\0') {
            st->err = sub.err != PSH_ARITH_OK ? sub.err : PSH_ARITH_SYNTAX;
            return 0;
        }
        return sub_val;
    }
}

static bool arith_scan_ident(struct arith_parser *st, char *out, size_t cap)
{
    const char *start;
    size_t len;

    arith_skip_ws(st);
    start = st->p;
    if (!isalpha((unsigned char)*start) && *start != '_') {
        return false;
    }
    while (isalnum((unsigned char)*st->p) || *st->p == '_') {
        ++st->p;
    }
    len = (size_t)(st->p - start);
    if (len == 0 || len >= cap) {
        st->err = PSH_ARITH_SYNTAX;
        return false;
    }
    memcpy(out, start, len);
    out[len] = '\0';
    return true;
}

static int64_t arith_parse_primary(struct arith_parser *st, bool eval)
{
    arith_skip_ws(st);
    if (st->err != PSH_ARITH_OK) {
        return 0;
    }
    if (st->depth >= PSH_MAX_ARITH_DEPTH) {
        st->err = PSH_ARITH_SYNTAX;
        return 0;
    }
    if (*st->p == '(') {
        int64_t val;

        ++st->p;
        ++st->depth;
        val = arith_parse_comma(st, eval);
        --st->depth;
        if (st->err != PSH_ARITH_OK) {
            return 0;
        }
        if (!arith_match(st, ")")) {
            st->err = PSH_ARITH_SYNTAX;
            return 0;
        }
        return val;
    }
    if (isdigit((unsigned char)*st->p)) {
        const char *end = NULL;
        int64_t val = 0;

        if (!arith_parse_i64_literal(st->p, &end, &val)) {
            st->err = PSH_ARITH_SYNTAX;
            return 0;
        }
        st->p = end;
        return val;
    }
    if (isalpha((unsigned char)*st->p) || *st->p == '_') {
        char name[64];
        int64_t cur = 0;

        if (!arith_scan_ident(st, name, sizeof(name))) {
            return 0;
        }
        if (eval) {
            cur = arith_read_var(st, name);
            if (st->err != PSH_ARITH_OK) {
                return 0;
            }
        }
        arith_skip_ws(st);
        if (st->p[0] == '+' && st->p[1] == '+') {
            st->p += 2;
            if (eval) {
                (void)arith_set_var_i64(st, name, (int64_t)((uint64_t)cur + 1U));
            }
            return cur;
        }
        if (st->p[0] == '-' && st->p[1] == '-') {
            st->p += 2;
            if (eval) {
                (void)arith_set_var_i64(st, name, (int64_t)((uint64_t)cur - 1U));
            }
            return cur;
        }
        return cur;
    }
    st->err = PSH_ARITH_SYNTAX;
    return 0;
}

static bool arith_peek_next_ident(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        ++p;
    }
    return isalpha((unsigned char)*p) || *p == '_';
}

static __attribute__((noinline)) int64_t arith_eval_prefix_incdec(
    struct arith_parser *st,
    bool inc,
    bool eval
)
{
    char name[64];
    int64_t cur = 0;

    if (!arith_scan_ident(st, name, sizeof(name))) {
        st->err = PSH_ARITH_SYNTAX;
        return 0;
    }
    if (eval) {
        cur = arith_read_var(st, name);
        if (st->err != PSH_ARITH_OK) {
            return 0;
        }
        cur = inc ? (int64_t)((uint64_t)cur + 1U) : (int64_t)((uint64_t)cur - 1U);
        (void)arith_set_var_i64(st, name, cur);
    }
    return cur;
}

static int64_t arith_parse_unary(struct arith_parser *st, bool eval)
{
    arith_skip_ws(st);
    if (st->err != PSH_ARITH_OK) {
        return 0;
    }
    if (st->depth >= PSH_MAX_ARITH_DEPTH) {
        st->err = PSH_ARITH_SYNTAX;
        return 0;
    }
    if (
        ((st->p[0] == '+' && st->p[1] == '+') || (st->p[0] == '-' && st->p[1] == '-'))
        && arith_peek_next_ident(st->p + 2)
    ) {
        bool inc = (st->p[0] == '+');

        st->p += 2;
        return arith_eval_prefix_incdec(st, inc, eval);
    }
    if (*st->p == '+' || *st->p == '-' || *st->p == '!' || *st->p == '~') {
        char op = *st->p++;
        int64_t v;

        ++st->depth;
        v = arith_parse_unary(st, eval);
        --st->depth;
        if (st->err != PSH_ARITH_OK) {
            return 0;
        }
        if (op == '+') return v;
        if (op == '-') return (int64_t)(UINT64_C(0) - (uint64_t)v);
        if (op == '!') return v == 0 ? 1 : 0;
        return (int64_t)(~(uint64_t)v);
    }
    return arith_parse_primary(st, eval);
}

static int64_t arith_apply_div_mod(struct arith_parser *st, int64_t lhs, int64_t rhs, bool is_mod)
{
    if (rhs == 0) {
        st->err = PSH_ARITH_DIVZERO;
        return 0;
    }
    if (lhs == INT64_MIN && rhs == -1) {
        return is_mod ? 0 : INT64_MIN;
    }
    return is_mod ? (lhs % rhs) : (lhs / rhs);
}

static int64_t arith_apply_shift(int64_t lhs, int64_t rhs, bool is_right)
{
    uint64_t u = (uint64_t)lhs;
    unsigned int cnt;

    if (rhs <= 0) {
        return lhs;
    }
    if (rhs >= 64) {
        if (!is_right) {
            return 0;
        }
        return lhs < 0 ? -1 : 0;
    }
    cnt = (unsigned int)rhs;
    if (!is_right) {
        return (int64_t)(u << cnt);
    }
    if (lhs >= 0) {
        return (int64_t)(u >> cnt);
    }
    return (int64_t)((u >> cnt) | (~UINT64_C(0) << (64U - cnt)));
}

static int64_t arith_parse_mul(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_unary(st, eval);

    while (st->err == PSH_ARITH_OK) {
        char op;

        arith_skip_ws(st);
        if ((*st->p != '*' && *st->p != '/' && *st->p != '%') || st->p[1] == '=') {
            break;
        }
        op = *st->p++;
        {
            int64_t rhs = arith_parse_unary(st, eval);

            if (st->err != PSH_ARITH_OK || !eval) {
                continue;
            }
            if (op == '*') {
                lhs = (int64_t)((uint64_t)lhs * (uint64_t)rhs);
            } else {
                lhs = arith_apply_div_mod(st, lhs, rhs, op == '%');
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_add(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_mul(st, eval);

    while (st->err == PSH_ARITH_OK) {
        char op;

        arith_skip_ws(st);
        if ((*st->p != '+' && *st->p != '-') || st->p[1] == '=' || st->p[1] == *st->p) {
            break;
        }
        op = *st->p++;
        {
            int64_t rhs = arith_parse_mul(st, eval);

            if (st->err != PSH_ARITH_OK || !eval) {
                continue;
            }
            if (op == '+') {
                lhs = (int64_t)((uint64_t)lhs + (uint64_t)rhs);
            } else {
                lhs = (int64_t)((uint64_t)lhs - (uint64_t)rhs);
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_shift(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_add(st, eval);

    while (st->err == PSH_ARITH_OK) {
        bool is_right = false;

        arith_skip_ws(st);
        if (st->p[0] == '<' && st->p[1] == '<' && st->p[2] != '=') {
            st->p += 2;
        } else if (st->p[0] == '>' && st->p[1] == '>' && st->p[2] != '=') {
            is_right = true;
            st->p += 2;
        } else {
            break;
        }
        {
            int64_t rhs = arith_parse_add(st, eval);

            if (st->err == PSH_ARITH_OK && eval) {
                lhs = arith_apply_shift(lhs, rhs, is_right);
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_rel(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_shift(st, eval);

    while (st->err == PSH_ARITH_OK) {
        int kind = 0;

        arith_skip_ws(st);
        if (st->p[0] == '<' && st->p[1] == '=') { kind = 1; st->p += 2; }
        else if (st->p[0] == '>' && st->p[1] == '=') { kind = 2; st->p += 2; }
        else if (st->p[0] == '<' && st->p[1] != '<') { kind = 3; st->p += 1; }
        else if (st->p[0] == '>' && st->p[1] != '>') { kind = 4; st->p += 1; }
        else break;
        {
            int64_t rhs = arith_parse_shift(st, eval);

            if (st->err == PSH_ARITH_OK && eval) {
                if (kind == 1) lhs = (lhs <= rhs) ? 1 : 0;
                else if (kind == 2) lhs = (lhs >= rhs) ? 1 : 0;
                else if (kind == 3) lhs = (lhs < rhs) ? 1 : 0;
                else lhs = (lhs > rhs) ? 1 : 0;
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_eq(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_rel(st, eval);

    while (st->err == PSH_ARITH_OK) {
        bool is_eq;

        arith_skip_ws(st);
        if (st->p[0] == '=' && st->p[1] == '=') { is_eq = true; st->p += 2; }
        else if (st->p[0] == '!' && st->p[1] == '=') { is_eq = false; st->p += 2; }
        else break;
        {
            int64_t rhs = arith_parse_rel(st, eval);

            if (st->err == PSH_ARITH_OK && eval) {
                lhs = is_eq ? (lhs == rhs ? 1 : 0) : (lhs != rhs ? 1 : 0);
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_bit_and(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_eq(st, eval);

    while (st->err == PSH_ARITH_OK) {
        arith_skip_ws(st);
        if (st->p[0] != '&' || st->p[1] == '&' || st->p[1] == '=') {
            break;
        }
        ++st->p;
        {
            int64_t rhs = arith_parse_eq(st, eval);

            if (st->err == PSH_ARITH_OK && eval) {
                lhs = (int64_t)((uint64_t)lhs & (uint64_t)rhs);
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_bit_xor(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_bit_and(st, eval);

    while (st->err == PSH_ARITH_OK) {
        arith_skip_ws(st);
        if (st->p[0] != '^' || st->p[1] == '=') {
            break;
        }
        ++st->p;
        {
            int64_t rhs = arith_parse_bit_and(st, eval);

            if (st->err == PSH_ARITH_OK && eval) {
                lhs = (int64_t)((uint64_t)lhs ^ (uint64_t)rhs);
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_bit_or(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_bit_xor(st, eval);

    while (st->err == PSH_ARITH_OK) {
        arith_skip_ws(st);
        if (st->p[0] != '|' || st->p[1] == '|' || st->p[1] == '=') {
            break;
        }
        ++st->p;
        {
            int64_t rhs = arith_parse_bit_xor(st, eval);

            if (st->err == PSH_ARITH_OK && eval) {
                lhs = (int64_t)((uint64_t)lhs | (uint64_t)rhs);
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_log_and(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_bit_or(st, eval);

    while (st->err == PSH_ARITH_OK) {
        arith_skip_ws(st);
        if (st->p[0] != '&' || st->p[1] != '&') {
            break;
        }
        st->p += 2;
        {
            bool eval_rhs = eval && (lhs != 0);
            int64_t rhs = arith_parse_bit_or(st, eval_rhs);

            if (st->err == PSH_ARITH_OK && eval) {
                lhs = (lhs != 0 && rhs != 0) ? 1 : 0;
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_log_or(struct arith_parser *st, bool eval)
{
    int64_t lhs = arith_parse_log_and(st, eval);

    while (st->err == PSH_ARITH_OK) {
        arith_skip_ws(st);
        if (st->p[0] != '|' || st->p[1] != '|') {
            break;
        }
        st->p += 2;
        {
            bool eval_rhs = eval && (lhs == 0);
            int64_t rhs = arith_parse_log_and(st, eval_rhs);

            if (st->err == PSH_ARITH_OK && eval) {
                lhs = (lhs != 0 || rhs != 0) ? 1 : 0;
            }
        }
    }
    return lhs;
}

static int64_t arith_parse_ternary(struct arith_parser *st, bool eval)
{
    int64_t cond = arith_parse_log_or(st, eval);

    if (st->err != PSH_ARITH_OK) {
        return 0;
    }
    arith_skip_ws(st);
    if (*st->p != '?') {
        return cond;
    }
    if (st->depth >= PSH_MAX_ARITH_DEPTH) {
        st->err = PSH_ARITH_SYNTAX;
        return 0;
    }
    ++st->p;
    {
        bool take_then = eval && (cond != 0);
        bool take_else = eval && (cond == 0);
        int64_t then_val;
        int64_t else_val;

        ++st->depth;
        then_val = arith_parse_comma(st, take_then);
        if (st->err == PSH_ARITH_OK && !arith_match(st, ":")) {
            st->err = PSH_ARITH_SYNTAX;
        }
        else_val = st->err == PSH_ARITH_OK ? arith_parse_ternary(st, take_else) : 0;
        --st->depth;
        return take_then ? then_val : else_val;
    }
}

enum arith_assign_op {
    ARITH_AS_NONE = 0,
    ARITH_AS_EQ,
    ARITH_AS_ADD,
    ARITH_AS_SUB,
    ARITH_AS_MUL,
    ARITH_AS_DIV,
    ARITH_AS_MOD,
    ARITH_AS_SHL,
    ARITH_AS_SHR,
    ARITH_AS_AND,
    ARITH_AS_XOR,
    ARITH_AS_OR,
};

static enum arith_assign_op arith_peek_assign(const char *p, size_t *len_out)
{
    if (p[0] == '=' && p[1] != '=') { *len_out = 1; return ARITH_AS_EQ; }
    if (p[0] == '+' && p[1] == '=') { *len_out = 2; return ARITH_AS_ADD; }
    if (p[0] == '-' && p[1] == '=') { *len_out = 2; return ARITH_AS_SUB; }
    if (p[0] == '*' && p[1] == '=') { *len_out = 2; return ARITH_AS_MUL; }
    if (p[0] == '/' && p[1] == '=') { *len_out = 2; return ARITH_AS_DIV; }
    if (p[0] == '%' && p[1] == '=') { *len_out = 2; return ARITH_AS_MOD; }
    if (p[0] == '&' && p[1] == '=') { *len_out = 2; return ARITH_AS_AND; }
    if (p[0] == '^' && p[1] == '=') { *len_out = 2; return ARITH_AS_XOR; }
    if (p[0] == '|' && p[1] == '=') { *len_out = 2; return ARITH_AS_OR; }
    if (p[0] == '<' && p[1] == '<' && p[2] == '=') { *len_out = 3; return ARITH_AS_SHL; }
    if (p[0] == '>' && p[1] == '>' && p[2] == '=') { *len_out = 3; return ARITH_AS_SHR; }
    *len_out = 0;
    return ARITH_AS_NONE;
}

static int64_t arith_parse_assign(struct arith_parser *st, bool eval)
{
    const char *save;

    arith_skip_ws(st);
    save = st->p;
    if (isalpha((unsigned char)*save) || *save == '_') {
        char name[64];
        size_t oplen = 0;
        enum arith_assign_op op;

        if (arith_scan_ident(st, name, sizeof(name))) {
            arith_skip_ws(st);
            op = arith_peek_assign(st->p, &oplen);
            if (op != ARITH_AS_NONE) {
                int64_t rhs;
                int64_t cur = 0;
                int64_t res = 0;

                if (st->depth >= PSH_MAX_ARITH_DEPTH) {
                    st->err = PSH_ARITH_SYNTAX;
                    return 0;
                }
                st->p += oplen;
                ++st->depth;
                rhs = arith_parse_assign(st, eval);
                --st->depth;
                if (st->err != PSH_ARITH_OK || !eval) {
                    return 0;
                }
                if (op != ARITH_AS_EQ) {
                    cur = arith_read_var(st, name);
                    if (st->err != PSH_ARITH_OK) {
                        return 0;
                    }
                }
                switch (op) {
                case ARITH_AS_EQ: res = rhs; break;
                case ARITH_AS_ADD: res = (int64_t)((uint64_t)cur + (uint64_t)rhs); break;
                case ARITH_AS_SUB: res = (int64_t)((uint64_t)cur - (uint64_t)rhs); break;
                case ARITH_AS_MUL: res = (int64_t)((uint64_t)cur * (uint64_t)rhs); break;
                case ARITH_AS_DIV: res = arith_apply_div_mod(st, cur, rhs, false); break;
                case ARITH_AS_MOD: res = arith_apply_div_mod(st, cur, rhs, true); break;
                case ARITH_AS_SHL: res = arith_apply_shift(cur, rhs, false); break;
                case ARITH_AS_SHR: res = arith_apply_shift(cur, rhs, true); break;
                case ARITH_AS_AND: res = (int64_t)((uint64_t)cur & (uint64_t)rhs); break;
                case ARITH_AS_XOR: res = (int64_t)((uint64_t)cur ^ (uint64_t)rhs); break;
                case ARITH_AS_OR:  res = (int64_t)((uint64_t)cur | (uint64_t)rhs); break;
                default: break;
                }
                if (st->err != PSH_ARITH_OK) {
                    return 0;
                }
                (void)arith_set_var_i64(st, name, res);
                return res;
            }
        }
        st->p = save;
        st->err = PSH_ARITH_OK;
    }
    return arith_parse_ternary(st, eval);
}

static int64_t arith_parse_comma(struct arith_parser *st, bool eval)
{
    int64_t val = arith_parse_assign(st, eval);

    while (st->err == PSH_ARITH_OK) {
        arith_skip_ws(st);
        if (*st->p != ',') {
            break;
        }
        ++st->p;
        val = arith_parse_assign(st, eval);
    }
    return val;
}

enum psh_arith_status psh_eval_arith(
    const char *expr,
    struct psh_expand_env *env,
    int64_t *result_out
)
{
    struct arith_parser st;
    int64_t val;

    if (expr == NULL || result_out == NULL) {
        return PSH_ARITH_SYNTAX;
    }
    st.p = expr;
    st.env = env;
    st.depth = 0;
    st.err = PSH_ARITH_OK;

    arith_skip_ws(&st);
    if (*st.p == '\0') {
        *result_out = 0;
        return PSH_ARITH_OK;
    }
    val = arith_parse_comma(&st, true);
    if (st.err != PSH_ARITH_OK) {
        return st.err;
    }
    arith_skip_ws(&st);
    if (*st.p != '\0') {
        return PSH_ARITH_SYNTAX;
    }
    *result_out = val;
    return PSH_ARITH_OK;
}
