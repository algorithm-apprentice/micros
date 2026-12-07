#include "user/posix_sh/psh_core.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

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
    ++out->count;
    return true;
}

static bool lex_buf_append(char **buf, size_t *len, size_t *cap, char ch)
{
    if (*len + 1U >= *cap) {
        size_t next_cap = *cap == 0 ? 64U : (*cap * 2U);
        char *grown = (char *)realloc(*buf, next_cap);

        if (grown == NULL) {
            return false;
        }
        *buf = grown;
        *cap = next_cap;
    }
    (*buf)[(*len)++] = ch;
    (*buf)[*len] = '\0';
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

enum psh_lex_status psh_tokenize(const char *input, struct psh_tokens *out)
{
    const char *p = input;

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
                psh_tokens_free(out);
                return PSH_LEX_OOM;
            }
            ++p;
            continue;
        }
        if (lex_is_op_start(*p)) {
            enum psh_tok_kind kind;

            if (*p == '&' && p[1] == '&') {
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
                psh_tokens_free(out);
                return PSH_LEX_OOM;
            }
            continue;
        }

        /* Word token (preserving single/double quotes and backslashes for expansion). */
        {
            char *buf = NULL;
            size_t len = 0;
            size_t cap = 0;
            int brace_depth = 0;
            enum psh_lex_status st = PSH_LEX_OK;

            while (*p != '\0') {
                if (brace_depth == 0 && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || lex_is_op_start(*p))) {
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
                    if (!lex_buf_append(&buf, &len, &cap, '\\') || !lex_buf_append(&buf, &len, &cap, p[1])) {
                        st = PSH_LEX_OOM;
                        break;
                    }
                    p += 2;
                    continue;
                }
                if (*p == '\'') {
                    if (!lex_buf_append(&buf, &len, &cap, '\'')) {
                        st = PSH_LEX_OOM;
                        break;
                    }
                    ++p;
                    while (*p != '\0' && *p != '\'') {
                        if (!lex_buf_append(&buf, &len, &cap, *p)) {
                            st = PSH_LEX_OOM;
                            break;
                        }
                        ++p;
                    }
                    if (st != PSH_LEX_OK) {
                        break;
                    }
                    if (*p != '\'') {
                        st = PSH_LEX_SYNTAX;
                        break;
                    }
                    if (!lex_buf_append(&buf, &len, &cap, '\'')) {
                        st = PSH_LEX_OOM;
                        break;
                    }
                    ++p;
                    continue;
                }
                if (*p == '"') {
                    int dq_brace = 0;

                    if (!lex_buf_append(&buf, &len, &cap, '"')) {
                        st = PSH_LEX_OOM;
                        break;
                    }
                    ++p;
                    while (*p != '\0' && (*p != '"' || dq_brace > 0)) {
                        if (*p == '\\') {
                            if (p[1] == '\n') {
                                p += 2;
                                continue;
                            }
                            if (p[1] == '\0') {
                                st = PSH_LEX_SYNTAX;
                                break;
                            }
                            if (!lex_buf_append(&buf, &len, &cap, '\\') || !lex_buf_append(&buf, &len, &cap, p[1])) {
                                st = PSH_LEX_OOM;
                                break;
                            }
                            p += 2;
                            continue;
                        }
                        if (*p == '$' && p[1] == '{') {
                            ++dq_brace;
                            if (!lex_buf_append(&buf, &len, &cap, '$') || !lex_buf_append(&buf, &len, &cap, '{')) {
                                st = PSH_LEX_OOM;
                                break;
                            }
                            p += 2;
                            continue;
                        }
                        if (*p == '}' && dq_brace > 0) {
                            --dq_brace;
                        }
                        if (!lex_buf_append(&buf, &len, &cap, *p)) {
                            st = PSH_LEX_OOM;
                            break;
                        }
                        ++p;
                    }
                    if (st != PSH_LEX_OK) {
                        break;
                    }
                    if (*p != '"' || dq_brace != 0) {
                        st = PSH_LEX_SYNTAX;
                        break;
                    }
                    if (!lex_buf_append(&buf, &len, &cap, '"')) {
                        st = PSH_LEX_OOM;
                        break;
                    }
                    ++p;
                    continue;
                }
                if (*p == '$' && p[1] == '{') {
                    ++brace_depth;
                    if (!lex_buf_append(&buf, &len, &cap, '$') || !lex_buf_append(&buf, &len, &cap, '{')) {
                        st = PSH_LEX_OOM;
                        break;
                    }
                    p += 2;
                    continue;
                }
                if (*p == '}' && brace_depth > 0) {
                    --brace_depth;
                }
                if (!lex_buf_append(&buf, &len, &cap, *p)) {
                    st = PSH_LEX_OOM;
                    break;
                }
                ++p;
            }
            if (st == PSH_LEX_OK && brace_depth != 0) {
                st = PSH_LEX_SYNTAX;
            }
            if (st != PSH_LEX_OK) {
                free(buf);
                psh_tokens_free(out);
                return st;
            }
            if (len > 0) {
                enum psh_tok_kind kind = PSH_TOK_WORD;

                if ((*p == '<' || *p == '>') && lex_all_digits(buf, len)) {
                    kind = PSH_TOK_IO_NUMBER;
                }
                if (!lex_push_token(out, kind, buf, len)) {
                    free(buf);
                    psh_tokens_free(out);
                    return PSH_LEX_OOM;
                }
            }
            free(buf);
        }
    }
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
    }
    free(tokens->items);
    tokens->items = NULL;
    tokens->count = 0;
    tokens->cap = 0;
}
