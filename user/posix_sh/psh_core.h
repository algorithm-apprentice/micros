#ifndef MICROS_USER_POSIX_SH_CORE_H
#define MICROS_USER_POSIX_SH_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PSH_MAX_PARSE_DEPTH = 48,
    PSH_MAX_EXPAND_DEPTH = 16,
    PSH_MAX_ARITH_DEPTH = 48,
    PSH_MAX_HEREDOC_PENDING = 16,
};

enum psh_tok_kind {
    PSH_TOK_EOF = 0,
    PSH_TOK_NEWLINE,
    PSH_TOK_WORD,
    PSH_TOK_IO_NUMBER,
    PSH_TOK_SEMI,
    PSH_TOK_DSEMI,
    PSH_TOK_AMP,
    PSH_TOK_PIPE,
    PSH_TOK_AND_IF,
    PSH_TOK_OR_IF,
    PSH_TOK_LPAREN,
    PSH_TOK_RPAREN,
    PSH_TOK_LT,
    PSH_TOK_GT,
    PSH_TOK_DGT,
    PSH_TOK_CLOBBER,
    PSH_TOK_LTAND,
    PSH_TOK_GTAND,
    PSH_TOK_DLESS,
    PSH_TOK_DLESSDASH,
    PSH_TOK_LESSGREAT,
};

struct psh_token {
    enum psh_tok_kind kind;
    char *text;
    char *heredoc_body;
    bool heredoc_quoted;
};

struct psh_tokens {
    struct psh_token *items;
    size_t count;
    size_t cap;
};

enum psh_lex_status {
    PSH_LEX_OK = 0,
    PSH_LEX_SYNTAX,
    PSH_LEX_OOM,
};

enum psh_lex_status psh_tokenize(const char *input, struct psh_tokens *out);
void psh_tokens_free(struct psh_tokens *tokens);

enum psh_redir_kind {
    PSH_REDIR_IN = 0,
    PSH_REDIR_OUT,
    PSH_REDIR_APPEND,
    PSH_REDIR_CLOBBER,
    PSH_REDIR_DUP_IN,
    PSH_REDIR_DUP_OUT,
    PSH_REDIR_RW,
    PSH_REDIR_HEREDOC,
    PSH_REDIR_HEREDOC_LIT,
};

struct psh_redir {
    enum psh_redir_kind kind;
    int fd;
    char *target;
};

enum psh_node_kind {
    PSH_NODE_SIMPLE = 1,
    PSH_NODE_PIPE,
    PSH_NODE_AND,
    PSH_NODE_OR,
    PSH_NODE_LIST,
    PSH_NODE_SUBSHELL,
    PSH_NODE_BRACE,
    PSH_NODE_IF,
    PSH_NODE_WHILE,
    PSH_NODE_FOR,
    PSH_NODE_CASE,
    PSH_NODE_FUNCDEF,
};

struct psh_list_item {
    struct psh_node *cmd;
    bool async;
};

struct psh_case_item {
    char **patterns;
    size_t pattern_count;
    struct psh_node *body;
};

struct psh_node {
    enum psh_node_kind kind;
    struct psh_redir *redirs;
    size_t redir_count;
    union {
        struct {
            char **assigns;
            size_t assign_count;
            char **words;
            size_t word_count;
        } simple;
        struct {
            struct psh_node **stages;
            size_t stage_count;
            bool negated;
        } pipe;
        struct {
            struct psh_node *left;
            struct psh_node *right;
        } pair;
        struct {
            struct psh_list_item *items;
            size_t count;
        } list;
        struct {
            struct psh_node *body;
        } subshell;
        struct {
            struct psh_node *cond;
            struct psh_node *then_body;
            struct psh_node *else_body;
        } if_cmd;
        struct {
            struct psh_node *cond;
            struct psh_node *body;
            bool until;
        } while_cmd;
        struct {
            char *var_name;
            char **words;
            size_t word_count;
            bool has_in;
            struct psh_node *body;
        } for_cmd;
        struct {
            char *word;
            struct psh_case_item *items;
            size_t item_count;
        } case_cmd;
        struct {
            char *name;
            struct psh_node *body;
        } funcdef;
    } u;
};

enum psh_parse_status {
    PSH_PARSE_OK = 0,
    PSH_PARSE_EMPTY,
    PSH_PARSE_SYNTAX,
    PSH_PARSE_OOM,
};

enum psh_parse_status psh_parse_string(const char *input, struct psh_node **root_out);
struct psh_node *psh_node_clone(const struct psh_node *node);
void psh_node_free(struct psh_node *node);
bool psh_is_valid_name(const char *s, size_t len);

struct psh_expand_env {
    const char *(*get_var)(void *ctx, const char *name);
    bool (*set_var)(void *ctx, const char *name, const char *value);
    bool (*list_dir)(void *ctx, const char *dir_path, char ***names_out, size_t *count_out);
    bool (*cmd_subst)(void *ctx, const char *cmd, char **out_str, int *status_out);
    void *ctx;
    int last_status;
    long self_pid;
    long last_bg_pid;
    const char *arg0;
    int argc;
    char *const *argv;
    bool nounset;
    bool had_cmd_subst;
    int last_cmd_subst_status;
    bool fatal_error;
};

enum psh_arith_status {
    PSH_ARITH_OK = 0,
    PSH_ARITH_SYNTAX,
    PSH_ARITH_DIVZERO,
    PSH_ARITH_UNBOUND,
    PSH_ARITH_OOM,
};

enum psh_arith_status psh_eval_arith(
    const char *expr,
    struct psh_expand_env *env,
    int64_t *result_out
);

bool psh_glob_match(const char *pattern, const char *text);
bool psh_pattern_match(const char *pattern, const char *text);

bool psh_expand_single(
    const char *raw,
    struct psh_expand_env *env,
    char **out_str,
    bool *unbound_error
);

bool psh_expand_pattern(
    const char *raw,
    struct psh_expand_env *env,
    char **out_pat,
    bool *unbound_error
);

bool psh_expand_heredoc(
    const char *raw,
    struct psh_expand_env *env,
    char **out_str,
    bool *unbound_error
);

bool psh_expand_words(
    char *const *raw_words,
    size_t raw_count,
    struct psh_expand_env *env,
    char ***out_argv,
    size_t *out_argc,
    bool *unbound_error
);

void psh_free_strv(char **strv, size_t count);

#endif
