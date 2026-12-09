#include "user/posix_sh/psh_core.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXP_FLAG_QUOTED ((unsigned char)0x01)
#define EXP_FLAG_FROM_EXPAND ((unsigned char)0x02)

struct exp_word {
    char *chars;
    unsigned char *flags;
    size_t len;
    size_t cap;
    bool had_quote;
};

struct exp_list {
    char **items;
    size_t count;
    size_t cap;
};

static bool exp_word_push(struct exp_word *w, char c, unsigned char fl)
{
    if (w->len + 1U >= w->cap) {
        size_t next_cap = w->cap == 0 ? 64U : w->cap * 2U;
        char *nc = (char *)realloc(w->chars, next_cap);
        unsigned char *nf;

        if (nc == NULL) {
            return false;
        }
        w->chars = nc;
        nf = (unsigned char *)realloc(w->flags, next_cap);
        if (nf == NULL) {
            return false;
        }
        w->flags = nf;
        w->cap = next_cap;
    }
    w->chars[w->len] = c;
    w->flags[w->len] = fl;
    ++w->len;
    w->chars[w->len] = '\0';
    return true;
}

static bool exp_word_push_mem(struct exp_word *w, const char *s, size_t n, unsigned char fl)
{
    for (size_t i = 0; i < n; ++i) {
        if (!exp_word_push(w, s[i], fl)) {
            return false;
        }
    }
    return true;
}

static bool exp_word_push_str(struct exp_word *w, const char *s, unsigned char fl)
{
    if (s == NULL) {
        return true;
    }
    return exp_word_push_mem(w, s, strlen(s), fl);
}

static void exp_word_free(struct exp_word *w)
{
    free(w->chars);
    free(w->flags);
    w->chars = NULL;
    w->flags = NULL;
    w->len = 0;
    w->cap = 0;
}

static bool exp_list_push(struct exp_list *list, const char *s, size_t len)
{
    char *dup;

    if (list->count + 1U >= list->cap) {
        size_t next_cap = list->cap == 0 ? 16U : list->cap * 2U;
        char **grown = (char **)realloc(list->items, next_cap * sizeof(*grown));

        if (grown == NULL) {
            return false;
        }
        list->items = grown;
        list->cap = next_cap;
    }
    dup = (char *)malloc(len + 1U);
    if (dup == NULL) {
        return false;
    }
    if (len > 0) {
        memcpy(dup, s, len);
    }
    dup[len] = '\0';
    list->items[list->count++] = dup;
    list->items[list->count] = NULL;
    return true;
}

void psh_free_strv(char **strv, size_t count)
{
    if (strv == NULL) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        free(strv[i]);
    }
    free(strv);
}

static const char *exp_lookup(const struct psh_expand_env *env, const char *name)
{
    if (env == NULL || env->get_var == NULL || name == NULL) {
        return NULL;
    }
    return env->get_var(env->ctx, name);
}

static bool exp_expand_raw(
    const char *raw,
    struct psh_expand_env *env,
    int depth,
    bool outer_quoted,
    bool pattern_mode,
    bool mark_from_expand,
    struct exp_word *out,
    bool *unbound_error
);

static bool exp_expand_heredoc_inner(
    const char *raw,
    struct psh_expand_env *env,
    int depth,
    struct exp_word *out,
    bool *unbound_error
);

/* Balanced delimiter scanners matching psh_lexer.c rules. */
static bool exp_is_word_boundary(char c)
{
    return c == '\0' || c == ' ' || c == '\t' || c == '\n' || c == '\r'
        || c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '<' || c == '>';
}

static const char *exp_skip_squote(const char *p)
{
    ++p;
    while (*p != '\0' && *p != '\'') {
        ++p;
    }
    return *p == '\'' ? (p + 1) : NULL;
}

static const char *exp_skip_backtick(const char *p)
{
    ++p;
    while (*p != '\0' && *p != '`') {
        if (*p == '\\' && p[1] != '\0') {
            p += 2;
            continue;
        }
        ++p;
    }
    return *p == '`' ? (p + 1) : NULL;
}

static const char *exp_skip_dquote(const char *p, int depth);
static const char *exp_skip_braced(const char *p, int depth, bool in_dquote);
static const char *exp_skip_arith(const char *p, int depth);
static const char *exp_skip_cmdsubst(const char *p, int depth);

static const char *exp_skip_dquote(const char *p, int depth)
{
    ++p;
    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return NULL;
    }
    while (*p != '\0' && *p != '"') {
        if (*p == '\\' && p[1] != '\0') {
            p += 2;
        } else if (*p == '$' && p[1] == '{') {
            p = exp_skip_braced(p, depth + 1, true);
        } else if (*p == '$' && p[1] == '(' && p[2] == '(') {
            p = exp_skip_arith(p, depth + 1);
        } else if (*p == '$' && p[1] == '(') {
            p = exp_skip_cmdsubst(p, depth + 1);
        } else if (*p == '`') {
            p = exp_skip_backtick(p);
        } else {
            ++p;
        }
        if (p == NULL) {
            return NULL;
        }
    }
    return *p == '"' ? (p + 1) : NULL;
}

static const char *exp_skip_braced(const char *p, int depth, bool in_dquote)
{
    p += 2; /* skip "${" */
    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return NULL;
    }
    while (*p != '\0' && *p != '}') {
        if (*p == '\\' && p[1] != '\0') {
            p += 2;
        } else if (!in_dquote && *p == '\'') {
            p = exp_skip_squote(p);
        } else if (*p == '"') {
            p = exp_skip_dquote(p, depth + 1);
        } else if (*p == '$' && p[1] == '{') {
            p = exp_skip_braced(p, depth + 1, in_dquote);
        } else if (*p == '$' && p[1] == '(' && p[2] == '(') {
            p = exp_skip_arith(p, depth + 1);
        } else if (*p == '$' && p[1] == '(') {
            p = exp_skip_cmdsubst(p, depth + 1);
        } else if (*p == '`') {
            p = exp_skip_backtick(p);
        } else {
            ++p;
        }
        if (p == NULL) {
            return NULL;
        }
    }
    return *p == '}' ? (p + 1) : NULL;
}

static const char *exp_skip_arith(const char *p, int depth)
{
    int parens = 0;

    p += 3; /* skip "$((" */
    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return NULL;
    }
    while (*p != '\0') {
        if (parens == 0 && p[0] == ')' && p[1] == ')') {
            return p + 2;
        }
        if (*p == '\\' && p[1] != '\0') {
            p += 2;
        } else if (*p == '\'') {
            p = exp_skip_squote(p);
        } else if (*p == '"') {
            p = exp_skip_dquote(p, depth + 1);
        } else if (*p == '$' && p[1] == '{') {
            p = exp_skip_braced(p, depth + 1, false);
        } else if (*p == '$' && p[1] == '(' && p[2] == '(') {
            p = exp_skip_arith(p, depth + 1);
        } else if (*p == '$' && p[1] == '(') {
            p = exp_skip_cmdsubst(p, depth + 1);
        } else if (*p == '`') {
            p = exp_skip_backtick(p);
        } else if (*p == '(') {
            ++parens;
            ++p;
        } else if (*p == ')') {
            if (parens > 0) --parens;
            ++p;
        } else {
            ++p;
        }
        if (p == NULL) {
            return NULL;
        }
    }
    return NULL;
}

static bool exp_match_kw(const char *p, const char *kw, size_t kwlen)
{
    return strncmp(p, kw, kwlen) == 0 && exp_is_word_boundary(p[kwlen]);
}

static const char *exp_skip_cmdsubst(const char *p, int depth)
{
    int parens = 1;
    int case_depth = 0;
    bool case_in_pat = false;
    bool expect_case_word = false;
    bool expect_case_in = false;
    bool cmd_pos = true;
    bool at_word_start = true;

    p += 2; /* skip "$(" */
    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return NULL;
    }
    while (*p != '\0' && parens > 0) {
        if (*p == '\\' && p[1] != '\0') {
            p += 2;
            if (expect_case_word) { expect_case_word = false; expect_case_in = true; }
            cmd_pos = false;
            at_word_start = false;
        } else if (*p == '\'') {
            p = exp_skip_squote(p);
            if (p == NULL) return NULL;
            if (expect_case_word) { expect_case_word = false; expect_case_in = true; }
            cmd_pos = false;
            at_word_start = false;
        } else if (*p == '"') {
            p = exp_skip_dquote(p, depth + 1);
            if (p == NULL) return NULL;
            if (expect_case_word) { expect_case_word = false; expect_case_in = true; }
            cmd_pos = false;
            at_word_start = false;
        } else if (at_word_start && *p == '#') {
            while (*p != '\0' && *p != '\n') ++p;
        } else if (*p == '$' && p[1] == '{') {
            p = exp_skip_braced(p, depth + 1, false);
            if (p == NULL) return NULL;
            if (expect_case_word) { expect_case_word = false; expect_case_in = true; }
            cmd_pos = false;
            at_word_start = false;
        } else if (*p == '$' && p[1] == '(' && p[2] == '(') {
            p = exp_skip_arith(p, depth + 1);
            if (p == NULL) return NULL;
            if (expect_case_word) { expect_case_word = false; expect_case_in = true; }
            cmd_pos = false;
            at_word_start = false;
        } else if (*p == '$' && p[1] == '(') {
            p = exp_skip_cmdsubst(p, depth + 1);
            if (p == NULL) return NULL;
            if (expect_case_word) { expect_case_word = false; expect_case_in = true; }
            cmd_pos = false;
            at_word_start = false;
        } else if (*p == '`') {
            p = exp_skip_backtick(p);
            if (p == NULL) return NULL;
            if (expect_case_word) { expect_case_word = false; expect_case_in = true; }
            cmd_pos = false;
            at_word_start = false;
        } else if (*p == ' ' || *p == '\t' || *p == '\r') {
            ++p;
            at_word_start = true;
        } else if (*p == '\n') {
            ++p;
            at_word_start = true;
            if (!expect_case_word && !expect_case_in && !case_in_pat) {
                cmd_pos = true;
            }
        } else if (at_word_start && expect_case_in && exp_match_kw(p, "in", 2)) {
            ++case_depth;
            case_in_pat = true;
            expect_case_in = false;
            cmd_pos = false;
            p += 2;
            at_word_start = false;
        } else if (
            at_word_start && case_depth > 0 && (cmd_pos || case_in_pat)
            && exp_match_kw(p, "esac", 4)
        ) {
            --case_depth;
            case_in_pat = false;
            cmd_pos = false;
            p += 4;
            at_word_start = false;
        } else if (at_word_start && cmd_pos && !case_in_pat && exp_match_kw(p, "case", 4)) {
            expect_case_word = true;
            cmd_pos = false;
            p += 4;
            at_word_start = false;
        } else if (
            at_word_start && cmd_pos && !case_in_pat
            && (exp_match_kw(p, "then", 4) || exp_match_kw(p, "else", 4)
                || exp_match_kw(p, "elif", 4) || exp_match_kw(p, "if", 2)
                || exp_match_kw(p, "do", 2) || exp_match_kw(p, "while", 5)
                || exp_match_kw(p, "until", 5) || exp_match_kw(p, "{", 1)
                || exp_match_kw(p, "!", 1))
        ) {
            while (!exp_is_word_boundary(*p)) ++p;
            cmd_pos = true;
            at_word_start = false;
        } else if (case_depth > 0 && p[0] == ';' && p[1] == ';') {
            case_in_pat = true;
            cmd_pos = false;
            p += 2;
            at_word_start = true;
        } else if (*p == '(') {
            if (!case_in_pat) {
                ++parens;
                cmd_pos = true;
            }
            at_word_start = true;
            ++p;
        } else if (*p == ')') {
            if (case_in_pat) {
                case_in_pat = false;
                cmd_pos = true;
            } else {
                --parens;
                cmd_pos = false;
            }
            at_word_start = true;
            ++p;
        } else if (*p == ';' || *p == '&' || *p == '|') {
            if (!case_in_pat) cmd_pos = true;
            at_word_start = true;
            ++p;
        } else if (*p == '<' || *p == '>') {
            at_word_start = true;
            ++p;
        } else {
            if (expect_case_word && at_word_start) {
                expect_case_word = false;
                expect_case_in = true;
            }
            if (!case_in_pat) cmd_pos = false;
            at_word_start = false;
            ++p;
        }
    }
    return parens == 0 ? p : NULL;
}

static bool exp_run_cmd_subst(
    const char *cmd,
    struct psh_expand_env *env,
    unsigned char fl,
    struct exp_word *out
)
{
    char *captured = NULL;
    int status = 0;
    size_t len;

    if (env == NULL || env->cmd_subst == NULL) {
        return true;
    }
    if (!env->cmd_subst(env->ctx, cmd, &captured, &status)) {
        free(captured);
        return false;
    }
    env->had_cmd_subst = true;
    env->last_cmd_subst_status = status;
    if (captured == NULL) {
        return true;
    }
    len = strlen(captured);
    while (len > 0 && captured[len - 1U] == '\n') {
        --len;
    }
    {
        bool ok = exp_word_push_mem(out, captured, len, fl);

        free(captured);
        return ok;
    }
}

static bool exp_expand_backtick(
    const char **pp,
    struct psh_expand_env *env,
    bool in_dquote,
    struct exp_word *out
)
{
    const char *p = *pp + 1;
    struct exp_word cmd = {0};
    unsigned char fl = (unsigned char)(EXP_FLAG_FROM_EXPAND | (in_dquote ? EXP_FLAG_QUOTED : 0));
    bool ok;

    while (*p != '\0' && *p != '`') {
        if (*p == '\\' && p[1] != '\0') {
            char next = p[1];

            if (next == '$' || next == '`' || next == '\\' || (in_dquote && next == '"')) {
                if (!exp_word_push(&cmd, next, 0)) {
                    exp_word_free(&cmd);
                    return false;
                }
                p += 2;
                continue;
            }
            if (next == '\n') {
                p += 2;
                continue;
            }
        }
        if (!exp_word_push(&cmd, *p++, 0)) {
            exp_word_free(&cmd);
            return false;
        }
    }
    if (*p != '`') {
        exp_word_free(&cmd);
        (void)fprintf(stderr, "sh: unterminated backtick substitution\n");
        if (env != NULL) {
            env->fatal_error = true;
        }
        return false;
    }
    *pp = p + 1;
    ok = exp_run_cmd_subst(cmd.chars != NULL ? cmd.chars : "", env, fl, out);
    exp_word_free(&cmd);
    return ok;
}

static bool exp_special_defined(char ch, const struct psh_expand_env *env)
{
    if (ch == '!') {
        return env != NULL && env->last_bg_pid > 0;
    }
    if (ch >= '1' && ch <= '9') {
        int idx = ch - '1';

        return env != NULL && idx < env->argc && env->argv != NULL && env->argv[idx] != NULL;
    }
    return true;
}

static bool exp_append_special(
    char ch,
    const struct psh_expand_env *env,
    unsigned char fl,
    struct exp_word *out,
    bool *unbound_error
)
{
    char nbuf[32];

    if (ch == '?') {
        (void)snprintf(nbuf, sizeof(nbuf), "%d", env != NULL ? env->last_status : 0);
        return exp_word_push_str(out, nbuf, fl);
    }
    if (ch == '$') {
        (void)snprintf(nbuf, sizeof(nbuf), "%ld", env != NULL ? env->self_pid : 0L);
        return exp_word_push_str(out, nbuf, fl);
    }
    if (ch == '!') {
        if (env != NULL && env->last_bg_pid > 0) {
            (void)snprintf(nbuf, sizeof(nbuf), "%ld", env->last_bg_pid);
            return exp_word_push_str(out, nbuf, fl);
        }
        return true;
    }
    if (ch == '#') {
        (void)snprintf(nbuf, sizeof(nbuf), "%d", env != NULL ? env->argc : 0);
        return exp_word_push_str(out, nbuf, fl);
    }
    if (ch == '0') {
        return exp_word_push_str(out, (env != NULL && env->arg0 != NULL) ? env->arg0 : "sh", fl);
    }
    if (ch >= '1' && ch <= '9') {
        int idx = (ch - '1');

        if (env != NULL && idx < env->argc && env->argv != NULL) {
            return exp_word_push_str(out, env->argv[idx], fl);
        }
        if (env != NULL && env->nounset && unbound_error != NULL) {
            *unbound_error = true;
            return false;
        }
        return true;
    }
    if (ch == '*' || ch == '@') {
        const char *ifs = exp_lookup(env, "IFS");
        char sep = (ifs == NULL) ? ' ' : ifs[0];

        if (env == NULL || env->argv == NULL) {
            return true;
        }
        for (int i = 0; i < env->argc; ++i) {
            if (i > 0 && sep != '\0') {
                if (!exp_word_push(out, sep, fl)) {
                    return false;
                }
            }
            if (!exp_word_push_str(out, env->argv[i], fl)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static char *exp_word_to_pattern(const struct exp_word *w)
{
    char *pat = (char *)malloc(w->len * 2U + 1U);
    size_t plen = 0;

    if (pat == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < w->len; ++i) {
        if (
            (w->flags[i] & EXP_FLAG_QUOTED) != 0
            && (w->chars[i] == '*' || w->chars[i] == '?' || w->chars[i] == '[' || w->chars[i] == '\\')
        ) {
            pat[plen++] = '\\';
        }
        pat[plen++] = w->chars[i];
    }
    pat[plen] = '\0';
    return pat;
}

static bool exp_strip_pattern(
    const char *val,
    const char *pat,
    bool is_suffix,
    bool longest,
    unsigned char fl,
    struct exp_word *out
)
{
    const char *s = val != NULL ? val : "";
    size_t vlen = strlen(s);

    if (!is_suffix) {
        char *tmp = (char *)malloc(vlen + 1U);

        if (tmp == NULL) {
            return false;
        }
        memcpy(tmp, s, vlen + 1U);
        if (!longest) {
            for (size_t k = 0; k <= vlen; ++k) {
                char saved = tmp[k];

                tmp[k] = '\0';
                if (psh_pattern_match(pat, tmp)) {
                    free(tmp);
                    return exp_word_push_str(out, s + k, fl);
                }
                tmp[k] = saved;
            }
        } else {
            for (size_t k = vlen + 1U; k > 0; --k) {
                size_t idx = k - 1U;
                char saved = tmp[idx];

                tmp[idx] = '\0';
                if (psh_pattern_match(pat, tmp)) {
                    free(tmp);
                    return exp_word_push_str(out, s + idx, fl);
                }
                tmp[idx] = saved;
            }
        }
        free(tmp);
        return exp_word_push_str(out, s, fl);
    }
    if (!longest) {
        for (size_t k = vlen + 1U; k > 0; --k) {
            size_t idx = k - 1U;

            if (psh_pattern_match(pat, s + idx)) {
                return exp_word_push_mem(out, s, idx, fl);
            }
        }
    } else {
        for (size_t k = 0; k <= vlen; ++k) {
            if (psh_pattern_match(pat, s + k)) {
                return exp_word_push_mem(out, s, k, fl);
            }
        }
    }
    return exp_word_push_str(out, s, fl);
}

static bool exp_apply_modifier(
    const char *var_name,
    bool is_defined,
    const char *val,
    const char *op_pos,
    const char *end,
    struct psh_expand_env *env,
    int depth,
    bool quoted,
    struct exp_word *out,
    bool *unbound_error
)
{
    unsigned char fl = (unsigned char)(EXP_FLAG_FROM_EXPAND | (quoted ? EXP_FLAG_QUOTED : 0));

    /* Pattern stripping: #, ##, %, %% */
    if (*op_pos == '#' || *op_pos == '%') {
        bool is_suffix = (*op_pos == '%');
        bool longest = (op_pos + 1 < end && op_pos[1] == *op_pos);
        const char *pat_start = op_pos + (longest ? 2 : 1);
        size_t plen = (size_t)(end - pat_start);
        char *raw_pat;
        struct exp_word pw = {0};
        char *pat;
        bool ok;

        if (!is_defined) {
            if (env != NULL && env->nounset) {
                if (unbound_error != NULL) {
                    *unbound_error = true;
                }
                return false;
            }
            return true;
        }
        raw_pat = (char *)malloc(plen + 1U);
        if (raw_pat == NULL) {
            return false;
        }
        if (plen > 0) {
            memcpy(raw_pat, pat_start, plen);
        }
        raw_pat[plen] = '\0';
        ok = exp_expand_raw(raw_pat, env, depth + 1, quoted, true, false, &pw, unbound_error);
        free(raw_pat);
        if (!ok) {
            exp_word_free(&pw);
            return false;
        }
        pat = exp_word_to_pattern(&pw);
        exp_word_free(&pw);
        if (pat == NULL) {
            return false;
        }
        ok = exp_strip_pattern(val, pat, is_suffix, longest, fl, out);
        free(pat);
        return ok;
    }

    {
        bool colon = (*op_pos == ':');
        char op = colon ? (op_pos + 1 < end ? op_pos[1] : '\0') : *op_pos;
        const char *word_start = op_pos + (colon ? 2 : 1);
        bool is_set = is_defined && (!colon || (val != NULL && val[0] != '\0'));
        size_t wlen = (size_t)(end - word_start);

        if (op == '-') {
            char *sub;
            bool ok;

            if (is_set) {
                return exp_word_push_str(out, val != NULL ? val : "", fl);
            }
            sub = (char *)malloc(wlen + 1U);
            if (sub == NULL) return false;
            if (wlen > 0) memcpy(sub, word_start, wlen);
            sub[wlen] = '\0';
            ok = exp_expand_raw(sub, env, depth + 1, quoted, false, !quoted, out, unbound_error);
            free(sub);
            return ok;
        }
        if (op == '+') {
            char *sub;
            bool ok;

            if (!is_set) {
                return true;
            }
            sub = (char *)malloc(wlen + 1U);
            if (sub == NULL) return false;
            if (wlen > 0) memcpy(sub, word_start, wlen);
            sub[wlen] = '\0';
            ok = exp_expand_raw(sub, env, depth + 1, quoted, false, !quoted, out, unbound_error);
            free(sub);
            return ok;
        }
        if (op == '=') {
            char *sub;
            struct exp_word assigned = {0};
            const char *astr;
            bool ok;

            if (is_set) {
                return exp_word_push_str(out, val != NULL ? val : "", fl);
            }
            if (var_name == NULL) {
                if (env != NULL) env->fatal_error = true;
                return false;
            }
            sub = (char *)malloc(wlen + 1U);
            if (sub == NULL) return false;
            if (wlen > 0) memcpy(sub, word_start, wlen);
            sub[wlen] = '\0';
            ok = exp_expand_raw(sub, env, depth + 1, quoted, false, false, &assigned, unbound_error);
            free(sub);
            if (!ok) {
                exp_word_free(&assigned);
                return false;
            }
            astr = assigned.chars != NULL ? assigned.chars : "";
            if (env != NULL && env->set_var != NULL) {
                if (!env->set_var(env->ctx, var_name, astr)) {
                    exp_word_free(&assigned);
                    env->fatal_error = true;
                    return false;
                }
            }
            ok = exp_word_push_str(out, astr, fl);
            exp_word_free(&assigned);
            return ok;
        }
        if (op == '?') {
            char *sub;
            struct exp_word msg = {0};
            const char *mstr = "parameter null or not set";

            if (is_set) {
                return exp_word_push_str(out, val != NULL ? val : "", fl);
            }
            if (wlen > 0) {
                sub = (char *)malloc(wlen + 1U);
                if (sub != NULL) {
                    memcpy(sub, word_start, wlen);
                    sub[wlen] = '\0';
                    if (
                        exp_expand_raw(sub, env, depth + 1, quoted, false, false, &msg, NULL)
                        && msg.chars != NULL && msg.chars[0] != '\0'
                    ) {
                        mstr = msg.chars;
                    }
                    free(sub);
                }
            }
            (void)fprintf(stderr, "sh: %s: %s\n", var_name != NULL ? var_name : "", mstr);
            exp_word_free(&msg);
            if (env != NULL) {
                env->fatal_error = true;
            }
            return false;
        }
    }
    (void)fprintf(stderr, "sh: bad substitution\n");
    if (env != NULL) {
        env->fatal_error = true;
    }
    return false;
}

static bool exp_is_mod_start(char c)
{
    return c == ':' || c == '-' || c == '+' || c == '=' || c == '?' || c == '#' || c == '%';
}

static bool exp_bad_subst(struct psh_expand_env *env)
{
    (void)fprintf(stderr, "sh: bad substitution\n");
    if (env != NULL) {
        env->fatal_error = true;
    }
    return false;
}

static bool exp_handle_braced(
    const char *start,
    const char *end,
    struct psh_expand_env *env,
    int depth,
    bool quoted,
    struct exp_word *out,
    bool *unbound_error
)
{
    size_t len = (size_t)(end - start);
    bool length_op = false;
    const char *p = start;
    const char *name_end;
    char *name_buf;
    size_t nlen;
    const char *val = NULL;
    char num_val[32];
    unsigned char fl = (unsigned char)(EXP_FLAG_FROM_EXPAND | (quoted ? EXP_FLAG_QUOTED : 0));

    if (len == 0) {
        return exp_bad_subst(env);
    }
    if (p[0] == '#' && len > 1 && !exp_is_mod_start(p[1])) {
        length_op = true;
        ++p;
    }

    /* Multi-digit positional parameters: ${0}, ${1}, ${10}, ${#10}, ${10:-def} */
    if (p < end && isdigit((unsigned char)*p)) {
        const char *num_end = p;
        unsigned long idx = 0;
        bool overflow = false;
        bool is_def;
        const char *pval = NULL;

        while (num_end < end && isdigit((unsigned char)*num_end)) {
            unsigned int d = (unsigned int)(*num_end - '0');

            if (idx > (UINT32_MAX - d) / 10U) {
                overflow = true;
            } else {
                idx = idx * 10U + d;
            }
            ++num_end;
        }
        if (num_end != end && !exp_is_mod_start(*num_end)) {
            return exp_bad_subst(env);
        }
        if (length_op && num_end != end) {
            return exp_bad_subst(env);
        }
        if (idx == 0 && !overflow) {
            is_def = true;
            pval = (env != NULL && env->arg0 != NULL) ? env->arg0 : "sh";
        } else if (
            !overflow
            && env != NULL
            && env->argv != NULL
            && idx <= (unsigned long)env->argc
            && env->argv[idx - 1U] != NULL
        ) {
            is_def = true;
            pval = env->argv[idx - 1U];
        } else {
            is_def = false;
            pval = NULL;
        }
        if (length_op) {
            if (!is_def && env != NULL && env->nounset) {
                if (unbound_error != NULL) *unbound_error = true;
                return false;
            }
            (void)snprintf(num_val, sizeof(num_val), "%zu", pval != NULL ? strlen(pval) : 0U);
            return exp_word_push_str(out, num_val, fl);
        }
        if (num_end == end) {
            if (!is_def) {
                if (env != NULL && env->nounset) {
                    if (unbound_error != NULL) *unbound_error = true;
                    return false;
                }
                return true;
            }
            return exp_word_push_str(out, pval, fl);
        }
        return exp_apply_modifier(
            NULL, is_def, pval, num_end, end, env, depth, quoted, out, unbound_error
        );
    }

    if (
        p < end
        && (*p == '?' || *p == '$' || *p == '!' || *p == '#' || *p == '*' || *p == '@')
        && (p + 1 == end || exp_is_mod_start(p[1]))
    ) {
        if (length_op && p + 1 != end) {
            return exp_bad_subst(env);
        }
        if (length_op && (*p == '@' || *p == '*')) {
            (void)snprintf(num_val, sizeof(num_val), "%d", env != NULL ? env->argc : 0);
            return exp_word_push_str(out, num_val, fl);
        }
        {
            struct exp_word tmp = {0};
            bool is_def = exp_special_defined(*p, env);
            bool ok;

            if (!exp_append_special(*p, env, EXP_FLAG_QUOTED, &tmp, NULL)) {
                exp_word_free(&tmp);
                return false;
            }
            if (length_op) {
                (void)snprintf(num_val, sizeof(num_val), "%zu", tmp.len);
                exp_word_free(&tmp);
                return exp_word_push_str(out, num_val, fl);
            }
            if (p + 1 == end) {
                ok = exp_word_push_str(out, tmp.chars != NULL ? tmp.chars : "", fl);
            } else {
                ok = exp_apply_modifier(
                    NULL, is_def, tmp.chars != NULL ? tmp.chars : "",
                    p + 1, end, env, depth, quoted, out, unbound_error
                );
            }
            exp_word_free(&tmp);
            return ok;
        }
    }

    if (p >= end || (!isalpha((unsigned char)*p) && *p != '_')) {
        return exp_bad_subst(env);
    }
    name_end = p;
    while (name_end < end && (isalnum((unsigned char)*name_end) || *name_end == '_')) {
        ++name_end;
    }
    nlen = (size_t)(name_end - p);
    if (nlen == 0 || (name_end != end && !exp_is_mod_start(*name_end))) {
        return exp_bad_subst(env);
    }
    if (length_op && name_end != end) {
        return exp_bad_subst(env);
    }
    name_buf = (char *)malloc(nlen + 1U);
    if (name_buf == NULL) {
        return false;
    }
    memcpy(name_buf, p, nlen);
    name_buf[nlen] = '\0';
    val = exp_lookup(env, name_buf);

    if (length_op) {
        free(name_buf);
        if (val == NULL && env != NULL && env->nounset) {
            if (unbound_error != NULL) {
                *unbound_error = true;
            }
            return false;
        }
        (void)snprintf(num_val, sizeof(num_val), "%zu", val != NULL ? strlen(val) : 0U);
        return exp_word_push_str(out, num_val, fl);
    }
    if (name_end == end) {
        free(name_buf);
        if (val == NULL) {
            if (env != NULL && env->nounset) {
                if (unbound_error != NULL) {
                    *unbound_error = true;
                }
                return false;
            }
            return true;
        }
        return exp_word_push_str(out, val, fl);
    }
    {
        bool ok = exp_apply_modifier(
            name_buf, val != NULL, val, name_end, end, env, depth, quoted, out, unbound_error
        );

        free(name_buf);
        return ok;
    }
}

static bool exp_expand_dollar(
    const char **pp,
    struct psh_expand_env *env,
    int depth,
    bool syntax_quoted,
    bool emit_quoted,
    struct exp_word *out,
    bool *unbound_error
)
{
    const char *p = *pp + 1;
    unsigned char fl = (unsigned char)(EXP_FLAG_FROM_EXPAND | (emit_quoted ? EXP_FLAG_QUOTED : 0));

    if (*p == '{') {
        const char *end = exp_skip_braced(*pp, depth, syntax_quoted);

        if (end == NULL || end <= p + 1 || end[-1] != '}') {
            return exp_bad_subst(env);
        }
        *pp = end;
        return exp_handle_braced(p + 1, end - 1, env, depth, emit_quoted, out, unbound_error);
    }
    if (*p == '(' && p[1] == '(') {
        const char *end = exp_skip_arith(*pp, depth);
        const char *inner_start = p + 2;
        size_t ilen;
        char *raw_expr;
        struct exp_word expanded = {0};
        int64_t val = 0;
        enum psh_arith_status ast;
        char nbuf[32];

        if (end == NULL || end < inner_start + 2 || end[-1] != ')' || end[-2] != ')') {
            return exp_bad_subst(env);
        }
        *pp = end;
        ilen = (size_t)((end - 2) - inner_start);
        raw_expr = (char *)malloc(ilen + 1U);
        if (raw_expr == NULL) {
            return false;
        }
        if (ilen > 0) {
            memcpy(raw_expr, inner_start, ilen);
        }
        raw_expr[ilen] = '\0';
        if (!exp_expand_heredoc_inner(raw_expr, env, depth + 1, &expanded, unbound_error)) {
            free(raw_expr);
            exp_word_free(&expanded);
            return false;
        }
        free(raw_expr);
        ast = psh_eval_arith(expanded.chars != NULL ? expanded.chars : "", env, &val);
        exp_word_free(&expanded);
        if (ast == PSH_ARITH_UNBOUND) {
            if (unbound_error != NULL) {
                *unbound_error = true;
            }
            return false;
        }
        if (ast != PSH_ARITH_OK) {
            (void)fprintf(
                stderr,
                "sh: arithmetic %s\n",
                ast == PSH_ARITH_DIVZERO ? "division by zero" : "syntax error"
            );
            if (env != NULL) {
                env->fatal_error = true;
            }
            return false;
        }
        (void)snprintf(nbuf, sizeof(nbuf), "%" PRId64, val);
        return exp_word_push_str(out, nbuf, fl);
    }
    if (*p == '(') {
        const char *end = exp_skip_cmdsubst(*pp, depth);
        const char *inner_start = p + 1;
        size_t clen;
        char *cmd;
        bool ok;

        if (end == NULL || end <= inner_start || end[-1] != ')') {
            return exp_bad_subst(env);
        }
        *pp = end;
        clen = (size_t)((end - 1) - inner_start);
        cmd = (char *)malloc(clen + 1U);
        if (cmd == NULL) {
            return false;
        }
        if (clen > 0) {
            memcpy(cmd, inner_start, clen);
        }
        cmd[clen] = '\0';
        ok = exp_run_cmd_subst(cmd, env, fl, out);
        free(cmd);
        return ok;
    }
    if (
        *p == '?' || *p == '$' || *p == '!' || *p == '#'
        || *p == '*' || *p == '@' || isdigit((unsigned char)*p)
    ) {
        *pp = p + 1;
        return exp_append_special(*p, env, fl, out, unbound_error);
    }
    if (isalpha((unsigned char)*p) || *p == '_') {
        const char *start = p;
        char *name_buf;
        size_t nlen;
        const char *val;

        while (isalnum((unsigned char)*p) || *p == '_') {
            ++p;
        }
        nlen = (size_t)(p - start);
        *pp = p;
        name_buf = (char *)malloc(nlen + 1U);
        if (name_buf == NULL) {
            return false;
        }
        memcpy(name_buf, start, nlen);
        name_buf[nlen] = '\0';
        val = exp_lookup(env, name_buf);
        free(name_buf);
        if (val == NULL) {
            if (env != NULL && env->nounset) {
                if (unbound_error != NULL) {
                    *unbound_error = true;
                }
                return false;
            }
            return true;
        }
        return exp_word_push_str(out, val, fl);
    }
    *pp = p;
    return exp_word_push(out, '$', emit_quoted ? EXP_FLAG_QUOTED : 0);
}

static bool exp_expand_heredoc_inner(
    const char *raw,
    struct psh_expand_env *env,
    int depth,
    struct exp_word *out,
    bool *unbound_error
)
{
    const char *p = raw;

    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return false;
    }
    while (*p != '\0') {
        if (*p == '\\') {
            if (p[1] == '\n') {
                p += 2;
                continue;
            }
            if (p[1] == '$' || p[1] == '`' || p[1] == '\\') {
                if (!exp_word_push(out, p[1], EXP_FLAG_QUOTED)) {
                    return false;
                }
                p += 2;
                continue;
            }
            if (!exp_word_push(out, '\\', EXP_FLAG_QUOTED)) {
                return false;
            }
            ++p;
            continue;
        }
        if (*p == '$') {
            if (!exp_expand_dollar(&p, env, depth, true, true, out, unbound_error)) {
                return false;
            }
            continue;
        }
        if (*p == '`') {
            if (!exp_expand_backtick(&p, env, true, out)) {
                return false;
            }
            continue;
        }
        if (!exp_word_push(out, *p++, EXP_FLAG_QUOTED)) {
            return false;
        }
    }
    return true;
}

static bool exp_expand_raw(
    const char *raw,
    struct psh_expand_env *env,
    int depth,
    bool outer_quoted,
    bool pattern_mode,
    bool mark_from_expand,
    struct exp_word *out,
    bool *unbound_error
)
{
    const char *p = raw;
    bool in_dquote = false;
    unsigned char lit_base = mark_from_expand ? EXP_FLAG_FROM_EXPAND : 0;

    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return false;
    }
    if (!outer_quoted && p[0] == '~' && (p[1] == '\0' || p[1] == '/')) {
        const char *home = exp_lookup(env, "HOME");

        if (home != NULL) {
            if (!exp_word_push_str(out, home, EXP_FLAG_QUOTED)) {
                return false;
            }
            ++p;
        }
    }
    while (*p != '\0') {
        bool eff_quoted = outer_quoted || in_dquote;
        bool emit_quoted = pattern_mode ? in_dquote : eff_quoted;

        if (!eff_quoted && *p == '\'') {
            out->had_quote = true;
            ++p;
            while (*p != '\0' && *p != '\'') {
                if (!exp_word_push(out, *p, EXP_FLAG_QUOTED)) {
                    return false;
                }
                ++p;
            }
            if (*p == '\'') {
                ++p;
            }
            continue;
        }
        if (*p == '"') {
            out->had_quote = true;
            in_dquote = !in_dquote;
            ++p;
            continue;
        }
        if (*p == '\\') {
            if (p[1] == '\0') {
                ++p;
                continue;
            }
            if (!eff_quoted || p[1] == '$' || p[1] == '"' || p[1] == '\\' || p[1] == '`') {
                out->had_quote = true;
                if (!exp_word_push(out, p[1], EXP_FLAG_QUOTED)) {
                    return false;
                }
                p += 2;
                continue;
            }
            if (!exp_word_push(out, '\\', emit_quoted ? EXP_FLAG_QUOTED : lit_base)) {
                return false;
            }
            ++p;
            continue;
        }
        if (*p == '$') {
            if (!exp_expand_dollar(&p, env, depth, eff_quoted, emit_quoted, out, unbound_error)) {
                return false;
            }
            continue;
        }
        if (*p == '`') {
            if (!exp_expand_backtick(&p, env, emit_quoted, out)) {
                return false;
            }
            continue;
        }
        if (!exp_word_push(out, *p, (unsigned char)(emit_quoted ? EXP_FLAG_QUOTED : lit_base))) {
            return false;
        }
        ++p;
    }
    return true;
}

bool psh_expand_single(
    const char *raw,
    struct psh_expand_env *env,
    char **out_str,
    bool *unbound_error
)
{
    struct exp_word w = {0};

    if (unbound_error != NULL) {
        *unbound_error = false;
    }
    if (raw == NULL || out_str == NULL) {
        return false;
    }
    *out_str = NULL;
    if (!exp_expand_raw(raw, env, 0, false, false, false, &w, unbound_error)) {
        exp_word_free(&w);
        return false;
    }
    if (w.chars == NULL) {
        *out_str = (char *)calloc(1, 1);
        exp_word_free(&w);
        return *out_str != NULL;
    }
    *out_str = w.chars;
    free(w.flags);
    return true;
}

bool psh_expand_pattern(
    const char *raw,
    struct psh_expand_env *env,
    char **out_pat,
    bool *unbound_error
)
{
    struct exp_word w = {0};
    char *pat;

    if (unbound_error != NULL) {
        *unbound_error = false;
    }
    if (raw == NULL || out_pat == NULL) {
        return false;
    }
    *out_pat = NULL;
    if (!exp_expand_raw(raw, env, 0, false, false, false, &w, unbound_error)) {
        exp_word_free(&w);
        return false;
    }
    pat = exp_word_to_pattern(&w);
    exp_word_free(&w);
    if (pat == NULL) {
        return false;
    }
    *out_pat = pat;
    return true;
}

bool psh_expand_heredoc(
    const char *raw,
    struct psh_expand_env *env,
    char **out_str,
    bool *unbound_error
)
{
    struct exp_word w = {0};

    if (unbound_error != NULL) {
        *unbound_error = false;
    }
    if (raw == NULL || out_str == NULL) {
        return false;
    }
    *out_str = NULL;
    if (!exp_expand_heredoc_inner(raw, env, 0, &w, unbound_error)) {
        exp_word_free(&w);
        return false;
    }
    if (w.chars == NULL) {
        *out_str = (char *)calloc(1, 1);
        exp_word_free(&w);
        return *out_str != NULL;
    }
    *out_str = w.chars;
    free(w.flags);
    return true;
}

static bool exp_glob_class(const char **pat_p, unsigned char ch)
{
    const char *p = *pat_p + 1;
    bool negate = false;
    bool matched = false;
    bool first = true;

    if (*p == '!' || *p == '^') {
        negate = true;
        ++p;
    }
    while (*p != '\0' && (first || *p != ']')) {
        unsigned char lo = (unsigned char)*p++;

        first = false;
        if (*p == '-' && p[1] != '\0' && p[1] != ']') {
            unsigned char hi = (unsigned char)p[1];

            p += 2;
            if (ch >= lo && ch <= hi) {
                matched = true;
            }
        } else if (ch == lo) {
            matched = true;
        }
    }
    if (*p != ']') {
        return false;
    }
    *pat_p = p + 1;
    return negate ? !matched : matched;
}

/* Iterative O(N*M) glob matcher (no exponential recursion on repeated '*'). */
static bool exp_glob_match_inner(const char *pat, const char *txt)
{
    const char *star_pat = NULL;
    const char *star_txt = NULL;

    while (*txt != '\0') {
        if (*pat == '*') {
            while (*pat == '*') {
                ++pat;
            }
            star_pat = pat;
            star_txt = txt;
            continue;
        }
        if (*pat == '?') {
            ++pat;
            ++txt;
            continue;
        }
        if (*pat == '[') {
            const char *next_pat = pat;

            if (exp_glob_class(&next_pat, (unsigned char)*txt)) {
                pat = next_pat;
                ++txt;
                continue;
            }
            if (next_pat != pat) {
                goto backtrack;
            }
        }
        {
            const char *p_char = pat;

            if (*p_char == '\\' && p_char[1] != '\0') {
                ++p_char;
            }
            if (*p_char != '\0' && *p_char == *txt) {
                pat = p_char + 1;
                ++txt;
                continue;
            }
        }
backtrack:
        if (star_pat != NULL) {
            pat = star_pat;
            txt = ++star_txt;
            continue;
        }
        return false;
    }
    while (*pat == '*') {
        ++pat;
    }
    return *pat == '\0';
}

bool psh_pattern_match(const char *pattern, const char *text)
{
    if (pattern == NULL || text == NULL) {
        return false;
    }
    return exp_glob_match_inner(pattern, text);
}

bool psh_glob_match(const char *pattern, const char *text)
{
    if (pattern == NULL || text == NULL) {
        return false;
    }
    if (text[0] == '.' && pattern[0] != '.') {
        return false;
    }
    return exp_glob_match_inner(pattern, text);
}

static int exp_cmp_str_ptr(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;

    return strcmp(sa, sb);
}

static bool exp_has_unquoted_glob(const char *s, const unsigned char *fl, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if ((fl[i] & EXP_FLAG_QUOTED) != 0) {
            continue;
        }
        if (s[i] == '*' || s[i] == '?') {
            return true;
        }
        if (s[i] == '[') {
            size_t j = i + 1U;

            if (j < len && (s[j] == '!' || s[j] == '^')) {
                ++j;
            }
            if (j < len) {
                ++j;
            }
            while (j < len) {
                if (s[j] == ']' && (fl[j] & EXP_FLAG_QUOTED) == 0) {
                    return true;
                }
                ++j;
            }
        }
    }
    return false;
}

static bool exp_emit_field_with_glob(
    const char *field,
    const unsigned char *fl,
    size_t len,
    const struct psh_expand_env *env,
    struct exp_list *out
)
{
    size_t slash_pos = 0;
    bool has_slash = false;
    char *dir_str = NULL;
    char *pat_str = NULL;
    size_t pat_len = 0;
    char **entries = NULL;
    size_t entry_count = 0;
    char **matches = NULL;
    size_t match_count = 0;

    if (env == NULL || env->list_dir == NULL || !exp_has_unquoted_glob(field, fl, len)) {
        return exp_list_push(out, field, len);
    }
    for (size_t i = 0; i < len; ++i) {
        if (field[i] == '/') {
            slash_pos = i;
            has_slash = true;
        }
    }
    if (has_slash && exp_has_unquoted_glob(field, fl, slash_pos)) {
        return exp_list_push(out, field, len);
    }
    {
        size_t dir_len = has_slash ? (slash_pos == 0 ? 1U : slash_pos) : 1U;
        size_t base_start = has_slash ? (slash_pos + 1U) : 0U;

        dir_str = (char *)malloc(dir_len + 1U);
        pat_str = (char *)malloc((len - base_start) * 2U + 1U);
        if (dir_str == NULL || pat_str == NULL) {
            free(dir_str);
            free(pat_str);
            return false;
        }
        if (!has_slash) {
            dir_str[0] = '.';
            dir_str[1] = '\0';
        } else if (slash_pos == 0) {
            dir_str[0] = '/';
            dir_str[1] = '\0';
        } else {
            memcpy(dir_str, field, slash_pos);
            dir_str[slash_pos] = '\0';
        }
        for (size_t i = base_start; i < len; ++i) {
            if (
                (fl[i] & EXP_FLAG_QUOTED) != 0
                && (field[i] == '*' || field[i] == '?' || field[i] == '[' || field[i] == '\\')
            ) {
                pat_str[pat_len++] = '\\';
            }
            pat_str[pat_len++] = field[i];
        }
        pat_str[pat_len] = '\0';
    }

    if (!env->list_dir(env->ctx, dir_str, &entries, &entry_count)) {
        free(dir_str);
        free(pat_str);
        return exp_list_push(out, field, len);
    }
    for (size_t i = 0; i < entry_count; ++i) {
        if (
            strcmp(entries[i], ".") == 0
            || strcmp(entries[i], "..") == 0
            || !psh_glob_match(pat_str, entries[i])
        ) {
            continue;
        }
        {
            char **grown = (char **)realloc(matches, (match_count + 1U) * sizeof(*grown));
            size_t nlen = strlen(entries[i]);
            char *full;

            if (grown == NULL) {
                psh_free_strv(matches, match_count);
                psh_free_strv(entries, entry_count);
                free(dir_str);
                free(pat_str);
                return false;
            }
            matches = grown;
            if (!has_slash) {
                full = (char *)malloc(nlen + 1U);
                if (full != NULL) {
                    memcpy(full, entries[i], nlen + 1U);
                }
            } else {
                size_t pfx_len = slash_pos + 1U;

                full = (char *)malloc(pfx_len + nlen + 1U);
                if (full != NULL) {
                    memcpy(full, field, pfx_len);
                    memcpy(full + pfx_len, entries[i], nlen + 1U);
                }
            }
            if (full == NULL) {
                psh_free_strv(matches, match_count);
                psh_free_strv(entries, entry_count);
                free(dir_str);
                free(pat_str);
                return false;
            }
            matches[match_count++] = full;
        }
    }
    psh_free_strv(entries, entry_count);
    free(dir_str);
    free(pat_str);

    if (match_count == 0) {
        free(matches);
        return exp_list_push(out, field, len);
    }
    qsort(matches, match_count, sizeof(matches[0]), exp_cmp_str_ptr);
    for (size_t i = 0; i < match_count; ++i) {
        if (!exp_list_push(out, matches[i], strlen(matches[i]))) {
            psh_free_strv(matches, match_count);
            return false;
        }
    }
    psh_free_strv(matches, match_count);
    return true;
}

static bool exp_is_splittable(unsigned char fl)
{
    return (fl & (EXP_FLAG_FROM_EXPAND | EXP_FLAG_QUOTED)) == EXP_FLAG_FROM_EXPAND;
}

static bool exp_is_ifs_ws(char c, const char *ifs)
{
    return (c == ' ' || c == '\t' || c == '\n') && strchr(ifs, (unsigned char)c) != NULL;
}

static bool exp_is_ifs_nonws(char c, const char *ifs)
{
    return c != ' ' && c != '\t' && c != '\n' && strchr(ifs, (unsigned char)c) != NULL;
}

static bool exp_split_word(
    const struct exp_word *w,
    const struct psh_expand_env *env,
    struct exp_list *out
)
{
    const char *ifs = exp_lookup(env, "IFS");
    size_t i = 0;

    if (ifs == NULL) {
        ifs = " \t\n";
    }
    if (w->len == 0) {
        return w->had_quote ? exp_list_push(out, "", 0) : true;
    }
    if (ifs[0] == '\0') {
        return exp_emit_field_with_glob(w->chars, w->flags, w->len, env, out);
    }
    while (i < w->len && exp_is_splittable(w->flags[i]) && exp_is_ifs_ws(w->chars[i], ifs)) {
        ++i;
    }
    if (i == w->len) {
        return w->had_quote ? exp_list_push(out, "", 0) : true;
    }
    while (i < w->len) {
        size_t start = i;

        while (
            i < w->len
            && (!exp_is_splittable(w->flags[i]) || strchr(ifs, (unsigned char)w->chars[i]) == NULL)
        ) {
            ++i;
        }
        if (!exp_emit_field_with_glob(w->chars + start, w->flags + start, i - start, env, out)) {
            return false;
        }
        while (i < w->len && exp_is_splittable(w->flags[i]) && exp_is_ifs_ws(w->chars[i], ifs)) {
            ++i;
        }
        if (i < w->len && exp_is_splittable(w->flags[i]) && exp_is_ifs_nonws(w->chars[i], ifs)) {
            ++i;
            while (i < w->len && exp_is_splittable(w->flags[i]) && exp_is_ifs_ws(w->chars[i], ifs)) {
                ++i;
            }
        }
    }
    return true;
}

bool psh_expand_words(
    char *const *raw_words,
    size_t raw_count,
    struct psh_expand_env *env,
    char ***out_argv,
    size_t *out_argc,
    bool *unbound_error
)
{
    struct exp_list list = {0};

    if (unbound_error != NULL) {
        *unbound_error = false;
    }
    if (out_argv == NULL || out_argc == NULL) {
        return false;
    }
    *out_argv = NULL;
    *out_argc = 0;

    for (size_t i = 0; i < raw_count; ++i) {
        if (strcmp(raw_words[i], "\"$@\"") == 0) {
            if (env != NULL && env->argv != NULL) {
                for (int j = 0; j < env->argc; ++j) {
                    if (!exp_list_push(&list, env->argv[j], strlen(env->argv[j]))) {
                        psh_free_strv(list.items, list.count);
                        return false;
                    }
                }
            }
            continue;
        }
        {
            struct exp_word w = {0};

            if (
                !exp_expand_raw(raw_words[i], env, 0, false, false, false, &w, unbound_error)
                || !exp_split_word(&w, env, &list)
            ) {
                exp_word_free(&w);
                psh_free_strv(list.items, list.count);
                return false;
            }
            exp_word_free(&w);
        }
    }
    if (list.items == NULL) {
        list.items = (char **)calloc(1, sizeof(char *));
        if (list.items == NULL) {
            return false;
        }
    }
    *out_argv = list.items;
    *out_argc = list.count;
    return true;
}
