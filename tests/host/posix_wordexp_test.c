#include "lib/posix/posix_sysdb_core.h"
#include "lib/posix/posix_wordexp_core.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                                      \
    do {                                                                                 \
        if (!(expr)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);              \
            return false;                                                                \
        }                                                                                \
    } while (0)

struct mock_env_kv {
    char key[32];
    char val[128];
    bool set;
};

struct mock_ctx {
    struct mock_env_kv vars[16];
    int cmd_calls;
    bool last_show_err;
    char last_cmd[128];
    const char *glob_files[8];
    size_t glob_file_count;
};

static const char *mock_get_env(void *ctx, const char *name)
{
    const struct mock_ctx *mc = (const struct mock_ctx *)ctx;

    for (size_t i = 0; i < 16; ++i) {
        if (mc->vars[i].set && strcmp(mc->vars[i].key, name) == 0) {
            return mc->vars[i].val;
        }
    }
    return NULL;
}

static int mock_set_env(void *ctx, const char *name, const char *val)
{
    struct mock_ctx *mc = (struct mock_ctx *)ctx;

    for (size_t i = 0; i < 16; ++i) {
        if (mc->vars[i].set && strcmp(mc->vars[i].key, name) == 0) {
            snprintf(mc->vars[i].val, sizeof(mc->vars[i].val), "%s", val);
            return 0;
        }
    }
    for (size_t i = 0; i < 16; ++i) {
        if (!mc->vars[i].set) {
            mc->vars[i].set = true;
            snprintf(mc->vars[i].key, sizeof(mc->vars[i].key), "%s", name);
            snprintf(mc->vars[i].val, sizeof(mc->vars[i].val), "%s", val);
            return 0;
        }
    }
    return -1;
}

static void mock_unset_env(struct mock_ctx *mc, const char *name)
{
    for (size_t i = 0; i < 16; ++i) {
        if (mc->vars[i].set && strcmp(mc->vars[i].key, name) == 0) {
            mc->vars[i].set = false;
        }
    }
}

static int mock_get_user_home(void *ctx, const char *user, char **out_home)
{
    const char *dir = NULL;

    (void)ctx;
    *out_home = NULL;
    if (strcmp(user, "root") == 0) {
        dir = "/root";
    } else if (strcmp(user, "alice") == 0) {
        dir = "/home/alice";
    }
    if (dir == NULL) {
        return 1;
    }
    *out_home = (char *)malloc(strlen(dir) + 1U);
    if (*out_home == NULL) {
        return MICROS_WRDE_NOSPACE;
    }
    strcpy(*out_home, dir);
    return 0;
}

static int mock_run_cmd(
    void *ctx, const char *cmd, bool show_err, char **out_buf, size_t *out_len
)
{
    struct mock_ctx *mc = (struct mock_ctx *)ctx;
    const char *reply = "";

    ++mc->cmd_calls;
    mc->last_show_err = show_err;
    snprintf(mc->last_cmd, sizeof(mc->last_cmd), "%s", cmd);
    if (strncmp(cmd, "echo ", 5) == 0) {
        reply = cmd + 5;
    } else if (strcmp(cmd, "multi") == 0) {
        reply = "alpha beta\n\n";
    } else if (strcmp(cmd, "lines") == 0) {
        reply = "one\ntwo\n\n\n";
    }
    {
        size_t len = strlen(reply);
        char *buf = (char *)malloc(len + 1U);

        if (buf == NULL) {
            return MICROS_WRDE_NOSPACE;
        }
        memcpy(buf, reply, len + 1U);
        *out_buf = buf;
        *out_len = len;
    }
    return 0;
}

static int mock_fnmatch(const char *pat, const char *str)
{
    return micros_posix_fnmatch(pat, str, 0);
}

static int mock_glob_match(
    void *ctx, const char *pattern, char ***out_matches, size_t *out_count
)
{
    const struct mock_ctx *mc = (const struct mock_ctx *)ctx;
    char **list = NULL;
    size_t count = 0;

    *out_matches = NULL;
    *out_count = 0;
    for (size_t i = 0; i < mc->glob_file_count; ++i) {
        if (micros_posix_fnmatch(pattern, mc->glob_files[i], 0) == 0) {
            char **grown = (char **)realloc(list, (count + 1U) * sizeof(*list));

            if (grown == NULL) {
                for (size_t j = 0; j < count; ++j) {
                    free(list[j]);
                }
                free(list);
                return MICROS_WRDE_NOSPACE;
            }
            list = grown;
            list[count] = (char *)malloc(strlen(mc->glob_files[i]) + 1U);
            strcpy(list[count], mc->glob_files[i]);
            ++count;
        }
    }
    if (count == 0) {
        return 1;
    }
    *out_matches = list;
    *out_count = count;
    return 0;
}

static struct micros_wordexp_ops make_ops(struct mock_ctx *mc)
{
    return (struct micros_wordexp_ops){
        .ctx = mc,
        .get_env = mock_get_env,
        .set_env = mock_set_env,
        .get_user_home = mock_get_user_home,
        .run_cmd = mock_run_cmd,
        .glob_match = mock_glob_match,
        .fnmatch_fn = mock_fnmatch,
    };
}

static bool test_quotes_tilde_and_badchar(void)
{
    struct mock_ctx mc = {0};
    struct micros_wordexp_ops ops = make_ops(&mc);
    micros_wordexp_t we;

    mock_set_env(&mc, "HOME", "/home/u s");
    /* Uninitialized we_offs must be safely ignored when WRDE_DOOFFS is clear. */
    we.we_offs = 99999U;
    CHECK(micros_wordexp_run("plain 'a b' \"c\\$d\" e\\ f \"\" ~ ~/bin ~alice/doc ~nobody/x \\~",
                             &we, 0, &ops) == 0);
    CHECK(we.we_wordc == 10U);
    CHECK(strcmp(we.we_wordv[0], "plain") == 0);
    CHECK(strcmp(we.we_wordv[1], "a b") == 0);
    CHECK(strcmp(we.we_wordv[2], "c$d") == 0);
    CHECK(strcmp(we.we_wordv[3], "e f") == 0);
    CHECK(strcmp(we.we_wordv[4], "") == 0);
    CHECK(strcmp(we.we_wordv[5], "/home/u s") == 0);
    CHECK(strcmp(we.we_wordv[6], "/home/u s/bin") == 0);
    CHECK(strcmp(we.we_wordv[7], "/home/alice/doc") == 0);
    CHECK(strcmp(we.we_wordv[8], "~nobody/x") == 0);
    CHECK(strcmp(we.we_wordv[9], "~") == 0);
    CHECK(we.we_wordv[10] == NULL);
    micros_wordfree_run(&we);

    /* Line continuation with backslash-newline */
    CHECK(micros_wordexp_run("foo\\\nbar \"a\\\nb\"", &we, 0, &ops) == 0);
    CHECK(we.we_wordc == 2U
          && strcmp(we.we_wordv[0], "foobar") == 0
          && strcmp(we.we_wordv[1], "ab") == 0);
    micros_wordfree_run(&we);

    /* WRDE_BADCHAR for unquoted metacharacters, but quoted versions succeed */
    {
        static const char *bad[] = {
            "a|b", "a&b", "a;b", "a<b", "a>b", "(a)", "a)", "{a}", "a}", "a\nb",
        };
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
            CHECK(micros_wordexp_run(bad[i], &we, 0, &ops) == MICROS_WRDE_BADCHAR);
        }
    }
    CHECK(micros_wordexp_run("'|&;<>(){}' \"|\n;\"", &we, 0, &ops) == 0);
    CHECK(we.we_wordc == 2U && strcmp(we.we_wordv[0], "|&;<>(){}") == 0
          && strcmp(we.we_wordv[1], "|\n;") == 0);
    micros_wordfree_run(&we);

    /* WRDE_SYNTAX on unterminated constructs */
    CHECK(micros_wordexp_run("'unterm", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("\"unterm", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("trail\\", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("${FOO", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("$(echo hi", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("$((1+2)", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("`echo hi", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run(NULL, &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("ok", NULL, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("ok", &we, 0x4000, &ops) == MICROS_WRDE_SYNTAX);
    return true;
}

static bool test_params_ifs_and_glob(void)
{
    struct mock_ctx mc = {0};
    struct micros_wordexp_ops ops = make_ops(&mc);
    micros_wordexp_t we;

    mock_set_env(&mc, "P", "/usr/local/bin/sh");
    mock_set_env(&mc, "EMPTY", "");
    mock_set_env(&mc, "SP", "  one   two  ");
    mock_set_env(&mc, "STAR", "*foo");

    CHECK(micros_wordexp_run(
        "${#P} ${P#*/} ${P##*/} ${P%/*} \"${P%%/*}\" ${P%%/*} ${NOPE:-a b} \"${NOPE:-a b}\" ${EMPTY-fb} ${EMPTY:-fb2} ${P:+alt} ${ASSIGN:=setv} ${STAR#\\*}",
        &we, MICROS_WRDE_UNDEF, &ops
    ) == 0);
    /* Unquoted longest-suffix trim and EMPTY-fb expand to empty -> 0 fields; quoted form -> "" */
    CHECK(we.we_wordc == 12U);
    CHECK(strcmp(we.we_wordv[0], "17") == 0);
    CHECK(strcmp(we.we_wordv[1], "usr/local/bin/sh") == 0);
    CHECK(strcmp(we.we_wordv[2], "sh") == 0);
    CHECK(strcmp(we.we_wordv[3], "/usr/local/bin") == 0);
    CHECK(strcmp(we.we_wordv[4], "") == 0);
    CHECK(strcmp(we.we_wordv[5], "a") == 0);
    CHECK(strcmp(we.we_wordv[6], "b") == 0);
    CHECK(strcmp(we.we_wordv[7], "a b") == 0);
    CHECK(strcmp(we.we_wordv[8], "fb2") == 0);
    CHECK(strcmp(we.we_wordv[9], "alt") == 0);
    CHECK(strcmp(we.we_wordv[10], "setv") == 0);
    CHECK(strcmp(we.we_wordv[11], "foo") == 0);
    CHECK(strcmp(mock_get_env(&mc, "ASSIGN"), "setv") == 0);
    micros_wordfree_run(&we);

    /* WRDE_UNDEF -> WRDE_BADVAL on $UNDEF, ${UNDEF}, ${#UNDEF}, ${UNDEF%x}, ${UNDEF:?msg} */
    CHECK(micros_wordexp_run("$UNDEF", &we, MICROS_WRDE_UNDEF, &ops) == MICROS_WRDE_BADVAL);
    CHECK(micros_wordexp_run("${UNDEF}", &we, MICROS_WRDE_UNDEF, &ops) == MICROS_WRDE_BADVAL);
    CHECK(micros_wordexp_run("${#UNDEF}", &we, MICROS_WRDE_UNDEF, &ops) == MICROS_WRDE_BADVAL);
    CHECK(micros_wordexp_run("${UNDEF#a}", &we, MICROS_WRDE_UNDEF, &ops) == MICROS_WRDE_BADVAL);
    CHECK(micros_wordexp_run("${UNDEF:?err}", &we, 0, &ops) == MICROS_WRDE_BADVAL);
    CHECK(micros_wordexp_run("${EMPTY:?err}", &we, 0, &ops) == MICROS_WRDE_BADVAL);

    /* Unquoted empty expansion yields 0 words; quoted empty yields 1 empty word */
    CHECK(micros_wordexp_run("$UNDEF $EMPTY", &we, 0, &ops) == 0 && we.we_wordc == 0);
    micros_wordfree_run(&we);
    CHECK(micros_wordexp_run("$SP \"$SP\"", &we, 0, &ops) == 0 && we.we_wordc == 3U
          && strcmp(we.we_wordv[0], "one") == 0
          && strcmp(we.we_wordv[1], "two") == 0
          && strcmp(we.we_wordv[2], "  one   two  ") == 0);
    micros_wordfree_run(&we);

    /* Custom IFS (whitespace + non-whitespace) only splits expansion results, NOT literals */
    mock_set_env(&mc, "IFS", " :");
    mock_set_env(&mc, "C", " : a : : b : ");
    CHECK(micros_wordexp_run("lit:val $C", &we, 0, &ops) == 0);
    CHECK(we.we_wordc == 5U
          && strcmp(we.we_wordv[0], "lit:val") == 0
          && strcmp(we.we_wordv[1], "") == 0
          && strcmp(we.we_wordv[2], "a") == 0
          && strcmp(we.we_wordv[3], "") == 0
          && strcmp(we.we_wordv[4], "b") == 0);
    micros_wordfree_run(&we);

    /* Empty IFS disables splitting completely */
    mock_set_env(&mc, "IFS", "");
    CHECK(micros_wordexp_run("$SP", &we, 0, &ops) == 0 && we.we_wordc == 1U
          && strcmp(we.we_wordv[0], "  one   two  ") == 0);
    micros_wordfree_run(&we);
    mock_unset_env(&mc, "IFS");

    /* Globbing: unquoted matches expand, quoted does NOT, unmatched stays literal */
    mc.glob_files[0] = "a.c";
    mc.glob_files[1] = "b.c";
    mc.glob_files[2] = "c.h";
    mc.glob_file_count = 3;
    mock_set_env(&mc, "PAT", "*.c");
    CHECK(micros_wordexp_run("*.c \"*.c\" \\*.c $PAT \"$PAT\" *.z", &we, 0, &ops) == 0);
    CHECK(we.we_wordc == 8U
          && strcmp(we.we_wordv[0], "a.c") == 0
          && strcmp(we.we_wordv[1], "b.c") == 0
          && strcmp(we.we_wordv[2], "*.c") == 0
          && strcmp(we.we_wordv[3], "*.c") == 0
          && strcmp(we.we_wordv[4], "a.c") == 0
          && strcmp(we.we_wordv[5], "b.c") == 0
          && strcmp(we.we_wordv[6], "*.c") == 0
          && strcmp(we.we_wordv[7], "*.z") == 0);
    micros_wordfree_run(&we);
    return true;
}

static bool test_cmdsub_arith_and_flags(void)
{
    struct mock_ctx mc = {0};
    struct micros_wordexp_ops ops = make_ops(&mc);
    micros_wordexp_t we;

    mock_set_env(&mc, "X", "6");
    mock_set_env(&mc, "Y", "7");

    /* Command substitution: $(...) and backticks, trailing newline stripping, WRDE_NOCMD */
    CHECK(micros_wordexp_run("$(multi) \"$(lines)\" `echo hi \\$X`", &we,
                             MICROS_WRDE_SHOWERR, &ops) == 0);
    CHECK(mc.cmd_calls == 3 && mc.last_show_err);
    CHECK(we.we_wordc == 5U
          && strcmp(we.we_wordv[0], "alpha") == 0
          && strcmp(we.we_wordv[1], "beta") == 0
          && strcmp(we.we_wordv[2], "one\ntwo") == 0
          && strcmp(we.we_wordv[3], "hi") == 0
          && strcmp(we.we_wordv[4], "$X") == 0);
    micros_wordfree_run(&we);

    mc.cmd_calls = 0;
    CHECK(micros_wordexp_run("$(echo blocked)", &we, MICROS_WRDE_NOCMD, &ops)
          == MICROS_WRDE_CMDSUB && mc.cmd_calls == 0);
    CHECK(micros_wordexp_run("`echo blocked`", &we, MICROS_WRDE_NOCMD, &ops)
          == MICROS_WRDE_CMDSUB && mc.cmd_calls == 0);

    /* Arithmetic: precedence, ternary lazy eval, short-circuit, hex/octal, assign, shifts, errors */
    CHECK(micros_wordexp_run(
        "$((1 + 2 * 3)) $((0x10 + 010)) $((X * Y)) $((0 ? 1/0 : 99)) $((0 && 1/0)) $((1 || 1/0)) $((Z = X + 4, Z * 2)) $((-8 >> 1)) $((1 << 4))",
        &we, MICROS_WRDE_UNDEF, &ops
    ) == 0);
    CHECK(we.we_wordc == 9U
          && strcmp(we.we_wordv[0], "7") == 0
          && strcmp(we.we_wordv[1], "24") == 0
          && strcmp(we.we_wordv[2], "42") == 0
          && strcmp(we.we_wordv[3], "99") == 0
          && strcmp(we.we_wordv[4], "0") == 0
          && strcmp(we.we_wordv[5], "1") == 0
          && strcmp(we.we_wordv[6], "20") == 0
          && strcmp(we.we_wordv[7], "-4") == 0
          && strcmp(we.we_wordv[8], "16") == 0);
    CHECK(strcmp(mock_get_env(&mc, "Z"), "10") == 0);
    micros_wordfree_run(&we);

    CHECK(micros_wordexp_run("$((1 / 0))", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("$((1 % 0))", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("$((1 << 64))", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    CHECK(micros_wordexp_run("$((UNDEF_VAR + 1))", &we, MICROS_WRDE_UNDEF, &ops)
          == MICROS_WRDE_BADVAL);
    /* Signed 64-bit min division edge case (must not trigger UBSan!) */
    CHECK(micros_wordexp_run("$(((-9223372036854775807 - 1) / -1)) $(((-9223372036854775807 - 1) % -1))",
                             &we, 0, &ops) == 0
          && we.we_wordc == 2U
          && strcmp(we.we_wordv[0], "-9223372036854775808") == 0
          && strcmp(we.we_wordv[1], "0") == 0);
    micros_wordfree_run(&we);

    /* WRDE_DOOFFS + WRDE_APPEND + atomic error preservation + WRDE_REUSE */
    we.we_offs = 2U;
    CHECK(micros_wordexp_run("first second", &we, MICROS_WRDE_DOOFFS, &ops) == 0);
    CHECK(we.we_wordc == 2U && we.we_wordv[0] == NULL && we.we_wordv[1] == NULL
          && strcmp(we.we_wordv[2], "first") == 0 && strcmp(we.we_wordv[3], "second") == 0
          && we.we_wordv[4] == NULL);
    /* Failed WRDE_APPEND must preserve existing we_wordv/we_wordc cleanly! */
    CHECK(micros_wordexp_run("ok | bad", &we, MICROS_WRDE_DOOFFS | MICROS_WRDE_APPEND, &ops)
          == MICROS_WRDE_BADCHAR);
    CHECK(we.we_wordc == 2U && we.we_wordv[0] == NULL && we.we_wordv[1] == NULL
          && strcmp(we.we_wordv[2], "first") == 0 && strcmp(we.we_wordv[3], "second") == 0);
    /* Successful WRDE_APPEND */
    CHECK(micros_wordexp_run("third", &we, MICROS_WRDE_DOOFFS | MICROS_WRDE_APPEND, &ops) == 0);
    CHECK(we.we_wordc == 3U && we.we_wordv[0] == NULL && we.we_wordv[1] == NULL
          && strcmp(we.we_wordv[2], "first") == 0 && strcmp(we.we_wordv[3], "second") == 0
          && strcmp(we.we_wordv[4], "third") == 0 && we.we_wordv[5] == NULL);
    /* WRDE_REUSE replaces prior buffer cleanly (without WRDE_DOOFFS) */
    CHECK(micros_wordexp_run("fresh", &we, MICROS_WRDE_REUSE, &ops) == 0);
    CHECK(we.we_wordc == 1U && strcmp(we.we_wordv[0], "fresh") == 0 && we.we_wordv[1] == NULL);
    micros_wordfree_run(&we);
    return true;
}

static bool test_review_regressions(void)
{
    struct mock_ctx mc = {0};
    struct micros_wordexp_ops ops = make_ops(&mc);
    micros_wordexp_t we;

    mock_set_env(&mc, "HOME", "/home/dev");
    mock_set_env(&mc, "P", "it's_ok");
    mock_set_env(&mc, "X", " a ");
    mock_set_env(&mc, "SP", " ");
    mock_set_env(&mc, "N", "8");

    /* Finding 1: caller populates WRDE_DOOFFS prefix slots with literals before APPEND + wordfree */
    we.we_offs = 2U;
    CHECK(micros_wordexp_run("arg1", &we, MICROS_WRDE_DOOFFS, &ops) == 0);
    we.we_wordv[0] = "ls";
    we.we_wordv[1] = "-la";
    CHECK(micros_wordexp_run("arg2", &we, MICROS_WRDE_DOOFFS | MICROS_WRDE_APPEND, &ops) == 0);
    CHECK(we.we_wordc == 2U
          && strcmp(we.we_wordv[0], "ls") == 0
          && strcmp(we.we_wordv[1], "-la") == 0
          && strcmp(we.we_wordv[2], "arg1") == 0
          && strcmp(we.we_wordv[3], "arg2") == 0
          && we.we_wordv[4] == NULL);
    micros_wordfree_run(&we);
    CHECK(we.we_wordv == NULL && we.we_wordc == 0);

    /* Finding 2: pre-scan rejects later WRDE_BADCHAR / WRDE_SYNTAX before any cmdsub or := */
    mc.cmd_calls = 0;
    CHECK(micros_wordexp_run("$(echo boom) | bad", &we, 0, &ops) == MICROS_WRDE_BADCHAR
          && mc.cmd_calls == 0);
    CHECK(micros_wordexp_run("$(echo boom) 'unclosed", &we, 0, &ops) == MICROS_WRDE_SYNTAX
          && mc.cmd_calls == 0);
    CHECK(micros_wordexp_run("${LATE_ASSIGN:=mutated} ; bad", &we, 0, &ops) == MICROS_WRDE_BADCHAR
          && mock_get_env(&mc, "LATE_ASSIGN") == NULL);

    /* Finding 3: deeply nested braces, unary chains, ternaries, and assignments -> WRDE_SYNTAX */
    {
        char deep[256];
        size_t p = 0;

        for (int k = 0; k < 30; ++k) {
            deep[p++] = '$';
            deep[p++] = '{';
            deep[p++] = 'A';
            deep[p++] = ':';
            deep[p++] = '-';
        }
        deep[p++] = 'x';
        for (int k = 0; k < 30; ++k) {
            deep[p++] = '}';
        }
        deep[p] = '\0';
        CHECK(micros_wordexp_run(deep, &we, 0, &ops) == MICROS_WRDE_SYNTAX);

        p = 0;
        deep[p++] = '$';
        deep[p++] = '(';
        deep[p++] = '(';
        for (int k = 0; k < 40; ++k) {
            deep[p++] = '-';
        }
        deep[p++] = '1';
        deep[p++] = ')';
        deep[p++] = ')';
        deep[p] = '\0';
        CHECK(micros_wordexp_run(deep, &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    }

    /* Finding 5: compound shift & bitwise assignments <<= >>= &= ^= |= */
    CHECK(micros_wordexp_run(
        "$((N <<= 2)) $((N >>= 1)) $((N |= 3)) $((N &= 18)) $((N ^= 6))",
        &we, MICROS_WRDE_UNDEF, &ops
    ) == 0);
    /* 8 << 2 = 32; 32 >> 1 = 16; 16 | 3 = 19; 19 & 18 = 18; 18 ^ 6 = 20 */
    CHECK(we.we_wordc == 5U
          && strcmp(we.we_wordv[0], "32") == 0
          && strcmp(we.we_wordv[1], "16") == 0
          && strcmp(we.we_wordv[2], "19") == 0
          && strcmp(we.we_wordv[3], "18") == 0
          && strcmp(we.we_wordv[4], "20") == 0
          && strcmp(mock_get_env(&mc, "N"), "20") == 0);
    micros_wordfree_run(&we);
    CHECK(micros_wordexp_run("$((N <<= 64))", &we, 0, &ops) == MICROS_WRDE_SYNTAX);
    /* Bare trailing identifier in wa_assign must not over-read past NUL under ASan. */
    CHECK(micros_wordexp_run("$((N)) $((1, N)) $((0 ? 1 : N))", &we, MICROS_WRDE_UNDEF, &ops) == 0
          && we.we_wordc == 3U
          && strcmp(we.we_wordv[0], "20") == 0
          && strcmp(we.we_wordv[1], "20") == 0
          && strcmp(we.we_wordv[2], "20") == 0);
    micros_wordfree_run(&we);

    /* Finding 6: quoting inside double-quoted ${...} */
    CHECK(micros_wordexp_run(
        "\"${UN:-it's}\" \"${UN:-\"a b\"}\" \"${UN:-\\\"a b\\\"}\" \"${UN:-a\\}b}\" \"${P#it's}\"",
        &we, 0, &ops
    ) == 0);
    CHECK(we.we_wordc == 5U
          && strcmp(we.we_wordv[0], "it's") == 0
          && strcmp(we.we_wordv[1], "a b") == 0
          && strcmp(we.we_wordv[2], "\"a b\"") == 0
          && strcmp(we.we_wordv[3], "a}b") == 0
          && strcmp(we.we_wordv[4], "_ok") == 0);
    micros_wordfree_run(&we);

    /* Finding 7: tilde expansion inside unquoted ${...} words & patterns, literal inside "..." */
    mock_set_env(&mc, "HP", "/home/dev/work");
    CHECK(micros_wordexp_run(
        "${UN:-~/bin} ${HP#~/} ${TA:=~} \"${UN:-~/bin}\"",
        &we, 0, &ops
    ) == 0);
    CHECK(we.we_wordc == 4U
          && strcmp(we.we_wordv[0], "/home/dev/bin") == 0
          && strcmp(we.we_wordv[1], "work") == 0
          && strcmp(we.we_wordv[2], "/home/dev") == 0
          && strcmp(we.we_wordv[3], "~/bin") == 0
          && strcmp(mock_get_env(&mc, "TA"), "/home/dev") == 0);
    micros_wordfree_run(&we);

    /* Finding 8: positional empty quoted fields adjacent to IFS whitespace */
    CHECK(micros_wordexp_run("\"\"$X", &we, 0, &ops) == 0
          && we.we_wordc == 2U
          && strcmp(we.we_wordv[0], "") == 0
          && strcmp(we.we_wordv[1], "a") == 0);
    micros_wordfree_run(&we);
    CHECK(micros_wordexp_run("$X\"\"", &we, 0, &ops) == 0
          && we.we_wordc == 2U
          && strcmp(we.we_wordv[0], "a") == 0
          && strcmp(we.we_wordv[1], "") == 0);
    micros_wordfree_run(&we);
    CHECK(micros_wordexp_run("\"\"$SP\"\"", &we, 0, &ops) == 0
          && we.we_wordc == 2U
          && strcmp(we.we_wordv[0], "") == 0
          && strcmp(we.we_wordv[1], "") == 0);
    micros_wordfree_run(&we);
    CHECK(micros_wordexp_run("foo${SP}''", &we, 0, &ops) == 0
          && we.we_wordc == 2U
          && strcmp(we.we_wordv[0], "foo") == 0
          && strcmp(we.we_wordv[1], "") == 0);
    micros_wordfree_run(&we);

    /* Finding 9: quoted bracket interior operators (-, !, ], ^) escaped for fnmatch/glob */
    mc.glob_files[0] = "a";
    mc.glob_files[1] = "b";
    mc.glob_files[2] = "-";
    mc.glob_files[3] = "!";
    mc.glob_file_count = 4;
    CHECK(micros_wordexp_run("[a\\-z] [\\!a]", &we, 0, &ops) == 0);
    /* [a\-z] matches 'a' and '-' (NOT 'b'!), [\!a] matches 'a' and '!' (NOT 'b' or '-')! */
    CHECK(we.we_wordc == 4U
          && strcmp(we.we_wordv[0], "a") == 0
          && strcmp(we.we_wordv[1], "-") == 0
          && strcmp(we.we_wordv[2], "a") == 0
          && strcmp(we.we_wordv[3], "!") == 0);
    micros_wordfree_run(&we);
    return true;
}

int main(void)
{
    if (!test_quotes_tilde_and_badchar()
        || !test_params_ifs_and_glob()
        || !test_cmdsub_arith_and_flags()
        || !test_review_regressions()) {
        return 1;
    }
    return 0;
}
