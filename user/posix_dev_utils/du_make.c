#include "user/posix_dev_utils/du_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
    MK_MAX_EXPAND_DEPTH = 64,
    MK_MAX_INCLUDE_DEPTH = 16,
};

enum mk_macro_origin {
    MK_ORIG_DEFAULT = 0,
    MK_ORIG_ENV = 1,
    MK_ORIG_FILE = 2,
    MK_ORIG_ENV_OVR = 3,
    MK_ORIG_CMDLINE = 4,
};

enum mk_visit_state {
    MK_VISIT_NONE = 0,
    MK_VISIT_ACTIVE = 1,
    MK_VISIT_DONE = 2,
};

struct mk_sbuf {
    char *data;
    size_t len;
    size_t cap;
};

struct mk_macro {
    char *name;
    char *value;
    enum mk_macro_origin origin;
    bool simple;
};

struct mk_rule_block {
    char **prereqs;
    size_t prereq_count;
    size_t prereq_cap;
    char **recipes;
    size_t recipe_count;
    size_t recipe_cap;
    bool has_recipe;
};

struct mk_target {
    char *name;
    struct mk_rule_block *blocks;
    size_t block_count;
    size_t block_cap;
    bool double_colon;
    bool explicit_rule;
    bool phony;
    bool silent;
    bool ignore;
    bool precious;
    enum mk_visit_state visit;
    bool rebuilt;
    bool failed;
};

struct mk_auto_vars {
    const char *target;
    const char *first_prereq;
    const char *stem;
    const char *newer_prereqs;
    const char *all_prereqs;
};

struct mk_state {
    struct mk_macro *macros;
    size_t macro_count;
    size_t macro_cap;

    struct mk_target *targets;
    size_t target_count;
    size_t target_cap;

    char **suffixes;
    size_t suffix_count;
    size_t suffix_cap;

    char *default_target;

    bool opt_dry_run;
    bool opt_silent;
    bool opt_ignore;
    bool opt_keep_going;
    bool opt_question;
    bool opt_touch;
    bool opt_env_override;
    bool opt_no_builtin;
    bool opt_print_db;

    bool global_silent;
    bool global_ignore;
    bool global_precious;
    bool question_needs_build;
    bool fatal_error;
    bool any_failed;
};

/* ---------- Dynamic string buffer helpers ---------- */

static bool mk_sb_reserve(struct mk_sbuf *sb, size_t extra)
{
    size_t need;
    size_t ncap;
    char *nb;

    if (extra > SIZE_MAX - sb->len - 1U) {
        return false;
    }
    need = sb->len + extra + 1U;
    if (need <= sb->cap) {
        return true;
    }
    ncap = sb->cap == 0U ? 64U : sb->cap * 2U;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    nb = (char *)realloc(sb->data, ncap);
    if (nb == NULL) {
        return false;
    }
    sb->data = nb;
    if (sb->len == 0U) {
        sb->data[0] = '\0';
    }
    sb->cap = ncap;
    return true;
}

static bool mk_sb_append_n(struct mk_sbuf *sb, const char *s, size_t n)
{
    if (!mk_sb_reserve(sb, n)) {
        return false;
    }
    if (n > 0U && s != NULL) {
        memcpy(sb->data + sb->len, s, n);
        sb->len += n;
    }
    sb->data[sb->len] = '\0';
    return true;
}

static bool mk_sb_append(struct mk_sbuf *sb, const char *s)
{
    return s != NULL ? mk_sb_append_n(sb, s, strlen(s)) : true;
}

static bool mk_sb_putc(struct mk_sbuf *sb, char c)
{
    return mk_sb_append_n(sb, &c, 1U);
}

static void mk_sb_free(struct mk_sbuf *sb)
{
    free(sb->data);
    sb->data = NULL;
    sb->len = 0U;
    sb->cap = 0U;
}

/* ---------- String list helpers ---------- */

static bool mk_strlist_push(char ***arr, size_t *count, size_t *cap, const char *s, size_t n)
{
    char *copy;

    if (*count >= *cap) {
        size_t ncap = *cap == 0U ? 8U : (*cap) * 2U;
        char **na = (char **)realloc(*arr, ncap * sizeof(*na));

        if (na == NULL) {
            return false;
        }
        *arr = na;
        *cap = ncap;
    }
    copy = du_strndup(s, n);
    if (copy == NULL) {
        return false;
    }
    (*arr)[(*count)++] = copy;
    return true;
}

static void mk_strlist_free(char **arr, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        free(arr[i]);
    }
    free(arr);
}

/* ---------- Suffix table ---------- */

static void mk_clear_suffixes(struct mk_state *mk)
{
    mk_strlist_free(mk->suffixes, mk->suffix_count);
    mk->suffixes = NULL;
    mk->suffix_count = 0U;
    mk->suffix_cap = 0U;
}

static bool mk_has_suffix(const struct mk_state *mk, const char *s, size_t len)
{
    for (size_t i = 0; i < mk->suffix_count; ++i) {
        if (strlen(mk->suffixes[i]) == len && memcmp(mk->suffixes[i], s, len) == 0) {
            return true;
        }
    }
    return false;
}

static bool mk_add_suffix(struct mk_state *mk, const char *s, size_t len)
{
    if (len == 0U || mk_has_suffix(mk, s, len)) {
        return true;
    }
    return mk_strlist_push(&mk->suffixes, &mk->suffix_count, &mk->suffix_cap, s, len);
}

/* ---------- Macro table & expansion ---------- */

static struct mk_macro *mk_find_macro(struct mk_state *mk, const char *name, size_t len)
{
    for (size_t i = 0; i < mk->macro_count; ++i) {
        if (strlen(mk->macros[i].name) == len && memcmp(mk->macros[i].name, name, len) == 0) {
            return &mk->macros[i];
        }
    }
    return NULL;
}

static const char *mk_lookup_raw(
    struct mk_state *mk,
    const char *name,
    size_t len,
    bool *is_simple_out
)
{
    struct mk_macro *m = mk_find_macro(mk, name, len);
    bool is_shell = (len == 5U && memcmp(name, "SHELL", 5U) == 0);
    char *tmp;
    const char *envv;

    if (m != NULL) {
        if (!is_shell && mk->opt_env_override && m->origin < MK_ORIG_ENV_OVR) {
            envv = getenv(m->name);
            if (envv != NULL) {
                if (is_simple_out != NULL) {
                    *is_simple_out = true;
                }
                return envv;
            }
        }
        if (is_simple_out != NULL) {
            *is_simple_out = m->simple;
        }
        return m->value;
    }
    if (is_shell) {
        if (is_simple_out != NULL) {
            *is_simple_out = true;
        }
        return NULL;
    }
    tmp = du_strndup(name, len);
    if (tmp == NULL) {
        return NULL;
    }
    envv = getenv(tmp);
    free(tmp);
    if (is_simple_out != NULL) {
        *is_simple_out = true;
    }
    return envv;
}

static bool mk_set_macro(
    struct mk_state *mk,
    const char *name,
    size_t name_len,
    const char *value,
    enum mk_macro_origin origin,
    bool simple
)
{
    struct mk_macro *m = mk_find_macro(mk, name, name_len);
    char *vcopy;

    if (m != NULL) {
        if (origin < m->origin) {
            return true;
        }
        vcopy = du_strdup(value);
        if (vcopy == NULL) {
            return false;
        }
        free(m->value);
        m->value = vcopy;
        m->origin = origin;
        m->simple = simple;
        return true;
    }
    if (mk->macro_count >= mk->macro_cap) {
        size_t ncap = mk->macro_cap == 0U ? 16U : mk->macro_cap * 2U;
        struct mk_macro *nm = (struct mk_macro *)realloc(mk->macros, ncap * sizeof(*nm));

        if (nm == NULL) {
            return false;
        }
        mk->macros = nm;
        mk->macro_cap = ncap;
    }
    char *ncopy = du_strndup(name, name_len);
    vcopy = du_strdup(value);
    if (ncopy == NULL || vcopy == NULL) {
        free(ncopy);
        free(vcopy);
        return false;
    }
    mk->macros[mk->macro_count++] = (struct mk_macro){
        .name = ncopy,
        .value = vcopy,
        .origin = origin,
        .simple = simple,
    };
    return true;
}

static bool mk_append_df_word(struct mk_sbuf *sb, const char *word, size_t wlen, char kind)
{
    const char *slash = NULL;

    for (size_t i = 0; i < wlen; ++i) {
        if (word[i] == '/') {
            slash = word + i;
        }
    }
    if (kind == 'D') {
        if (slash == NULL) {
            return mk_sb_append_n(sb, ".", 1U);
        }
        if (slash == word) {
            return mk_sb_append_n(sb, "/", 1U);
        }
        return mk_sb_append_n(sb, word, (size_t)(slash - word));
    }
    if (slash == NULL) {
        return mk_sb_append_n(sb, word, wlen);
    }
    return mk_sb_append_n(sb, slash + 1, wlen - (size_t)(slash + 1 - word));
}

static bool mk_append_df_list(struct mk_sbuf *sb, const char *val, char kind)
{
    const char *p = val;
    bool first = true;

    if (val == NULL) {
        return true;
    }
    while (*p != '\0') {
        while (*p != '\0' && isspace((unsigned char)*p)) {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;

        while (*p != '\0' && !isspace((unsigned char)*p)) {
            ++p;
        }
        if (!first && !mk_sb_putc(sb, ' ')) {
            return false;
        }
        first = false;
        if (!mk_append_df_word(sb, start, (size_t)(p - start), kind)) {
            return false;
        }
    }
    return true;
}

static const char *mk_auto_lookup(const struct mk_auto_vars *av, char ch)
{
    if (av == NULL) {
        return NULL;
    }
    switch (ch) {
    case '@':
        return av->target;
    case '<':
        return av->first_prereq;
    case '*':
        return av->stem;
    case '?':
        return av->newer_prereqs;
    case '^':
        return av->all_prereqs;
    default:
        return NULL;
    }
}

static bool mk_expand_into(
    struct mk_state *mk,
    const char *src,
    size_t src_len,
    const struct mk_auto_vars *av,
    int depth,
    struct mk_sbuf *out
);

static bool mk_expand_subst(
    struct mk_state *mk,
    const char *val,
    const char *s1,
    size_t s1_len,
    const char *s2,
    size_t s2_len,
    struct mk_sbuf *out
)
{
    const char *p = val;
    bool first = true;

    (void)mk;
    if (val == NULL) {
        return true;
    }
    while (*p != '\0') {
        while (*p != '\0' && isspace((unsigned char)*p)) {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;

        while (*p != '\0' && !isspace((unsigned char)*p)) {
            ++p;
        }
        size_t wlen = (size_t)(p - start);

        if (!first && !mk_sb_putc(out, ' ')) {
            return false;
        }
        first = false;
        if (wlen >= s1_len && memcmp(start + (wlen - s1_len), s1, s1_len) == 0) {
            if (!mk_sb_append_n(out, start, wlen - s1_len) || !mk_sb_append_n(out, s2, s2_len)) {
                return false;
            }
        } else {
            if (!mk_sb_append_n(out, start, wlen)) {
                return false;
            }
        }
    }
    return true;
}

static bool mk_expand_ref(
    struct mk_state *mk,
    const char *expr,
    size_t expr_len,
    const struct mk_auto_vars *av,
    int depth,
    struct mk_sbuf *out
)
{
    const char *colon = NULL;
    const char *eq = NULL;

    /* Find top-level ':' and '=' for $(VAR:s1=s2) substitution reference. */
    int nest = 0;

    for (size_t i = 0; i < expr_len; ++i) {
        if (expr[i] == '$' && i + 1U < expr_len && (expr[i + 1U] == '(' || expr[i + 1U] == '{')) {
            ++nest;
            ++i;
        } else if (nest > 0 && (expr[i] == ')' || expr[i] == '}')) {
            --nest;
        } else if (nest == 0) {
            if (colon == NULL && expr[i] == ':') {
                colon = expr + i;
            } else if (colon != NULL && eq == NULL && expr[i] == '=') {
                eq = expr + i;
                break;
            }
        }
    }

    if (colon != NULL && eq != NULL) {
        struct mk_sbuf var_name = {0};
        struct mk_sbuf var_val = {0};
        struct mk_sbuf pat1 = {0};
        struct mk_sbuf pat2 = {0};
        bool ok = false;

        if (
            mk_expand_into(mk, expr, (size_t)(colon - expr), av, depth + 1, &var_name)
            && mk_expand_into(mk, colon + 1, (size_t)(eq - (colon + 1)), av, depth + 1, &pat1)
            && mk_expand_into(
                mk, eq + 1, expr_len - (size_t)((eq + 1) - expr), av, depth + 1, &pat2
            )
            && mk_expand_ref(
                mk,
                var_name.data != NULL ? var_name.data : "",
                var_name.len,
                av,
                depth + 1,
                &var_val
            )
        ) {
            ok = mk_expand_subst(
                mk,
                var_val.data != NULL ? var_val.data : "",
                pat1.data != NULL ? pat1.data : "",
                pat1.len,
                pat2.data != NULL ? pat2.data : "",
                pat2.len,
                out
            );
        }
        mk_sb_free(&var_name);
        mk_sb_free(&var_val);
        mk_sb_free(&pat1);
        mk_sb_free(&pat2);
        return ok;
    }

    struct mk_sbuf name_sb = {0};

    if (!mk_expand_into(mk, expr, expr_len, av, depth + 1, &name_sb)) {
        mk_sb_free(&name_sb);
        return false;
    }
    const char *name = name_sb.data != NULL ? name_sb.data : "";
    size_t nlen = name_sb.len;

    if (nlen == 1U) {
        const char *aval = mk_auto_lookup(av, name[0]);

        if (aval != NULL) {
            bool ok = mk_sb_append(out, aval);
            mk_sb_free(&name_sb);
            return ok;
        }
    } else if (
        nlen == 2U
        && (name[0] == '@' || name[0] == '<' || name[0] == '*' || name[0] == '?' || name[0] == '^')
        && (name[1] == 'D' || name[1] == 'F')
    ) {
        const char *aval = mk_auto_lookup(av, name[0]);
        bool ok = mk_append_df_list(out, aval, name[1]);

        mk_sb_free(&name_sb);
        return ok;
    }

    bool is_simple = false;
    const char *raw = mk_lookup_raw(mk, name, nlen, &is_simple);

    mk_sb_free(&name_sb);
    if (raw == NULL) {
        return true;
    }
    if (is_simple) {
        return mk_sb_append(out, raw);
    }
    return mk_expand_into(mk, raw, strlen(raw), av, depth + 1, out);
}

static bool mk_expand_into(
    struct mk_state *mk,
    const char *src,
    size_t src_len,
    const struct mk_auto_vars *av,
    int depth,
    struct mk_sbuf *out
)
{
    if (depth > MK_MAX_EXPAND_DEPTH) {
        (void)fprintf(stderr, "make: recursive macro expansion limit exceeded\n");
        mk->fatal_error = true;
        return false;
    }
    if (!mk_sb_reserve(out, src_len)) {
        mk->fatal_error = true;
        return false;
    }
    for (size_t i = 0; i < src_len; ++i) {
        if (src[i] != '$') {
            if (!mk_sb_putc(out, src[i])) {
                mk->fatal_error = true;
                return false;
            }
            continue;
        }
        if (i + 1U >= src_len) {
            if (!mk_sb_putc(out, '$')) {
                mk->fatal_error = true;
                return false;
            }
            break;
        }
        char next = src[i + 1U];

        if (next == '$') {
            if (!mk_sb_putc(out, '$')) {
                mk->fatal_error = true;
                return false;
            }
            ++i;
            continue;
        }
        if (next == '(' || next == '{') {
            char open_ch = next;
            char close_ch = (open_ch == '(') ? ')' : '}';
            int nest = 1;
            size_t j = i + 2U;

            while (j < src_len && nest > 0) {
                if (src[j] == open_ch) {
                    ++nest;
                } else if (src[j] == close_ch) {
                    --nest;
                }
                if (nest > 0) {
                    ++j;
                }
            }
            if (nest != 0) {
                (void)fprintf(stderr, "make: unterminated macro reference\n");
                mk->fatal_error = true;
                return false;
            }
            if (!mk_expand_ref(mk, src + i + 2U, j - (i + 2U), av, depth, out)) {
                return false;
            }
            i = j;
            continue;
        }
        if (!mk_expand_ref(mk, src + i + 1U, 1U, av, depth, out)) {
            return false;
        }
        ++i;
    }
    return true;
}

static char *mk_expand_str(struct mk_state *mk, const char *src, const struct mk_auto_vars *av)
{
    struct mk_sbuf sb = {0};

    if (!mk_expand_into(mk, src, strlen(src), av, 0, &sb)) {
        mk_sb_free(&sb);
        return NULL;
    }
    if (sb.data == NULL) {
        return du_strdup("");
    }
    return sb.data;
}

static char *mk_shell_capture(struct mk_state *mk, const char *cmd)
{
    FILE *fp = popen(cmd, "r");
    struct mk_sbuf sb = {0};
    int ch;

    if (fp == NULL) {
        (void)fprintf(stderr, "make: failed to execute shell assignment: %s\n", cmd);
        mk->fatal_error = true;
        return NULL;
    }
    while ((ch = fgetc(fp)) != EOF) {
        if (!mk_sb_putc(&sb, (char)ch)) {
            (void)pclose(fp);
            mk_sb_free(&sb);
            mk->fatal_error = true;
            return NULL;
        }
    }
    (void)pclose(fp);
    if (sb.data == NULL) {
        return du_strdup("");
    }
    while (sb.len > 0U && sb.data[sb.len - 1U] == '\n') {
        sb.data[--sb.len] = '\0';
    }
    for (size_t i = 0; i < sb.len; ++i) {
        if (sb.data[i] == '\n') {
            sb.data[i] = ' ';
        }
    }
    return sb.data;
}

/* ---------- Target & rule management ---------- */

static struct mk_target *mk_find_target(struct mk_state *mk, const char *name)
{
    for (size_t i = 0; i < mk->target_count; ++i) {
        if (strcmp(mk->targets[i].name, name) == 0) {
            return &mk->targets[i];
        }
    }
    return NULL;
}

static struct mk_target *mk_get_or_create_target(struct mk_state *mk, const char *name)
{
    struct mk_target *t = mk_find_target(mk, name);

    if (t != NULL) {
        return t;
    }
    if (mk->target_count >= mk->target_cap) {
        size_t ncap = mk->target_cap == 0U ? 16U : mk->target_cap * 2U;
        struct mk_target *nt = (struct mk_target *)realloc(mk->targets, ncap * sizeof(*nt));

        if (nt == NULL) {
            return NULL;
        }
        mk->targets = nt;
        mk->target_cap = ncap;
    }
    t = &mk->targets[mk->target_count++];
    memset(t, 0, sizeof(*t));
    t->name = du_strdup(name);
    if (t->name == NULL) {
        --mk->target_count;
        return NULL;
    }
    return t;
}

static struct mk_rule_block *mk_target_add_block(struct mk_target *t)
{
    if (t->block_count >= t->block_cap) {
        size_t ncap = t->block_cap == 0U ? 2U : t->block_cap * 2U;
        struct mk_rule_block *nb =
            (struct mk_rule_block *)realloc(t->blocks, ncap * sizeof(*nb));

        if (nb == NULL) {
            return NULL;
        }
        t->blocks = nb;
        t->block_cap = ncap;
    }
    struct mk_rule_block *b = &t->blocks[t->block_count++];

    memset(b, 0, sizeof(*b));
    return b;
}

static bool mk_is_special_target(const char *name)
{
    return strcmp(name, ".PHONY") == 0
        || strcmp(name, ".SILENT") == 0
        || strcmp(name, ".IGNORE") == 0
        || strcmp(name, ".PRECIOUS") == 0
        || strcmp(name, ".SUFFIXES") == 0
        || strcmp(name, ".DEFAULT") == 0
        || strcmp(name, ".POSIX") == 0;
}

static bool mk_is_inference_target(const struct mk_state *mk, const char *name)
{
    if (name[0] != '.' || strchr(name, '/') != NULL) {
        return false;
    }
    if (mk_has_suffix(mk, name, strlen(name))) {
        return true;
    }
    for (size_t i = 0; i < mk->suffix_count; ++i) {
        size_t l1 = strlen(mk->suffixes[i]);

        if (strncmp(name, mk->suffixes[i], l1) == 0 && name[l1] == '.') {
            if (mk_has_suffix(mk, name + l1, strlen(name + l1))) {
                return true;
            }
        }
    }
    return false;
}

/* ---------- Makefile parser ---------- */

static bool mk_parse_file(struct mk_state *mk, const char *path, bool optional, int inc_depth);

static const char *mk_skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    return p;
}

static void mk_rtrim_ws(char *s)
{
    size_t n = strlen(s);

    while (n > 0U && (s[n - 1U] == ' ' || s[n - 1U] == '\t' || s[n - 1U] == '\r')) {
        s[--n] = '\0';
    }
}

static void mk_strip_comment(char *s)
{
    size_t r = 0U;
    size_t w = 0U;
    int nest = 0;
    bool seen_rule_colon = false;
    bool seen_assign = false;

    while (s[r] != '\0') {
        if (s[r] == '$' && (s[r + 1U] == '(' || s[r + 1U] == '{')) {
            ++nest;
            s[w++] = s[r++];
            s[w++] = s[r++];
            continue;
        }
        if (nest > 0 && (s[r] == ')' || s[r] == '}')) {
            --nest;
            s[w++] = s[r++];
            continue;
        }
        if (nest == 0 && !seen_assign) {
            if (s[r] == '=' || ((s[r] == ':' || s[r] == '?' || s[r] == '+' || s[r] == '!') && s[r + 1U] == '=')
                || (s[r] == ':' && s[r + 1U] == ':' && s[r + 2U] == '=')) {
                if (!seen_rule_colon) {
                    seen_assign = true;
                }
            } else if (s[r] == ':') {
                seen_rule_colon = true;
            } else if (seen_rule_colon && s[r] == ';') {
                /* Preserve '#' inside inline '; recipe' verbatim per POSIX. */
                while (s[r] != '\0') {
                    s[w++] = s[r++];
                }
                break;
            }
        }
        if (s[r] == '\\' && s[r + 1U] == '#') {
            s[w++] = '#';
            r += 2U;
            continue;
        }
        if (s[r] == '#') {
            break;
        }
        s[w++] = s[r++];
    }
    s[w] = '\0';
}

static bool mk_valid_macro_lhs(const char *ns, const char *ne)
{
    int nest = 0;

    if (ne <= ns) {
        return false;
    }
    for (const char *q = ns; q < ne; ++q) {
        if (*q == '$' && q + 1 < ne && (q[1] == '(' || q[1] == '{')) {
            ++nest;
            ++q;
            continue;
        }
        if (nest > 0 && (*q == ')' || *q == '}')) {
            --nest;
            continue;
        }
        if (nest == 0 && (*q == ' ' || *q == '\t')) {
            return false;
        }
    }
    return true;
}

/*
 * Identify whether a logical non-recipe line is a macro assignment.
 * Returns assignment operator kind: 0=none, 1='=', 2=':=', 3='?=', 4='+=', 5='!=',
 * and outputs name span and value start pointer.
 */
static int mk_detect_assignment(
    const char *line,
    const char **name_start,
    size_t *name_len,
    const char **val_start
)
{
    const char *p = mk_skip_ws(line);
    const char *ns = p;
    int nest = 0;

    while (*p != '\0') {
        if (*p == '$' && (p[1] == '(' || p[1] == '{')) {
            ++nest;
            p += 2;
            continue;
        }
        if (nest > 0 && (*p == ')' || *p == '}')) {
            --nest;
            ++p;
            continue;
        }
        if (nest == 0) {
            if (*p == ':' && p[1] == ':' && p[2] == '=') {
                const char *ne = p;

                while (ne > ns && (ne[-1] == ' ' || ne[-1] == '\t')) {
                    --ne;
                }
                if (!mk_valid_macro_lhs(ns, ne)) {
                    return 0;
                }
                *name_start = ns;
                *name_len = (size_t)(ne - ns);
                *val_start = mk_skip_ws(p + 3);
                return 2;
            }
            if ((*p == ':' || *p == '?' || *p == '+' || *p == '!') && p[1] == '=') {
                const char *ne = p;

                while (ne > ns && (ne[-1] == ' ' || ne[-1] == '\t')) {
                    --ne;
                }
                if (!mk_valid_macro_lhs(ns, ne)) {
                    return 0;
                }
                *name_start = ns;
                *name_len = (size_t)(ne - ns);
                *val_start = mk_skip_ws(p + 2);
                if (*p == ':') return 2;
                if (*p == '?') return 3;
                if (*p == '+') return 4;
                return 5;
            }
            if (*p == '=') {
                const char *ne = p;

                while (ne > ns && (ne[-1] == ' ' || ne[-1] == '\t')) {
                    --ne;
                }
                if (!mk_valid_macro_lhs(ns, ne)) {
                    return 0;
                }
                *name_start = ns;
                *name_len = (size_t)(ne - ns);
                *val_start = mk_skip_ws(p + 1);
                return 1;
            }
            if (*p == ':') {
                return 0;
            }
        }
        ++p;
    }
    return 0;
}

static bool mk_apply_assignment(
    struct mk_state *mk,
    const char *raw_name,
    size_t raw_name_len,
    int op_kind,
    const char *raw_val,
    enum mk_macro_origin origin
)
{
    struct mk_sbuf exp_name = {0};

    if (!mk_expand_into(mk, raw_name, raw_name_len, NULL, 0, &exp_name)) {
        mk_sb_free(&exp_name);
        return false;
    }
    if (exp_name.data == NULL || exp_name.len == 0U) {
        mk_sb_free(&exp_name);
        return true;
    }
    const char *name = exp_name.data;
    size_t nlen = exp_name.len;
    bool ok = true;

    if (op_kind == 1) {
        ok = mk_set_macro(mk, name, nlen, raw_val, origin, false);
    } else if (op_kind == 2) {
        char *ev = mk_expand_str(mk, raw_val, NULL);

        if (ev == NULL) {
            ok = false;
        } else {
            ok = mk_set_macro(mk, name, nlen, ev, origin, true);
            free(ev);
        }
    } else if (op_kind == 3) {
        if (mk_lookup_raw(mk, name, nlen, NULL) == NULL) {
            ok = mk_set_macro(mk, name, nlen, raw_val, origin, false);
        }
    } else if (op_kind == 4) {
        bool was_simple = false;
        const char *prev = mk_lookup_raw(mk, name, nlen, &was_simple);

        if (prev == NULL) {
            ok = mk_set_macro(mk, name, nlen, raw_val, origin, false);
        } else {
            struct mk_sbuf joined = {0};
            char *rhs = was_simple ? mk_expand_str(mk, raw_val, NULL) : du_strdup(raw_val);

            if (rhs == NULL) {
                ok = false;
            } else {
                ok = mk_sb_append(&joined, prev)
                    && (prev[0] == '\0' || rhs[0] == '\0' || mk_sb_putc(&joined, ' '))
                    && mk_sb_append(&joined, rhs)
                    && mk_set_macro(
                        mk, name, nlen, joined.data != NULL ? joined.data : "", origin, was_simple
                    );
                free(rhs);
                mk_sb_free(&joined);
            }
        }
    } else if (op_kind == 5) {
        char *cmd = mk_expand_str(mk, raw_val, NULL);

        if (cmd == NULL) {
            ok = false;
        } else {
            char *out = mk_shell_capture(mk, cmd);

            free(cmd);
            if (out == NULL) {
                ok = false;
            } else {
                ok = mk_set_macro(mk, name, nlen, out, origin, true);
                free(out);
            }
        }
    }
    mk_sb_free(&exp_name);
    return ok;
}

static bool mk_split_words(const char *s, char ***out_words, size_t *out_count)
{
    char **words = NULL;
    size_t count = 0U;
    size_t cap = 0U;
    const char *p = s;

    while (*p != '\0') {
        while (*p != '\0' && isspace((unsigned char)*p)) {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;

        while (*p != '\0' && !isspace((unsigned char)*p)) {
            ++p;
        }
        if (!mk_strlist_push(&words, &count, &cap, start, (size_t)(p - start))) {
            mk_strlist_free(words, count);
            return false;
        }
    }
    *out_words = words;
    *out_count = count;
    return true;
}

static bool mk_handle_rule_line(
    struct mk_state *mk,
    const char *line,
    size_t **cur_tidx_io,
    size_t **cur_block_idx_io,
    size_t *cur_count_io,
    bool *had_inline_recipe_out
)
{
    const char *colon = NULL;
    bool is_dc = false;
    int nest = 0;

    if (had_inline_recipe_out != NULL) {
        *had_inline_recipe_out = false;
    }

    for (const char *p = line; *p != '\0'; ++p) {
        if (*p == '$' && (p[1] == '(' || p[1] == '{')) {
            ++nest;
            ++p;
            continue;
        }
        if (nest > 0 && (*p == ')' || *p == '}')) {
            --nest;
            continue;
        }
        if (nest == 0 && *p == ':') {
            colon = p;
            if (p[1] == ':') {
                is_dc = true;
            }
            break;
        }
    }
    if (colon == NULL) {
        (void)fprintf(stderr, "make: syntax error: missing separator in line: %s\n", line);
        mk->fatal_error = true;
        return false;
    }

    const char *rhs_raw = colon + (is_dc ? 2 : 1);
    const char *semi = NULL;

    nest = 0;
    for (const char *p = rhs_raw; *p != '\0'; ++p) {
        if (*p == '$' && (p[1] == '(' || p[1] == '{')) {
            ++nest;
            ++p;
            continue;
        }
        if (nest > 0 && (*p == ')' || *p == '}')) {
            --nest;
            continue;
        }
        if (nest == 0 && *p == ';') {
            semi = p;
            break;
        }
    }

    struct mk_sbuf lhs_sb = {0};
    struct mk_sbuf prereq_sb = {0};

    if (
        !mk_expand_into(mk, line, (size_t)(colon - line), NULL, 0, &lhs_sb)
        || !mk_expand_into(
            mk, rhs_raw, semi != NULL ? (size_t)(semi - rhs_raw) : strlen(rhs_raw),
            NULL, 0, &prereq_sb
        )
    ) {
        mk_sb_free(&lhs_sb);
        mk_sb_free(&prereq_sb);
        return false;
    }

    char **twords = NULL;
    size_t tcount = 0U;
    char **pwords = NULL;
    size_t pcount = 0U;

    if (
        !mk_split_words(lhs_sb.data != NULL ? lhs_sb.data : "", &twords, &tcount)
        || !mk_split_words(prereq_sb.data != NULL ? prereq_sb.data : "", &pwords, &pcount)
    ) {
        mk_sb_free(&lhs_sb);
        mk_sb_free(&prereq_sb);
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        mk->fatal_error = true;
        return false;
    }
    mk_sb_free(&lhs_sb);
    mk_sb_free(&prereq_sb);

    free(*cur_tidx_io);
    free(*cur_block_idx_io);
    *cur_tidx_io = NULL;
    *cur_block_idx_io = NULL;
    *cur_count_io = 0U;

    if (tcount == 0U) {
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        return true;
    }

    /* Special directive targets. */
    if (tcount == 1U && strcmp(twords[0], ".SUFFIXES") == 0) {
        if (pcount == 0U) {
            mk_clear_suffixes(mk);
        } else {
            for (size_t i = 0; i < pcount; ++i) {
                (void)mk_add_suffix(mk, pwords[i], strlen(pwords[i]));
            }
        }
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        return true;
    }
    if (tcount == 1U && strcmp(twords[0], ".PHONY") == 0) {
        for (size_t i = 0; i < pcount; ++i) {
            struct mk_target *pt = mk_get_or_create_target(mk, pwords[i]);

            if (pt != NULL) {
                pt->phony = true;
            }
        }
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        return true;
    }
    if (tcount == 1U && strcmp(twords[0], ".SILENT") == 0) {
        if (pcount == 0U) {
            mk->global_silent = true;
        } else {
            for (size_t i = 0; i < pcount; ++i) {
                struct mk_target *pt = mk_get_or_create_target(mk, pwords[i]);

                if (pt != NULL) {
                    pt->silent = true;
                }
            }
        }
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        return true;
    }
    if (tcount == 1U && strcmp(twords[0], ".IGNORE") == 0) {
        if (pcount == 0U) {
            mk->global_ignore = true;
        } else {
            for (size_t i = 0; i < pcount; ++i) {
                struct mk_target *pt = mk_get_or_create_target(mk, pwords[i]);

                if (pt != NULL) {
                    pt->ignore = true;
                }
            }
        }
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        return true;
    }
    if (tcount == 1U && strcmp(twords[0], ".PRECIOUS") == 0) {
        if (pcount == 0U) {
            mk->global_precious = true;
        } else {
            for (size_t i = 0; i < pcount; ++i) {
                struct mk_target *pt = mk_get_or_create_target(mk, pwords[i]);

                if (pt != NULL) {
                    pt->precious = true;
                }
            }
        }
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        return true;
    }
    if (tcount == 1U && strcmp(twords[0], ".POSIX") == 0) {
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        return true;
    }

    size_t *active = (size_t *)calloc(tcount, sizeof(*active));
    size_t *bidx = (size_t *)calloc(tcount, sizeof(*bidx));

    if (active == NULL || bidx == NULL) {
        free(active);
        free(bidx);
        mk_strlist_free(twords, tcount);
        mk_strlist_free(pwords, pcount);
        mk->fatal_error = true;
        return false;
    }

    for (size_t i = 0; i < tcount; ++i) {
        struct mk_target *t = mk_get_or_create_target(mk, twords[i]);
        struct mk_rule_block *blk;

        if (t == NULL) {
            free(active);
            free(bidx);
            mk_strlist_free(twords, tcount);
            mk_strlist_free(pwords, pcount);
            mk->fatal_error = true;
            return false;
        }
        if (t->explicit_rule && t->double_colon != is_dc) {
            (void)fprintf(
                stderr, "make: cannot mix ':' and '::' rules for target '%s'\n", t->name
            );
            free(active);
            free(bidx);
            mk_strlist_free(twords, tcount);
            mk_strlist_free(pwords, pcount);
            mk->fatal_error = true;
            return false;
        }
        t->explicit_rule = true;
        if (is_dc) {
            t->double_colon = true;
            blk = mk_target_add_block(t);
        } else {
            if (t->block_count == 0U) {
                blk = mk_target_add_block(t);
            } else {
                blk = &t->blocks[0];
            }
        }
        if (blk == NULL) {
            free(active);
            free(bidx);
            mk_strlist_free(twords, tcount);
            mk_strlist_free(pwords, pcount);
            mk->fatal_error = true;
            return false;
        }
        for (size_t j = 0; j < pcount; ++j) {
            if (!mk_strlist_push(
                    &blk->prereqs, &blk->prereq_count, &blk->prereq_cap,
                    pwords[j], strlen(pwords[j])
                )) {
                free(active);
                free(bidx);
                mk_strlist_free(twords, tcount);
                mk_strlist_free(pwords, pcount);
                mk->fatal_error = true;
                return false;
            }
        }
        if (semi != NULL) {
            const char *inline_cmd = mk_skip_ws(semi + 1);

            if (!is_dc && blk->has_recipe) {
                mk_strlist_free(blk->recipes, blk->recipe_count);
                blk->recipes = NULL;
                blk->recipe_count = 0U;
                blk->recipe_cap = 0U;
            }
            blk->has_recipe = true;
            if (!mk_strlist_push(
                    &blk->recipes, &blk->recipe_count, &blk->recipe_cap,
                    inline_cmd, strlen(inline_cmd)
                )) {
                free(active);
                free(bidx);
                mk_strlist_free(twords, tcount);
                mk_strlist_free(pwords, pcount);
                mk->fatal_error = true;
                return false;
            }
        }
        if (
            mk->default_target == NULL
            && !mk_is_special_target(t->name)
            && !(t->name[0] == '.' && strchr(t->name, '/') == NULL)
            && !mk_is_inference_target(mk, t->name)
        ) {
            mk->default_target = du_strdup(t->name);
        }
        active[i] = (size_t)(t - mk->targets);
        bidx[i] = is_dc ? (t->block_count - 1U) : 0U;
    }

    mk_strlist_free(twords, tcount);
    mk_strlist_free(pwords, pcount);
    *cur_tidx_io = active;
    *cur_block_idx_io = bidx;
    *cur_count_io = tcount;
    if (had_inline_recipe_out != NULL) {
        *had_inline_recipe_out = (semi != NULL);
    }
    return true;
}

static bool mk_parse_stream(struct mk_state *mk, FILE *fp, int inc_depth)
{
    char *raw = NULL;
    size_t raw_cap = 0U;
    size_t raw_len = 0U;
    size_t *cur_tidx = NULL;
    size_t *cur_bidx = NULL;
    size_t cur_count = 0U;
    bool replaced_recipe = false;
    bool ok = true;

    for (;;) {
        int r = du_read_line(fp, &raw, &raw_cap, &raw_len);

        if (r < 0) {
            mk->fatal_error = true;
            ok = false;
            break;
        }
        if (r == 0) {
            break;
        }
        while (raw_len > 0U && (raw[raw_len - 1U] == '\n' || raw[raw_len - 1U] == '\r')) {
            raw[--raw_len] = '\0';
        }

        if (raw[0] == '\t' && cur_count > 0U) {
            struct mk_sbuf rsb = {0};

            if (!mk_sb_append(&rsb, raw + 1)) {
                mk_sb_free(&rsb);
                mk->fatal_error = true;
                ok = false;
                break;
            }
            while (rsb.len > 0U && rsb.data[rsb.len - 1U] == '\\') {
                int nr = du_read_line(fp, &raw, &raw_cap, &raw_len);

                if (nr <= 0) {
                    break;
                }
                while (raw_len > 0U && (raw[raw_len - 1U] == '\n' || raw[raw_len - 1U] == '\r')) {
                    raw[--raw_len] = '\0';
                }
                const char *cont = (raw[0] == '\t') ? (raw + 1) : raw;

                if (!mk_sb_putc(&rsb, '\n') || !mk_sb_append(&rsb, cont)) {
                    mk_sb_free(&rsb);
                    mk->fatal_error = true;
                    ok = false;
                    break;
                }
            }
            if (!ok) {
                break;
            }
            for (size_t i = 0; i < cur_count; ++i) {
                struct mk_target *t = &mk->targets[cur_tidx[i]];
                struct mk_rule_block *blk = &t->blocks[cur_bidx[i]];

                if (!replaced_recipe && !t->double_colon && blk->has_recipe) {
                    mk_strlist_free(blk->recipes, blk->recipe_count);
                    blk->recipes = NULL;
                    blk->recipe_count = 0U;
                    blk->recipe_cap = 0U;
                }
                blk->has_recipe = true;
                if (!mk_strlist_push(
                        &blk->recipes, &blk->recipe_count, &blk->recipe_cap,
                        rsb.data != NULL ? rsb.data : "", rsb.len
                    )) {
                    mk_sb_free(&rsb);
                    mk->fatal_error = true;
                    ok = false;
                    break;
                }
            }
            replaced_recipe = true;
            mk_sb_free(&rsb);
            if (!ok) {
                break;
            }
            continue;
        }

        /* Non-recipe line: join backslash-newline continuations cleanly. */
        struct mk_sbuf lsb = {0};

        if (!mk_sb_append_n(&lsb, raw, raw_len)) {
            mk_sb_free(&lsb);
            mk->fatal_error = true;
            ok = false;
            break;
        }
        while (lsb.len > 0U && lsb.data[lsb.len - 1U] == '\\') {
            lsb.data[--lsb.len] = '\0';
            int nr = du_read_line(fp, &raw, &raw_cap, &raw_len);

            if (nr <= 0) {
                break;
            }
            while (raw_len > 0U && (raw[raw_len - 1U] == '\n' || raw[raw_len - 1U] == '\r')) {
                raw[--raw_len] = '\0';
            }
            const char *cont = mk_skip_ws(raw);

            if (lsb.len > 0U && lsb.data[lsb.len - 1U] != ' ' && cont[0] != '\0') {
                if (!mk_sb_putc(&lsb, ' ')) {
                    mk_sb_free(&lsb);
                    mk->fatal_error = true;
                    ok = false;
                    break;
                }
            }
            if (!mk_sb_append(&lsb, cont)) {
                mk_sb_free(&lsb);
                mk->fatal_error = true;
                ok = false;
                break;
            }
        }
        if (!ok) {
            break;
        }
        if (lsb.data == NULL) {
            continue;
        }
        mk_strip_comment(lsb.data);
        mk_rtrim_ws(lsb.data);
        const char *trimmed = mk_skip_ws(lsb.data);

        if (trimmed[0] == '\0') {
            mk_sb_free(&lsb);
            continue;
        }

        /* Active recipe section ends once a non-blank, non-tab line arrives. */
        free(cur_tidx);
        free(cur_bidx);
        cur_tidx = NULL;
        cur_bidx = NULL;
        cur_count = 0U;
        replaced_recipe = false;

        /* Macro assignment must be checked BEFORE include/-include (e.g., include = /usr/include). */
        const char *ns = NULL;
        size_t nlen = 0U;
        const char *vs = NULL;
        int op_kind = mk_detect_assignment(trimmed, &ns, &nlen, &vs);

        if (op_kind != 0) {
            if (!mk_apply_assignment(mk, ns, nlen, op_kind, vs, MK_ORIG_FILE)) {
                mk_sb_free(&lsb);
                ok = false;
                break;
            }
            mk_sb_free(&lsb);
            continue;
        }

        /* Handle include / -include directives (not rule lines like 'include : deps'). */
        bool opt_inc = false;
        const char *inc_rest = NULL;

        if (strncmp(trimmed, "include", 7) == 0 && (trimmed[7] == ' ' || trimmed[7] == '\t')) {
            const char *cand = mk_skip_ws(trimmed + 7);

            if (cand[0] != ':') {
                inc_rest = cand;
            }
        } else if (
            strncmp(trimmed, "-include", 8) == 0 && (trimmed[8] == ' ' || trimmed[8] == '\t')
        ) {
            const char *cand = mk_skip_ws(trimmed + 8);

            if (cand[0] != ':') {
                opt_inc = true;
                inc_rest = cand;
            }
        }
        if (inc_rest != NULL) {
            char *exp_files = mk_expand_str(mk, inc_rest, NULL);

            mk_sb_free(&lsb);
            if (exp_files == NULL) {
                ok = false;
                break;
            }
            char **fwords = NULL;
            size_t fcount = 0U;

            if (!mk_split_words(exp_files, &fwords, &fcount)) {
                free(exp_files);
                mk->fatal_error = true;
                ok = false;
                break;
            }
            free(exp_files);
            for (size_t i = 0; i < fcount; ++i) {
                if (!mk_parse_file(mk, fwords[i], opt_inc, inc_depth + 1)) {
                    ok = false;
                    break;
                }
            }
            mk_strlist_free(fwords, fcount);
            if (!ok) {
                break;
            }
            continue;
        }

        bool had_inline = false;

        if (!mk_handle_rule_line(mk, trimmed, &cur_tidx, &cur_bidx, &cur_count, &had_inline)) {
            mk_sb_free(&lsb);
            ok = false;
            break;
        }
        replaced_recipe = had_inline;
        mk_sb_free(&lsb);
    }

    free(cur_tidx);
    free(cur_bidx);
    free(raw);
    return ok;
}

static bool mk_parse_file(struct mk_state *mk, const char *path, bool optional, int inc_depth)
{
    FILE *fp;
    bool ok;

    if (inc_depth > MK_MAX_INCLUDE_DEPTH) {
        (void)fprintf(stderr, "make: include nesting too deep: %s\n", path);
        mk->fatal_error = true;
        return false;
    }
    if (strcmp(path, "-") == 0) {
        return mk_parse_stream(mk, stdin, inc_depth);
    }
    fp = fopen(path, "r");
    if (fp == NULL) {
        if (optional) {
            return true;
        }
        (void)fprintf(stderr, "make: cannot open '%s': %s\n", path, strerror(errno));
        mk->fatal_error = true;
        return false;
    }
    ok = mk_parse_stream(mk, fp, inc_depth);
    (void)fclose(fp);
    return ok;
}

/* ---------- Timestamps & Recipe Execution ---------- */

static bool mk_stat_mtime(const char *path, time_t *sec_out, long *nsec_out)
{
    struct stat st;

    if (stat(path, &st) != 0) {
        return false;
    }
    *sec_out = st.st_mtim.tv_sec;
    *nsec_out = st.st_mtim.tv_nsec;
    return true;
}

static bool mk_mtime_newer(time_t a_sec, long a_nsec, time_t b_sec, long b_nsec)
{
    return a_sec > b_sec || (a_sec == b_sec && a_nsec > b_nsec);
}

static bool mk_touch_file(const char *path)
{
    int fd;

    if (utimensat(AT_FDCWD, path, NULL, 0) == 0) {
        return true;
    }
    if (errno != ENOENT) {
        return false;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0) {
        return false;
    }
    (void)close(fd);
    return true;
}

static bool mk_cmd_contains_make_ref(const char *raw_recipe)
{
    return strstr(raw_recipe, "$(MAKE)") != NULL || strstr(raw_recipe, "${MAKE}") != NULL;
}

static int mk_run_shell_cmd(struct mk_state *mk, const char *cmd)
{
    char *exp_shell = mk_expand_str(mk, "$(SHELL)", NULL);

    if (exp_shell == NULL) {
        return 127;
    }
    const char *shell = exp_shell[0] != '\0' ? exp_shell : "/bin/sh";
    pid_t pid;
    int status = 0;

    (void)fflush(stdout);
    (void)fflush(stderr);
    pid = fork();
    if (pid < 0) {
        (void)fprintf(stderr, "make: fork failed: %s\n", strerror(errno));
        free(exp_shell);
        return 127;
    }
    if (pid == 0) {
        (void)execl(shell, shell, "-c", cmd, (char *)NULL);
        _exit(127);
    }
    free(exp_shell);
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return 127;
        }
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 1;
}

static bool mk_execute_recipes(
    struct mk_state *mk,
    const struct mk_target *t,
    char **recipes,
    size_t recipe_count,
    const struct mk_auto_vars *av
)
{
    if (mk->opt_question) {
        for (size_t i = 0; i < recipe_count; ++i) {
            const char *p = mk_skip_ws(recipes[i]);

            if (*p != '\0') {
                mk->question_needs_build = true;
                return true;
            }
        }
        return true;
    }
    if (mk->opt_touch) {
        if (!t->phony) {
            if (!mk->opt_silent && !mk->global_silent && !t->silent) {
                (void)printf("touch %s\n", t->name);
            }
            if (!mk_touch_file(t->name)) {
                (void)fprintf(stderr, "make: cannot touch '%s': %s\n", t->name, strerror(errno));
                return false;
            }
        }
        return true;
    }

    time_t pre_sec = 0;
    long pre_nsec = 0;
    bool existed_before = !t->phony && mk_stat_mtime(t->name, &pre_sec, &pre_nsec);

    for (size_t i = 0; i < recipe_count; ++i) {
        bool raw_has_make = mk_cmd_contains_make_ref(recipes[i]);
        char *expanded = mk_expand_str(mk, recipes[i], av);

        if (expanded == NULL) {
            return false;
        }
        const char *p = expanded;
        bool silent = mk->opt_silent || mk->global_silent || t->silent;
        bool ignore = mk->opt_ignore || mk->global_ignore || t->ignore;
        bool force_run = raw_has_make;

        while (*p == '@' || *p == '-' || *p == '+' || *p == ' ' || *p == '\t') {
            if (*p == '@') {
                silent = true;
            } else if (*p == '-') {
                ignore = true;
            } else if (*p == '+') {
                force_run = true;
            }
            ++p;
        }
        if (*p == '\0') {
            free(expanded);
            continue;
        }
        if (!silent || mk->opt_dry_run) {
            (void)printf("%s\n", p);
            (void)fflush(stdout);
        }
        if (mk->opt_dry_run && !force_run) {
            free(expanded);
            continue;
        }
        int rc = mk_run_shell_cmd(mk, p);

        free(expanded);
        if (rc != 0) {
            if (ignore) {
                (void)fprintf(stderr, "make: [%s] Error %d (ignored)\n", t->name, rc);
                continue;
            }
            (void)fprintf(stderr, "make: *** [%s] Error %d\n", t->name, rc);
            if (!t->phony && !t->precious && !mk->global_precious) {
                time_t post_sec = 0;
                long post_nsec = 0;

                if (
                    mk_stat_mtime(t->name, &post_sec, &post_nsec)
                    && (!existed_before || mk_mtime_newer(post_sec, post_nsec, pre_sec, pre_nsec))
                ) {
                    (void)unlink(t->name);
                }
            }
            return false;
        }
    }
    return true;
}

/* ---------- Inference Rule Lookup & Target DAG Builder ---------- */

static bool mk_find_inference_rule(
    struct mk_state *mk,
    const char *target_name,
    struct mk_target **rule_out,
    char **src_name_out,
    char **stem_out
)
{
    size_t tlen = strlen(target_name);
    time_t dummy_s;
    long dummy_ns;

    /* 1. Try double-suffix rules .s1.s2 matching target ending in s2. */
    for (size_t j = 0; j < mk->suffix_count; ++j) {
        const char *s2 = mk->suffixes[j];
        size_t l2 = strlen(s2);

        if (tlen <= l2 || strcmp(target_name + (tlen - l2), s2) != 0) {
            continue;
        }
        size_t stem_len = tlen - l2;

        for (size_t i = 0; i < mk->suffix_count; ++i) {
            const char *s1 = mk->suffixes[i];
            size_t l1 = strlen(s1);
            struct mk_sbuf rname = {0};

            if (!mk_sb_append_n(&rname, s1, l1) || !mk_sb_append_n(&rname, s2, l2)) {
                mk_sb_free(&rname);
                return false;
            }
            struct mk_target *rt = mk_find_target(mk, rname.data);

            mk_sb_free(&rname);
            if (rt == NULL || rt->block_count == 0U || !rt->blocks[0].has_recipe) {
                continue;
            }
            struct mk_sbuf cand = {0};

            if (!mk_sb_append_n(&cand, target_name, stem_len) || !mk_sb_append_n(&cand, s1, l1)) {
                mk_sb_free(&cand);
                return false;
            }
            if (mk_find_target(mk, cand.data) != NULL || mk_stat_mtime(cand.data, &dummy_s, &dummy_ns)) {
                char *stem = du_strndup(target_name, stem_len);

                if (stem == NULL) {
                    mk_sb_free(&cand);
                    return false;
                }
                *rule_out = rt;
                *src_name_out = cand.data;
                *stem_out = stem;
                return true;
            }
            mk_sb_free(&cand);
        }
    }

    /* 2. Try single-suffix rules .s1 for suffixless targets. */
    for (size_t i = 0; i < mk->suffix_count; ++i) {
        const char *s1 = mk->suffixes[i];
        size_t l1 = strlen(s1);
        struct mk_target *rt = mk_find_target(mk, s1);

        if (rt == NULL || rt->block_count == 0U || !rt->blocks[0].has_recipe) {
            continue;
        }
        struct mk_sbuf cand = {0};

        if (!mk_sb_append_n(&cand, target_name, tlen) || !mk_sb_append_n(&cand, s1, l1)) {
            mk_sb_free(&cand);
            return false;
        }
        if (mk_find_target(mk, cand.data) != NULL || mk_stat_mtime(cand.data, &dummy_s, &dummy_ns)) {
            char *stem = du_strdup(target_name);

            if (stem == NULL) {
                mk_sb_free(&cand);
                return false;
            }
            *rule_out = rt;
            *src_name_out = cand.data;
            *stem_out = stem;
            return true;
        }
        mk_sb_free(&cand);
    }
    return false;
}

static bool mk_sbuf_has_word(const struct mk_sbuf *sb, const char *word)
{
    if (sb->data == NULL || sb->len == 0U || word == NULL) {
        return false;
    }
    size_t wlen = strlen(word);
    const char *p = sb->data;

    while (*p != '\0') {
        while (*p == ' ') ++p;
        const char *start = p;

        while (*p != '\0' && *p != ' ') ++p;
        if ((size_t)(p - start) == wlen && memcmp(start, word, wlen) == 0) {
            return true;
        }
    }
    return false;
}

static bool mk_build_target(struct mk_state *mk, const char *name, bool *rebuilt_out)
{
    struct mk_target *t = mk_find_target(mk, name);
    time_t t_sec = 0;
    long t_nsec = 0;
    bool exists = false;

    *rebuilt_out = false;
    if (mk->fatal_error || (mk->opt_question && mk->question_needs_build)) {
        return !mk->fatal_error;
    }

    if (t == NULL) {
        struct mk_target *inf_rule = NULL;
        char *inf_src = NULL;
        char *inf_stem = NULL;

        if (mk_find_inference_rule(mk, name, &inf_rule, &inf_src, &inf_stem)) {
            t = mk_get_or_create_target(mk, name);
            if (t == NULL) {
                free(inf_src);
                free(inf_stem);
                mk->fatal_error = true;
                return false;
            }
            /* Fall through with newly created target; inference will match below. */
            free(inf_src);
            free(inf_stem);
        } else {
            if (mk_stat_mtime(name, &t_sec, &t_nsec)) {
                return true;
            }
            struct mk_target *def = mk_find_target(mk, ".DEFAULT");

            if (def != NULL && def->block_count > 0U && def->blocks[0].has_recipe) {
                struct mk_target tmp;
                struct mk_auto_vars av = {
                    .target = name,
                    .first_prereq = name,
                    .stem = name,
                    .newer_prereqs = "",
                    .all_prereqs = "",
                };

                memset(&tmp, 0, sizeof(tmp));
                tmp.name = (char *)name;
                if (!mk_execute_recipes(
                        mk, &tmp, def->blocks[0].recipes, def->blocks[0].recipe_count, &av
                    )) {
                    mk->any_failed = true;
                    return false;
                }
                *rebuilt_out = true;
                return true;
            }
            (void)fprintf(stderr, "make: no rule to make target '%s'\n", name);
            mk->any_failed = true;
            return false;
        }
    }

    if (t->visit == MK_VISIT_ACTIVE) {
        (void)fprintf(stderr, "make: circular dependency detected involving '%s'\n", t->name);
        mk->fatal_error = true;
        mk->any_failed = true;
        return false;
    }
    if (t->visit == MK_VISIT_DONE) {
        *rebuilt_out = t->rebuilt;
        return !t->failed;
    }
    t->visit = MK_VISIT_ACTIVE;

    /* Snapshot index (not pointer!) since recursive inference builds may realloc mk->targets. */
    size_t tidx = (size_t)(t - mk->targets);
    bool target_ok = true;
    bool target_rebuilt = false;

    if (mk->targets[tidx].double_colon) {
        size_t nb = mk->targets[tidx].block_count;

        for (size_t b = 0; b < nb; ++b) {
            struct mk_sbuf newer_sb = {0};
            struct mk_sbuf all_sb = {0};
            bool block_needs = false;
            bool prereq_failed = false;

            exists = !mk->targets[tidx].phony
                && mk_stat_mtime(mk->targets[tidx].name, &t_sec, &t_nsec);
            if (!exists || mk->targets[tidx].phony || mk->targets[tidx].blocks[b].prereq_count == 0U) {
                block_needs = true;
            }
            size_t np = mk->targets[tidx].blocks[b].prereq_count;
            char *first_p = np > 0U ? du_strdup(mk->targets[tidx].blocks[b].prereqs[0]) : NULL;

            for (size_t p = 0; p < np; ++p) {
                char *pname = du_strdup(mk->targets[tidx].blocks[b].prereqs[p]);
                bool pre_rebuilt = false;

                if (pname == NULL) {
                    mk->fatal_error = true;
                    prereq_failed = true;
                    break;
                }
                if (!mk_build_target(mk, pname, &pre_rebuilt)) {
                    prereq_failed = true;
                    free(pname);
                    if (!mk->opt_keep_going) {
                        break;
                    }
                    continue;
                }
                if (mk->opt_question && mk->question_needs_build) {
                    free(pname);
                    break;
                }
                time_t p_sec = 0;
                long p_nsec = 0;
                bool p_exists = mk_stat_mtime(pname, &p_sec, &p_nsec);
                bool p_newer = pre_rebuilt || !exists
                    || (p_exists && mk_mtime_newer(p_sec, p_nsec, t_sec, t_nsec));

                if (p_newer) {
                    block_needs = true;
                    if (!mk_sbuf_has_word(&newer_sb, pname)) {
                        if (newer_sb.len > 0U) (void)mk_sb_putc(&newer_sb, ' ');
                        (void)mk_sb_append(&newer_sb, pname);
                    }
                }
                if (!mk_sbuf_has_word(&all_sb, pname)) {
                    if (all_sb.len > 0U) (void)mk_sb_putc(&all_sb, ' ');
                    (void)mk_sb_append(&all_sb, pname);
                }
                free(pname);
            }
            if (prereq_failed) {
                target_ok = false;
                free(first_p);
                mk_sb_free(&newer_sb);
                mk_sb_free(&all_sb);
                if (!mk->opt_keep_going) {
                    break;
                }
                continue;
            }
            if (block_needs && mk->targets[tidx].blocks[b].has_recipe) {
                struct mk_auto_vars av = {
                    .target = mk->targets[tidx].name,
                    .first_prereq = first_p != NULL ? first_p : "",
                    .stem = mk->targets[tidx].name,
                    .newer_prereqs = newer_sb.data != NULL ? newer_sb.data : "",
                    .all_prereqs = all_sb.data != NULL ? all_sb.data : "",
                };

                if (!mk_execute_recipes(
                        mk,
                        &mk->targets[tidx],
                        mk->targets[tidx].blocks[b].recipes,
                        mk->targets[tidx].blocks[b].recipe_count,
                        &av
                    )) {
                    target_ok = false;
                    mk->any_failed = true;
                } else {
                    target_rebuilt = true;
                }
            }
            free(first_p);
            mk_sb_free(&newer_sb);
            mk_sb_free(&all_sb);
            if (!target_ok && !mk->opt_keep_going) {
                break;
            }
        }
    } else {
        struct mk_sbuf newer_sb = {0};
        struct mk_sbuf all_sb = {0};
        bool needs_build = false;
        bool prereq_failed = false;
        bool has_explicit_recipe =
            mk->targets[tidx].block_count > 0U && mk->targets[tidx].blocks[0].has_recipe;

        char *inf_src = NULL;
        char *inf_stem = NULL;
        char *inf_rule_name = NULL;

        if (!has_explicit_recipe && !mk->targets[tidx].phony) {
            struct mk_target *inf_rt = NULL;

            if (mk_find_inference_rule(mk, mk->targets[tidx].name, &inf_rt, &inf_src, &inf_stem)) {
                inf_rule_name = du_strdup(inf_rt->name);
            }
        }

        exists = !mk->targets[tidx].phony
            && mk_stat_mtime(mk->targets[tidx].name, &t_sec, &t_nsec);
        if (!exists || mk->targets[tidx].phony) {
            needs_build = true;
        }

        /* Build implicit prerequisite first if using an inference rule. */
        if (inf_src != NULL) {
            bool pre_rebuilt = false;

            if (!mk_build_target(mk, inf_src, &pre_rebuilt)) {
                prereq_failed = true;
            } else if (!(mk->opt_question && mk->question_needs_build)) {
                time_t p_sec = 0;
                long p_nsec = 0;
                bool p_exists = mk_stat_mtime(inf_src, &p_sec, &p_nsec);
                bool p_newer = pre_rebuilt || !exists
                    || (p_exists && mk_mtime_newer(p_sec, p_nsec, t_sec, t_nsec));

                if (p_newer) {
                    needs_build = true;
                    (void)mk_sb_append(&newer_sb, inf_src);
                }
                (void)mk_sb_append(&all_sb, inf_src);
            }
        }

        size_t np = mk->targets[tidx].block_count > 0U
            ? mk->targets[tidx].blocks[0].prereq_count : 0U;
        char *first_p = inf_src != NULL
            ? du_strdup(inf_src)
            : (np > 0U ? du_strdup(mk->targets[tidx].blocks[0].prereqs[0]) : NULL);

        if (!prereq_failed || mk->opt_keep_going) {
            for (size_t p = 0; p < np; ++p) {
                char *pname = du_strdup(mk->targets[tidx].blocks[0].prereqs[p]);
                bool pre_rebuilt = false;

                if (pname == NULL) {
                    mk->fatal_error = true;
                    prereq_failed = true;
                    break;
                }
                if (!mk_build_target(mk, pname, &pre_rebuilt)) {
                    prereq_failed = true;
                    free(pname);
                    if (!mk->opt_keep_going) {
                        break;
                    }
                    continue;
                }
                if (mk->opt_question && mk->question_needs_build) {
                    free(pname);
                    break;
                }
                time_t p_sec = 0;
                long p_nsec = 0;
                bool p_exists = mk_stat_mtime(pname, &p_sec, &p_nsec);
                bool p_newer = pre_rebuilt || !exists
                    || (p_exists && mk_mtime_newer(p_sec, p_nsec, t_sec, t_nsec));

                if (p_newer) {
                    needs_build = true;
                    if (!mk_sbuf_has_word(&newer_sb, pname)) {
                        if (newer_sb.len > 0U) (void)mk_sb_putc(&newer_sb, ' ');
                        (void)mk_sb_append(&newer_sb, pname);
                    }
                }
                if (!mk_sbuf_has_word(&all_sb, pname)) {
                    if (all_sb.len > 0U) (void)mk_sb_putc(&all_sb, ' ');
                    (void)mk_sb_append(&all_sb, pname);
                }
                free(pname);
            }
        }

        if (prereq_failed) {
            target_ok = false;
        } else if (needs_build && !(mk->opt_question && mk->question_needs_build)) {
            char **recipes = NULL;
            size_t rcount = 0U;

            if (has_explicit_recipe) {
                recipes = mk->targets[tidx].blocks[0].recipes;
                rcount = mk->targets[tidx].blocks[0].recipe_count;
            } else if (inf_rule_name != NULL) {
                struct mk_target *rt = mk_find_target(mk, inf_rule_name);

                if (rt != NULL && rt->block_count > 0U) {
                    recipes = rt->blocks[0].recipes;
                    rcount = rt->blocks[0].recipe_count;
                }
            }
            if (rcount > 0U) {
                struct mk_auto_vars av = {
                    .target = mk->targets[tidx].name,
                    .first_prereq = first_p != NULL ? first_p : "",
                    .stem = inf_stem != NULL ? inf_stem : mk->targets[tidx].name,
                    .newer_prereqs = newer_sb.data != NULL ? newer_sb.data : "",
                    .all_prereqs = all_sb.data != NULL ? all_sb.data : "",
                };

                if (!mk_execute_recipes(mk, &mk->targets[tidx], recipes, rcount, &av)) {
                    target_ok = false;
                    mk->any_failed = true;
                } else {
                    target_rebuilt = true;
                }
            } else if (!exists && !mk->targets[tidx].phony && !mk->targets[tidx].explicit_rule) {
                (void)fprintf(
                    stderr, "make: no rule to make target '%s'\n", mk->targets[tidx].name
                );
                target_ok = false;
                mk->any_failed = true;
            } else if (mk->targets[tidx].phony || needs_build) {
                target_rebuilt = !exists || mk->targets[tidx].phony;
            }
        }
        free(first_p);
        free(inf_src);
        free(inf_stem);
        free(inf_rule_name);
        mk_sb_free(&newer_sb);
        mk_sb_free(&all_sb);
    }

    mk->targets[tidx].visit = MK_VISIT_DONE;
    mk->targets[tidx].rebuilt = target_rebuilt;
    mk->targets[tidx].failed = !target_ok;
    *rebuilt_out = target_rebuilt;
    return target_ok;
}

static void mk_print_database(const struct mk_state *mk)
{
    (void)printf("# Macros\n");
    for (size_t i = 0; i < mk->macro_count; ++i) {
        (void)printf("%s = %s\n", mk->macros[i].name, mk->macros[i].value);
    }
    (void)printf("\n# Targets\n");
    for (size_t i = 0; i < mk->target_count; ++i) {
        const struct mk_target *t = &mk->targets[i];

        for (size_t b = 0; b < t->block_count; ++b) {
            (void)printf("%s%s", t->name, t->double_colon ? "::" : ":");
            for (size_t p = 0; p < t->blocks[b].prereq_count; ++p) {
                (void)printf(" %s", t->blocks[b].prereqs[p]);
            }
            (void)printf("\n");
            for (size_t r = 0; r < t->blocks[b].recipe_count; ++r) {
                (void)printf("\t%s\n", t->blocks[b].recipes[r]);
            }
        }
    }
}

static void mk_init_builtins(struct mk_state *mk, const char *argv0)
{
    (void)mk_set_macro(
        mk, "MAKE", 4U, (argv0 != NULL && argv0[0] != '\0') ? argv0 : "make", MK_ORIG_DEFAULT, true
    );
    (void)mk_set_macro(mk, "SHELL", 5U, "/bin/sh", MK_ORIG_DEFAULT, true);
    (void)mk_set_macro(mk, "CC", 2U, "c17", MK_ORIG_DEFAULT, false);
    (void)mk_set_macro(mk, "LEX", 3U, "lex", MK_ORIG_DEFAULT, false);
    (void)mk_set_macro(mk, "YACC", 4U, "yacc", MK_ORIG_DEFAULT, false);
    (void)mk_set_macro(mk, "AR", 2U, "ar", MK_ORIG_DEFAULT, false);

    if (mk->opt_no_builtin) {
        return;
    }
    (void)mk_add_suffix(mk, ".o", 2U);
    (void)mk_add_suffix(mk, ".c", 2U);
    (void)mk_add_suffix(mk, ".y", 2U);
    (void)mk_add_suffix(mk, ".l", 2U);
    (void)mk_add_suffix(mk, ".s", 2U);
    (void)mk_add_suffix(mk, ".sh", 3U);
    (void)mk_add_suffix(mk, ".out", 4U);

    struct mk_target *co = mk_get_or_create_target(mk, ".c.o");

    if (co != NULL) {
        struct mk_rule_block *blk = mk_target_add_block(co);

        if (blk != NULL) {
            blk->has_recipe = true;
            const char *cmd = "$(CC) $(CFLAGS) -c $<";
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, cmd, strlen(cmd));
        }
    }
    struct mk_target *yc = mk_get_or_create_target(mk, ".y.c");

    if (yc != NULL) {
        struct mk_rule_block *blk = mk_target_add_block(yc);

        if (blk != NULL) {
            blk->has_recipe = true;
            const char *c1 = "$(YACC) $(YFLAGS) $<";
            const char *c2 = "mv -f y.tab.c $@";
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c1, strlen(c1));
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c2, strlen(c2));
        }
    }
    struct mk_target *yo = mk_get_or_create_target(mk, ".y.o");

    if (yo != NULL) {
        struct mk_rule_block *blk = mk_target_add_block(yo);

        if (blk != NULL) {
            blk->has_recipe = true;
            const char *c1 = "$(YACC) $(YFLAGS) $<";
            const char *c2 = "$(CC) $(CFLAGS) -c y.tab.c";
            const char *c3 = "rm -f y.tab.c";
            const char *c4 = "mv -f y.tab.o $@";
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c1, strlen(c1));
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c2, strlen(c2));
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c3, strlen(c3));
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c4, strlen(c4));
        }
    }
    struct mk_target *lc = mk_get_or_create_target(mk, ".l.c");

    if (lc != NULL) {
        struct mk_rule_block *blk = mk_target_add_block(lc);

        if (blk != NULL) {
            blk->has_recipe = true;
            const char *c1 = "$(LEX) $(LFLAGS) $<";
            const char *c2 = "mv -f lex.yy.c $@";
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c1, strlen(c1));
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c2, strlen(c2));
        }
    }
    struct mk_target *lo = mk_get_or_create_target(mk, ".l.o");

    if (lo != NULL) {
        struct mk_rule_block *blk = mk_target_add_block(lo);

        if (blk != NULL) {
            blk->has_recipe = true;
            const char *c1 = "$(LEX) $(LFLAGS) $<";
            const char *c2 = "$(CC) $(CFLAGS) -c lex.yy.c";
            const char *c3 = "rm -f lex.yy.c";
            const char *c4 = "mv -f lex.yy.o $@";
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c1, strlen(c1));
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c2, strlen(c2));
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c3, strlen(c3));
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, c4, strlen(c4));
        }
    }
    struct mk_target *sh = mk_get_or_create_target(mk, ".sh");

    if (sh != NULL) {
        struct mk_rule_block *blk = mk_target_add_block(sh);

        if (blk != NULL) {
            blk->has_recipe = true;
            const char *cmd = "cp $< $@ && chmod a+x $@";
            (void)mk_strlist_push(&blk->recipes, &blk->recipe_count, &blk->recipe_cap, cmd, strlen(cmd));
        }
    }
}

static void mk_destroy(struct mk_state *mk)
{
    for (size_t i = 0; i < mk->macro_count; ++i) {
        free(mk->macros[i].name);
        free(mk->macros[i].value);
    }
    free(mk->macros);
    for (size_t i = 0; i < mk->target_count; ++i) {
        free(mk->targets[i].name);
        for (size_t b = 0; b < mk->targets[i].block_count; ++b) {
            mk_strlist_free(mk->targets[i].blocks[b].prereqs, mk->targets[i].blocks[b].prereq_count);
            mk_strlist_free(mk->targets[i].blocks[b].recipes, mk->targets[i].blocks[b].recipe_count);
        }
        free(mk->targets[i].blocks);
    }
    free(mk->targets);
    mk_clear_suffixes(mk);
    free(mk->default_target);
    free(mk);
}

struct mk_saved_env {
    char *name;
    char *old_val;
    bool had_old;
};

static bool mk_save_and_setenv(
    struct mk_saved_env **saved_io,
    size_t *count_io,
    size_t *cap_io,
    const char *name,
    const char *val
)
{
    for (size_t i = 0; i < *count_io; ++i) {
        if (strcmp((*saved_io)[i].name, name) == 0) {
            return setenv(name, val, 1) == 0;
        }
    }
    if (*count_io >= *cap_io) {
        size_t ncap = *cap_io == 0U ? 8U : (*cap_io) * 2U;
        struct mk_saved_env *ns =
            (struct mk_saved_env *)realloc(*saved_io, ncap * sizeof(*ns));

        if (ns == NULL) {
            return false;
        }
        *saved_io = ns;
        *cap_io = ncap;
    }
    const char *prev = getenv(name);
    char *ncopy = du_strdup(name);
    char *pcopy = prev != NULL ? du_strdup(prev) : NULL;

    if (ncopy == NULL || (prev != NULL && pcopy == NULL)) {
        free(ncopy);
        free(pcopy);
        return false;
    }
    (*saved_io)[(*count_io)++] = (struct mk_saved_env){
        .name = ncopy,
        .old_val = pcopy,
        .had_old = (prev != NULL),
    };
    return setenv(name, val, 1) == 0;
}

static void mk_restore_saved_env(struct mk_saved_env *saved, size_t count)
{
    for (size_t i = count; i > 0U; --i) {
        struct mk_saved_env *e = &saved[i - 1U];

        if (e->had_old) {
            (void)setenv(e->name, e->old_val, 1);
        } else {
            (void)unsetenv(e->name);
        }
        free(e->name);
        free(e->old_val);
    }
    free(saved);
}

static void mk_parse_makeflags_env(struct mk_state *mk)
{
    const char *mf = getenv("MAKEFLAGS");

    if (mf == NULL || mf[0] == '\0') {
        return;
    }
    const char *p = mk_skip_ws(mf);
    bool first_tok = true;
    bool skip_next_arg = false;

    while (*p != '\0') {
        const char *start = p;

        while (*p != '\0' && !isspace((unsigned char)*p)) {
            ++p;
        }
        size_t len = (size_t)(p - start);

        p = mk_skip_ws(p);
        if (len == 0U) {
            continue;
        }
        if (skip_next_arg) {
            skip_next_arg = false;
            first_tok = false;
            continue;
        }
        /* Stop flag parsing at '--', macro assignments, or non-option words after first token. */
        if (len == 2U && start[0] == '-' && start[1] == '-') {
            break;
        }
        if (memchr(start, '=', len) != NULL) {
            break;
        }
        if (len > 2U && start[0] == '-' && start[1] == '-') {
            first_tok = false;
            continue;
        }
        if (!first_tok && start[0] != '-') {
            break;
        }
        size_t k = (start[0] == '-') ? 1U : 0U;

        for (; k < len; ++k) {
            char opt = start[k];

            if (opt == 'f' || opt == 'C') {
                if (k + 1U == len) {
                    skip_next_arg = true;
                }
                break;
            }
            if (opt == 'n') mk->opt_dry_run = true;
            else if (opt == 's') mk->opt_silent = true;
            else if (opt == 'i') mk->opt_ignore = true;
            else if (opt == 'k') mk->opt_keep_going = true;
            else if (opt == 'q') mk->opt_question = true;
            else if (opt == 't') mk->opt_touch = true;
            else if (opt == 'e') mk->opt_env_override = true;
            else if (opt == 'r') mk->opt_no_builtin = true;
        }
        first_tok = false;
    }
}

int du_cmd_make(int argc, char **argv)
{
    struct mk_state *mk = (struct mk_state *)calloc(1U, sizeof(*mk));
    char **makefiles = NULL;
    size_t mf_count = 0U;
    size_t mf_cap = 0U;
    char **cli_targets = NULL;
    size_t ct_count = 0U;
    size_t ct_cap = 0U;
    char **cli_assigns = NULL;
    size_t ca_count = 0U;
    size_t ca_cap = 0U;
    struct mk_saved_env *saved_env = NULL;
    size_t saved_env_count = 0U;
    size_t saved_env_cap = 0U;
    int orig_cwd = -1;
    int exit_code = 0;
    bool opts_done = false;

    if (mk == NULL) {
        (void)fprintf(stderr, "make: out of memory\n");
        return 2;
    }

    mk_parse_makeflags_env(mk);

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];

        if (!opts_done && strcmp(arg, "--") == 0) {
            opts_done = true;
            continue;
        }
        if (!opts_done && arg[0] == '-' && arg[1] != '\0') {
            for (size_t k = 1U; arg[k] != '\0'; ++k) {
                char opt = arg[k];

                if (opt == 'f' || opt == 'C') {
                    const char *val = (arg[k + 1U] != '\0') ? (arg + k + 1U) : NULL;

                    if (val == NULL) {
                        if (i + 1 >= argc) {
                            (void)fprintf(stderr, "make: option -%c requires an argument\n", opt);
                            exit_code = 2;
                            goto cleanup;
                        }
                        val = argv[++i];
                    }
                    if (opt == 'f') {
                        if (!mk_strlist_push(&makefiles, &mf_count, &mf_cap, val, strlen(val))) {
                            exit_code = 2;
                            goto cleanup;
                        }
                    } else {
                        if (orig_cwd < 0) {
                            orig_cwd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                        }
                        if (chdir(val) != 0) {
                            (void)fprintf(
                                stderr, "make: cannot chdir to '%s': %s\n", val, strerror(errno)
                            );
                            exit_code = 2;
                            goto cleanup;
                        }
                    }
                    break;
                } else if (opt == 'n') {
                    mk->opt_dry_run = true;
                } else if (opt == 's') {
                    mk->opt_silent = true;
                } else if (opt == 'i') {
                    mk->opt_ignore = true;
                } else if (opt == 'k') {
                    mk->opt_keep_going = true;
                } else if (opt == 'q') {
                    mk->opt_question = true;
                } else if (opt == 't') {
                    mk->opt_touch = true;
                } else if (opt == 'e') {
                    mk->opt_env_override = true;
                } else if (opt == 'r') {
                    mk->opt_no_builtin = true;
                } else if (opt == 'p') {
                    mk->opt_print_db = true;
                } else {
                    (void)fprintf(stderr, "make: unknown option -%c\n", opt);
                    exit_code = 2;
                    goto cleanup;
                }
            }
            continue;
        }
        if (strchr(arg, '=') != NULL && arg[0] != '=') {
            if (!mk_strlist_push(&cli_assigns, &ca_count, &ca_cap, arg, strlen(arg))) {
                exit_code = 2;
                goto cleanup;
            }
        } else {
            if (!mk_strlist_push(&cli_targets, &ct_count, &ct_cap, arg, strlen(arg))) {
                exit_code = 2;
                goto cleanup;
            }
        }
    }

    mk_init_builtins(mk, argc > 0 ? argv[0] : "make");

    /* Export active POSIX flags into MAKEFLAGS (macro + environment) for recursive $(MAKE). */
    {
        char mflags[16];
        size_t pos = 0U;

        if (mk->opt_env_override) mflags[pos++] = 'e';
        if (mk->opt_ignore) mflags[pos++] = 'i';
        if (mk->opt_keep_going) mflags[pos++] = 'k';
        if (mk->opt_dry_run) mflags[pos++] = 'n';
        if (mk->opt_question) mflags[pos++] = 'q';
        if (mk->opt_no_builtin) mflags[pos++] = 'r';
        if (mk->opt_silent) mflags[pos++] = 's';
        if (mk->opt_touch) mflags[pos++] = 't';
        mflags[pos] = '\0';
        (void)mk_set_macro(mk, "MAKEFLAGS", 9U, mflags, MK_ORIG_DEFAULT, true);
        if (!mk_save_and_setenv(&saved_env, &saved_env_count, &saved_env_cap, "MAKEFLAGS", mflags)) {
            exit_code = 2;
            goto cleanup;
        }
    }

    /* Apply command-line NAME=VALUE macro overrides before parsing Makefiles. */
    for (size_t i = 0; i < ca_count; ++i) {
        const char *ns = NULL;
        size_t nlen = 0U;
        const char *vs = NULL;
        int op_kind = mk_detect_assignment(cli_assigns[i], &ns, &nlen, &vs);

        if (op_kind == 0 || !mk_apply_assignment(mk, ns, nlen, op_kind, vs, MK_ORIG_CMDLINE)) {
            exit_code = 2;
            goto cleanup;
        }
        /* Export command-line macro overrides (except expanded SHELL) for recursive $(MAKE). */
        {
            struct mk_sbuf exp_n = {0};

            if (mk_expand_into(mk, ns, nlen, NULL, 0, &exp_n)
                && exp_n.data != NULL && exp_n.len > 0U) {
                struct mk_macro *m = mk_find_macro(mk, exp_n.data, exp_n.len);

                if (m != NULL && strcmp(m->name, "SHELL") != 0) {
                    (void)mk_save_and_setenv(
                        &saved_env, &saved_env_count, &saved_env_cap, m->name, m->value
                    );
                }
            }
            mk_sb_free(&exp_n);
        }
    }

    if (mf_count > 0U) {
        for (size_t i = 0; i < mf_count; ++i) {
            if (!mk_parse_file(mk, makefiles[i], false, 0)) {
                exit_code = 2;
                goto cleanup;
            }
        }
    } else {
        struct stat st;

        if (stat("makefile", &st) == 0) {
            if (!mk_parse_file(mk, "makefile", false, 0)) {
                exit_code = 2;
                goto cleanup;
            }
        } else if (stat("Makefile", &st) == 0) {
            if (!mk_parse_file(mk, "Makefile", false, 0)) {
                exit_code = 2;
                goto cleanup;
            }
        } else if (ct_count == 0U && !mk->opt_print_db) {
            (void)fprintf(stderr, "make: no targets and no makefile found\n");
            exit_code = 2;
            goto cleanup;
        }
    }

    if (mk->opt_print_db) {
        mk_print_database(mk);
    }

    if (ct_count > 0U) {
        for (size_t i = 0; i < ct_count; ++i) {
            bool rebuilt = false;

            if (!mk_build_target(mk, cli_targets[i], &rebuilt)) {
                if (!mk->opt_keep_going || mk->fatal_error) {
                    break;
                }
            }
            if (mk->opt_question && mk->question_needs_build) {
                break;
            }
        }
    } else if (mk->default_target != NULL) {
        bool rebuilt = false;

        (void)mk_build_target(mk, mk->default_target, &rebuilt);
    } else if (!mk->opt_print_db) {
        (void)fprintf(stderr, "make: no targets\n");
        exit_code = 2;
        goto cleanup;
    }

    if (mk->fatal_error || mk->any_failed) {
        exit_code = mk->opt_question ? 2 : 1;
    } else if (mk->opt_question && mk->question_needs_build) {
        exit_code = 1;
    } else {
        exit_code = 0;
    }

cleanup:
    mk_restore_saved_env(saved_env, saved_env_count);
    if (orig_cwd >= 0) {
        (void)fchdir(orig_cwd);
        (void)close(orig_cwd);
    }
    mk_strlist_free(makefiles, mf_count);
    mk_strlist_free(cli_targets, ct_count);
    mk_strlist_free(cli_assigns, ca_count);
    mk_destroy(mk);
    return exit_code;
}
