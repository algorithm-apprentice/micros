#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    psh_vars_free(&sh);
    return true;
}

static bool test_randomized_parser_fuzz(void)
{
    static const char *const pieces[] = {
        "echo", "a", "A=1", "'q'", "\"d\"", " ", "\n", ";", "&", "|",
        "&&", "||", "(", ")", "<", ">", ">>", "2>&1", "if", "then",
        "elif", "else", "fi", "while", "until", "for", "in", "do", "done", "!", "#", "${X:-y}"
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
            if (root == NULL) {
                fprintf(stderr, "FUZZ FAIL seed=0x%" PRIx64 " iter=%zu line=[%s]\n", seed, iter, line);
                return false;
            }
            psh_node_free(root);
        } else if (root != NULL) {
            fprintf(stderr, "FUZZ FAIL seed=0x%" PRIx64 " iter=%zu line=[%s]\n", seed, iter, line);
            psh_node_free(root);
            return false;
        }
    }
    return true;
}

int main(void)
{
    if (
        !test_lexer()
        || !test_parser_ast()
        || !test_expander_and_glob()
        || !test_vars_export_unset()
        || !test_randomized_parser_fuzz()
    ) {
        return 1;
    }
    puts("POSIX shell frontend tests passed");
    return 0;
}
