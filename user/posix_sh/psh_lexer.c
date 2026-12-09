#include "user/posix_sh/psh_core.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

struct lex_buf {
    char *data;
    size_t len;
    size_t cap;
};

struct lex_hdoc_pending {
    size_t tok_idx;
    char *delim;
    bool strip_tabs;
    bool quoted;
};

static bool lex_buf_push(struct lex_buf *b, char ch)
{
    if (b->len + 1U >= b->cap) {
        size_t next_cap = b->cap == 0 ? 64U : (b->cap * 2U);
        char *grown = (char *)realloc(b->data, next_cap);

        if (grown == NULL) {
            return false;
        }
        b->data = grown;
        b->cap = next_cap;
    }
    b->data[b->len++] = ch;
    b->data[b->len] = '\0';
    return true;
}

static bool lex_buf_push_mem(struct lex_buf *b, const char *s, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (!lex_buf_push(b, s[i])) {
            return false;
        }
    }
    return true;
}

static bool lex_push_token(struct psh_tokens *out, enum psh_tok_kind kind, const char *s, size_t len)
{
    char *copy = NULL;

    if (out->count == out->cap) {
        size_t next_cap = out->cap == 0 ? 32U : out->cap * 2U;
        struct psh_token *grown = (struct psh_token *)realloc(
            out->items, next_cap * sizeof(*grown)
        );

        if (grown == NULL) {
            return false;
        }
        out->items = grown;
        out->cap = next_cap;
    }
    if (s != NULL) {
        copy = (char *)malloc(len + 1U);
        if (copy == NULL) {
            return false;
        }
        if (len > 0) {
            memcpy(copy, s, len);
        }
        copy[len] = '\0';
    }
    out->items[out->count].kind = kind;
    out->items[out->count].text = copy;
    out->items[out->count].heredoc_body = NULL;
    out->items[out->count].heredoc_quoted = false;
    ++out->count;
    return true;
}

static bool lex_is_op_start(char c)
{
    return c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '<' || c == '>';
}

static bool lex_all_digits(const char *s, size_t len)
{
    if (len == 0) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!isdigit((unsigned char)s[i])) {
            return false;
        }
    }
    return true;
}

static enum psh_lex_status lex_scan_squote(const char **pp, struct lex_buf *b)
{
    const char *p = *pp;

    if (!lex_buf_push(b, '\'')) {
        return PSH_LEX_OOM;
    }
    ++p;
    while (*p != '\0' && *p != '\'') {
        if (!lex_buf_push(b, *p)) {
            return PSH_LEX_OOM;
        }
        ++p;
    }
    if (*p != '\'') {
        return PSH_LEX_SYNTAX;
    }
    if (!lex_buf_push(b, '\'')) {
        return PSH_LEX_OOM;
    }
    *pp = p + 1;
    return PSH_LEX_OK;
}

static enum psh_lex_status lex_scan_dollar_brace(
    const char **pp, struct lex_buf *b, int depth, bool in_dquote
);
static enum psh_lex_status lex_scan_dollar_paren(const char **pp, struct lex_buf *b, int depth);
static enum psh_lex_status lex_scan_arith(const char **pp, struct lex_buf *b, int depth);
static enum psh_lex_status lex_scan_backtick(const char **pp, struct lex_buf *b);

static enum psh_lex_status lex_scan_dquote(const char **pp, struct lex_buf *b, int depth)
{
    const char *p = *pp;

    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return PSH_LEX_SYNTAX;
    }
    if (!lex_buf_push(b, '"')) {
        return PSH_LEX_OOM;
    }
    ++p;
    while (*p != '\0' && *p != '"') {
        if (*p == '\\') {
            if (p[1] == '\n') {
                p += 2;
                continue;
            }
            if (p[1] == '\0') {
                return PSH_LEX_SYNTAX;
            }
            if (!lex_buf_push(b, '\\') || !lex_buf_push(b, p[1])) {
                return PSH_LEX_OOM;
            }
            p += 2;
            continue;
        }
        if (*p == '$' && p[1] == '{') {
            enum psh_lex_status st = lex_scan_dollar_brace(&p, b, depth + 1, true);

            if (st != PSH_LEX_OK) {
                return st;
            }
            continue;
        }
        if (*p == '$' && p[1] == '(' && p[2] == '(') {
            enum psh_lex_status st = lex_scan_arith(&p, b, depth + 1);

            if (st != PSH_LEX_OK) {
                return st;
            }
            continue;
        }
        if (*p == '$' && p[1] == '(') {
            enum psh_lex_status st = lex_scan_dollar_paren(&p, b, depth + 1);

            if (st != PSH_LEX_OK) {
                return st;
            }
            continue;
        }
        if (*p == '`') {
            enum psh_lex_status st = lex_scan_backtick(&p, b);

            if (st != PSH_LEX_OK) {
                return st;
            }
            continue;
        }
        if (!lex_buf_push(b, *p)) {
            return PSH_LEX_OOM;
        }
        ++p;
    }
    if (*p != '"') {
        return PSH_LEX_SYNTAX;
    }
    if (!lex_buf_push(b, '"')) {
        return PSH_LEX_OOM;
    }
    *pp = p + 1;
    return PSH_LEX_OK;
}

static enum psh_lex_status lex_scan_backtick(const char **pp, struct lex_buf *b)
{
    const char *p = *pp;

    if (!lex_buf_push(b, '`')) {
        return PSH_LEX_OOM;
    }
    ++p;
    while (*p != '\0' && *p != '`') {
        if (*p == '\\') {
            if (p[1] == '\n') {
                p += 2;
                continue;
            }
            if (p[1] == '\0') {
                return PSH_LEX_SYNTAX;
            }
            if (!lex_buf_push(b, '\\') || !lex_buf_push(b, p[1])) {
                return PSH_LEX_OOM;
            }
            p += 2;
            continue;
        }
        if (!lex_buf_push(b, *p)) {
            return PSH_LEX_OOM;
        }
        ++p;
    }
    if (*p != '`') {
        return PSH_LEX_SYNTAX;
    }
    if (!lex_buf_push(b, '`')) {
        return PSH_LEX_OOM;
    }
    *pp = p + 1;
    return PSH_LEX_OK;
}

static enum psh_lex_status lex_scan_dollar_brace(
    const char **pp, struct lex_buf *b, int depth, bool in_dquote
)
{
    const char *p = *pp;

    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return PSH_LEX_SYNTAX;
    }
    if (!lex_buf_push(b, '$') || !lex_buf_push(b, '{')) {
        return PSH_LEX_OOM;
    }
    p += 2;
    while (*p != '\0' && *p != '}') {
        if (*p == '\\') {
            if (p[1] == '\n') {
                p += 2;
                continue;
            }
            if (p[1] == '\0') {
                return PSH_LEX_SYNTAX;
            }
            if (!lex_buf_push(b, '\\') || !lex_buf_push(b, p[1])) {
                return PSH_LEX_OOM;
            }
            p += 2;
            continue;
        }
        if (!in_dquote && *p == '\'') {
            enum psh_lex_status st = lex_scan_squote(&p, b);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '"') {
            enum psh_lex_status st = lex_scan_dquote(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '$' && p[1] == '{') {
            enum psh_lex_status st = lex_scan_dollar_brace(&p, b, depth + 1, in_dquote);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '$' && p[1] == '(' && p[2] == '(') {
            enum psh_lex_status st = lex_scan_arith(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '$' && p[1] == '(') {
            enum psh_lex_status st = lex_scan_dollar_paren(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '`') {
            enum psh_lex_status st = lex_scan_backtick(&p, b);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (!lex_buf_push(b, *p)) {
            return PSH_LEX_OOM;
        }
        ++p;
    }
    if (*p != '}') {
        return PSH_LEX_SYNTAX;
    }
    if (!lex_buf_push(b, '}')) {
        return PSH_LEX_OOM;
    }
    *pp = p + 1;
    return PSH_LEX_OK;
}

static enum psh_lex_status lex_scan_arith(const char **pp, struct lex_buf *b, int depth)
{
    const char *p = *pp;
    int parens = 0;

    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return PSH_LEX_SYNTAX;
    }
    if (!lex_buf_push_mem(b, "$((", 3)) {
        return PSH_LEX_OOM;
    }
    p += 3;
    while (*p != '\0') {
        if (parens == 0 && p[0] == ')' && p[1] == ')') {
            if (!lex_buf_push_mem(b, "))", 2)) {
                return PSH_LEX_OOM;
            }
            *pp = p + 2;
            return PSH_LEX_OK;
        }
        if (*p == '\\') {
            if (p[1] == '\n') {
                p += 2;
                continue;
            }
            if (p[1] == '\0') {
                return PSH_LEX_SYNTAX;
            }
            if (!lex_buf_push(b, '\\') || !lex_buf_push(b, p[1])) {
                return PSH_LEX_OOM;
            }
            p += 2;
            continue;
        }
        if (*p == '\'') {
            enum psh_lex_status st = lex_scan_squote(&p, b);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '"') {
            enum psh_lex_status st = lex_scan_dquote(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '$' && p[1] == '{') {
            enum psh_lex_status st = lex_scan_dollar_brace(&p, b, depth + 1, false);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '$' && p[1] == '(' && p[2] == '(') {
            enum psh_lex_status st = lex_scan_arith(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '$' && p[1] == '(') {
            enum psh_lex_status st = lex_scan_dollar_paren(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '`') {
            enum psh_lex_status st = lex_scan_backtick(&p, b);

            if (st != PSH_LEX_OK) return st;
            continue;
        }
        if (*p == '(') {
            ++parens;
        } else if (*p == ')') {
            if (parens > 0) {
                --parens;
            } else {
                return PSH_LEX_SYNTAX;
            }
        }
        if (!lex_buf_push(b, *p)) {
            return PSH_LEX_OOM;
        }
        ++p;
    }
    return PSH_LEX_SYNTAX;
}

static bool lex_word_boundary_char(char c)
{
    return c == '\0' || c == ' ' || c == '\t' || c == '\n' || c == '\r' || lex_is_op_start(c);
}

static bool lex_match_kw(const char *p, const char *kw, size_t kwlen)
{
    return strncmp(p, kw, kwlen) == 0 && lex_word_boundary_char(p[kwlen]);
}

static enum psh_lex_status lex_scan_dollar_paren(const char **pp, struct lex_buf *b, int depth)
{
    const char *p = *pp;
    int parens = 1;
    int case_depth = 0;
    bool case_in_pat = false;
    bool expect_case_word = false;
    bool expect_case_in = false;
    bool cmd_pos = true;
    bool at_word_start = true;

    if (depth > PSH_MAX_EXPAND_DEPTH) {
        return PSH_LEX_SYNTAX;
    }
    if (!lex_buf_push(b, '$') || !lex_buf_push(b, '(')) {
        return PSH_LEX_OOM;
    }
    p += 2;
    while (*p != '\0' && parens > 0) {
        if (*p == '\\') {
            if (p[1] == '\n') {
                p += 2;
                continue;
            }
            if (p[1] == '\0') {
                return PSH_LEX_SYNTAX;
            }
            if (!lex_buf_push(b, '\\') || !lex_buf_push(b, p[1])) {
                return PSH_LEX_OOM;
            }
            p += 2;
            if (expect_case_word) {
                expect_case_word = false;
                expect_case_in = true;
            }
            cmd_pos = false;
            at_word_start = false;
            continue;
        }
        if (*p == '\'') {
            enum psh_lex_status st = lex_scan_squote(&p, b);

            if (st != PSH_LEX_OK) return st;
            if (expect_case_word) {
                expect_case_word = false;
                expect_case_in = true;
            }
            cmd_pos = false;
            at_word_start = false;
            continue;
        }
        if (*p == '"') {
            enum psh_lex_status st = lex_scan_dquote(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            if (expect_case_word) {
                expect_case_word = false;
                expect_case_in = true;
            }
            cmd_pos = false;
            at_word_start = false;
            continue;
        }
        if (at_word_start && *p == '#') {
            while (*p != '\0' && *p != '\n') {
                if (!lex_buf_push(b, *p)) return PSH_LEX_OOM;
                ++p;
            }
            continue;
        }
        if (*p == '$' && p[1] == '{') {
            enum psh_lex_status st = lex_scan_dollar_brace(&p, b, depth + 1, false);

            if (st != PSH_LEX_OK) return st;
            if (expect_case_word) {
                expect_case_word = false;
                expect_case_in = true;
            }
            cmd_pos = false;
            at_word_start = false;
            continue;
        }
        if (*p == '$' && p[1] == '(' && p[2] == '(') {
            enum psh_lex_status st = lex_scan_arith(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            if (expect_case_word) {
                expect_case_word = false;
                expect_case_in = true;
            }
            cmd_pos = false;
            at_word_start = false;
            continue;
        }
        if (*p == '$' && p[1] == '(') {
            enum psh_lex_status st = lex_scan_dollar_paren(&p, b, depth + 1);

            if (st != PSH_LEX_OK) return st;
            if (expect_case_word) {
                expect_case_word = false;
                expect_case_in = true;
            }
            cmd_pos = false;
            at_word_start = false;
            continue;
        }
        if (*p == '`') {
            enum psh_lex_status st = lex_scan_backtick(&p, b);

            if (st != PSH_LEX_OK) return st;
            if (expect_case_word) {
                expect_case_word = false;
                expect_case_in = true;
            }
            cmd_pos = false;
            at_word_start = false;
            continue;
        }
        if (*p == ' ' || *p == '\t' || *p == '\r') {
            if (!lex_buf_push(b, *p++)) return PSH_LEX_OOM;
            at_word_start = true;
            continue;
        }
        if (*p == '\n') {
            if (!lex_buf_push(b, *p++)) return PSH_LEX_OOM;
            at_word_start = true;
            if (!expect_case_word && !expect_case_in && !case_in_pat) {
                cmd_pos = true;
            }
            continue;
        }
        if (at_word_start) {
            if (expect_case_in && lex_match_kw(p, "in", 2)) {
                ++case_depth;
                case_in_pat = true;
                expect_case_in = false;
                cmd_pos = false;
                if (!lex_buf_push_mem(b, p, 2)) return PSH_LEX_OOM;
                p += 2;
                at_word_start = false;
                continue;
            }
            if (case_depth > 0 && (cmd_pos || case_in_pat) && lex_match_kw(p, "esac", 4)) {
                --case_depth;
                case_in_pat = false;
                cmd_pos = false;
                if (!lex_buf_push_mem(b, p, 4)) return PSH_LEX_OOM;
                p += 4;
                at_word_start = false;
                continue;
            }
            if (cmd_pos && !case_in_pat) {
                if (lex_match_kw(p, "case", 4)) {
                    expect_case_word = true;
                    cmd_pos = false;
                    if (!lex_buf_push_mem(b, p, 4)) return PSH_LEX_OOM;
                    p += 4;
                    at_word_start = false;
                    continue;
                }
                if (
                    lex_match_kw(p, "then", 4) || lex_match_kw(p, "else", 4)
                    || lex_match_kw(p, "elif", 4) || lex_match_kw(p, "if", 2)
                    || lex_match_kw(p, "do", 2) || lex_match_kw(p, "while", 5)
                    || lex_match_kw(p, "until", 5) || lex_match_kw(p, "{", 1)
                    || lex_match_kw(p, "!", 1)
                ) {
                    size_t klen = 0;

                    while (!lex_word_boundary_char(p[klen])) ++klen;
                    if (!lex_buf_push_mem(b, p, klen)) return PSH_LEX_OOM;
                    p += klen;
                    cmd_pos = true;
                    at_word_start = false;
                    continue;
                }
            }
        }
        if (case_depth > 0 && p[0] == ';' && p[1] == ';') {
            case_in_pat = true;
            cmd_pos = false;
            if (!lex_buf_push_mem(b, ";;", 2)) return PSH_LEX_OOM;
            p += 2;
            at_word_start = true;
            continue;
        }
        if (*p == '(') {
            if (!case_in_pat) {
                ++parens;
                cmd_pos = true;
            }
            if (!lex_buf_push(b, *p++)) return PSH_LEX_OOM;
            at_word_start = true;
            continue;
        }
        if (*p == ')') {
            if (case_in_pat) {
                case_in_pat = false;
                cmd_pos = true;
            } else {
                --parens;
                cmd_pos = false;
            }
            if (!lex_buf_push(b, *p++)) return PSH_LEX_OOM;
            at_word_start = true;
            continue;
        }
        if (*p == ';' || *p == '&' || *p == '|') {
            if (!case_in_pat) {
                cmd_pos = true;
            }
            if (!lex_buf_push(b, *p++)) return PSH_LEX_OOM;
            at_word_start = true;
            continue;
        }
        if (lex_is_op_start(*p)) {
            if (!lex_buf_push(b, *p++)) return PSH_LEX_OOM;
            at_word_start = true;
            continue;
        }
        if (expect_case_word && at_word_start) {
            expect_case_word = false;
            expect_case_in = true;
        }
        if (!case_in_pat) {
            cmd_pos = false;
        }
        if (!lex_buf_push(b, *p++)) {
            return PSH_LEX_OOM;
        }
        at_word_start = false;
    }
    if (parens != 0) {
        return PSH_LEX_SYNTAX;
    }
    *pp = p;
    return PSH_LEX_OK;
}

static bool lex_parse_hdoc_delim(const char *raw, char **delim_out, bool *quoted_out)
{
    struct lex_buf b = {0};
    const char *p = raw;
    bool quoted = false;
    bool in_sq = false;
    bool in_dq = false;

    while (*p != '\0') {
        if (!in_sq && !in_dq && *p == '\'') {
            quoted = true;
            in_sq = true;
            ++p;
            continue;
        }
        if (in_sq) {
            if (*p == '\'') {
                in_sq = false;
                ++p;
                continue;
            }
            if (!lex_buf_push(&b, *p++)) {
                free(b.data);
                return false;
            }
            continue;
        }
        if (*p == '"') {
            quoted = true;
            in_dq = !in_dq;
            ++p;
            continue;
        }
        if (*p == '\\' && p[1] != '\0') {
            if (!in_dq || p[1] == '$' || p[1] == '`' || p[1] == '"' || p[1] == '\\' || p[1] == '\n') {
                quoted = true;
                if (p[1] != '\n' && !lex_buf_push(&b, p[1])) {
                    free(b.data);
                    return false;
                }
                p += 2;
                continue;
            }
        }
        if (!lex_buf_push(&b, *p++)) {
            free(b.data);
            return false;
        }
    }
    if (b.data == NULL) {
        b.data = (char *)calloc(1, 1);
        if (b.data == NULL) {
            return false;
        }
    }
    *delim_out = b.data;
    *quoted_out = quoted;
    return true;
}

static enum psh_lex_status lex_drain_heredocs(
    const char **pp,
    struct psh_tokens *out,
    struct lex_hdoc_pending *pending,
    size_t *pending_count
)
{
    const char *p = *pp;

    for (size_t i = 0; i < *pending_count; ++i) {
        struct lex_buf body = {0};
        const char *delim = pending[i].delim;
        size_t dlen = strlen(delim);
        bool strip_tabs = pending[i].strip_tabs;
        bool matched = false;

        while (*p != '\0') {
            const char *line_start = p;
            const char *line_end;
            size_t line_len;

            if (strip_tabs) {
                while (*line_start == '\t') {
                    ++line_start;
                }
            }
            line_end = line_start;
            while (*line_end != '\0' && *line_end != '\n') {
                ++line_end;
            }
            line_len = (size_t)(line_end - line_start);
            if (line_len == dlen && memcmp(line_start, delim, dlen) == 0) {
                p = (*line_end == '\n') ? (line_end + 1) : line_end;
                matched = true;
                break;
            }
            if (!lex_buf_push_mem(&body, line_start, line_len)) {
                free(body.data);
                return PSH_LEX_OOM;
            }
            if (*line_end == '\n') {
                if (!lex_buf_push(&body, '\n')) {
                    free(body.data);
                    return PSH_LEX_OOM;
                }
                p = line_end + 1;
            } else {
                p = line_end;
            }
        }
        if (!matched) {
            free(body.data);
            return PSH_LEX_SYNTAX;
        }
        if (body.data == NULL) {
            body.data = (char *)calloc(1, 1);
            if (body.data == NULL) {
                return PSH_LEX_OOM;
            }
        }
        out->items[pending[i].tok_idx].heredoc_body = body.data;
        out->items[pending[i].tok_idx].heredoc_quoted = pending[i].quoted;
    }
    for (size_t i = 0; i < *pending_count; ++i) {
        free(pending[i].delim);
        pending[i].delim = NULL;
    }
    *pending_count = 0;
    *pp = p;
    return PSH_LEX_OK;
}

static void lex_free_pending(struct lex_hdoc_pending *pending, size_t count)
{
    if (pending == NULL) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        free(pending[i].delim);
    }
    free(pending);
}

enum psh_lex_status psh_tokenize(const char *input, struct psh_tokens *out)
{
    const char *p = input;
    struct lex_hdoc_pending *pending = NULL;
    size_t pending_count = 0;

    if (input == NULL || out == NULL) {
        return PSH_LEX_SYNTAX;
    }
    out->items = NULL;
    out->count = 0;
    out->cap = 0;

    while (*p != '\0') {
        if (*p == ' ' || *p == '\t' || *p == '\r') {
            ++p;
            continue;
        }
        if (*p == '\\' && p[1] == '\n') {
            p += 2;
            continue;
        }
        if (*p == '#') {
            while (*p != '\0' && *p != '\n') {
                ++p;
            }
            continue;
        }
        if (*p == '\n') {
            if (!lex_push_token(out, PSH_TOK_NEWLINE, NULL, 0)) {
                lex_free_pending(pending, pending_count);
                psh_tokens_free(out);
                return PSH_LEX_OOM;
            }
            ++p;
            if (pending_count > 0) {
                enum psh_lex_status hst = lex_drain_heredocs(&p, out, pending, &pending_count);

                if (hst != PSH_LEX_OK) {
                    lex_free_pending(pending, pending_count);
                    psh_tokens_free(out);
                    return hst;
                }
            }
            continue;
        }
        if (lex_is_op_start(*p)) {
            enum psh_tok_kind kind;

            if (*p == ';' && p[1] == ';') {
                kind = PSH_TOK_DSEMI;
                p += 2;
            } else if (*p == '<' && p[1] == '<' && p[2] == '-') {
                kind = PSH_TOK_DLESSDASH;
                p += 3;
            } else if (*p == '<' && p[1] == '<') {
                kind = PSH_TOK_DLESS;
                p += 2;
            } else if (*p == '<' && p[1] == '>') {
                kind = PSH_TOK_LESSGREAT;
                p += 2;
            } else if (*p == '&' && p[1] == '&') {
                kind = PSH_TOK_AND_IF;
                p += 2;
            } else if (*p == '|' && p[1] == '|') {
                kind = PSH_TOK_OR_IF;
                p += 2;
            } else if (*p == '>' && p[1] == '>') {
                kind = PSH_TOK_DGT;
                p += 2;
            } else if (*p == '>' && p[1] == '|') {
                kind = PSH_TOK_CLOBBER;
                p += 2;
            } else if (*p == '>' && p[1] == '&') {
                kind = PSH_TOK_GTAND;
                p += 2;
            } else if (*p == '<' && p[1] == '&') {
                kind = PSH_TOK_LTAND;
                p += 2;
            } else if (*p == ';') {
                kind = PSH_TOK_SEMI;
                ++p;
            } else if (*p == '&') {
                kind = PSH_TOK_AMP;
                ++p;
            } else if (*p == '|') {
                kind = PSH_TOK_PIPE;
                ++p;
            } else if (*p == '(') {
                kind = PSH_TOK_LPAREN;
                ++p;
            } else if (*p == ')') {
                kind = PSH_TOK_RPAREN;
                ++p;
            } else if (*p == '<') {
                kind = PSH_TOK_LT;
                ++p;
            } else {
                kind = PSH_TOK_GT;
                ++p;
            }
            if (!lex_push_token(out, kind, NULL, 0)) {
                lex_free_pending(pending, pending_count);
                psh_tokens_free(out);
                return PSH_LEX_OOM;
            }
            continue;
        }

        /* Word token preserving quoting, ${...}, $(...), $((...)), and `...`. */
        {
            struct lex_buf b = {0};
            enum psh_lex_status st = PSH_LEX_OK;

            while (*p != '\0') {
                if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || lex_is_op_start(*p)) {
                    break;
                }
                if (*p == '\\') {
                    if (p[1] == '\n') {
                        p += 2;
                        continue;
                    }
                    if (p[1] == '\0') {
                        st = PSH_LEX_SYNTAX;
                        break;
                    }
                    if (!lex_buf_push(&b, '\\') || !lex_buf_push(&b, p[1])) {
                        st = PSH_LEX_OOM;
                        break;
                    }
                    p += 2;
                    continue;
                }
                if (*p == '\'') {
                    st = lex_scan_squote(&p, &b);
                    if (st != PSH_LEX_OK) break;
                    continue;
                }
                if (*p == '"') {
                    st = lex_scan_dquote(&p, &b, 0);
                    if (st != PSH_LEX_OK) break;
                    continue;
                }
                if (*p == '$' && p[1] == '{') {
                    st = lex_scan_dollar_brace(&p, &b, 0, false);
                    if (st != PSH_LEX_OK) break;
                    continue;
                }
                if (*p == '$' && p[1] == '(' && p[2] == '(') {
                    st = lex_scan_arith(&p, &b, 0);
                    if (st != PSH_LEX_OK) break;
                    continue;
                }
                if (*p == '$' && p[1] == '(') {
                    st = lex_scan_dollar_paren(&p, &b, 0);
                    if (st != PSH_LEX_OK) break;
                    continue;
                }
                if (*p == '`') {
                    st = lex_scan_backtick(&p, &b);
                    if (st != PSH_LEX_OK) break;
                    continue;
                }
                if (!lex_buf_push(&b, *p)) {
                    st = PSH_LEX_OOM;
                    break;
                }
                ++p;
            }
            if (st != PSH_LEX_OK) {
                free(b.data);
                lex_free_pending(pending, pending_count);
                psh_tokens_free(out);
                return st;
            }
            if (b.len > 0) {
                enum psh_tok_kind kind = PSH_TOK_WORD;
                bool prev_is_hdoc = out->count > 0
                    && (out->items[out->count - 1U].kind == PSH_TOK_DLESS
                        || out->items[out->count - 1U].kind == PSH_TOK_DLESSDASH);

                if (!prev_is_hdoc && (*p == '<' || *p == '>') && lex_all_digits(b.data, b.len)) {
                    kind = PSH_TOK_IO_NUMBER;
                }
                if (!lex_push_token(out, kind, b.data, b.len)) {
                    free(b.data);
                    lex_free_pending(pending, pending_count);
                    psh_tokens_free(out);
                    return PSH_LEX_OOM;
                }
                if (prev_is_hdoc) {
                    char *delim = NULL;
                    bool quoted = false;

                    if (pending_count >= PSH_MAX_HEREDOC_PENDING) {
                        free(b.data);
                        lex_free_pending(pending, pending_count);
                        psh_tokens_free(out);
                        return PSH_LEX_SYNTAX;
                    }
                    if (pending == NULL) {
                        pending = (struct lex_hdoc_pending *)calloc(
                            PSH_MAX_HEREDOC_PENDING, sizeof(*pending)
                        );
                        if (pending == NULL) {
                            free(b.data);
                            psh_tokens_free(out);
                            return PSH_LEX_OOM;
                        }
                    }
                    if (!lex_parse_hdoc_delim(b.data, &delim, &quoted)) {
                        free(b.data);
                        lex_free_pending(pending, pending_count);
                        psh_tokens_free(out);
                        return PSH_LEX_OOM;
                    }
                    pending[pending_count].tok_idx = out->count - 1U;
                    pending[pending_count].delim = delim;
                    pending[pending_count].strip_tabs =
                        out->items[out->count - 2U].kind == PSH_TOK_DLESSDASH;
                    pending[pending_count].quoted = quoted;
                    ++pending_count;
                }
            }
            free(b.data);
        }
    }
    if (pending_count > 0) {
        lex_free_pending(pending, pending_count);
        psh_tokens_free(out);
        return PSH_LEX_SYNTAX;
    }
    free(pending);
    if (!lex_push_token(out, PSH_TOK_EOF, NULL, 0)) {
        psh_tokens_free(out);
        return PSH_LEX_OOM;
    }
    return PSH_LEX_OK;
}

void psh_tokens_free(struct psh_tokens *tokens)
{
    if (tokens == NULL) {
        return;
    }
    for (size_t i = 0; i < tokens->count; ++i) {
        free(tokens->items[i].text);
        free(tokens->items[i].heredoc_body);
    }
    free(tokens->items);
    tokens->items = NULL;
    tokens->count = 0;
    tokens->cap = 0;
}
