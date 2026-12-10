#define _POSIX_C_SOURCE 200809L

#include "lib/posix/posix_issue8_core.h"
#include "lib/posix/posix_libintl_core.h"
#include "user/posix_lang_utils/lu_core.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                    \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

#define EXPECT_STR_EQ(got, want)                                                               \
    do {                                                                                       \
        if (strcmp((got), (want)) != 0) {                                                      \
            fprintf(stderr, "FAIL %s:%d: got='%s' want='%s'\n", __FILE__, __LINE__,            \
                    (got), (want));                                                            \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

static int run_io(
    int (*fn)(int, char **),
    char **argv,
    int argc,
    const char *stdin_data,
    char *stdout_buf,
    size_t stdout_cap
)
{
    char in_path[] = "/tmp/lu_in_XXXXXX";
    char out_path[] = "/tmp/lu_out_XXXXXX";
    int in_fd = mkstemp(in_path);
    int out_fd = mkstemp(out_path);
    int save_in;
    int save_out;
    int rc;

    if (in_fd < 0 || out_fd < 0) return -1;
    if (stdin_data != NULL && stdin_data[0] != '\0') {
        size_t len = strlen(stdin_data);
        if (write(in_fd, stdin_data, len) != (ssize_t)len) {
            close(in_fd); close(out_fd); unlink(in_path); unlink(out_path);
            return -1;
        }
    }
    (void)lseek(in_fd, 0, SEEK_SET);
    (void)fflush(stdout);
    (void)fflush(stderr);
    save_in = dup(STDIN_FILENO);
    save_out = dup(STDOUT_FILENO);
    (void)dup2(in_fd, STDIN_FILENO);
    (void)dup2(out_fd, STDOUT_FILENO);
    clearerr(stdin);
    clearerr(stdout);
    (void)fseek(stdin, 0, SEEK_SET);

    rc = fn(argc, argv);

    (void)fflush(stdout);
    (void)dup2(save_in, STDIN_FILENO);
    (void)dup2(save_out, STDOUT_FILENO);
    (void)close(save_in);
    (void)close(save_out);
    (void)close(in_fd);

    (void)lseek(out_fd, 0, SEEK_SET);
    {
        ssize_t n = read(out_fd, stdout_buf, stdout_cap - 1U);
        stdout_buf[n > 0 ? n : 0] = '\0';
    }
    (void)close(out_fd);
    (void)unlink(in_path);
    (void)unlink(out_path);
    return rc;
}

static void test_ed(void)
{
    char fpath[] = "/tmp/lu_ed_XXXXXX";
    int fd = mkstemp(fpath);
    char out[1024];

    EXPECT_TRUE(fd >= 0);
    (void)close(fd);
    (void)unlink(fpath);

    /* 1. Append, insert, substitute with backref, move, join, undo, write, quit */
    {
        char *argv[] = {"ed", "-s", fpath, NULL};
        const char *script =
            "a\n"
            "alpha one\n"
            "beta two\n"
            "gamma three\n"
            ".\n"
            "2s/\\([a-z]*\\) two/TWO-\\1/\n"
            "1,3p\n"
            "3m1\n"
            "2,3j\n"
            "1,$p\n"
            "u\n"
            "1,$p\n"
            "w\n"
            "q\n";
        int rc = run_io(lu_cmd_ed, argv, 3, script, out, sizeof(out));

        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(
            out,
            "alpha one\nTWO-beta\ngamma three\n"
            "alpha one\ngamma threeTWO-beta\n"
            "alpha one\ngamma three\nTWO-beta\n"
        );
    }

    /* 2. Re-open written file, test g/re/d, v/re/p, marks, and = */
    {
        char *argv[] = {"ed", "-s", fpath, NULL};
        const char *script =
            "=\n"
            "2ka\n"
            "'ap\n"
            "g/gamma/d\n"
            "v/alpha/s/TWO/2/\n"
            "1,$n\n"
            "Q\n";
        int rc = run_io(lu_cmd_ed, argv, 3, script, out, sizeof(out));

        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(out, "3\ngamma three\n1\talpha one\n2\t2-beta\n");
    }

    /* 3. Regressions: empty buffer write clears dirty, e confirmation works, failed s preserves undo */
    {
        char *argv[] = {"ed", "-s", fpath, NULL};
        const char *script =
            "1,$d\n"
            "w\n"
            "q\n";
        int rc = run_io(lu_cmd_ed, argv, 3, script, out, sizeof(out));
        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(out, "");
    }
    {
        char *argv[] = {"ed", "-s", fpath, NULL};
        const char *script =
            "a\nhello\n.\n"
            "1s/nope/bad/\n"
            "u\n"
            "=\n"
            "a\nsecond\n.\n"
            "e\n"
            "e\n"
            "=\n"
            "q\n";
        int rc = run_io(lu_cmd_ed, argv, 3, script, out, sizeof(out));
        EXPECT_TRUE(rc == 1); /* expected ? from failed s and first e warning */
        EXPECT_STR_EQ(out, "?\n0\n?\n0\n");
    }
    (void)unlink(fpath);
}

static void test_bc(void)
{
    char out[1024];

    /* 1. Arbitrary precision (50-digit power & division), scale, sqrt, ibase/obase */
    {
        char *argv[] = {"bc", NULL};
        const char *script =
            "2^100\n"
            "scale=10; 1/7\n"
            "scale=6; sqrt(2)\n"
            "scale=0; 17 % 5\n"
            "ibase=16; FF + 1\n"
            "ibase=A; obase=16; 255\n";
        int rc = run_io(lu_cmd_bc, argv, 1, script, out, sizeof(out));

        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(
            out,
            "1267650600228229401496703205376\n"
            ".1428571428\n"
            "1.414213\n"
            "2\n"
            "256\n"
            "FF\n"
        );
    }

    /* 2. Functions, auto locals, recursion (factorial), arrays, loops, if/else */
    {
        char *argv[] = {"bc", NULL};
        const char *script =
            "define f(n) {\n"
            "  auto r;\n"
            "  if (n <= 1) return (1);\n"
            "  r = n * f(n - 1);\n"
            "  return (r);\n"
            "}\n"
            "f(25)\n"
            "s = 0\n"
            "for (i = 1; i <= 10; i++) { a[i] = i * i; s += a[i]; }\n"
            "s\n"
            "a[10]\n";
        int rc = run_io(lu_cmd_bc, argv, 1, script, out, sizeof(out));

        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(
            out,
            "15511210043330985984000000\n"
            "385\n"
            "100\n"
        );
    }

    /* 3. -l math library: 4*a(1) == pi, e(1), l(e(1)), c(0), s(0), j(0,1), scale/length */
    {
        char *argv[] = {"bc", "-l", NULL};
        const char *script =
            "scale=10; 4*a(1)\n"
            "scale=6; e(1)\n"
            "scale=6; l(e(1))\n"
            "scale=6; c(0)\n"
            "scale=6; s(0)\n"
            "scale=6; j(0, 1)\n"
            "scale=4; 2^-2\n"
            "scale(1.23)\n"
            "length(123.45)\n";
        int rc = run_io(lu_cmd_bc, argv, 2, script, out, sizeof(out));

        EXPECT_TRUE(rc == 0);
        EXPECT_TRUE(strncmp(out, "3.141592653", 11) == 0);
        EXPECT_TRUE(strstr(out, "2.71828") != NULL);
        EXPECT_TRUE(strstr(out, "1.000000\n") != NULL);
        EXPECT_TRUE(strstr(out, ".765197\n") != NULL);
        EXPECT_TRUE(strstr(out, ".2500\n") != NULL);
        EXPECT_TRUE(strstr(out, "\n2\n5\n") != NULL);
    }

    /* 4. Regressions: single-digit ibase=A from ibase=2, non-10 fractional obase,
     *    obase > 16 no leading space, scale(2^0)==0, array params & auto arrays, illegal char error */
    {
        char *argv[] = {"bc", NULL};
        const char *script =
            "ibase=2; ibase=A; 10\n"
            "scale=5; 2^0\n"
            "obase=16; scale=4; 0.5/1\n"
            "obase=100; scale=0; 102\n"
            "obase=10\n"
            "define g(x[]) { auto a[]; a[0] = 99; return (x[1] + a[0]); }\n"
            "a[0] = 7; v[1] = 10; g(v[])\n"
            "a[0]\n";
        int rc = run_io(lu_cmd_bc, argv, 1, script, out, sizeof(out));
        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(out, "10\n1\n.8000\n01 02\n109\n7\n");
    }
    {
        char *argv[] = {"bc", NULL};
        int rc = run_io(lu_cmd_bc, argv, 1, "1 @ 2\n", out, sizeof(out));
        EXPECT_TRUE(rc != 0);
    }
}

static void test_m4(void)
{
    char out[1024];

    /* 1. define, pushdef/popdef, positional args, eval, ifelse, shift, dnl, quotes, divert */
    {
        char *argv[] = {"m4", "-DCLI=ok", NULL};
        const char *script =
            "define(`GREET', `Hello $1 ($#)!')dnl\n"
            "GREET(`World')\n"
            "pushdef(`X', `first')pushdef(`X', `second')X popdef(`X')X popdef(`X')X\n"
            "eval(2 + 3 * 4) eval(255, 16, 4) incr(41) decr(10)\n"
            "ifelse(`a', `b', `no', `a', `a', `YES', `fallback')\n"
            "ifdef(`CLI', ``CLI'='CLI, `missing')\n"
            "len(`abcdef') index(`abcdef', `cd') substr(`abcdef', 2, 3) translit(`abc', `a-c', `A-C')\n"
            "divert(1)TAIL\n"
            "divert(0)HEAD\n";
        int rc = run_io(lu_cmd_m4, argv, 2, script, out, sizeof(out));

        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(
            out,
            "Hello World (1)!\n"
            "second first X\n"
            "14 00ff 42 9\n"
            "YES\n"
            "CLI=ok\n"
            "6 2 cde ABC\n"
            "HEAD\n"
            "TAIL\n"
        );
    }

    /* 2. changequote, m4wrap, undefine */
    {
        char *argv[] = {"m4", NULL};
        const char *script =
            "changequote([, ])dnl\n"
            "define([Z], [wrapped])dnl\n"
            "m4wrap([END:Z\n])dnl\n"
            "MAIN\n";
        int rc = run_io(lu_cmd_m4, argv, 1, script, out, sizeof(out));

        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(out, "MAIN\nEND:wrapped\n");
    }

    /* 3. shift recursion, defn, divnum, and m4exit */
    {
        char *argv[] = {"m4", NULL};
        const char *script =
            "define(`JOIN', `ifelse(`$#', `1', `$1', `$1:JOIN(shift($@))')')dnl\n"
            "define(`ORIG', `val')define(`COPY', defn(`ORIG'))undefine(`ORIG')dnl\n"
            "JOIN(`a', `b', `c') COPY divnum\n"
            "m4exit(7)\n"
            "UNREACHABLE\n";
        int rc = run_io(lu_cmd_m4, argv, 1, script, out, sizeof(out));

        EXPECT_TRUE(rc == 7);
        EXPECT_STR_EQ(out, "a:b:c val 0\n");
    }

    /* 4. Regressions: bare arg-requiring builtins preserved as text, multi-arg defn order,
     *    eval short-circuit, single '=', negative radix-10 min-width, trailing garbage error */
    {
        char *argv[] = {"m4", NULL};
        const char *script =
            "index len define include\n"
            "define(`A', `1')define(`B', `2')defn(`A', `B')\n"
            "eval(0 && 1/0) eval(1 || 1/0) eval(5 = 5) eval(-5, 10, 4)\n";
        int rc = run_io(lu_cmd_m4, argv, 1, script, out, sizeof(out));
        EXPECT_TRUE(rc == 0);
        EXPECT_STR_EQ(out, "index len define include\n12\n0 1 1 -0005\n");
    }
    {
        char *argv[] = {"m4", NULL};
        int rc = run_io(lu_cmd_m4, argv, 1, "eval(2 foo)\n", out, sizeof(out));
        EXPECT_TRUE(rc != 0);
    }
}

static void test_msg_utils(void)
{
    char out[2048];

    /* 1. gencat: create, line continuation, escapes, merge, message deletion, $delset */
    {
        char cat_path[] = "/tmp/lu_cat_XXXXXX";
        char m1_path[] = "/tmp/lu_m1_XXXXXX";
        char m2_path[] = "/tmp/lu_m2_XXXXXX";
        int fcat = mkstemp(cat_path);
        int fm1 = mkstemp(m1_path);
        int fm2 = mkstemp(m2_path);

        EXPECT_TRUE(fcat >= 0 && fm1 >= 0 && fm2 >= 0);
        (void)close(fcat);
        (void)unlink(cat_path);
        const char *m1 =
            "$quote \"\n"
            "$set 1\n"
            "1 \"hello\\t\\101\\\n"
            "world\"\n"
            "2 \"remove_me\"\n"
            "$set 2\n"
            "1 \"drop_set\"\n";
        const char *m2 =
            "$set 1\n"
            "2\n"
            "3 plain\\nline\n"
            "$delset 2\n";
        EXPECT_TRUE(write(fm1, m1, strlen(m1)) == (ssize_t)strlen(m1));
        EXPECT_TRUE(write(fm2, m2, strlen(m2)) == (ssize_t)strlen(m2));
        (void)close(fm1);
        (void)close(fm2);

        char *av1[] = {"gencat", cat_path, m1_path, NULL};
        char *av2[] = {"gencat", cat_path, m2_path, NULL};
        EXPECT_TRUE(run_io(lu_cmd_gencat, av1, 3, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(run_io(lu_cmd_gencat, av2, 3, NULL, out, sizeof(out)) == 0);

        FILE *fp = fopen(cat_path, "rb");
        EXPECT_TRUE(fp != NULL);
        if (fp != NULL) {
            size_t n = fread(out, 1, sizeof(out) - 1U, fp);
            out[n] = '\0';
            (void)fclose(fp);
            int err = 0;
            struct micros_cat_db *db = micros_cat_parse_core(out, n, &err);

            EXPECT_TRUE(db != NULL && err == 0);
            if (db != NULL) {
                const char *v1 = micros_cat_lookup_core(db, 1, 1);
                const char *v3 = micros_cat_lookup_core(db, 1, 3);
                EXPECT_TRUE(v1 != NULL && strcmp(v1, "hello\tAworld") == 0);
                EXPECT_TRUE(micros_cat_lookup_core(db, 1, 2) == NULL);
                EXPECT_TRUE(v3 != NULL && strcmp(v3, "plain\nline") == 0);
                EXPECT_TRUE(micros_cat_lookup_core(db, 2, 1) == NULL);
                micros_cat_free_core(db);
            }
        }
        (void)unlink(cat_path);
        (void)unlink(m1_path);
        (void)unlink(m2_path);
    }

    /* 2. msgfmt: .po -> binary .mo with Plural-Forms, msgctxt, fuzzy skip, dup error */
    {
        char po_path[] = "/tmp/lu_po_XXXXXX";
        char mo_path[] = "/tmp/lu_mo_XXXXXX";
        int fpo = mkstemp(po_path);
        int fmo = mkstemp(mo_path);

        EXPECT_TRUE(fpo >= 0 && fmo >= 0);
        (void)close(fmo);
        const char *po =
            "msgid \"\"\n"
            "msgstr \"\"\n"
            "\"Content-Type: text/plain; charset=UTF-8\\n\"\n"
            "\"Plural-Forms: nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : \"\n"
            "\"n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);\\n\"\n"
            "\n"
            "msgid \"hello\"\n"
            "msgstr \"bon\"\n"
            "\"jour\"\n"
            "\n"
            "msgctxt \"menu\"\n"
            "msgid \"File\"\n"
            "msgstr \"Fichier\"\n"
            "\n"
            "msgid \"item\"\n"
            "msgid_plural \"items\"\n"
            "msgstr[0] \"one_item\"\n"
            "msgstr[1] \"few_items\"\n"
            "msgstr[2] \"many_items\"\n"
            "\n"
            "#, fuzzy\n"
            "msgid \"skip_fuzzy\"\n"
            "msgstr \"ignored\"\n"
            "\n"
            "#, fuzzy\n"
            "#~ msgid \"obsolete_old\"\n"
            "#~ msgstr \"ancien\"\n"
            "\n"
            "msgid \"after_obsolete\"\n"
            "msgstr \"preserved\"\n"
            "\n"
            "msgid \"untranslated\"\n"
            "msgstr \"\"\n";
        EXPECT_TRUE(write(fpo, po, strlen(po)) == (ssize_t)strlen(po));
        (void)close(fpo);

        char *av[] = {"msgfmt", "-o", mo_path, po_path, NULL};
        EXPECT_TRUE(run_io(lu_cmd_msgfmt, av, 4, NULL, out, sizeof(out)) == 0);

        FILE *fp = fopen(mo_path, "rb");
        EXPECT_TRUE(fp != NULL);
        if (fp != NULL) {
            uint8_t mobuf[2048];
            size_t n = fread(mobuf, 1, sizeof(mobuf), fp);
            (void)fclose(fp);
            struct micros_mo_db *db = micros_mo_parse(mobuf, n);

            EXPECT_TRUE(db != NULL && db->sorted && db->nplurals == 3U);
            if (db != NULL) {
                const char *v = micros_mo_lookup(db, "hello", 5, NULL);
                EXPECT_TRUE(v != NULL && strcmp(v, "bonjour") == 0);
                const char ctx_key[] = "menu\x04" "File";
                v = micros_mo_lookup(db, ctx_key, sizeof(ctx_key) - 1U, NULL);
                EXPECT_TRUE(v != NULL && strcmp(v, "Fichier") == 0);
                EXPECT_TRUE(micros_mo_lookup(db, "skip_fuzzy", 10, NULL) == NULL);
                EXPECT_TRUE(micros_mo_lookup(db, "untranslated", 12, NULL) == NULL);
                v = micros_mo_lookup(db, "after_obsolete", 14, NULL);
                EXPECT_TRUE(v != NULL && strcmp(v, "preserved") == 0);
                v = micros_mo_lookup_plural(db, "item", "other_plural", 1);
                EXPECT_TRUE(v != NULL && strcmp(v, "one_item") == 0);
                v = micros_mo_lookup_plural(db, "item", "items", 3);
                EXPECT_TRUE(v != NULL && strcmp(v, "few_items") == 0);
                v = micros_mo_lookup_plural(db, "item", "items", 11);
                EXPECT_TRUE(v != NULL && strcmp(v, "many_items") == 0);
                micros_mo_free(db);
            }
        }
        /* Duplicate msgid (singular/singular and singular/plural) fails */
        {
            char *av_dup[] = {"msgfmt", "-o", mo_path, "-", NULL};
            const char *dup_po = "msgid \"x\"\nmsgstr \"a\"\nmsgid \"x\"\nmsgstr \"b\"\n";
            const char *dup_pl =
                "msgid \"file\"\nmsgstr \"f1\"\n"
                "msgid \"file\"\nmsgid_plural \"files\"\nmsgstr[0] \"f1\"\nmsgstr[1] \"f2\"\n";
            EXPECT_TRUE(run_io(lu_cmd_msgfmt, av_dup, 4, dup_po, out, sizeof(out)) != 0);
            EXPECT_TRUE(run_io(lu_cmd_msgfmt, av_dup, 4, dup_pl, out, sizeof(out)) != 0);
        }
        /* Grouped short flags (-fv) work */
        {
            char *av_fv[] = {"msgfmt", "-fv", "-o", mo_path, po_path, NULL};
            EXPECT_TRUE(run_io(lu_cmd_msgfmt, av_fv, 5, NULL, out, sizeof(out)) == 0);
        }
        (void)unlink(po_path);
        (void)unlink(mo_path);
    }

    /* 3. xgettext: default Issue 8 keywords, custom -k context, -c, -s, -x, concat */
    {
        char c_path[] = "/tmp/lu_src_XXXXXX";
        char ex_path[] = "/tmp/lu_ex_XXXXXX";
        int fc = mkstemp(c_path);
        int fex = mkstemp(ex_path);

        EXPECT_TRUE(fc >= 0 && fex >= 0);
        const char *csrc =
            "#include \"ignored.h\"\n"
            "/* NOTE: greeting\n"
            "line two */\n"
            "const char *a = gettext(\"alpha \" \"beta\");\n"
            "const char *b = dgettext_l(\"dom\", \"delta\", loc);\n"
            "const char *c = ngettext(\"one\", \"many\", n);\n"
            "const char *d = pgettext(\"ctx\", \"save\");\n"
            "const char *e = gettext(\"excluded_msg\");\n";
        const char *exsrc = "msgid \"excluded_msg\"\nmsgstr \"\"\n";
        EXPECT_TRUE(write(fc, csrc, strlen(csrc)) == (ssize_t)strlen(csrc));
        EXPECT_TRUE(write(fex, exsrc, strlen(exsrc)) == (ssize_t)strlen(exsrc));
        (void)close(fc);
        (void)close(fex);

        char *av[] = {
            "xgettext", "-s", "-cNOTE:", "-kpgettext:1c,2", "-x", ex_path, "-o", "-", c_path, NULL
        };
        EXPECT_TRUE(run_io(lu_cmd_xgettext, av, 9, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(strstr(out, "#. NOTE: greeting\n#. line two\n") != NULL);
        EXPECT_TRUE(strstr(out, "msgid \"alpha beta\"\nmsgstr \"\"\n") != NULL);
        EXPECT_TRUE(strstr(out, "msgid \"delta\"\nmsgstr \"\"\n") != NULL);
        EXPECT_TRUE(strstr(out, "msgid \"one\"\nmsgid_plural \"many\"\nmsgstr[0] \"\"\n") != NULL);
        EXPECT_TRUE(strstr(out, "msgctxt \"ctx\"\nmsgid \"save\"\nmsgstr \"\"\n") != NULL);
        EXPECT_TRUE(strstr(out, "excluded_msg") == NULL);
        EXPECT_TRUE(strstr(out, "ignored.h") == NULL);
        /* Verify extracted .po (including multi-line comment) is accepted by msgfmt */
        {
            char *av_mf[] = {"msgfmt", "-o", "/dev/null", "-", NULL};
            EXPECT_TRUE(run_io(lu_cmd_msgfmt, av_mf, 4, out, out, sizeof(out)) == 0);
        }
        /* Bare -k clears defaults without consuming -o; grouped -as extracts all */
        {
            char *av_k[] = {"xgettext", "-k", "-o", "-", c_path, NULL};
            EXPECT_TRUE(run_io(lu_cmd_xgettext, av_k, 5, NULL, out, sizeof(out)) == 0);
            EXPECT_STR_EQ(out, "");
            char *av_as[] = {"xgettext", "-as", "-o", "-", c_path, NULL};
            EXPECT_TRUE(run_io(lu_cmd_xgettext, av_as, 5, NULL, out, sizeof(out)) == 0);
            EXPECT_TRUE(strstr(out, "msgid \"alpha beta\"") != NULL);
        }
        (void)unlink(c_path);
        (void)unlink(ex_path);
    }

    /* 4. gettext and ngettext CLI: -e escapes, -s/-n echo mode, plural selection, invalid count */
    {
        (void)setenv("LC_ALL", "C", 1);
        (void)unsetenv("TEXTDOMAIN");
        (void)unsetenv("TEXTDOMAINDIR");

        char *av1[] = {"gettext", "-e", "hi\\t\\0101\\cSKIP", NULL};
        EXPECT_TRUE(run_io(lu_cmd_gettext, av1, 3, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "hi\tA");

        char *av2[] = {"gettext", "-s", "one", "two", NULL};
        EXPECT_TRUE(run_io(lu_cmd_gettext, av2, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "one two\n");

        char *av3[] = {"gettext", "-sn", "raw", NULL};
        EXPECT_TRUE(run_io(lu_cmd_gettext, av3, 3, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "raw");

        char *av4[] = {"ngettext", "1 file", "N files", "1", NULL};
        EXPECT_TRUE(run_io(lu_cmd_ngettext, av4, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "1 file");

        char *av5[] = {"ngettext", "1 file", "N files", "2", NULL};
        EXPECT_TRUE(run_io(lu_cmd_ngettext, av5, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "N files");

        char *av6[] = {"ngettext", "1 file", "N files", "bad", NULL};
        EXPECT_TRUE(run_io(lu_cmd_ngettext, av6, 4, NULL, out, sizeof(out)) != 0);

        char *av7[] = {"ngettext", "1 file", "N files", " -1", NULL};
        EXPECT_TRUE(run_io(lu_cmd_ngettext, av7, 4, NULL, out, sizeof(out)) != 0);
    }
}

int main(void)
{
    (void)setvbuf(stdin, NULL, _IONBF, 0);
    test_ed();
    test_bc();
    test_m4();
    test_msg_utils();

    if (g_failures != 0) {
        fprintf(stderr, "posix_lang_utils_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("posix_lang_utils_test: all assertions passed\n");
    return 0;
}
