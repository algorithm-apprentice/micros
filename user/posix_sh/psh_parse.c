#include "user/posix_sh/psh_core.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

struct prs_state {
    const struct psh_tokens *tokens;
    size_t pos;
    int depth;
    enum psh_parse_status err;
};

static const struct psh_token *prs_peek(const struct prs_state *st)
{
    return &st->tokens->items[st->pos];
}

static const struct psh_token *prs_peek_at(const struct prs_state *st, size_t offset)
{
    if (st->pos + offset < st->tokens->count) {
        return &st->tokens->items[st->pos + offset];
    }
    return &st->tokens->items[st->tokens->count - 1U];
}

static const struct psh_token *prs_advance(struct prs_state *st)
{
    const struct psh_token *t = &st->tokens->items[st->pos];

    if (t->kind != PSH_TOK_EOF) {
        ++st->pos;
    }
    return t;
}

static void prs_skip_newlines(struct prs_state *st)
{
    while (prs_peek(st)->kind == PSH_TOK_NEWLINE) {
        (void)prs_advance(st);
    }
}

static bool prs_is_word(const struct prs_state *st, const char *kw)
{
    const struct psh_token *t = prs_peek(st);

    return t->kind == PSH_TOK_WORD && t->text != NULL && strcmp(t->text, kw) == 0;
}

static bool prs_is_terminator_kw(const struct prs_state *st)
{
    return prs_is_word(st, "then")
        || prs_is_word(st, "elif")
        || prs_is_word(st, "else")
        || prs_is_word(st, "fi")
        || prs_is_word(st, "do")
        || prs_is_word(st, "done")
        || prs_is_word(st, "esac")
        || prs_is_word(st, "}");
}

static bool prs_is_reserved_word(const char *s)
{
    static const char *const kws[] = {
        "if", "then", "elif", "else", "fi", "while", "until", "do", "done",
        "for", "case", "esac", "in", "{", "}", "!",
    };

    for (size_t i = 0; i < sizeof(kws) / sizeof(kws[0]); ++i) {
        if (strcmp(s, kws[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool prs_is_redir_op(enum psh_tok_kind kind)
{
    return kind == PSH_TOK_LT
        || kind == PSH_TOK_GT
        || kind == PSH_TOK_DGT
        || kind == PSH_TOK_CLOBBER
        || kind == PSH_TOK_LTAND
        || kind == PSH_TOK_GTAND
        || kind == PSH_TOK_DLESS
        || kind == PSH_TOK_DLESSDASH
        || kind == PSH_TOK_LESSGREAT;
}

bool psh_is_valid_name(const char *s, size_t len)
{
    if (s == NULL || len == 0) {
        return false;
    }
    if (!isalpha((unsigned char)s[0]) && s[0] != '_') {
        return false;
    }
    for (size_t i = 1; i < len; ++i) {
        if (!isalnum((unsigned char)s[i]) && s[i] != '_') {
            return false;
        }
    }
    return true;
}

static bool prs_is_assignment(const char *word)
{
    const char *eq;

    if (word == NULL) {
        return false;
    }
    eq = strchr(word, '=');
    if (eq == NULL || eq == word) {
        return false;
    }
    return psh_is_valid_name(word, (size_t)(eq - word));
}

static struct psh_node *prs_new_node(struct prs_state *st, enum psh_node_kind kind)
{
    struct psh_node *node = (struct psh_node *)calloc(1, sizeof(*node));

    if (node == NULL) {
        st->err = PSH_PARSE_OOM;
        return NULL;
    }
    node->kind = kind;
    return node;
}

static char *prs_strdup(struct prs_state *st, const char *s)
{
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1U);

    if (copy == NULL) {
        st->err = PSH_PARSE_OOM;
        return NULL;
    }
    memcpy(copy, s, len + 1U);
    return copy;
}

static bool prs_push_str(struct prs_state *st, char ***arr, size_t *count, const char *s)
{
    char **grown = (char **)realloc(*arr, (*count + 1U) * sizeof(*grown));
    char *dup;

    if (grown == NULL) {
        st->err = PSH_PARSE_OOM;
        return false;
    }
    *arr = grown;
    dup = prs_strdup(st, s);
    if (dup == NULL) {
        return false;
    }
    (*arr)[(*count)++] = dup;
    return true;
}

static bool prs_parse_redir(struct prs_state *st, struct psh_redir **redirs, size_t *count)
{
    int fd = -1;
    enum psh_tok_kind op;
    enum psh_redir_kind rkind;
    const struct psh_token *target;
    struct psh_redir *grown;
    char *dup;

    if (prs_peek(st)->kind == PSH_TOK_IO_NUMBER) {
        const char *num = prs_advance(st)->text;
        long val = strtol(num, NULL, 10);

        if (val < 0 || val > 64) {
            st->err = PSH_PARSE_SYNTAX;
            return false;
        }
        fd = (int)val;
    }
    op = prs_peek(st)->kind;
    if (!prs_is_redir_op(op)) {
        st->err = PSH_PARSE_SYNTAX;
        return false;
    }
    (void)prs_advance(st);
    switch (op) {
    case PSH_TOK_LT:
        rkind = PSH_REDIR_IN;
        if (fd < 0) fd = 0;
        break;
    case PSH_TOK_GT:
        rkind = PSH_REDIR_OUT;
        if (fd < 0) fd = 1;
        break;
    case PSH_TOK_DGT:
        rkind = PSH_REDIR_APPEND;
        if (fd < 0) fd = 1;
        break;
    case PSH_TOK_CLOBBER:
        rkind = PSH_REDIR_CLOBBER;
        if (fd < 0) fd = 1;
        break;
    case PSH_TOK_LTAND:
        rkind = PSH_REDIR_DUP_IN;
        if (fd < 0) fd = 0;
        break;
    case PSH_TOK_GTAND:
        rkind = PSH_REDIR_DUP_OUT;
        if (fd < 0) fd = 1;
        break;
    case PSH_TOK_LESSGREAT:
        rkind = PSH_REDIR_RW;
        if (fd < 0) fd = 0;
        break;
    case PSH_TOK_DLESS:
    case PSH_TOK_DLESSDASH:
        rkind = PSH_REDIR_HEREDOC;
        if (fd < 0) fd = 0;
        break;
    default:
        st->err = PSH_PARSE_SYNTAX;
        return false;
    }
    target = prs_peek(st);
    if (target->kind != PSH_TOK_WORD || target->text == NULL) {
        st->err = PSH_PARSE_SYNTAX;
        return false;
    }
    if (rkind == PSH_REDIR_HEREDOC) {
        if (target->heredoc_body == NULL) {
            st->err = PSH_PARSE_SYNTAX;
            return false;
        }
        if (target->heredoc_quoted) {
            rkind = PSH_REDIR_HEREDOC_LIT;
        }
    }
    (void)prs_advance(st);
    grown = (struct psh_redir *)realloc(*redirs, (*count + 1U) * sizeof(*grown));
    if (grown == NULL) {
        st->err = PSH_PARSE_OOM;
        return false;
    }
    *redirs = grown;
    dup = prs_strdup(
        st,
        (rkind == PSH_REDIR_HEREDOC || rkind == PSH_REDIR_HEREDOC_LIT)
            ? target->heredoc_body : target->text
    );
    if (dup == NULL) {
        return false;
    }
    (*redirs)[*count].kind = rkind;
    (*redirs)[*count].fd = fd;
    (*redirs)[*count].target = dup;
    ++(*count);
    return true;
}

static bool prs_parse_trailing_redirs(struct prs_state *st, struct psh_node *node)
{
    while (prs_peek(st)->kind == PSH_TOK_IO_NUMBER || prs_is_redir_op(prs_peek(st)->kind)) {
        if (!prs_parse_redir(st, &node->redirs, &node->redir_count)) {
            return false;
        }
    }
    return true;
}

static struct psh_node *prs_parse_compound_list(struct prs_state *st);
static struct psh_node *prs_parse_command(struct prs_state *st);

static struct psh_node *prs_parse_if(struct prs_state *st)
{
    struct psh_node *root = NULL;
    struct psh_node *tail = NULL;

    for (;;) {
        struct psh_node *node;

        (void)prs_advance(st); /* consume 'if' or 'elif' */
        node = prs_new_node(st, PSH_NODE_IF);
        if (node == NULL) {
            psh_node_free(root);
            return NULL;
        }
        if (root == NULL) {
            root = node;
        } else {
            tail->u.if_cmd.else_body = node;
        }
        tail = node;
        node->u.if_cmd.cond = prs_parse_compound_list(st);
        if (node->u.if_cmd.cond == NULL || !prs_is_word(st, "then")) {
            if (st->err == PSH_PARSE_OK) {
                st->err = PSH_PARSE_SYNTAX;
            }
            psh_node_free(root);
            return NULL;
        }
        (void)prs_advance(st); /* consume 'then' */
        node->u.if_cmd.then_body = prs_parse_compound_list(st);
        if (node->u.if_cmd.then_body == NULL) {
            if (st->err == PSH_PARSE_OK) {
                st->err = PSH_PARSE_SYNTAX;
            }
            psh_node_free(root);
            return NULL;
        }
        if (prs_is_word(st, "elif")) {
            continue;
        }
        if (prs_is_word(st, "else")) {
            (void)prs_advance(st);
            node->u.if_cmd.else_body = prs_parse_compound_list(st);
            if (node->u.if_cmd.else_body == NULL) {
                if (st->err == PSH_PARSE_OK) {
                    st->err = PSH_PARSE_SYNTAX;
                }
                psh_node_free(root);
                return NULL;
            }
        }
        break;
    }
    if (!prs_is_word(st, "fi")) {
        st->err = PSH_PARSE_SYNTAX;
        psh_node_free(root);
        return NULL;
    }
    (void)prs_advance(st); /* consume 'fi' */
    if (!prs_parse_trailing_redirs(st, root)) {
        psh_node_free(root);
        return NULL;
    }
    return root;
}

static struct psh_node *prs_parse_while(struct prs_state *st, bool until)
{
    struct psh_node *node;

    (void)prs_advance(st); /* consume 'while' or 'until' */
    node = prs_new_node(st, PSH_NODE_WHILE);
    if (node == NULL) {
        return NULL;
    }
    node->u.while_cmd.until = until;
    node->u.while_cmd.cond = prs_parse_compound_list(st);
    if (node->u.while_cmd.cond == NULL || !prs_is_word(st, "do")) {
        if (st->err == PSH_PARSE_OK) {
            st->err = PSH_PARSE_SYNTAX;
        }
        psh_node_free(node);
        return NULL;
    }
    (void)prs_advance(st);
    node->u.while_cmd.body = prs_parse_compound_list(st);
    if (node->u.while_cmd.body == NULL || !prs_is_word(st, "done")) {
        if (st->err == PSH_PARSE_OK) {
            st->err = PSH_PARSE_SYNTAX;
        }
        psh_node_free(node);
        return NULL;
    }
    (void)prs_advance(st);
    if (!prs_parse_trailing_redirs(st, node)) {
        psh_node_free(node);
        return NULL;
    }
    return node;
}

static struct psh_node *prs_parse_for(struct prs_state *st)
{
    struct psh_node *node;
    const struct psh_token *name_tok;

    (void)prs_advance(st); /* consume 'for' */
    name_tok = prs_peek(st);
    if (
        name_tok->kind != PSH_TOK_WORD
        || name_tok->text == NULL
        || !psh_is_valid_name(name_tok->text, strlen(name_tok->text))
    ) {
        st->err = PSH_PARSE_SYNTAX;
        return NULL;
    }
    (void)prs_advance(st);
    node = prs_new_node(st, PSH_NODE_FOR);
    if (node == NULL) {
        return NULL;
    }
    node->u.for_cmd.var_name = prs_strdup(st, name_tok->text);
    if (node->u.for_cmd.var_name == NULL) {
        psh_node_free(node);
        return NULL;
    }
    prs_skip_newlines(st);
    if (prs_is_word(st, "in")) {
        (void)prs_advance(st);
        node->u.for_cmd.has_in = true;
        while (prs_peek(st)->kind == PSH_TOK_WORD) {
            if (!prs_push_str(st, &node->u.for_cmd.words, &node->u.for_cmd.word_count, prs_advance(st)->text)) {
                psh_node_free(node);
                return NULL;
            }
        }
        if (prs_peek(st)->kind == PSH_TOK_SEMI || prs_peek(st)->kind == PSH_TOK_NEWLINE) {
            (void)prs_advance(st);
        } else {
            st->err = PSH_PARSE_SYNTAX;
            psh_node_free(node);
            return NULL;
        }
    } else if (prs_peek(st)->kind == PSH_TOK_SEMI) {
        (void)prs_advance(st);
    }
    prs_skip_newlines(st);
    if (!prs_is_word(st, "do")) {
        st->err = PSH_PARSE_SYNTAX;
        psh_node_free(node);
        return NULL;
    }
    (void)prs_advance(st);
    node->u.for_cmd.body = prs_parse_compound_list(st);
    if (node->u.for_cmd.body == NULL || !prs_is_word(st, "done")) {
        if (st->err == PSH_PARSE_OK) {
            st->err = PSH_PARSE_SYNTAX;
        }
        psh_node_free(node);
        return NULL;
    }
    (void)prs_advance(st);
    if (!prs_parse_trailing_redirs(st, node)) {
        psh_node_free(node);
        return NULL;
    }
    return node;
}

static struct psh_node *prs_parse_subshell(struct prs_state *st)
{
    struct psh_node *node;

    (void)prs_advance(st); /* consume '(' */
    node = prs_new_node(st, PSH_NODE_SUBSHELL);
    if (node == NULL) {
        return NULL;
    }
    node->u.subshell.body = prs_parse_compound_list(st);
    if (node->u.subshell.body == NULL || prs_peek(st)->kind != PSH_TOK_RPAREN) {
        if (st->err == PSH_PARSE_OK) {
            st->err = PSH_PARSE_SYNTAX;
        }
        psh_node_free(node);
        return NULL;
    }
    (void)prs_advance(st); /* consume ')' */
    if (!prs_parse_trailing_redirs(st, node)) {
        psh_node_free(node);
        return NULL;
    }
    return node;
}

static struct psh_node *prs_parse_brace(struct prs_state *st)
{
    struct psh_node *node;

    (void)prs_advance(st); /* consume '{' */
    node = prs_new_node(st, PSH_NODE_BRACE);
    if (node == NULL) {
        return NULL;
    }
    node->u.subshell.body = prs_parse_compound_list(st);
    if (node->u.subshell.body == NULL || !prs_is_word(st, "}")) {
        if (st->err == PSH_PARSE_OK) {
            st->err = PSH_PARSE_SYNTAX;
        }
        psh_node_free(node);
        return NULL;
    }
    (void)prs_advance(st); /* consume '}' */
    if (!prs_parse_trailing_redirs(st, node)) {
        psh_node_free(node);
        return NULL;
    }
    return node;
}

static struct psh_node *prs_parse_case(struct prs_state *st)
{
    struct psh_node *node;
    const struct psh_token *word_tok;

    (void)prs_advance(st); /* consume 'case' */
    word_tok = prs_peek(st);
    if (word_tok->kind != PSH_TOK_WORD || word_tok->text == NULL) {
        st->err = PSH_PARSE_SYNTAX;
        return NULL;
    }
    (void)prs_advance(st);
    prs_skip_newlines(st);
    if (!prs_is_word(st, "in")) {
        st->err = PSH_PARSE_SYNTAX;
        return NULL;
    }
    (void)prs_advance(st); /* consume 'in' */
    prs_skip_newlines(st);

    node = prs_new_node(st, PSH_NODE_CASE);
    if (node == NULL) {
        return NULL;
    }
    node->u.case_cmd.word = prs_strdup(st, word_tok->text);
    if (node->u.case_cmd.word == NULL) {
        psh_node_free(node);
        return NULL;
    }

    while (!prs_is_word(st, "esac")) {
        struct psh_case_item item = {0};
        struct psh_case_item *grown;

        if (prs_peek(st)->kind == PSH_TOK_EOF) {
            st->err = PSH_PARSE_SYNTAX;
            psh_node_free(node);
            return NULL;
        }
        if (prs_peek(st)->kind == PSH_TOK_LPAREN) {
            (void)prs_advance(st);
        }
        for (;;) {
            const struct psh_token *pat = prs_peek(st);

            if (pat->kind != PSH_TOK_WORD || pat->text == NULL) {
                psh_free_strv(item.patterns, item.pattern_count);
                st->err = PSH_PARSE_SYNTAX;
                psh_node_free(node);
                return NULL;
            }
            if (!prs_push_str(st, &item.patterns, &item.pattern_count, pat->text)) {
                psh_free_strv(item.patterns, item.pattern_count);
                psh_node_free(node);
                return NULL;
            }
            (void)prs_advance(st);
            if (prs_peek(st)->kind != PSH_TOK_PIPE) {
                break;
            }
            (void)prs_advance(st);
        }
        if (prs_peek(st)->kind != PSH_TOK_RPAREN) {
            psh_free_strv(item.patterns, item.pattern_count);
            st->err = PSH_PARSE_SYNTAX;
            psh_node_free(node);
            return NULL;
        }
        (void)prs_advance(st); /* consume ')' */
        prs_skip_newlines(st);
        if (!prs_is_word(st, "esac") && prs_peek(st)->kind != PSH_TOK_DSEMI) {
            item.body = prs_parse_compound_list(st);
            if (item.body == NULL) {
                psh_free_strv(item.patterns, item.pattern_count);
                if (st->err == PSH_PARSE_OK) {
                    st->err = PSH_PARSE_SYNTAX;
                }
                psh_node_free(node);
                return NULL;
            }
            prs_skip_newlines(st);
        }
        grown = (struct psh_case_item *)realloc(
            node->u.case_cmd.items,
            (node->u.case_cmd.item_count + 1U) * sizeof(*grown)
        );
        if (grown == NULL) {
            psh_free_strv(item.patterns, item.pattern_count);
            psh_node_free(item.body);
            st->err = PSH_PARSE_OOM;
            psh_node_free(node);
            return NULL;
        }
        node->u.case_cmd.items = grown;
        node->u.case_cmd.items[node->u.case_cmd.item_count++] = item;

        if (prs_peek(st)->kind == PSH_TOK_DSEMI) {
            (void)prs_advance(st);
            prs_skip_newlines(st);
        } else if (prs_is_word(st, "esac")) {
            break;
        } else {
            st->err = PSH_PARSE_SYNTAX;
            psh_node_free(node);
            return NULL;
        }
    }
    (void)prs_advance(st); /* consume 'esac' */
    if (!prs_parse_trailing_redirs(st, node)) {
        psh_node_free(node);
        return NULL;
    }
    return node;
}

static struct psh_node *prs_parse_compound_command(struct prs_state *st)
{
    if (prs_peek(st)->kind == PSH_TOK_LPAREN) {
        return prs_parse_subshell(st);
    }
    if (prs_is_word(st, "{")) {
        return prs_parse_brace(st);
    }
    if (prs_is_word(st, "if")) {
        return prs_parse_if(st);
    }
    if (prs_is_word(st, "while")) {
        return prs_parse_while(st, false);
    }
    if (prs_is_word(st, "until")) {
        return prs_parse_while(st, true);
    }
    if (prs_is_word(st, "for")) {
        return prs_parse_for(st);
    }
    if (prs_is_word(st, "case")) {
        return prs_parse_case(st);
    }
    return NULL;
}

static struct psh_node *prs_parse_funcdef(struct prs_state *st)
{
    const struct psh_token *name_tok = prs_advance(st);
    struct psh_node *node;
    struct psh_node *body;

    (void)prs_advance(st); /* consume '(' */
    (void)prs_advance(st); /* consume ')' */
    prs_skip_newlines(st);
    body = prs_parse_compound_command(st);
    if (body == NULL) {
        if (st->err == PSH_PARSE_OK) {
            st->err = PSH_PARSE_SYNTAX;
        }
        return NULL;
    }
    node = prs_new_node(st, PSH_NODE_FUNCDEF);
    if (node == NULL) {
        psh_node_free(body);
        return NULL;
    }
    node->u.funcdef.name = prs_strdup(st, name_tok->text);
    if (node->u.funcdef.name == NULL) {
        psh_node_free(body);
        psh_node_free(node);
        return NULL;
    }
    node->u.funcdef.body = body;
    return node;
}

static struct psh_node *prs_parse_simple(struct prs_state *st)
{
    struct psh_node *node = prs_new_node(st, PSH_NODE_SIMPLE);

    if (node == NULL) {
        return NULL;
    }
    for (;;) {
        const struct psh_token *t = prs_peek(st);

        if (t->kind == PSH_TOK_IO_NUMBER || prs_is_redir_op(t->kind)) {
            if (!prs_parse_redir(st, &node->redirs, &node->redir_count)) {
                psh_node_free(node);
                return NULL;
            }
        } else if (t->kind == PSH_TOK_WORD) {
            if (node->u.simple.word_count == 0 && prs_is_assignment(t->text)) {
                if (!prs_push_str(st, &node->u.simple.assigns, &node->u.simple.assign_count, t->text)) {
                    psh_node_free(node);
                    return NULL;
                }
            } else {
                if (!prs_push_str(st, &node->u.simple.words, &node->u.simple.word_count, t->text)) {
                    psh_node_free(node);
                    return NULL;
                }
            }
            (void)prs_advance(st);
        } else {
            break;
        }
    }
    if (node->u.simple.word_count == 0 && node->u.simple.assign_count == 0 && node->redir_count == 0) {
        psh_node_free(node);
        st->err = PSH_PARSE_SYNTAX;
        return NULL;
    }
    return node;
}

static struct psh_node *prs_parse_command(struct prs_state *st)
{
    struct psh_node *res;

    if (st->depth >= PSH_MAX_PARSE_DEPTH) {
        st->err = PSH_PARSE_SYNTAX;
        return NULL;
    }
    ++st->depth;
    res = prs_parse_compound_command(st);
    if (res == NULL && st->err == PSH_PARSE_OK) {
        const struct psh_token *t0 = prs_peek(st);

        if (prs_is_terminator_kw(st)) {
            st->err = PSH_PARSE_SYNTAX;
        } else if (
            t0->kind == PSH_TOK_WORD
            && t0->text != NULL
            && psh_is_valid_name(t0->text, strlen(t0->text))
            && !prs_is_reserved_word(t0->text)
            && prs_peek_at(st, 1)->kind == PSH_TOK_LPAREN
            && prs_peek_at(st, 2)->kind == PSH_TOK_RPAREN
        ) {
            res = prs_parse_funcdef(st);
        } else {
            res = prs_parse_simple(st);
        }
    }
    --st->depth;
    return res;
}

static struct psh_node *prs_parse_pipeline(struct prs_state *st)
{
    bool negated = false;
    struct psh_node *first;

    while (prs_is_word(st, "!")) {
        negated = !negated;
        (void)prs_advance(st);
    }
    first = prs_parse_command(st);
    if (first == NULL) {
        return NULL;
    }
    if (!negated && prs_peek(st)->kind != PSH_TOK_PIPE) {
        return first;
    }
    {
        struct psh_node *pipe_node = prs_new_node(st, PSH_NODE_PIPE);

        if (pipe_node == NULL) {
            psh_node_free(first);
            return NULL;
        }
        pipe_node->u.pipe.negated = negated;
        pipe_node->u.pipe.stages = (struct psh_node **)malloc(sizeof(*pipe_node->u.pipe.stages));
        if (pipe_node->u.pipe.stages == NULL) {
            st->err = PSH_PARSE_OOM;
            psh_node_free(first);
            psh_node_free(pipe_node);
            return NULL;
        }
        pipe_node->u.pipe.stages[0] = first;
        pipe_node->u.pipe.stage_count = 1;
        while (prs_peek(st)->kind == PSH_TOK_PIPE) {
            struct psh_node *stage;
            struct psh_node **grown;

            (void)prs_advance(st);
            prs_skip_newlines(st);
            stage = prs_parse_command(st);
            if (stage == NULL) {
                psh_node_free(pipe_node);
                return NULL;
            }
            grown = (struct psh_node **)realloc(
                pipe_node->u.pipe.stages,
                (pipe_node->u.pipe.stage_count + 1U) * sizeof(*grown)
            );
            if (grown == NULL) {
                st->err = PSH_PARSE_OOM;
                psh_node_free(stage);
                psh_node_free(pipe_node);
                return NULL;
            }
            pipe_node->u.pipe.stages = grown;
            pipe_node->u.pipe.stages[pipe_node->u.pipe.stage_count++] = stage;
        }
        return pipe_node;
    }
}

static struct psh_node *prs_parse_and_or(struct prs_state *st)
{
    struct psh_node *left = prs_parse_pipeline(st);

    if (left == NULL) {
        return NULL;
    }
    while (prs_peek(st)->kind == PSH_TOK_AND_IF || prs_peek(st)->kind == PSH_TOK_OR_IF) {
        enum psh_node_kind kind = prs_advance(st)->kind == PSH_TOK_AND_IF
            ? PSH_NODE_AND : PSH_NODE_OR;
        struct psh_node *right;
        struct psh_node *pair;

        prs_skip_newlines(st);
        right = prs_parse_pipeline(st);
        if (right == NULL) {
            psh_node_free(left);
            return NULL;
        }
        pair = prs_new_node(st, kind);
        if (pair == NULL) {
            psh_node_free(left);
            psh_node_free(right);
            return NULL;
        }
        pair->u.pair.left = left;
        pair->u.pair.right = right;
        left = pair;
    }
    return left;
}

static bool prs_starts_command(const struct prs_state *st)
{
    enum psh_tok_kind k = prs_peek(st)->kind;

    if (
        k == PSH_TOK_EOF || k == PSH_TOK_RPAREN || k == PSH_TOK_SEMI
        || k == PSH_TOK_DSEMI || k == PSH_TOK_AMP || k == PSH_TOK_NEWLINE
    ) {
        return false;
    }
    if (prs_is_terminator_kw(st)) {
        return false;
    }
    return k == PSH_TOK_WORD || k == PSH_TOK_LPAREN || k == PSH_TOK_IO_NUMBER || prs_is_redir_op(k);
}

static struct psh_node *prs_parse_compound_list(struct prs_state *st)
{
    struct psh_list_item *items = NULL;
    size_t count = 0;
    size_t cap = 0;

    prs_skip_newlines(st);
    if (!prs_starts_command(st)) {
        return NULL;
    }
    for (;;) {
        struct psh_node *cmd = prs_parse_and_or(st);
        enum psh_tok_kind sep;
        bool async = false;

        if (cmd == NULL) {
            for (size_t i = 0; i < count; ++i) {
                psh_node_free(items[i].cmd);
            }
            free(items);
            return NULL;
        }
        sep = prs_peek(st)->kind;
        if (sep == PSH_TOK_SEMI || sep == PSH_TOK_AMP || sep == PSH_TOK_NEWLINE) {
            async = (sep == PSH_TOK_AMP);
            (void)prs_advance(st);
            prs_skip_newlines(st);
        }
        if (count == cap) {
            size_t ncap = cap == 0 ? 4U : cap * 2U;
            struct psh_list_item *grown = (struct psh_list_item *)realloc(
                items, ncap * sizeof(*grown)
            );

            if (grown == NULL) {
                st->err = PSH_PARSE_OOM;
                psh_node_free(cmd);
                for (size_t i = 0; i < count; ++i) {
                    psh_node_free(items[i].cmd);
                }
                free(items);
                return NULL;
            }
            items = grown;
            cap = ncap;
        }
        items[count].cmd = cmd;
        items[count].async = async;
        ++count;
        if (sep != PSH_TOK_SEMI && sep != PSH_TOK_AMP && sep != PSH_TOK_NEWLINE) {
            break;
        }
        if (!prs_starts_command(st)) {
            break;
        }
    }
    if (count == 1 && !items[0].async) {
        struct psh_node *only = items[0].cmd;

        free(items);
        return only;
    }
    {
        struct psh_node *list = prs_new_node(st, PSH_NODE_LIST);

        if (list == NULL) {
            for (size_t i = 0; i < count; ++i) {
                psh_node_free(items[i].cmd);
            }
            free(items);
            return NULL;
        }
        list->u.list.items = items;
        list->u.list.count = count;
        return list;
    }
}

enum psh_parse_status psh_parse_string(const char *input, struct psh_node **root_out)
{
    struct psh_tokens tokens = {0};
    struct prs_state st = {0};
    enum psh_lex_status lst;
    struct psh_node *root;

    if (input == NULL || root_out == NULL) {
        return PSH_PARSE_SYNTAX;
    }
    *root_out = NULL;
    lst = psh_tokenize(input, &tokens);
    if (lst == PSH_LEX_OOM) {
        return PSH_PARSE_OOM;
    }
    if (lst != PSH_LEX_OK) {
        return PSH_PARSE_SYNTAX;
    }
    st.tokens = &tokens;
    st.pos = 0;
    st.depth = 0;
    st.err = PSH_PARSE_OK;

    prs_skip_newlines(&st);
    if (prs_peek(&st)->kind == PSH_TOK_EOF) {
        psh_tokens_free(&tokens);
        return PSH_PARSE_EMPTY;
    }
    root = prs_parse_compound_list(&st);
    prs_skip_newlines(&st);
    if (root == NULL || st.err != PSH_PARSE_OK || prs_peek(&st)->kind != PSH_TOK_EOF) {
        enum psh_parse_status out_err = st.err != PSH_PARSE_OK ? st.err : PSH_PARSE_SYNTAX;

        psh_node_free(root);
        psh_tokens_free(&tokens);
        return out_err;
    }
    psh_tokens_free(&tokens);
    *root_out = root;
    return PSH_PARSE_OK;
}

static char *prs_dup_raw(const char *s)
{
    size_t len;
    char *copy;

    if (s == NULL) {
        return NULL;
    }
    len = strlen(s);
    copy = (char *)malloc(len + 1U);
    if (copy != NULL) {
        memcpy(copy, s, len + 1U);
    }
    return copy;
}

static char **prs_clone_strv(char *const *src, size_t count)
{
    char **dst;

    if (count == 0 || src == NULL) {
        return NULL;
    }
    dst = (char **)calloc(count, sizeof(char *));
    if (dst == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < count; ++i) {
        dst[i] = prs_dup_raw(src[i]);
        if (dst[i] == NULL) {
            psh_free_strv(dst, i);
            return NULL;
        }
    }
    return dst;
}

struct psh_node *psh_node_clone(const struct psh_node *node)
{
    struct psh_node *copy;

    if (node == NULL) {
        return NULL;
    }
    copy = (struct psh_node *)calloc(1, sizeof(*copy));
    if (copy == NULL) {
        return NULL;
    }
    copy->kind = node->kind;
    if (node->redir_count > 0) {
        copy->redirs = (struct psh_redir *)calloc(node->redir_count, sizeof(*copy->redirs));
        if (copy->redirs == NULL) {
            free(copy);
            return NULL;
        }
        for (size_t i = 0; i < node->redir_count; ++i) {
            copy->redirs[i].kind = node->redirs[i].kind;
            copy->redirs[i].fd = node->redirs[i].fd;
            copy->redirs[i].target = prs_dup_raw(node->redirs[i].target);
            if (copy->redirs[i].target == NULL) {
                copy->redir_count = i;
                psh_node_free(copy);
                return NULL;
            }
            copy->redir_count = i + 1U;
        }
    }
    switch (node->kind) {
    case PSH_NODE_SIMPLE:
        if (node->u.simple.assign_count > 0) {
            copy->u.simple.assigns = prs_clone_strv(node->u.simple.assigns, node->u.simple.assign_count);
            if (copy->u.simple.assigns == NULL) { psh_node_free(copy); return NULL; }
            copy->u.simple.assign_count = node->u.simple.assign_count;
        }
        if (node->u.simple.word_count > 0) {
            copy->u.simple.words = prs_clone_strv(node->u.simple.words, node->u.simple.word_count);
            if (copy->u.simple.words == NULL) { psh_node_free(copy); return NULL; }
            copy->u.simple.word_count = node->u.simple.word_count;
        }
        break;
    case PSH_NODE_PIPE:
        copy->u.pipe.negated = node->u.pipe.negated;
        if (node->u.pipe.stage_count > 0) {
            copy->u.pipe.stages = (struct psh_node **)calloc(
                node->u.pipe.stage_count, sizeof(*copy->u.pipe.stages)
            );
            if (copy->u.pipe.stages == NULL) { psh_node_free(copy); return NULL; }
            for (size_t i = 0; i < node->u.pipe.stage_count; ++i) {
                copy->u.pipe.stages[i] = psh_node_clone(node->u.pipe.stages[i]);
                if (copy->u.pipe.stages[i] == NULL) { psh_node_free(copy); return NULL; }
                copy->u.pipe.stage_count = i + 1U;
            }
        }
        break;
    case PSH_NODE_AND:
    case PSH_NODE_OR:
        copy->u.pair.left = psh_node_clone(node->u.pair.left);
        copy->u.pair.right = psh_node_clone(node->u.pair.right);
        if (copy->u.pair.left == NULL || copy->u.pair.right == NULL) {
            psh_node_free(copy);
            return NULL;
        }
        break;
    case PSH_NODE_LIST:
        if (node->u.list.count > 0) {
            copy->u.list.items = (struct psh_list_item *)calloc(
                node->u.list.count, sizeof(*copy->u.list.items)
            );
            if (copy->u.list.items == NULL) { psh_node_free(copy); return NULL; }
            for (size_t i = 0; i < node->u.list.count; ++i) {
                copy->u.list.items[i].async = node->u.list.items[i].async;
                copy->u.list.items[i].cmd = psh_node_clone(node->u.list.items[i].cmd);
                if (copy->u.list.items[i].cmd == NULL) { psh_node_free(copy); return NULL; }
                copy->u.list.count = i + 1U;
            }
        }
        break;
    case PSH_NODE_SUBSHELL:
    case PSH_NODE_BRACE:
        copy->u.subshell.body = psh_node_clone(node->u.subshell.body);
        if (copy->u.subshell.body == NULL) { psh_node_free(copy); return NULL; }
        break;
    case PSH_NODE_IF:
        copy->u.if_cmd.cond = psh_node_clone(node->u.if_cmd.cond);
        copy->u.if_cmd.then_body = psh_node_clone(node->u.if_cmd.then_body);
        if (node->u.if_cmd.else_body != NULL) {
            copy->u.if_cmd.else_body = psh_node_clone(node->u.if_cmd.else_body);
            if (copy->u.if_cmd.else_body == NULL) { psh_node_free(copy); return NULL; }
        }
        if (copy->u.if_cmd.cond == NULL || copy->u.if_cmd.then_body == NULL) {
            psh_node_free(copy);
            return NULL;
        }
        break;
    case PSH_NODE_WHILE:
        copy->u.while_cmd.until = node->u.while_cmd.until;
        copy->u.while_cmd.cond = psh_node_clone(node->u.while_cmd.cond);
        copy->u.while_cmd.body = psh_node_clone(node->u.while_cmd.body);
        if (copy->u.while_cmd.cond == NULL || copy->u.while_cmd.body == NULL) {
            psh_node_free(copy);
            return NULL;
        }
        break;
    case PSH_NODE_FOR:
        copy->u.for_cmd.has_in = node->u.for_cmd.has_in;
        copy->u.for_cmd.var_name = prs_dup_raw(node->u.for_cmd.var_name);
        if (copy->u.for_cmd.var_name == NULL) { psh_node_free(copy); return NULL; }
        if (node->u.for_cmd.word_count > 0) {
            copy->u.for_cmd.words = prs_clone_strv(node->u.for_cmd.words, node->u.for_cmd.word_count);
            if (copy->u.for_cmd.words == NULL) { psh_node_free(copy); return NULL; }
            copy->u.for_cmd.word_count = node->u.for_cmd.word_count;
        }
        copy->u.for_cmd.body = psh_node_clone(node->u.for_cmd.body);
        if (copy->u.for_cmd.body == NULL) { psh_node_free(copy); return NULL; }
        break;
    case PSH_NODE_CASE:
        copy->u.case_cmd.word = prs_dup_raw(node->u.case_cmd.word);
        if (copy->u.case_cmd.word == NULL) { psh_node_free(copy); return NULL; }
        if (node->u.case_cmd.item_count > 0) {
            copy->u.case_cmd.items = (struct psh_case_item *)calloc(
                node->u.case_cmd.item_count, sizeof(*copy->u.case_cmd.items)
            );
            if (copy->u.case_cmd.items == NULL) { psh_node_free(copy); return NULL; }
            for (size_t i = 0; i < node->u.case_cmd.item_count; ++i) {
                struct psh_case_item *dst = &copy->u.case_cmd.items[i];
                const struct psh_case_item *src = &node->u.case_cmd.items[i];

                dst->patterns = prs_clone_strv(src->patterns, src->pattern_count);
                if (src->pattern_count > 0 && dst->patterns == NULL) {
                    psh_node_free(copy);
                    return NULL;
                }
                dst->pattern_count = src->pattern_count;
                if (src->body != NULL) {
                    dst->body = psh_node_clone(src->body);
                    if (dst->body == NULL) {
                        copy->u.case_cmd.item_count = i + 1U;
                        psh_node_free(copy);
                        return NULL;
                    }
                }
                copy->u.case_cmd.item_count = i + 1U;
            }
        }
        break;
    case PSH_NODE_FUNCDEF:
        copy->u.funcdef.name = prs_dup_raw(node->u.funcdef.name);
        copy->u.funcdef.body = psh_node_clone(node->u.funcdef.body);
        if (copy->u.funcdef.name == NULL || copy->u.funcdef.body == NULL) {
            psh_node_free(copy);
            return NULL;
        }
        break;
    }
    return copy;
}

void psh_node_free(struct psh_node *node)
{
    if (node == NULL) {
        return;
    }
    for (size_t i = 0; i < node->redir_count; ++i) {
        free(node->redirs[i].target);
    }
    free(node->redirs);
    switch (node->kind) {
    case PSH_NODE_SIMPLE:
        psh_free_strv(node->u.simple.assigns, node->u.simple.assign_count);
        psh_free_strv(node->u.simple.words, node->u.simple.word_count);
        break;
    case PSH_NODE_PIPE:
        for (size_t i = 0; i < node->u.pipe.stage_count; ++i) {
            psh_node_free(node->u.pipe.stages[i]);
        }
        free(node->u.pipe.stages);
        break;
    case PSH_NODE_AND:
    case PSH_NODE_OR:
        psh_node_free(node->u.pair.left);
        psh_node_free(node->u.pair.right);
        break;
    case PSH_NODE_LIST:
        for (size_t i = 0; i < node->u.list.count; ++i) {
            psh_node_free(node->u.list.items[i].cmd);
        }
        free(node->u.list.items);
        break;
    case PSH_NODE_SUBSHELL:
    case PSH_NODE_BRACE:
        psh_node_free(node->u.subshell.body);
        break;
    case PSH_NODE_IF:
        psh_node_free(node->u.if_cmd.cond);
        psh_node_free(node->u.if_cmd.then_body);
        psh_node_free(node->u.if_cmd.else_body);
        break;
    case PSH_NODE_WHILE:
        psh_node_free(node->u.while_cmd.cond);
        psh_node_free(node->u.while_cmd.body);
        break;
    case PSH_NODE_FOR:
        free(node->u.for_cmd.var_name);
        psh_free_strv(node->u.for_cmd.words, node->u.for_cmd.word_count);
        psh_node_free(node->u.for_cmd.body);
        break;
    case PSH_NODE_CASE:
        free(node->u.case_cmd.word);
        for (size_t i = 0; i < node->u.case_cmd.item_count; ++i) {
            psh_free_strv(
                node->u.case_cmd.items[i].patterns,
                node->u.case_cmd.items[i].pattern_count
            );
            psh_node_free(node->u.case_cmd.items[i].body);
        }
        free(node->u.case_cmd.items);
        break;
    case PSH_NODE_FUNCDEF:
        free(node->u.funcdef.name);
        psh_node_free(node->u.funcdef.body);
        break;
    }
    free(node);
}
