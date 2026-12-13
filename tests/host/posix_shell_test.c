#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "user/posix_sh/psh_core.h"
#include "user/posix_sh/psh_runtime.h"

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

struct mock_kv {
    const char *key;
    const char *val;
};

struct mock_env_ctx {
    const struct mock_kv *vars;
    size_t var_count;
    const char *const *dir_entries;
    size_t dir_count;
    const char *expected_dir;
    size_t list_dir_calls;
};

static const char *mock_get_var(void *ctx, const char *name)
{
    const struct mock_env_ctx *m = (const struct mock_env_ctx *)ctx;

    for (size_t i = 0; i < m->var_count; ++i) {
        if (strcmp(m->vars[i].key, name) == 0) {
            return m->vars[i].val;
        }
    }
    return NULL;
}

static bool mock_list_dir(void *ctx, const char *dir_path, char ***names_out, size_t *count_out)
{
    struct mock_env_ctx *m = (struct mock_env_ctx *)ctx;
    char **arr;

    ++m->list_dir_calls;
    if (m->expected_dir != NULL && strcmp(dir_path, m->expected_dir) != 0) {
        return false;
    }
    arr = (char **)calloc(m->dir_count + 1U, sizeof(char *));
    if (arr == NULL) {
        return false;
    }
    for (size_t i = 0; i < m->dir_count; ++i) {
        size_t len = strlen(m->dir_entries[i]);

        arr[i] = (char *)malloc(len + 1U);
        if (arr[i] == NULL) {
            psh_free_strv(arr, i);
            return false;
        }
        memcpy(arr[i], m->dir_entries[i], len + 1U);
    }
    *names_out = arr;
    *count_out = m->dir_count;
    return true;
}

static bool test_lexer(void)
{
    struct psh_tokens toks = {0};

    EXPECT_TRUE(psh_tokenize("echo 'a b' \"c\\$d\" 2>&1 | cat >>/tmp/out # comment\n", &toks) == PSH_LEX_OK);
    EXPECT_TRUE(
        toks.count == 12
        && toks.items[0].kind == PSH_TOK_WORD && strcmp(toks.items[0].text, "echo") == 0
        && toks.items[1].kind == PSH_TOK_WORD && strcmp(toks.items[1].text, "'a b'") == 0
        && toks.items[2].kind == PSH_TOK_WORD && strcmp(toks.items[2].text, "\"c\\$d\"") == 0
        && toks.items[3].kind == PSH_TOK_IO_NUMBER && strcmp(toks.items[3].text, "2") == 0
        && toks.items[4].kind == PSH_TOK_GTAND
        && toks.items[5].kind == PSH_TOK_WORD && strcmp(toks.items[5].text, "1") == 0
        && toks.items[6].kind == PSH_TOK_PIPE
        && toks.items[7].kind == PSH_TOK_WORD && strcmp(toks.items[7].text, "cat") == 0
        && toks.items[8].kind == PSH_TOK_DGT
        && toks.items[9].kind == PSH_TOK_WORD && strcmp(toks.items[9].text, "/tmp/out") == 0
        && toks.items[10].kind == PSH_TOK_NEWLINE
        && toks.items[11].kind == PSH_TOK_EOF
    );
    psh_tokens_free(&toks);

    EXPECT_TRUE(psh_tokenize("echo ${X:-a b} \\\nmore", &toks) == PSH_LEX_OK);
    EXPECT_TRUE(
        toks.count == 4
        && strcmp(toks.items[0].text, "echo") == 0
        && strcmp(toks.items[1].text, "${X:-a b}") == 0
        && strcmp(toks.items[2].text, "more") == 0
        && toks.items[3].kind == PSH_TOK_EOF
    );
    psh_tokens_free(&toks);

    EXPECT_TRUE(psh_tokenize("echo 'unterminated", &toks) == PSH_LEX_SYNTAX);
    EXPECT_TRUE(psh_tokenize("echo \"unterminated", &toks) == PSH_LEX_SYNTAX);
    EXPECT_TRUE(psh_tokenize("echo \"${unterminated\"", &toks) == PSH_LEX_SYNTAX);
    EXPECT_TRUE(psh_tokenize("echo ${unterminated", &toks) == PSH_LEX_SYNTAX);
    EXPECT_TRUE(psh_tokenize("echo \\", &toks) == PSH_LEX_SYNTAX);
    return true;
}

static bool test_parser_ast(void)
{
    struct psh_node *root = NULL;

    EXPECT_TRUE(psh_parse_string("   # only comment\n\n", &root) == PSH_PARSE_EMPTY && root == NULL);

    /* Flat list: '&' binds ONLY to its immediately preceding and_or (not earlier list items). */
    EXPECT_TRUE(
        psh_parse_string("X=1; echo bg & echo fg", &root) == PSH_PARSE_OK
        && root->kind == PSH_NODE_LIST
        && root->u.list.count == 3
        && !root->u.list.items[0].async
        && root->u.list.items[1].async
        && !root->u.list.items[2].async
    );
    psh_node_free(root);

    EXPECT_TRUE(
        psh_parse_string("a & b &", &root) == PSH_PARSE_OK
        && root->kind == PSH_NODE_LIST
        && root->u.list.count == 2
        && root->u.list.items[0].async
        && root->u.list.items[1].async
    );
    psh_node_free(root);

    /* Mixed assignments, redirections, pipeline negation, and-or, background item */
    EXPECT_TRUE(
        psh_parse_string("A=1 >out echo hi && ! cat <in | wc -l || (echo fallback) &", &root)
            == PSH_PARSE_OK
        && root != NULL
        && root->kind == PSH_NODE_LIST
        && root->u.list.count == 1
        && root->u.list.items[0].async
        && root->u.list.items[0].cmd->kind == PSH_NODE_OR
    );
    {
        const struct psh_node *or_n = root->u.list.items[0].cmd;
        const struct psh_node *and_n = or_n->u.pair.left;
        const struct psh_node *simp = and_n->u.pair.left;
        const struct psh_node *pipe_n = and_n->u.pair.right;
        const struct psh_node *sub = or_n->u.pair.right;

        EXPECT_TRUE(
            and_n->kind == PSH_NODE_AND
            && simp->kind == PSH_NODE_SIMPLE
            && simp->u.simple.assign_count == 1 && strcmp(simp->u.simple.assigns[0], "A=1") == 0
            && simp->u.simple.word_count == 2 && strcmp(simp->u.simple.words[0], "echo") == 0
            && simp->redir_count == 1 && simp->redirs[0].kind == PSH_REDIR_OUT && simp->redirs[0].fd == 1
            && pipe_n->kind == PSH_NODE_PIPE && pipe_n->u.pipe.negated && pipe_n->u.pipe.stage_count == 2
            && sub->kind == PSH_NODE_SUBSHELL && sub->u.subshell.body->kind == PSH_NODE_SIMPLE
        );
    }
    psh_node_free(root);

    /* Flat list parses 30 statements in O(1) depth without recursion. */
    {
        char big[512];
        size_t pos = 0;

        for (int i = 0; i < 30; ++i) {
            pos += (size_t)snprintf(big + pos, sizeof(big) - pos, "x=%d;", i);
        }
        EXPECT_TRUE(
            psh_parse_string(big, &root) == PSH_PARSE_OK
            && root->kind == PSH_NODE_LIST
            && root->u.list.count == 30
        );
        psh_node_free(root);
    }

    /* if / elif / else / fi with trailing redirection */
    EXPECT_TRUE(
        psh_parse_string("if test -f a; then echo 1; elif test -d b; then echo 2; else echo 3; fi >res", &root)
            == PSH_PARSE_OK
        && root->kind == PSH_NODE_IF
        && root->redir_count == 1 && strcmp(root->redirs[0].target, "res") == 0
        && root->u.if_cmd.else_body != NULL
        && root->u.if_cmd.else_body->kind == PSH_NODE_IF
        && root->u.if_cmd.else_body->u.if_cmd.else_body != NULL
    );
    psh_node_free(root);

    /* while / until / for */
    EXPECT_TRUE(
        psh_parse_string("for x in a b c; do while false; do echo $x; done; done", &root)
            == PSH_PARSE_OK
        && root->kind == PSH_NODE_FOR
        && strcmp(root->u.for_cmd.var_name, "x") == 0
        && root->u.for_cmd.has_in && root->u.for_cmd.word_count == 3
        && root->u.for_cmd.body->kind == PSH_NODE_WHILE
        && !root->u.for_cmd.body->u.while_cmd.until
    );
    psh_node_free(root);

    EXPECT_TRUE(
        psh_parse_string("for item; do echo $item; done", &root) == PSH_PARSE_OK
        && root->kind == PSH_NODE_FOR && !root->u.for_cmd.has_in
    );
    psh_node_free(root);

    /* Syntax errors must fail cleanly without leaking memory. */
    EXPECT_TRUE(psh_parse_string("echo a |", &root) == PSH_PARSE_SYNTAX && root == NULL);
    EXPECT_TRUE(psh_parse_string("if true; then echo x", &root) == PSH_PARSE_SYNTAX && root == NULL);
    EXPECT_TRUE(psh_parse_string("for 1bad in a; do echo x; done", &root) == PSH_PARSE_SYNTAX && root == NULL);
    EXPECT_TRUE(psh_parse_string("echo >", &root) == PSH_PARSE_SYNTAX && root == NULL);
    EXPECT_TRUE(psh_parse_string("(echo hi", &root) == PSH_PARSE_SYNTAX && root == NULL);
    EXPECT_TRUE(psh_parse_string("then echo x; fi", &root) == PSH_PARSE_SYNTAX && root == NULL);
    return true;
}

static bool test_expander_and_glob(void)
{
    static const struct mock_kv vars[] = {
        {"HOME", "/root"},
        {"FOO", "hello world"},
        {"EMPTY", ""},
        {"IFS_COLON", "a:b::c"},
    };
    static const char *const files[] = {".", "..", ".hidden", "b.txt", "a.txt", "c.log"};
    static char *const pos_args[] = {"arg one", "arg2"};
    struct mock_env_ctx ctx = {
        .vars = vars,
        .var_count = sizeof(vars) / sizeof(vars[0]),
        .dir_entries = files,
        .dir_count = sizeof(files) / sizeof(files[0]),
        .expected_dir = "/etc",
    };
    struct psh_expand_env env = {
        .get_var = mock_get_var,
        .list_dir = mock_list_dir,
        .ctx = &ctx,
        .last_status = 42,
        .self_pid = 123,
        .last_bg_pid = 456,
        .arg0 = "/bin/sh",
        .argc = 2,
        .argv = pos_args,
        .nounset = false,
    };
    char *single = NULL;
    bool unbound = false;

    /* Tilde, parameter forms, specials, quoting, ${#@} */
    EXPECT_TRUE(psh_expand_single("~/sub", &env, &single, &unbound) && strcmp(single, "/root/sub") == 0);
    free(single);
    EXPECT_TRUE(psh_expand_single("'$FOO'", &env, &single, &unbound) && strcmp(single, "$FOO") == 0);
    free(single);
    EXPECT_TRUE(
        psh_expand_single("${EMPTY:-def}|${EMPTY-def}|${FOO:+yes}|${#FOO}|${#@}|$?|$#|$$|$!", &env, &single, &unbound)
        && strcmp(single, "def||yes|11|2|42|2|123|456") == 0
    );
    free(single);

    /* Apostrophe inside double-quoted ${...} is literal; single-quoted '}' outside "..." is quoted. */
    EXPECT_TRUE(
        psh_expand_single("\"${FOO:-don't} world\"", &env, &single, &unbound)
        && strcmp(single, "hello world world") == 0
    );
    free(single);
    EXPECT_TRUE(
        psh_expand_single("\"${UNSET:-don't} world\"", &env, &single, &unbound)
        && strcmp(single, "don't world") == 0
    );
    free(single);
    EXPECT_TRUE(
        psh_expand_single("${UNSET:-'a}b'}", &env, &single, &unbound)
        && strcmp(single, "a}b") == 0
    );
    free(single);

    /* Special parameter set to empty string: ${1-def} must be "", ${1:-def} must be "def", ${1+alt} must be "alt". */
    {
        char *empty_pos[] = {""};
        struct psh_expand_env e2 = env;

        e2.argc = 1;
        e2.argv = empty_pos;
        EXPECT_TRUE(
            psh_expand_single("${1-def}|${1:-def}|${1+alt}|${1:+alt}", &e2, &single, &unbound)
            && strcmp(single, "|def|alt|") == 0
        );
        free(single);
    }

    /* Custom IFS splits expanded values ONLY, never literal unquoted characters! */
    {
        static const struct mock_kv ifs_vars[] = {
            {"IFS", ":/"},
            {"VAL", "a:b::c"},
        };
        struct mock_env_ctx ifs_ctx = {
            .vars = ifs_vars,
            .var_count = 2,
        };
        struct psh_expand_env ifs_env = env;
        char *raw[] = {"/etc/motd", "$VAL"};
        char **argv = NULL;
        size_t argc = 0;

        ifs_env.ctx = &ifs_ctx;
        ifs_env.list_dir = NULL;
        EXPECT_TRUE(psh_expand_words(raw, 2, &ifs_env, &argv, &argc, &unbound));
        EXPECT_TRUE(
            argc == 5
            && strcmp(argv[0], "/etc/motd") == 0
            && strcmp(argv[1], "a") == 0
            && strcmp(argv[2], "b") == 0
            && strcmp(argv[3], "") == 0
            && strcmp(argv[4], "c") == 0
        );
        psh_free_strv(argv, argc);
    }

    /* Unquoted IFS splitting vs double-quoted preservation vs "$@" vs globbing */
    {
        char *raw[] = {"$FOO", "\"$FOO\"", "$UNSET", "\"\"", "\"$@\"", "/etc/*.txt", "/etc/*.none"};
        char **argv = NULL;
        size_t argc = 0;

        EXPECT_TRUE(psh_expand_words(raw, 7, &env, &argv, &argc, &unbound) && !unbound);
        EXPECT_TRUE(
            argc == 9
            && strcmp(argv[0], "hello") == 0
            && strcmp(argv[1], "world") == 0
            && strcmp(argv[2], "hello world") == 0
            && strcmp(argv[3], "") == 0
            && strcmp(argv[4], "arg one") == 0
            && strcmp(argv[5], "arg2") == 0
            && strcmp(argv[6], "/etc/a.txt") == 0
            && strcmp(argv[7], "/etc/b.txt") == 0
            && strcmp(argv[8], "/etc/*.none") == 0
        );
        psh_free_strv(argv, argc);
    }

    /* set -u (nounset) rejects unset named variables AND unset positional parameters ($3). */
    env.nounset = true;
    EXPECT_TRUE(!psh_expand_single("$NO_SUCH_VAR", &env, &single, &unbound) && unbound && single == NULL);
    EXPECT_TRUE(!psh_expand_single("$3", &env, &single, &unbound) && unbound && single == NULL);
    EXPECT_TRUE(psh_expand_single("${NO_SUCH_VAR:-ok}", &env, &single, &unbound) && !unbound && strcmp(single, "ok") == 0);
    free(single);
    EXPECT_TRUE(psh_expand_single("${3:-p3}", &env, &single, &unbound) && !unbound && strcmp(single, "p3") == 0);
    free(single);

    /* Regression: lone '[' (as in '[ -f x ]') is not a glob and must not call list_dir. */
    {
        char *bracket_raw[] = {"[", "-f", "x", "]"};
        char **argv = NULL;
        size_t argc = 0;
        size_t before = ctx.list_dir_calls;

        env.nounset = false;
        EXPECT_TRUE(psh_expand_words(bracket_raw, 4, &env, &argv, &argc, &unbound));
        EXPECT_TRUE(argc == 4 && strcmp(argv[0], "[") == 0 && ctx.list_dir_calls == before);
        psh_free_strv(argv, argc);
    }

    /* Glob matcher edge cases including multi-'*' pathological pattern (must run fast iteratively). */
    EXPECT_TRUE(psh_glob_match("*.txt", "hello.txt"));
    EXPECT_TRUE(!psh_glob_match("*.txt", ".hidden.txt"));
    EXPECT_TRUE(psh_glob_match(".*.txt", ".hidden.txt"));
    EXPECT_TRUE(psh_glob_match("a?c[0-9][!a-z]", "aXc5Z"));
    EXPECT_TRUE(!psh_glob_match("a?c[0-9][!a-z]", "aXc5m"));
    EXPECT_TRUE(psh_glob_match("foo\\*bar", "foo*bar"));
    EXPECT_TRUE(!psh_glob_match("foo\\*bar", "fooXXbar"));
    EXPECT_TRUE(!psh_glob_match("*a*a*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaac"));
    return true;
}

static bool test_vars_export_unset(void)
{
    struct psh_shell sh = {0};
    char **envp;
    bool found_e1 = false;

    /* Export before assignment must persist exported flag when variable is later set. */
    EXPECT_TRUE(psh_var_export(&sh, "E1"));
    EXPECT_TRUE(psh_var_get(&sh, "E1") == NULL);
    envp = psh_vars_build_envp(&sh, NULL, NULL, 0, 8);
    EXPECT_TRUE(envp != NULL && envp[0] == NULL);
    psh_vars_free_envp(envp);

    EXPECT_TRUE(psh_var_set(&sh, "E1", "hello", false));
    EXPECT_TRUE(strcmp(psh_var_get(&sh, "E1"), "hello") == 0);
    envp = psh_vars_build_envp(&sh, NULL, NULL, 0, 8);
    EXPECT_TRUE(envp != NULL);
    for (size_t i = 0; envp[i] != NULL; ++i) {
        if (strcmp(envp[i], "E1=hello") == 0) {
            found_e1 = true;
        }
    }
    EXPECT_TRUE(found_e1);
    psh_vars_free_envp(envp);

    /* Readonly protection and function registry clone/overwrite/unset */
    EXPECT_TRUE(psh_var_set(&sh, "RO1", "v1", false));
    EXPECT_TRUE(psh_var_readonly(&sh, "RO1") && psh_var_is_readonly(&sh, "RO1"));
    EXPECT_TRUE(!psh_var_set(&sh, "RO1", "v2", false));
    EXPECT_TRUE(!psh_var_unset(&sh, "RO1"));
    EXPECT_TRUE(strcmp(psh_var_get(&sh, "RO1"), "v1") == 0);
    {
        struct psh_node *body1 = NULL;
        struct psh_node *body2 = NULL;

        EXPECT_TRUE(psh_parse_string("{ echo one; }", &body1) == PSH_PARSE_OK);
        EXPECT_TRUE(psh_parse_string("{ echo two; }", &body2) == PSH_PARSE_OK);
        EXPECT_TRUE(psh_func_set(&sh, "myfn", body1));
        psh_node_free(body1);
        EXPECT_TRUE(psh_func_get(&sh, "myfn") != NULL);
        EXPECT_TRUE(psh_func_set(&sh, "myfn", body2));
        psh_node_free(body2);
        EXPECT_TRUE(psh_func_unset(&sh, "myfn") && psh_func_get(&sh, "myfn") == NULL);
    }
    EXPECT_TRUE(psh_alias_set(&sh, "ll", "ls -l"));
    EXPECT_TRUE(psh_alias_get(&sh, "ll") != NULL && strcmp(psh_alias_get(&sh, "ll"), "ls -l") == 0);
    EXPECT_TRUE(psh_alias_set(&sh, "ll", "ls -la"));
    EXPECT_TRUE(strcmp(psh_alias_get(&sh, "ll"), "ls -la") == 0);
    EXPECT_TRUE(psh_alias_unset(&sh, "ll") && psh_alias_get(&sh, "ll") == NULL);

    psh_vars_free(&sh);
    return true;
}

static bool test_som18_grammar_and_heredocs(void)
{
    struct psh_node *root = NULL;
    struct psh_node *cloned = NULL;

    /* Multiple here-docs on one line + <<- tab stripping + quoted delimiter */
    EXPECT_TRUE(
        psh_parse_string(
            "cat <<EOF <<-'END'\nline1 $X\nEOF\n\t\tlit $Y\n\tEND\n",
            &root
        ) == PSH_PARSE_OK
        && root != NULL
        && root->kind == PSH_NODE_SIMPLE
        && root->redir_count == 2
        && root->redirs[0].kind == PSH_REDIR_HEREDOC
        && strcmp(root->redirs[0].target, "line1 $X\n") == 0
        && root->redirs[1].kind == PSH_REDIR_HEREDOC_LIT
        && strcmp(root->redirs[1].target, "lit $Y\n") == 0
    );
    cloned = psh_node_clone(root);
    EXPECT_TRUE(
        cloned != NULL
        && cloned->redir_count == 2
        && strcmp(cloned->redirs[0].target, "line1 $X\n") == 0
        && strcmp(cloned->redirs[1].target, "lit $Y\n") == 0
    );
    psh_node_free(cloned);
    psh_node_free(root);

    /* Unterminated here-doc must fail cleanly */
    EXPECT_TRUE(psh_parse_string("cat <<EOF\nhello\n", &root) == PSH_PARSE_SYNTAX && root == NULL);
    EXPECT_TRUE(psh_parse_string("cat <<EOF", &root) == PSH_PARSE_SYNTAX && root == NULL);

    /* case ... esac with optional leading '(', '|', empty clause, and omitted trailing ';;' */
    EXPECT_TRUE(
        psh_parse_string(
            "case $x in\n  (a|b) echo one;;\n  c) ;;\n  *) echo other\nesac > out\n",
            &root
        ) == PSH_PARSE_OK
        && root != NULL
        && root->kind == PSH_NODE_CASE
        && strcmp(root->u.case_cmd.word, "$x") == 0
        && root->u.case_cmd.item_count == 3
        && root->u.case_cmd.items[0].pattern_count == 2
        && strcmp(root->u.case_cmd.items[0].patterns[0], "a") == 0
        && strcmp(root->u.case_cmd.items[0].patterns[1], "b") == 0
        && root->u.case_cmd.items[1].body == NULL
        && root->u.case_cmd.items[2].body != NULL
        && root->redir_count == 1
    );
    cloned = psh_node_clone(root);
    EXPECT_TRUE(cloned != NULL && cloned->kind == PSH_NODE_CASE && cloned->u.case_cmd.item_count == 3);
    psh_node_free(cloned);
    psh_node_free(root);

    /* Brace group { ...; } and shell function definition with deep clone */
    EXPECT_TRUE(
        psh_parse_string("add() {\n  echo $(($1 + $2))\n} > /tmp/f\n", &root) == PSH_PARSE_OK
        && root != NULL
        && root->kind == PSH_NODE_FUNCDEF
        && strcmp(root->u.funcdef.name, "add") == 0
        && root->u.funcdef.body != NULL
        && root->u.funcdef.body->kind == PSH_NODE_BRACE
        && root->u.funcdef.body->redir_count == 1
    );
    cloned = psh_node_clone(root->u.funcdef.body);
    EXPECT_TRUE(cloned != NULL && cloned->kind == PSH_NODE_BRACE && cloned->redir_count == 1);
    psh_node_free(cloned);
    psh_node_free(root);

    /* Balanced $(...), $((...)), and `...` with nested quotes and case inside $(...) */
    {
        struct psh_tokens toks = {0};

        EXPECT_TRUE(
            psh_tokenize(
                "echo \"$(case a in a) echo \"ok)\";; esac)\" $(( (2 + 3) * 4 )) `echo hi`",
                &toks
            ) == PSH_LEX_OK
            && toks.count == 5
            && strcmp(toks.items[1].text, "\"$(case a in a) echo \"ok)\";; esac)\"") == 0
            && strcmp(toks.items[2].text, "$(( (2 + 3) * 4 ))") == 0
            && strcmp(toks.items[3].text, "`echo hi`") == 0
        );
        psh_tokens_free(&toks);
        EXPECT_TRUE(psh_tokenize("echo $(unterminated", &toks) == PSH_LEX_SYNTAX);
        EXPECT_TRUE(psh_tokenize("echo $((1 + 2)", &toks) == PSH_LEX_SYNTAX);
        EXPECT_TRUE(psh_tokenize("echo `unterminated", &toks) == PSH_LEX_SYNTAX);
    }
    return true;
}

static bool mock_shell_set_var(void *ctx, const char *name, const char *val)
{
    return psh_var_set((struct psh_shell *)ctx, name, val, false);
}

static const char *mock_shell_get_var(void *ctx, const char *name)
{
    return psh_var_get((const struct psh_shell *)ctx, name);
}

static bool mock_cmd_subst(void *ctx, const char *cmd, char **out_str, int *status_out)
{
    (void)ctx;
    if (strcmp(cmd, "echo hi") == 0) {
        *out_str = strdup("hi\n\n");
        *status_out = 0;
        return *out_str != NULL;
    }
    if (strcmp(cmd, "two words") == 0) {
        *out_str = strdup("alpha  beta\n");
        *status_out = 7;
        return *out_str != NULL;
    }
    *out_str = strdup(cmd);
    *status_out = 0;
    return *out_str != NULL;
}

static bool test_arith_and_advanced_expansions(void)
{
    struct psh_shell sh = {0};
    struct psh_expand_env env = {
        .get_var = mock_shell_get_var,
        .set_var = mock_shell_set_var,
        .cmd_subst = mock_cmd_subst,
        .ctx = &sh,
    };
    int64_t val = 0;
    char *s = NULL;
    bool unbound = false;

    /* Precedence, hex/octal, unary, bitwise, shifts, short-circuit, ternary, assignments */
    EXPECT_TRUE(psh_eval_arith("1 + 2 * 3", &env, &val) == PSH_ARITH_OK && val == 7);
    EXPECT_TRUE(psh_eval_arith("(1 + 2) * 3 - 0x10 + 010", &env, &val) == PSH_ARITH_OK && val == 1);
    EXPECT_TRUE(psh_eval_arith("1 ? 42 : 1 / 0", &env, &val) == PSH_ARITH_OK && val == 42);
    EXPECT_TRUE(psh_eval_arith("0 && (1 / 0)", &env, &val) == PSH_ARITH_OK && val == 0);
    EXPECT_TRUE(psh_eval_arith("1 || (1 / 0)", &env, &val) == PSH_ARITH_OK && val == 1);
    EXPECT_TRUE(psh_eval_arith("1 / 0", &env, &val) == PSH_ARITH_DIVZERO);
    EXPECT_TRUE(psh_eval_arith("1 % 0", &env, &val) == PSH_ARITH_DIVZERO);
    EXPECT_TRUE(psh_eval_arith("a = 5, b = (a += 3) * 2, ++a + b++", &env, &val) == PSH_ARITH_OK && val == 25);
    EXPECT_TRUE(strcmp(psh_var_get(&sh, "a"), "9") == 0 && strcmp(psh_var_get(&sh, "b"), "17") == 0);
    EXPECT_TRUE(psh_eval_arith("(1 << 4) | (3 << 1) ^ 2 & 7", &env, &val) == PSH_ARITH_OK && val == 20);
    EXPECT_TRUE(psh_eval_arith("-16 >> 2", &env, &val) == PSH_ARITH_OK && val == -4);
    EXPECT_TRUE(psh_eval_arith("(-9223372036854775807 - 1) / -1", &env, &val) == PSH_ARITH_OK);
    EXPECT_TRUE(psh_eval_arith("(-9223372036854775807 - 1) % -1", &env, &val) == PSH_ARITH_OK && val == 0);

    /* Self-referential variable must hit bounded depth error without crashing */
    EXPECT_TRUE(psh_var_set(&sh, "LOOP", "LOOP", false));
    EXPECT_TRUE(psh_eval_arith("LOOP", &env, &val) == PSH_ARITH_SYNTAX);

    /* Command substitution (stripping trailing newlines, status, unquoted splitting) */
    EXPECT_TRUE(psh_expand_single("x=$(echo hi)", &env, &s, &unbound) && strcmp(s, "x=hi") == 0 && env.had_cmd_subst && env.last_cmd_subst_status == 0);
    free(s);
    EXPECT_TRUE(psh_expand_single("y=`two words`", &env, &s, &unbound) && strcmp(s, "y=alpha  beta") == 0 && env.last_cmd_subst_status == 7);
    free(s);
    {
        char *raw[] = {"$(two words)", "\"$(two words)\""};
        char **argv = NULL;
        size_t argc = 0;

        EXPECT_TRUE(psh_expand_words(raw, 2, &env, &argv, &argc, &unbound));
        EXPECT_TRUE(argc == 3 && strcmp(argv[0], "alpha") == 0 && strcmp(argv[1], "beta") == 0 && strcmp(argv[2], "alpha  beta") == 0);
        psh_free_strv(argv, argc);
    }

    /* Arithmetic expansion inside strings */
    EXPECT_TRUE(psh_expand_single("sum=$((a + 1))", &env, &s, &unbound) && strcmp(s, "sum=10") == 0);
    free(s);

    /* Parameter modifiers: :=, =, :?, #, ##, %, %% */
    EXPECT_TRUE(psh_expand_single("${NEWV:=hello}", &env, &s, &unbound) && strcmp(s, "hello") == 0 && strcmp(psh_var_get(&sh, "NEWV"), "hello") == 0);
    free(s);
    EXPECT_TRUE(psh_var_set(&sh, "P", "/usr/local/bin/sh", false));
    EXPECT_TRUE(psh_expand_single("${P#*/}", &env, &s, &unbound) && strcmp(s, "usr/local/bin/sh") == 0);
    free(s);
    EXPECT_TRUE(psh_expand_single("${P##*/}", &env, &s, &unbound) && strcmp(s, "sh") == 0);
    free(s);
    EXPECT_TRUE(psh_expand_single("${P%/*}", &env, &s, &unbound) && strcmp(s, "/usr/local/bin") == 0);
    free(s);
    EXPECT_TRUE(psh_expand_single("${P%%/*}", &env, &s, &unbound) && strcmp(s, "") == 0);
    free(s);
    EXPECT_TRUE(psh_var_set(&sh, "DOT", ".hidden", false));
    EXPECT_TRUE(psh_expand_single("${DOT#?}", &env, &s, &unbound) && strcmp(s, "hidden") == 0);
    free(s);
    env.fatal_error = false;
    EXPECT_TRUE(!psh_expand_single("${UNSET_REQ:?missing}", &env, &s, &unbound) && env.fatal_error);
    env.fatal_error = false;

    /* Here-doc expansion keeps quotes literal while expanding $var, $(...), $((...)), and \$ */
    EXPECT_TRUE(
        psh_expand_heredoc("'q' \"d\" $a $((1+2)) $(echo hi) \\$a \\x\n", &env, &s, &unbound)
        && strcmp(s, "'q' \"d\" 9 3 hi $a \\x\n") == 0
    );
    free(s);

    /* Case pattern expansion preserves quoted metacharacters literally */
    EXPECT_TRUE(psh_expand_pattern("\"a*\"", &env, &s, &unbound) && psh_pattern_match(s, "a*") && !psh_pattern_match(s, "abc"));
    free(s);
    EXPECT_TRUE(psh_expand_pattern("a*", &env, &s, &unbound) && psh_pattern_match(s, "abc"));
    free(s);

    psh_vars_free(&sh);
    return true;
}

static bool test_randomized_arith_fuzz(void)
{
    static const char *const atoms[] = {
        "0", "1", "7", "-3", "0x10", "010", "x", "y", "(", ")",
        "+", "-", "*", "/", "%", "<<", ">>", "&", "|", "^",
        "&&", "||", "==", "!=", "<", "<=", ">", ">=", "?", ":", ",",
        "=", "+=", "-=", "++", "--", "!", "~"
    };
    uint64_t seed = UINT64_C(0x4152495448465a31);
    uint64_t rng = seed;
    struct psh_shell sh = {0};
    struct psh_expand_env env = {
        .get_var = mock_shell_get_var,
        .set_var = mock_shell_set_var,
        .ctx = &sh,
    };
    char expr[160];

    for (size_t iter = 0; iter < 1500; ++iter) {
        size_t pos = 0;
        size_t count;
        int64_t out = 0;

        rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        count = 1U + (size_t)((rng >> 32) % 12U);
        for (size_t j = 0; j < count; ++j) {
            const char *tok;
            size_t tlen;

            rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
            tok = atoms[(rng >> 32) % (sizeof(atoms) / sizeof(atoms[0]))];
            tlen = strlen(tok);
            if (pos + tlen + 2U >= sizeof(expr)) {
                break;
            }
            memcpy(expr + pos, tok, tlen);
            pos += tlen;
            expr[pos++] = ' ';
        }
        expr[pos] = '\0';
        (void)psh_eval_arith(expr, &env, &out);
    }
    psh_vars_free(&sh);
    return true;
}

static bool test_randomized_parser_fuzz(void)
{
    static const char *const pieces[] = {
        "echo", "a", "A=1", "'q'", "\"d\"", " ", "\n", ";", ";;", "&", "|",
        "&&", "||", "(", ")", "{", "}", "<", ">", ">>", "<>", "2>&1",
        "if", "then", "elif", "else", "fi", "while", "until", "for", "in",
        "do", "done", "case", "esac", "f()", "!", "#", "${X:-y}", "${X##*}",
        "$(echo a)", "$((1+2))", "`a`"
    };
    uint64_t seed = UINT64_C(0x50534846555a5a01);
    uint64_t rng = seed;
    char line[256];

    for (size_t iter = 0; iter < 1500; ++iter) {
        size_t pos = 0;
        size_t count;
        struct psh_node *root = NULL;
        enum psh_parse_status st;

        rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        count = 1U + (size_t)((rng >> 32) % 14U);
        for (size_t j = 0; j < count; ++j) {
            const char *tok;
            size_t tlen;

            rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
            tok = pieces[(rng >> 32) % (sizeof(pieces) / sizeof(pieces[0]))];
            tlen = strlen(tok);
            if (pos + tlen + 2U >= sizeof(line)) {
                break;
            }
            memcpy(line + pos, tok, tlen);
            pos += tlen;
            line[pos++] = ' ';
        }
        line[pos] = '\0';
        st = psh_parse_string(line, &root);
        if (st == PSH_PARSE_OK) {
            struct psh_node *cloned;

            if (root == NULL) {
                fprintf(stderr, "FUZZ FAIL seed=0x%" PRIx64 " iter=%zu line=[%s]\n", seed, iter, line);
                return false;
            }
            cloned = psh_node_clone(root);
            if (cloned == NULL) {
                fprintf(stderr, "FUZZ CLONE FAIL seed=0x%" PRIx64 " iter=%zu line=[%s]\n", seed, iter, line);
                psh_node_free(root);
                return false;
            }
            psh_node_free(cloned);
            psh_node_free(root);
        } else if (root != NULL) {
            fprintf(stderr, "FUZZ FAIL seed=0x%" PRIx64 " iter=%zu line=[%s]\n", seed, iter, line);
            psh_node_free(root);
            return false;
        }
    }
    return true;
}

static bool test_review_regressions(void)
{
    struct psh_shell sh = {0};
    char *pos_args[] = {
        "a1", "a2", "a3", "a4", "a5", "a6", "a7", "a8", "a9", "tenval"
    };
    struct psh_expand_env env = {
        .get_var = mock_shell_get_var,
        .set_var = mock_shell_set_var,
        .cmd_subst = mock_cmd_subst,
        .ctx = &sh,
        .arg0 = "sh",
        .argc = 10,
        .argv = pos_args,
    };
    int64_t val = 0;
    char *s = NULL;
    char **fields = NULL;
    size_t nfields = 0;
    bool unbound = false;
    struct psh_node *root = NULL;

    /* Unary double negation / double plus on numbers (--5 -> 5, ++5 -> 5) while ++x still increments. */
    EXPECT_TRUE(psh_var_set(&sh, "x", "-5", false));
    EXPECT_TRUE(psh_eval_arith("--5", &env, &val) == PSH_ARITH_OK && val == 5);
    EXPECT_TRUE(psh_eval_arith("++5", &env, &val) == PSH_ARITH_OK && val == 5);
    EXPECT_TRUE(psh_eval_arith("- -5", &env, &val) == PSH_ARITH_OK && val == 5);
    EXPECT_TRUE(psh_eval_arith("++x", &env, &val) == PSH_ARITH_OK && val == -4);
    EXPECT_TRUE(psh_expand_single("$((-$x))", &env, &s, &unbound) && strcmp(s, "4") == 0);
    free(s);

    /* Nested double-quoted parameter expansion preserves quoting and single quotes literally. */
    EXPECT_TRUE(psh_var_set(&sh, "FOO", "a  b", false));
    EXPECT_TRUE(psh_var_set(&sh, "X", "don't", false));
    {
        char *w1[] = {"\"${UNSET:-\"$FOO\"}\""};
        char *w2[] = {"\"${UNSET:-\"*.txt\"}\""};

        EXPECT_TRUE(psh_expand_words(w1, 1, &env, &fields, &nfields, &unbound));
        EXPECT_TRUE(nfields == 1 && strcmp(fields[0], "a  b") == 0);
        psh_free_strv(fields, nfields);
        EXPECT_TRUE(psh_expand_words(w2, 1, &env, &fields, &nfields, &unbound));
        EXPECT_TRUE(nfields == 1 && strcmp(fields[0], "*.txt") == 0);
        psh_free_strv(fields, nfields);
    }
    EXPECT_TRUE(psh_expand_single("\"${X#don'}\"", &env, &s, &unbound) && strcmp(s, "t") == 0);
    free(s);
    EXPECT_TRUE(psh_expand_single("\"${Y:=don't}\"", &env, &s, &unbound) && strcmp(s, "don't") == 0);
    free(s);
    EXPECT_TRUE(strcmp(psh_var_get(&sh, "Y"), "don't") == 0);

    /* Multi-digit positional parameters: ${10}, ${#10}, ${10:-def}, ${11:-fallback}. */
    EXPECT_TRUE(psh_expand_single("${10}", &env, &s, &unbound) && strcmp(s, "tenval") == 0);
    free(s);
    EXPECT_TRUE(psh_expand_single("${#10}", &env, &s, &unbound) && strcmp(s, "6") == 0);
    free(s);
    EXPECT_TRUE(psh_expand_single("${10:-def}", &env, &s, &unbound) && strcmp(s, "tenval") == 0);
    free(s);
    EXPECT_TRUE(psh_expand_single("${11:-fallback}", &env, &s, &unbound) && strcmp(s, "fallback") == 0);
    free(s);

    /* Invalid braced parameter forms fail with fatal_error = true. */
    {
        static const char *const bad_braced[] = {
            "${}", "${/}", "${FOO:x}", "${#FOO:-bar}", "${10x}", "${#10:-x}"
        };

        for (size_t i = 0; i < sizeof(bad_braced) / sizeof(bad_braced[0]); ++i) {
            env.fatal_error = false;
            EXPECT_TRUE(!psh_expand_single(bad_braced[i], &env, &s, &unbound) && env.fatal_error);
            free(s);
            s = NULL;
        }
    }

    /* Unterminated expansions inside here-documents fail with fatal_error = true. */
    {
        static const char *const bad_hdocs[] = {
            "${UNSET\n",
            "${A:-${B}\n",
            "$((1+2\n",
            "$(( (1+2))\n",
            "$(echo hi\n",
            "$( (echo hi)\n",
            "`echo hi\n",
        };

        for (size_t i = 0; i < sizeof(bad_hdocs) / sizeof(bad_hdocs[0]); ++i) {
            env.fatal_error = false;
            EXPECT_TRUE(!psh_expand_heredoc(bad_hdocs[i], &env, &s, &unbound) && env.fatal_error);
            free(s);
            s = NULL;
        }
    }
    env.fatal_error = false;

    /* Command substitution scanner tracks command position so 'case'/'in' args and nested loops work. */
    EXPECT_TRUE(psh_parse_string("echo $(echo case in foo)", &root) == PSH_PARSE_OK);
    EXPECT_TRUE(
        root != NULL
        && root->kind == PSH_NODE_SIMPLE
        && root->u.simple.word_count == 2
        && strcmp(root->u.simple.words[1], "$(echo case in foo)") == 0
    );
    psh_node_free(root);
    root = NULL;

    EXPECT_TRUE(
        psh_parse_string("echo $(case x in x) for i in a b; do echo $i; done ;; esac)", &root)
        == PSH_PARSE_OK
    );
    EXPECT_TRUE(root != NULL && root->kind == PSH_NODE_SIMPLE && root->u.simple.word_count == 2);
    psh_node_free(root);
    root = NULL;

    /* Double-quoted backslash in here-doc delimiter stays literal when not before $ ` " \ */
    EXPECT_TRUE(
        psh_parse_string("cat <<\"E\\X\"\nhello\nE\\X\n", &root) == PSH_PARSE_OK
        && root != NULL
        && root->kind == PSH_NODE_SIMPLE
        && root->redir_count == 1
        && root->redirs[0].kind == PSH_REDIR_HEREDOC_LIT
        && strcmp(root->redirs[0].target, "hello\n") == 0
    );
    psh_node_free(root);
    root = NULL;

    /* Variable restore preserves exported bit and unset rejects invalid names. */
    EXPECT_TRUE(psh_var_set(&sh, "TMPV", "orig", false));
    EXPECT_TRUE(!psh_var_is_exported(&sh, "TMPV"));
    EXPECT_TRUE(psh_var_set(&sh, "TMPV", "temp", true));
    EXPECT_TRUE(psh_var_is_exported(&sh, "TMPV"));
    psh_var_restore(&sh, "TMPV", true, "orig", false);
    EXPECT_TRUE(strcmp(psh_var_get(&sh, "TMPV"), "orig") == 0 && !psh_var_is_exported(&sh, "TMPV"));
    EXPECT_TRUE(!psh_var_unset(&sh, "1BAD"));
    EXPECT_TRUE(!psh_func_unset(&sh, "1BAD"));

    psh_vars_free(&sh);
    return true;
}

static bool test_builtins_and_aliases(void)
{
    struct psh_shell sh = {0};

    psh_vars_init(&sh);
    psh_jobs_init(&sh);
    sh.root_pid = getpid();

    /* OPTIND must start at "1" */
    EXPECT_TRUE(psh_var_get(&sh, "OPTIND") != NULL && strcmp(psh_var_get(&sh, "OPTIND"), "1") == 0);

    /* getopts clustered options, silent mode, missing optarg, and OPTIND=1 reset OOB regression */
    EXPECT_TRUE(psh_eval_string(&sh, "getopts 'ab:' o -ab") == 0);
    EXPECT_TRUE(strcmp(psh_var_get(&sh, "o"), "a") == 0 && strcmp(psh_var_get(&sh, "OPTIND"), "1") == 0);
    /* Reset OPTIND=1 and pass empty/short arg: must NOT read past cur[0] */
    EXPECT_TRUE(psh_eval_string(&sh, "OPTIND=1; getopts 'ab' o ''") == 1);
    EXPECT_TRUE(strcmp(psh_var_get(&sh, "o"), "?") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "getopts 'ab' o -") == 1);
    EXPECT_TRUE(psh_eval_string(&sh, "OPTIND=1; getopts ':ab:' o -b") == 0);
    EXPECT_TRUE(strcmp(psh_var_get(&sh, "o"), ":") == 0 && strcmp(psh_var_get(&sh, "OPTARG"), "b") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "readonly RO_OPT=x; getopts 'a' RO_OPT -a") == 2);

    /* times, type, hash, and test unary device/symlink primaries */
    EXPECT_TRUE(psh_eval_string(&sh, "times >/dev/null") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "type -- times getopts >/dev/null") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "hash -r; hash sh") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "test -c /dev/null && ! test -b /dev/null && ! test -L /dev/null") == 0);

    /* alias, unalias, embedded quote escaping, command -v, prefix assignment preservation, mutual recursion */
    EXPECT_TRUE(psh_eval_string(&sh, "alias -- hi=\"echo it's\"") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "command -v hi >/dev/null") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "alias g='RES=$PREFIX'; PREFIX=preserved g") == 0);
    EXPECT_TRUE(psh_var_get(&sh, "RES") != NULL && strcmp(psh_var_get(&sh, "RES"), "preserved") == 0);
    /* Mutual recursion terminates immediately on active alias and invokes function ma() */
    EXPECT_TRUE(psh_eval_string(&sh, "ma() { MUTREC=ok; }; alias ma=mb; alias mb=ma; ma") == 0);
    EXPECT_TRUE(psh_var_get(&sh, "MUTREC") != NULL && strcmp(psh_var_get(&sh, "MUTREC"), "ok") == 0);
    EXPECT_TRUE(sh.alias_depth == 0);
    /* Quoted command name does not expand alias */
    EXPECT_TRUE(psh_eval_string(&sh, "alias qcmd='QVAL=expanded'; qcmd() { QVAL=literal; }; 'qcmd'") == 0);
    EXPECT_TRUE(psh_var_get(&sh, "QVAL") != NULL && strcmp(psh_var_get(&sh, "QVAL"), "literal") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "unalias hi g ma mb qcmd") == 0);
    EXPECT_TRUE(psh_alias_get(&sh, "hi") == NULL);

    psh_jobs_free(&sh);
    psh_vars_free(&sh);
    return true;
}

struct mock_ed_io {
    const uint8_t *in;
    size_t in_len;
    size_t in_pos;
    char out[2048];
    size_t out_len;
};

static int mock_read_byte(void *ctx, uint8_t *out)
{
    struct mock_ed_io *m = (struct mock_ed_io *)ctx;

    if (m->in_pos >= m->in_len) {
        return 0;
    }
    *out = m->in[m->in_pos++];
    return 1;
}

static int mock_write_bytes(void *ctx, const void *buf, size_t len)
{
    struct mock_ed_io *m = (struct mock_ed_io *)ctx;
    size_t take = len;

    if (m->out_len + take >= sizeof(m->out)) {
        take = sizeof(m->out) - 1U - m->out_len;
    }
    if (take > 0U) {
        memcpy(m->out + m->out_len, buf, take);
        m->out_len += take;
        m->out[m->out_len] = '\0';
    }
    return 0;
}

static int run_mock_edit(
    struct psh_shell *sh,
    const char *input,
    size_t in_len,
    char *line_out,
    size_t line_cap,
    char *term_out,
    size_t term_cap
)
{
    struct mock_ed_io m = {.in = (const uint8_t *)input, .in_len = in_len, .in_pos = 0U, .out = {0}, .out_len = 0U};
    struct psh_edit_io io = {.ctx = &m, .read_byte = mock_read_byte, .write_bytes = mock_write_bytes};
    int rc = psh_edit_line(sh, "$ ", line_out, line_cap, &io);

    if (term_out != NULL && term_cap > 0U) {
        size_t cp = m.out_len < term_cap - 1U ? m.out_len : (term_cap - 1U);
        memcpy(term_out, m.out, cp);
        term_out[cp] = '\0';
    }
    return rc;
}

static bool test_line_editing_history_and_completion(void)
{
    struct psh_shell sh = {0};
    char line[256] = {0};
    char term[1024] = {0};

    psh_vars_init(&sh);
    psh_jobs_init(&sh);
    sh.root_pid = getpid();
    sh.interactive = true;
    psh_hist_init(&sh);

    /* 1. Pure left-to-right append emits ZERO ANSI escape sequences (exact transcript compat),
     *    and literal tabs inside quotes are preserved verbatim (e.g. Makefile rules / <<- heredocs). */
    EXPECT_TRUE(run_mock_edit(&sh, "echo hi\r", 8U, line, sizeof(line), term, sizeof(term)) == 8);
    EXPECT_TRUE(strcmp(line, "echo hi\n") == 0);
    EXPECT_TRUE(strcmp(term, "echo hi\n") == 0);
    EXPECT_TRUE(run_mock_edit(&sh, "echo '\t@cmd'\r", 13U, line, sizeof(line), term, sizeof(term)) == 13);
    EXPECT_TRUE(strcmp(line, "echo '\t@cmd'\n") == 0 && strcmp(term, "echo '\t@cmd'\n") == 0);

    /* 2. Mid-line cursor movement (Left/Home/End/Ctrl-A/Ctrl-E), Backspace, Delete, Ctrl-K/U/W/Y. */
    /* Type "abXYef", Left x2, Backspace x2 -> "abef", insert "cd" -> "abcdef", Ctrl-A, Delete -> "bcdef",
     * insert "a" -> "abcdef", Ctrl-E, "\r" */
    {
        const char seq[] = "abXYef\x1b[D\x1b[D\x7f\x08" "cd\x01\x1b[3~a\x05\r";
        EXPECT_TRUE(run_mock_edit(&sh, seq, sizeof(seq) - 1U, line, sizeof(line), term, sizeof(term)) == 7);
        EXPECT_TRUE(strcmp(line, "abcdef\n") == 0);
    }
    /* Ctrl-W kills previous word, Ctrl-U kills to start, Ctrl-Y yanks last kill, Ctrl-K kills to end. */
    {
        const char seq[] = "one two three\x17" "FOUR\x01\x06\x06\x06\x06\x0b\x19\r";
        /* "one two three" -> Ctrl-W -> "one two " -> "FOUR" -> "one two FOUR" ->
         * Ctrl-A + 4x Ctrl-F (at 't') -> Ctrl-K kills "two FOUR" -> "one " -> Ctrl-Y -> "one two FOUR" */
        EXPECT_TRUE(run_mock_edit(&sh, seq, sizeof(seq) - 1U, line, sizeof(line), term, sizeof(term)) == 13);
        EXPECT_TRUE(strcmp(line, "one two FOUR\n") == 0);
    }
    /* Ctrl-C cancels line, returns -3, and flushes queued tty_rx_buf bytes; Ctrl-D on empty returns 0 (EOF). */
    sh.tty_rx_buf[0] = 'X';
    sh.tty_rx_buf[1] = '\r';
    sh.tty_rx_pos = 0U;
    sh.tty_rx_len = 2U;
    EXPECT_TRUE(run_mock_edit(&sh, "abort\x03", 6U, line, sizeof(line), term, sizeof(term)) == 2);
    EXPECT_TRUE(strcmp(line, "X\n") == 0);
    /* Queued bytes following Ctrl-C in the same rx buffer must be discarded cleanly. */
    memcpy(sh.tty_rx_buf, "ab\x03" "cd\r", 6U);
    sh.tty_rx_pos = 0U;
    sh.tty_rx_len = 6U;
    EXPECT_TRUE(run_mock_edit(&sh, "", 0U, line, sizeof(line), term, sizeof(term)) == -3);
    EXPECT_TRUE(strstr(term, "^C\n") != NULL && sh.tty_rx_pos == 0U && sh.tty_rx_len == 0U);
    EXPECT_TRUE(run_mock_edit(&sh, "\x04", 1U, line, sizeof(line), term, sizeof(term)) == 0);

    /* Multi-digit CSI '~' keys (e.g. ESC[15~ F5, ESC[31~) must be ignored (not Home/Delete). */
    {
        const char seq[] = "abc\x1b[15~d\x1b[D\x1b[31~e\r";
        EXPECT_TRUE(run_mock_edit(&sh, seq, sizeof(seq) - 1U, line, sizeof(line), term, sizeof(term)) == 6);
        EXPECT_TRUE(strcmp(line, "abced\n") == 0);
    }

    /* Tab completion when buffer is too small must not append a stray trailing space. */
    {
        char tiny[8] = {0};
        const char seq[] = "hist\t\r";
        EXPECT_TRUE(run_mock_edit(&sh, seq, sizeof(seq) - 1U, tiny, sizeof(tiny), term, sizeof(term)) == 5);
        EXPECT_TRUE(strcmp(tiny, "hist\n") == 0);
    }
    /* Ctrl-L clears screen and redraws current buffer. */
    EXPECT_TRUE(run_mock_edit(&sh, "hi\x0c\r", 4U, line, sizeof(line), term, sizeof(term)) == 3);
    EXPECT_TRUE(strcmp(line, "hi\n") == 0 && strstr(term, "\x1b[2J\x1b[H") != NULL);

    /* 3. History ring, deduplication, Up/Down with draft restoration. */
    psh_hist_add(&sh, "echo first\n", false);
    psh_hist_add(&sh, "echo first\n", false); /* consecutive duplicate ignored */
    psh_hist_add(&sh, "   \n", false);         /* blank ignored */
    psh_hist_add(&sh, "fc -l\n", false);       /* fc itself ignored */
    psh_hist_add(&sh, "echo second\n", false);
    EXPECT_TRUE(sh.hist_count == 2U);

    /* Type draft "my_", Up -> "echo second", Up -> "echo first", Down -> "echo second", Down -> "my_", finish "cmd" */
    {
        const char seq[] = "my_\x1b[A\x1b[A\x1b[B\x1b[Bcmd\r";
        EXPECT_TRUE(run_mock_edit(&sh, seq, sizeof(seq) - 1U, line, sizeof(line), term, sizeof(term)) == 7);
        EXPECT_TRUE(strcmp(line, "my_cmd\n") == 0);
    }
    /* Recall history #1 via Ctrl-P x2 and edit end! */
    {
        const char seq[] = "\x10\x10!\r";
        EXPECT_TRUE(run_mock_edit(&sh, seq, sizeof(seq) - 1U, line, sizeof(line), term, sizeof(term)) == 12);
        EXPECT_TRUE(strcmp(line, "echo first!\n") == 0);
    }

    /* 4. Tab completion: builtin command, filesystem unique dir/file, and longest common prefix. */
    {
        const char seq[] = "hist\t\r";
        EXPECT_TRUE(run_mock_edit(&sh, seq, sizeof(seq) - 1U, line, sizeof(line), term, sizeof(term)) == 9);
        EXPECT_TRUE(strcmp(line, "history \n") == 0);
    }
    char tmpl[] = "/tmp/micros_sh_comp_XXXXXX";
    char *tdir = mkdtemp(tmpl);
    EXPECT_TRUE(tdir != NULL);
    char p_sub[256], p_a[256], p_b[256], p_u[256], p_hf[256];
    snprintf(p_sub, sizeof(p_sub), "%s/subdir", tdir);
    snprintf(p_a, sizeof(p_a), "%s/prefix_alpha", tdir);
    snprintf(p_b, sizeof(p_b), "%s/prefix_beta", tdir);
    snprintf(p_u, sizeof(p_u), "%s/unique_file", tdir);
    snprintf(p_hf, sizeof(p_hf), "%s/sh_history", tdir);
    EXPECT_TRUE(mkdir(p_sub, 0755) == 0);
    FILE *fp = fopen(p_a, "w"); EXPECT_TRUE(fp != NULL); fclose(fp);
    fp = fopen(p_b, "w"); EXPECT_TRUE(fp != NULL); fclose(fp);
    fp = fopen(p_u, "w"); EXPECT_TRUE(fp != NULL); fclose(fp);

    /* Unique directory completion appends '/' */
    char tab_in[320];
    snprintf(tab_in, sizeof(tab_in), "cd %s/sub\t\r", tdir);
    EXPECT_TRUE(run_mock_edit(&sh, tab_in, strlen(tab_in), line, sizeof(line), term, sizeof(term)) > 0);
    char want_dir[320];
    snprintf(want_dir, sizeof(want_dir), "cd %s/subdir/\n", tdir);
    EXPECT_TRUE(strcmp(line, want_dir) == 0);

    /* Unique file completion appends ' ' */
    snprintf(tab_in, sizeof(tab_in), "cat %s/uniq\t\r", tdir);
    EXPECT_TRUE(run_mock_edit(&sh, tab_in, strlen(tab_in), line, sizeof(line), term, sizeof(term)) > 0);
    char want_file[320];
    snprintf(want_file, sizeof(want_file), "cat %s/unique_file \n", tdir);
    EXPECT_TRUE(strcmp(line, want_file) == 0);

    /* Multiple matches extend to longest common prefix ("prefix_") */
    snprintf(tab_in, sizeof(tab_in), "cat %s/pre\t\r", tdir);
    EXPECT_TRUE(run_mock_edit(&sh, tab_in, strlen(tab_in), line, sizeof(line), term, sizeof(term)) > 0);
    char want_lcp[320];
    snprintf(want_lcp, sizeof(want_lcp), "cat %s/prefix_\n", tdir);
    EXPECT_TRUE(strcmp(line, want_lcp) == 0);

    /* 5. history, fc -l, fc -s old=new, and HISTFILE persistence across shell restart. */
    EXPECT_TRUE(psh_var_set(&sh, "HISTFILE", p_hf, false));
    psh_hist_add(&sh, "FCVAR=alpha\n", true);
    EXPECT_TRUE(psh_eval_string(&sh, "history >/dev/null && history 1 >/dev/null") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "fc -l -n -r -2 -1 >/dev/null") == 0);
    EXPECT_TRUE(psh_eval_string(&sh, "fc -s alpha=beta FCVAR 2>/dev/null") == 0);
    EXPECT_TRUE(psh_var_get(&sh, "FCVAR") != NULL && strcmp(psh_var_get(&sh, "FCVAR"), "beta") == 0);

    /* Reload HISTFILE in a fresh shell instance */
    struct psh_shell sh2 = {0};
    psh_vars_init(&sh2);
    psh_jobs_init(&sh2);
    sh2.root_pid = getpid();
    sh2.interactive = true;
    EXPECT_TRUE(psh_var_set(&sh2, "HISTFILE", p_hf, false));
    psh_hist_init(&sh2);
    EXPECT_TRUE(sh2.hist_count >= 2U);
    EXPECT_TRUE(strcmp(sh2.history[sh2.hist_count - 1U].line, "FCVAR=beta") == 0);
    EXPECT_TRUE(psh_eval_string(&sh2, "history -c") == 0 && sh2.hist_count == 0U);
    psh_jobs_free(&sh2);
    psh_vars_free(&sh2);

    (void)unlink(p_a);
    (void)unlink(p_b);
    (void)unlink(p_u);
    (void)unlink(p_hf);
    (void)rmdir(p_sub);
    (void)rmdir(tdir);

    psh_jobs_free(&sh);
    psh_vars_free(&sh);
    return true;
}

static bool test_ulimit_builtin(void)
{
    struct psh_shell sh = {0};
    const char *v;

    psh_vars_init(&sh);
    psh_jobs_init(&sh);
    sh.root_pid = getpid();
    EXPECT_TRUE(psh_is_builtin("ulimit"));
    EXPECT_TRUE(psh_parse_signal_spec("XCPU") == SIGXCPU);
    EXPECT_TRUE(psh_parse_signal_spec("SIGXFSZ") == SIGXFSZ);
    EXPECT_TRUE(psh_parse_signal_spec("SEGV") == SIGSEGV);
    EXPECT_TRUE(psh_parse_signal_spec("SIGSEGV") == SIGSEGV);
    EXPECT_TRUE(psh_parse_signal_spec("ILL") == SIGILL);
    EXPECT_TRUE(psh_parse_signal_spec("TRAP") == SIGTRAP);
    EXPECT_TRUE(psh_parse_signal_spec("BUS") == SIGBUS);
    EXPECT_TRUE(psh_parse_signal_spec("FPE") == SIGFPE);
    EXPECT_TRUE(psh_parse_signal_spec("SYS") == SIGSYS);

    EXPECT_TRUE(psh_eval_string(&sh, "U_TYPE=$(type ulimit)") == 0);
    v = psh_var_get(&sh, "U_TYPE");
    EXPECT_TRUE(v != NULL && strstr(v, "ulimit is a shell builtin") != NULL);

    EXPECT_TRUE(psh_eval_string(&sh, "U_ALL=$(ulimit -a)") == 0);
    v = psh_var_get(&sh, "U_ALL");
    EXPECT_TRUE(v != NULL && strstr(v, "open files") != NULL && strstr(v, "file size") != NULL
                && strstr(v, "cpu time") != NULL && strstr(v, "virtual memory") != NULL);

    /* Subshell isolates lowered ulimit -n and ulimit -f from parent shell. */
    EXPECT_TRUE(psh_eval_string(&sh, "U_N=$(ulimit -Sn 16 && ulimit -Sn)") == 0);
    v = psh_var_get(&sh, "U_N");
    EXPECT_TRUE(v != NULL && strcmp(v, "16") == 0);

    EXPECT_TRUE(psh_eval_string(&sh, "U_F=$(ulimit -Sf 4 && ulimit -f)") == 0);
    v = psh_var_get(&sh, "U_F");
    EXPECT_TRUE(v != NULL && strcmp(v, "4") == 0);

    EXPECT_TRUE(psh_eval_string(&sh, "( ulimit -Hn 20 && ulimit -Sn 25 2>/dev/null )") == 1);
    EXPECT_TRUE(psh_eval_string(&sh, "( ulimit -Z 2>/dev/null )") == 2);
    EXPECT_TRUE(psh_eval_string(&sh, "( ulimit -n abc 2>/dev/null )") == 2);
    EXPECT_TRUE(psh_eval_string(&sh, "( ulimit -n 12abc 2>/dev/null )") == 2);
    EXPECT_TRUE(psh_eval_string(&sh, "( ulimit -t 18446744073709551615 2>/dev/null )") == 1);
    EXPECT_TRUE(psh_eval_string(&sh, "( ulimit -a 10 2>/dev/null )") == 2);

    psh_jobs_free(&sh);
    psh_vars_free(&sh);
    return true;
}

int main(void)
{
    if (
        !test_lexer()
        || !test_parser_ast()
        || !test_expander_and_glob()
        || !test_vars_export_unset()
        || !test_som18_grammar_and_heredocs()
        || !test_arith_and_advanced_expansions()
        || !test_review_regressions()
        || !test_builtins_and_aliases()
        || !test_line_editing_history_and_completion()
        || !test_ulimit_builtin()
        || !test_randomized_arith_fuzz()
        || !test_randomized_parser_fuzz()
    ) {
        return 1;
    }
    puts("POSIX shell frontend tests passed");
    return 0;
}
