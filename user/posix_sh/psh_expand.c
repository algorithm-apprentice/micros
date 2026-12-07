#include "user/posix_sh/psh_core.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct exp_word {
    char *chars;
    unsigned char *quoted; /* 1 if char was protected by quotes/backslash */
    size_t len;
    size_t cap;
    bool had_quote;
};

struct exp_list {
    char **items;
    size_t count;
    size_t cap;
};

static bool exp_word_push(struct exp_word *w, char c, bool is_quoted)
{
    if (w->len + 1U >= w->cap) {
        size_t next_cap = w->cap == 0 ? 64U : w->cap * 2U;
        char *nc = (char *)realloc(w->chars, next_cap);
        unsigned char *nq;

        if (nc == NULL) {
            return false;
        }
        w->chars = nc;
        nq = (unsigned char *)realloc(w->quoted, next_cap);
        if (nq == NULL) {
            return false;
        }
        w->quoted = nq;
        w->cap = next_cap;
    }
    w->chars[w->len] = c;
    w->quoted[w->len] = is_quoted ? 1U : 0U;
    ++w->len;
    w->chars[w->len] = '\0';
    return true;
}

static bool exp_word_push_str(struct exp_word *w, const char *s, bool is_quoted)
{
    if (s == NULL) {
        return true;
    }
    for (size_t i = 0; s[i] != '\0'; ++i) {
        if (!exp_word_push(w, s[i], is_quoted)) {
            return false;
        }
    }
    return true;
}

static void exp_word_free(struct exp_word *w)
{
    free(w->chars);
    free(w->quoted);
    w->chars = NULL;
    w->quoted = NULL;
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
    const struct psh_expand_env *env,
    int depth,
    bool in_dquote_outer,
    struct exp_word *out,
    bool *unbound_error
);

static bool exp_append_special(
    char ch,
    const struct psh_expand_env *env,
    bool quoted,
    struct exp_word *out
)
{
    char nbuf[32];

    if (ch == '?') {
        (void)snprintf(nbuf, sizeof(nbuf), "%d", env != NULL ? env->last_status : 0);
        return exp_word_push_str(out, nbuf, quoted);
    }
    if (ch == '$') {
        (void)snprintf(nbuf, sizeof(nbuf), "%ld", env != NULL ? env->self_pid : 0L);
        return exp_word_push_str(out, nbuf, quoted);
    }
    if (ch == '!') {
        if (env != NULL && env->last_bg_pid > 0) {
            (void)snprintf(nbuf, sizeof(nbuf), "%ld", env->last_bg_pid);
            return exp_word_push_str(out, nbuf, quoted);
        }
        return true;
    }
    if (ch == '#') {
        (void)snprintf(nbuf, sizeof(nbuf), "%d", env != NULL ? env->argc : 0);
        return exp_word_push_str(out, nbuf, quoted);
    }
    if (ch == '0') {
        return exp_word_push_str(out, (env != NULL && env->arg0 != NULL) ? env->arg0 : "sh", quoted);
    }
    if (ch >= '1' && ch <= '9') {
        int idx = (ch - '1');

        if (env != NULL && idx < env->argc && env->argv != NULL) {
            return exp_word_push_str(out, env->argv[idx], quoted);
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
                if (!exp_word_push(out, sep, quoted)) {
                    return false;
                }
            }
            if (!exp_word_push_str(out, env->argv[i], quoted)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static bool exp_handle_braced(
    const char *start,
    const char *end,
    const struct psh_expand_env *env,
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
    char name_buf[64];
    size_t nlen;
    const char *val = NULL;
    char num_val[32];

    if (len == 0) {
        return true;
    }
    if (p[0] == '#' && len > 1) {
        length_op = true;
        ++p;
    }
    if (
        p < end
        && (*p == '?' || *p == '$' || *p == '!' || *p == '#' || *p == '*' || *p == '@'
            || isdigit((unsigned char)*p))
        && (p + 1 == end || p[1] == ':' || p[1] == '-' || p[1] == '+')
    ) {
        struct exp_word tmp = {0};

        if (!exp_append_special(*p, env, true, &tmp)) {
            exp_word_free(&tmp);
            return false;
        }
        if (length_op) {
            (void)snprintf(num_val, sizeof(num_val), "%zu", tmp.len);
            exp_word_free(&tmp);
            return exp_word_push_str(out, num_val, quoted);
        }
        if (p + 1 == end) {
            bool ok = exp_word_push_str(out, tmp.chars != NULL ? tmp.chars : "", quoted);

            exp_word_free(&tmp);
            return ok;
        }
        val = tmp.chars;
        name_end = p + 1;
        /* Special params with modifiers handled via tmp below. */
        {
            bool colon = (*name_end == ':');
            char op = colon ? (name_end + 1 < end ? name_end[1] : '\0') : *name_end;
            const char *word_start = name_end + (colon ? 2 : 1);
            bool is_set = (val != NULL && (!colon || val[0] != '\0'));
            bool ok = true;

            if (op == '-') {
                if (is_set) {
                    ok = exp_word_push_str(out, val, quoted);
                } else {
                    size_t wlen = (size_t)(end - word_start);
                    char *sub = (char *)malloc(wlen + 1U);

                    if (sub == NULL) {
                        exp_word_free(&tmp);
                        return false;
                    }
                    if (wlen > 0) {
                        memcpy(sub, word_start, wlen);
                    }
                    sub[wlen] = '\0';
                    ok = exp_expand_raw(sub, env, depth + 1, quoted, out, unbound_error);
                    free(sub);
                }
            } else if (op == '+') {
                if (is_set) {
                    size_t wlen = (size_t)(end - word_start);
                    char *sub = (char *)malloc(wlen + 1U);

                    if (sub == NULL) {
                        exp_word_free(&tmp);
                        return false;
                    }
                    if (wlen > 0) {
                        memcpy(sub, word_start, wlen);
                    }
                    sub[wlen] = '\0';
                    ok = exp_expand_raw(sub, env, depth + 1, quoted, out, unbound_error);
                    free(sub);
                }
            }
            exp_word_free(&tmp);
            return ok;
        }
    }

    name_end = p;
    while (name_end < end && (isalnum((unsigned char)*name_end) || *name_end == '_')) {
        ++name_end;
    }
    nlen = (size_t)(name_end - p);
    if (nlen == 0 || nlen >= sizeof(name_buf)) {
        return true;
    }
    memcpy(name_buf, p, nlen);
    name_buf[nlen] = '\0';
    val = exp_lookup(env, name_buf);

    if (length_op) {
        if (val == NULL && env != NULL && env->nounset) {
            if (unbound_error != NULL) {
                *unbound_error = true;
            }
            return false;
        }
        (void)snprintf(num_val, sizeof(num_val), "%zu", val != NULL ? strlen(val) : 0U);
        return exp_word_push_str(out, num_val, quoted);
    }
    if (name_end == end) {
        if (val == NULL) {
            if (env != NULL && env->nounset) {
                if (unbound_error != NULL) {
                    *unbound_error = true;
                }
                return false;
            }
            return true;
        }
        return exp_word_push_str(out, val, quoted);
    }
    {
        bool colon = (*name_end == ':');
        char op = colon ? (name_end + 1 < end ? name_end[1] : '\0') : *name_end;
        const char *word_start = name_end + (colon ? 2 : 1);
        bool is_set = (val != NULL && (!colon || val[0] != '\0'));

        if (op == '-') {
            if (is_set) {
                return exp_word_push_str(out, val, quoted);
            }
            {
                size_t wlen = (size_t)(end - word_start);
                char *sub = (char *)malloc(wlen + 1U);
                bool ok;

                if (sub == NULL) {
                    return false;
                }
                if (wlen > 0) {
                    memcpy(sub, word_start, wlen);
                }
                sub[wlen] = '\0';
                ok = exp_expand_raw(sub, env, depth + 1, quoted, out, unbound_error);
                free(sub);
                return ok;
            }
        }
        if (op == '+') {
            if (!is_set) {
                return true;
            }
            {
                size_t wlen = (size_t)(end - word_start);
                char *sub = (char *)malloc(wlen + 1U);
                bool ok;

                if (sub == NULL) {
                    return false;
                }
                if (wlen > 0) {
                    memcpy(sub, word_start, wlen);
                }
                sub[wlen] = '\0';
                ok = exp_expand_raw(sub, env, depth + 1, quoted, out, unbound_error);
                free(sub);
                return ok;
            }
        }
    }
    return true;
}

static bool exp_expand_dollar(
    const char **pp,
    const struct psh_expand_env *env,
    int depth,
    bool quoted,
    struct exp_word *out,
    bool *unbound_error
)
{
    const char *p = *pp + 1;

    if (*p == '{') {
        const char *start = p + 1;
        const char *cur = start;
        int nest = 1;

        while (*cur != '\0' && nest > 0) {
            if (*cur == '\\' && cur[1] != '\0') {
                cur += 2;
                continue;
            }
            if (*cur == '$' && cur[1] == '{') {
                ++nest;
                cur += 2;
                continue;
            }
            if (*cur == '}') {
                --nest;
                if (nest == 0) {
                    break;
                }
            }
            ++cur;
        }
        *pp = (*cur == '}') ? (cur + 1) : cur;
        return exp_handle_braced(start, cur, env, depth, quoted, out, unbound_error);
    }
    if (
        *p == '?' || *p == '$' || *p == '!' || *p == '#'
        || *p == '*' || *p == '@' || isdigit((unsigned char)*p)
    ) {
        *pp = p + 1;
        return exp_append_special(*p, env, quoted, out);
    }
    if (isalpha((unsigned char)*p) || *p == '_') {
        const char *start = p;
        char name_buf[64];
        size_t nlen;
        const char *val;

        while (isalnum((unsigned char)*p) || *p == '_') {
            ++p;
        }
        nlen = (size_t)(p - start);
        *pp = p;
        if (nlen >= sizeof(name_buf)) {
            return true;
        }
        memcpy(name_buf, start, nlen);
        name_buf[nlen] = '\0';
        val = exp_lookup(env, name_buf);
        if (val == NULL) {
            if (env != NULL && env->nounset) {
                if (unbound_error != NULL) {
                    *unbound_error = true;
                }
                return false;
            }
            return true;
        }
        return exp_word_push_str(out, val, quoted);
    }
    *pp = p;
    return exp_word_push(out, '$', quoted);
}

static bool exp_expand_raw(
    const char *raw,
    const struct psh_expand_env *env,
    int depth,
    bool in_dquote_outer,
    struct exp_word *out,
    bool *unbound_error
)
{
    const char *p = raw;
    bool in_dquote = in_dquote_outer;

    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return false;
    }
    if (!in_dquote && p[0] == '~' && (p[1] == '\0' || p[1] == '/')) {
        const char *home = exp_lookup(env, "HOME");

        if (home != NULL) {
            if (!exp_word_push_str(out, home, true)) {
                return false;
            }
            ++p;
        }
    }
    while (*p != '\0') {
        if (!in_dquote && *p == '\'') {
            out->had_quote = true;
            ++p;
            while (*p != '\0' && *p != '\'') {
                if (!exp_word_push(out, *p, true)) {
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
            if (!in_dquote || p[1] == '$' || p[1] == '"' || p[1] == '\\' || p[1] == '`') {
                out->had_quote = true;
                if (!exp_word_push(out, p[1], true)) {
                    return false;
                }
                p += 2;
                continue;
            }
            if (!exp_word_push(out, '\\', true)) {
                return false;
            }
            ++p;
            continue;
        }
        if (*p == '$') {
            if (!exp_expand_dollar(&p, env, depth, in_dquote, out, unbound_error)) {
                return false;
            }
            continue;
        }
        if (!exp_word_push(out, *p, in_dquote)) {
            return false;
        }
        ++p;
    }
    return true;
}

bool psh_expand_single(
    const char *raw,
    const struct psh_expand_env *env,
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
    if (!exp_expand_raw(raw, env, 0, false, &w, unbound_error)) {
        exp_word_free(&w);
        return false;
    }
    if (w.chars == NULL) {
        *out_str = (char *)calloc(1, 1);
        exp_word_free(&w);
        return *out_str != NULL;
    }
    *out_str = w.chars;
    free(w.quoted);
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

static bool exp_glob_match_inner(const char *pat, const char *txt)
{
    while (*pat != '\0') {
        if (*pat == '*') {
            while (*pat == '*') {
                ++pat;
            }
            if (*pat == '\0') {
                return true;
            }
            for (const char *t = txt; ; ++t) {
                if (exp_glob_match_inner(pat, t)) {
                    return true;
                }
                if (*t == '\0') {
                    return false;
                }
            }
        }
        if (*txt == '\0') {
            return false;
        }
        if (*pat == '?') {
            ++pat;
            ++txt;
            continue;
        }
        if (*pat == '[') {
            const char *saved = pat;

            if (exp_glob_class(&pat, (unsigned char)*txt)) {
                ++txt;
                continue;
            }
            if (pat != saved) {
                return false;
            }
        }
        if (*pat == '\\' && pat[1] != '\0') {
            ++pat;
        }
        if (*pat != *txt) {
            return false;
        }
        ++pat;
        ++txt;
    }
    return *txt == '\0';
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

static bool exp_has_unquoted_glob(const char *s, const unsigned char *q, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (q[i] != 0) {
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
                ++j; /* bracket expression must contain at least one char before ']' */
            }
            while (j < len) {
                if (s[j] == ']' && q[j] == 0) {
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
    const unsigned char *q,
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

    if (env == NULL || env->list_dir == NULL || !exp_has_unquoted_glob(field, q, len)) {
        return exp_list_push(out, field, len);
    }
    for (size_t i = 0; i < len; ++i) {
        if (field[i] == '/') {
            slash_pos = i;
            has_slash = true;
        }
    }
    /* Only glob basename component if directory prefix itself contains no unquoted wildcard. */
    if (has_slash && exp_has_unquoted_glob(field, q, slash_pos)) {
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
            if (q[i] != 0 && (field[i] == '*' || field[i] == '?' || field[i] == '[' || field[i] == '\\')) {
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
        return exp_emit_field_with_glob(w->chars, w->quoted, w->len, env, out);
    }
    /* Skip leading unquoted IFS whitespace. */
    while (i < w->len && w->quoted[i] == 0 && exp_is_ifs_ws(w->chars[i], ifs)) {
        ++i;
    }
    if (i == w->len) {
        return w->had_quote ? exp_list_push(out, "", 0) : true;
    }
    while (i < w->len) {
        size_t start = i;

        while (i < w->len && (w->quoted[i] != 0 || strchr(ifs, (unsigned char)w->chars[i]) == NULL)) {
            ++i;
        }
        if (!exp_emit_field_with_glob(w->chars + start, w->quoted + start, i - start, env, out)) {
            return false;
        }
        while (i < w->len && w->quoted[i] == 0 && exp_is_ifs_ws(w->chars[i], ifs)) {
            ++i;
        }
        if (i < w->len && w->quoted[i] == 0 && exp_is_ifs_nonws(w->chars[i], ifs)) {
            ++i;
            while (i < w->len && w->quoted[i] == 0 && exp_is_ifs_ws(w->chars[i], ifs)) {
                ++i;
            }
        }
    }
    return true;
}

bool psh_expand_words(
    char *const *raw_words,
    size_t raw_count,
    const struct psh_expand_env *env,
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
        /* Special POSIX case: exact "$@" splits positional params (0 fields if $# == 0). */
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
                !exp_expand_raw(raw_words[i], env, 0, false, &w, unbound_error)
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
