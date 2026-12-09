#define _POSIX_C_SOURCE 200809L

#include "user/posix_ext_utils/xu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

static void reset_getopt(void)
{
    optind = 1;
    opterr = 0;
}

static bool write_file(const char *path, const char *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ssize_t w;

    if (fd < 0) return false;
    w = len > 0 ? write(fd, data, len) : 0;
    (void)close(fd);
    return w == (ssize_t)len;
}

static bool write_text(const char *path, const char *s)
{
    return write_file(path, s, strlen(s));
}

static bool read_text(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    ssize_t n;

    if (fd < 0) return false;
    n = read(fd, buf, cap - 1U);
    (void)close(fd);
    if (n < 0) return false;
    buf[n] = '\0';
    return true;
}

static int run_io(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    const char *in_data,
    size_t in_len,
    const char *tmp_dir,
    char *out_buf,
    size_t out_cap
)
{
    char in_path[512];
    char out_path[512];
    int saved_in = dup(STDIN_FILENO);
    int saved_out = dup(STDOUT_FILENO);
    int in_fd = -1;
    int out_fd = -1;
    int rc = -999;

    (void)snprintf(in_path, sizeof(in_path), "%s/_io_in", tmp_dir);
    (void)snprintf(out_path, sizeof(out_path), "%s/_io_out", tmp_dir);
    if (saved_in < 0 || saved_out < 0) goto done;
    if (in_data != NULL) {
        if (!write_file(in_path, in_data, in_len)) goto done;
        in_fd = open(in_path, O_RDONLY);
        if (in_fd < 0) goto done;
        (void)dup2(in_fd, STDIN_FILENO);
        (void)close(in_fd);
        in_fd = -1;
        rewind(stdin);
        clearerr(stdin);
    }
    out_fd = open(out_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (out_fd < 0) goto done;
    (void)fflush(stdout);
    (void)fflush(stderr);
    (void)dup2(out_fd, STDOUT_FILENO);
    clearerr(stdout);
    reset_getopt();
    rc = fn(argc, argv);
    (void)fflush(stdout);
    (void)dup2(saved_out, STDOUT_FILENO);
    if (in_data != NULL) {
        (void)dup2(saved_in, STDIN_FILENO);
        clearerr(stdin);
    }
    if (out_buf != NULL && out_cap > 0) {
        ssize_t n;

        (void)lseek(out_fd, 0, SEEK_SET);
        n = read(out_fd, out_buf, out_cap - 1U);
        out_buf[n > 0 ? (size_t)n : 0U] = '\0';
    }
done:
    if (in_fd >= 0) (void)close(in_fd);
    if (out_fd >= 0) (void)close(out_fd);
    if (saved_in >= 0) (void)close(saved_in);
    if (saved_out >= 0) (void)close(saved_out);
    (void)unlink(in_path);
    (void)unlink(out_path);
    return rc;
}

static bool test_sed(const char *root)
{
    char out[4096];
    char wpath[512];
    char rpath[512];
    char fpath[512];
    char buf[512];

    /* s///g, backreferences, custom delimiter, Nth match, i flag */
    {
        char *av[] = {"sed", "s/\\([a-z]*\\):\\([0-9]*\\)/\\2=\\1/g", NULL};
        const char *in = "foo:12 bar:34\n";

        EXPECT(run_io(xu_cmd_sed, 2, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "12=foo 34=bar\n") == 0);
    }
    {
        char *av[] = {"sed", "-E", "s#([a-z]+)=([0-9]+)#\\2->\\1#2", NULL};
        const char *in = "a=1 b=2 c=3\n";

        EXPECT(run_io(xu_cmd_sed, 3, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "a=1 2->b c=3\n") == 0);
    }
    /* -n, address ranges, $, ! negation, = */
    {
        char *av[] = {"sed", "-n", "2,3p; $=; $p", NULL};
        const char *in = "L1\nL2\nL3\nL4\n";

        EXPECT(run_io(xu_cmd_sed, 3, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "L2\nL3\n4\nL4\n") == 0);
    }
    /* Inverted line range 3,1d must only delete line 3 */
    {
        char *av[] = {"sed", "3,1d", NULL};
        const char *in = "1\n2\n3\n4\n";

        EXPECT(run_io(xu_cmd_sed, 2, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "1\n2\n4\n") == 0);
    }
    /* Hold space reversal: 1!G;h;$!d */
    {
        char *av[] = {"sed", "1!G;h;$!d", NULL};
        const char *in = "first\nsecond\nthird\n";

        EXPECT(run_io(xu_cmd_sed, 2, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "third\nsecond\nfirst\n") == 0);
    }
    /* y/// transliteration, labels/branching t, blocks {}, a/i/c */
    {
        char *av[] = {"sed", ":loop; s/ab/ba/; t loop; y/ab/AB/", NULL};
        const char *in = "aab\n";

        EXPECT(run_io(xu_cmd_sed, 2, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "BAA\n") == 0);
    }
    {
        char *av[] = {"sed", "2,3c\\\nREPLACED\n1i\\\nHEAD\n4a\\\nTAIL", NULL};
        const char *in = "1\n2\n3\n4\n";

        EXPECT(run_io(xu_cmd_sed, 2, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "HEAD\n1\nREPLACED\n4\nTAIL\n") == 0);
    }
    /* r/w files + -f script file + empty regex reuse */
    (void)snprintf(wpath, sizeof(wpath), "%s/sed_w.txt", root);
    (void)snprintf(rpath, sizeof(rpath), "%s/sed_r.txt", root);
    (void)snprintf(fpath, sizeof(fpath), "%s/sed_prog.sed", root);
    EXPECT(write_text(rpath, "INC\n"));
    (void)snprintf(buf, sizeof(buf), "/beta/{\ns//BETA/\nw %s\nr %s\n}\n", wpath, rpath);
    EXPECT(write_text(fpath, buf));
    {
        char *av[] = {"sed", "-f", fpath, NULL};
        const char *in = "alpha\nbeta\ngamma\n";

        EXPECT(run_io(xu_cmd_sed, 3, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "alpha\nBETA\nINC\ngamma\n") == 0);
        EXPECT(read_text(wpath, buf, sizeof(buf)) && strcmp(buf, "BETA\n") == 0);
    }
    /* Invalid script fails cleanly */
    {
        char *av[] = {"sed", "b nonexistent", NULL};

        EXPECT(run_io(xu_cmd_sed, 2, av, "", 0, root, out, sizeof(out)) != 0);
    }
    return true;
}

static bool test_awk(const char *root)
{
    char out[4096];
    char outf[512];
    char inf[512];
    char buf[512];

    /* Fixed-point decimal arithmetic, printf, BEGIN */
    {
        char *av[] = {
            "awk",
            "BEGIN { printf \"%g %.2f %d %g\\n\", 10/4, 10/3, int(-3.7), 5.5%2 }",
            NULL
        };

        EXPECT(run_io(xu_cmd_awk, 2, av, "", 0, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "2.5 3.33 -3 1.5\n") == 0);
    }
    /* -F, -v, associative arrays, sum, END */
    {
        char *av[] = {
            "awk", "-F:", "-v", "scale=2",
            "{ sum[$1] += $2 * scale } END { printf \"a=%g b=%g\\n\", sum[\"a\"], sum[\"b\"] }",
            NULL
        };
        const char *in = "a:1.5\nb:3\na:2.5\n";

        EXPECT(run_io(xu_cmd_awk, 5, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "a=8 b=6\n") == 0);
    }
    /* User-defined recursive function + local variable shadowing */
    {
        char *av[] = {
            "awk",
            "function fact(n) { if (n <= 1) return 1; return n * fact(n - 1) } "
            "BEGIN { n = 99; print fact(5), n }",
            NULL
        };

        EXPECT(run_io(xu_cmd_awk, 2, av, "", 0, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "120 99\n") == 0);
    }
    /* String & regex builtins: split, sub, gsub, match, substr, index, tolower, toupper, multi-dim array */
    {
        char *av[] = {
            "awk",
            "BEGIN {"
            "  n = split(\"x,y,z\", a, \",\");"
            "  s = \"hello world world\";"
            "  c = gsub(/world/, \"AWK\", s);"
            "  m = match(\"abc123def\", /[0-9]+/);"
            "  grid[1,2] = \"ok\";"
            "  has = ((1,2) in grid);"
            "  delete grid[1,2];"
            "  gone = !((1,2) in grid);"
            "  print n, a[2], c, s, m, RSTART, RLENGTH, toupper(substr(\"micros\", 1, 3)), index(\"abcd\", \"bc\"), has, gone;"
            "}",
            NULL
        };

        EXPECT(run_io(xu_cmd_awk, 2, av, "", 0, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "3 y 2 hello AWK AWK 4 4 3 MIC 2 1 1\n") == 0);
    }
    /* Pattern range, field assignment rebuilding $0, redirections > / >> / getline < file */
    (void)snprintf(outf, sizeof(outf), "%s/awk_out.txt", root);
    (void)snprintf(inf, sizeof(inf), "%s/awk_in.txt", root);
    EXPECT(write_text(inf, "fromfile\n"));
    (void)snprintf(
        buf, sizeof(buf),
        "/START/,/STOP/ { $2 = \"X\"; print > \"%s\" } "
        "END { close(\"%s\"); getline line < \"%s\"; close(\"%s\"); print line }",
        outf, outf, inf, inf
    );
    {
        char *av[] = {"awk", buf, NULL};
        const char *in = "skip 0\nSTART 1\nMID 2\nSTOP 3\nafter 4\n";

        EXPECT(run_io(xu_cmd_awk, 2, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "fromfile\n") == 0);
        EXPECT(read_text(outf, buf, sizeof(buf)) && strcmp(buf, "START X\nMID X\nSTOP X\n") == 0);
    }
    /* Division by zero returns error */
    {
        char *av[] = {"awk", "BEGIN { print 1 / 0 }", NULL};

        EXPECT(run_io(xu_cmd_awk, 2, av, "", 0, root, out, sizeof(out)) != 0);
    }
    return true;
}

static bool test_find_and_xargs(const char *root)
{
    char fdir[512];
    char sub[512];
    char f1[512];
    char f2[512];
    char lnk[512];
    char out[4096];

    (void)snprintf(fdir, sizeof(fdir), "%s/ftree", root);
    (void)snprintf(sub, sizeof(sub), "%s/ftree/sub", root);
    (void)snprintf(f1, sizeof(f1), "%s/ftree/a.txt", root);
    (void)snprintf(f2, sizeof(f2), "%s/ftree/sub/b.log", root);
    (void)snprintf(lnk, sizeof(lnk), "%s/ftree/sub/loop", root);
    EXPECT(mkdir(fdir, 0755) == 0 && mkdir(sub, 0755) == 0);
    EXPECT(write_text(f1, "hello\n") && write_text(f2, "0123456789\n"));
    EXPECT(chmod(f1, 0750) == 0);
    EXPECT(symlink(fdir, lnk) == 0);

    /* find -type f ( -name *.txt -o -size +8c ) */
    {
        char *av[] = {"find", fdir, "-type", "f", "(", "-name", "*.txt", "-o", "-size", "+8c", ")", NULL};

        EXPECT(run_io(xu_cmd_find, 11, av, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(strstr(out, "a.txt\n") != NULL && strstr(out, "b.log\n") != NULL);
    }
    /* find -perm -u+x */
    {
        char *av[] = {"find", fdir, "-type", "f", "-perm", "-u+x", NULL};

        EXPECT(run_io(xu_cmd_find, 6, av, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(strstr(out, "a.txt\n") != NULL && strstr(out, "b.log") == NULL);
    }
    /* find -prune skips sub/ */
    {
        char *av[] = {"find", fdir, "-name", "sub", "-prune", "-o", "-type", "f", "-print", NULL};

        EXPECT(run_io(xu_cmd_find, 9, av, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(strstr(out, "a.txt\n") != NULL && strstr(out, "b.log") == NULL);
    }
    /* find -L detects symlink loop without infinite recursion */
    {
        char *av[] = {"find", "-L", fdir, "-name", "*.txt", NULL};

        EXPECT(run_io(xu_cmd_find, 5, av, NULL, 0, root, out, sizeof(out)) != 0);
        EXPECT(strstr(out, "a.txt\n") != NULL);
    }
    /* find -exec ... {} + batched invocation */
    {
        char *av[] = {"find", fdir, "-type", "f", "-exec", "/bin/echo", "GOT:", "{}", "+", NULL};

        EXPECT(run_io(xu_cmd_find, 9, av, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(strstr(out, "GOT:") != NULL && strstr(out, "a.txt") != NULL && strstr(out, "b.log") != NULL);
    }

    /* xargs -n 2 with quotes and backslash */
    {
        char *av[] = {"xargs", "-n", "2", "/bin/echo", "ITEM", NULL};
        const char *in = "one 'two words' three\\ four\n";

        EXPECT(run_io(xu_cmd_xargs, 5, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "ITEM one two words\nITEM three four\n") == 0);
    }
    /* xargs -I {} + -E STOP */
    {
        char *av[] = {"xargs", "-I", "{}", "-E", "STOP", "/bin/echo", "[{}]", NULL};
        const char *in = "  alpha\n\nbeta\nSTOP\ngamma\n";

        EXPECT(run_io(xu_cmd_xargs, 7, av, in, strlen(in), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "[alpha]\n[beta]\n") == 0);
    }
    /* xargs -0 + -r empty + exit 127 on missing binary */
    {
        char *av0[] = {"xargs", "-0", "-n", "1", "/bin/echo", NULL};
        const char in0[] = "a b\0c d\0";
        char *avr[] = {"xargs", "-r", "/bin/echo", "SHOULD_NOT_RUN", NULL};
        char *av127[] = {"xargs", "/nonexistent_xargs_bin_xyz", NULL};

        EXPECT(run_io(xu_cmd_xargs, 5, av0, in0, sizeof(in0) - 1U, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "a b\nc d\n") == 0);
        EXPECT(run_io(xu_cmd_xargs, 4, avr, "", 0, root, out, sizeof(out)) == 0 && out[0] == '\0');
        EXPECT(run_io(xu_cmd_xargs, 2, av127, "x\n", 2, root, out, sizeof(out)) == 127);
    }
    return true;
}

static bool test_diff(const char *root)
{
    char a[512];
    char b[512];
    char da[512];
    char db[512];
    char f1[512];
    char f2[512];
    char f3[512];
    char out[4096];

    (void)snprintf(a, sizeof(a), "%s/da.txt", root);
    (void)snprintf(b, sizeof(b), "%s/db.txt", root);
    EXPECT(write_text(a, "one\ntwo\nthree\nfour\n"));
    EXPECT(write_text(b, "one\nTWO\nthree\nfour\nfive\n"));

    /* Normal diff */
    {
        char *av[] = {"diff", a, b, NULL};

        EXPECT(run_io(xu_cmd_diff, 3, av, NULL, 0, root, out, sizeof(out)) == 1);
        EXPECT(strstr(out, "2c2\n< two\n---\n> TWO\n") != NULL);
        EXPECT(strstr(out, "4a5\n> five\n") != NULL);
    }
    /* Unified diff -u */
    {
        char *av[] = {"diff", "-u", a, b, NULL};

        EXPECT(run_io(xu_cmd_diff, 4, av, NULL, 0, root, out, sizeof(out)) == 1);
        EXPECT(strstr(out, "@@ -1,4 +1,5 @@\n") != NULL && strstr(out, "-two\n+TWO\n") != NULL && strstr(out, "+five\n") != NULL);
    }
    /* Context diff -c & ed diff -e & case-insensitive -i */
    {
        char *avc[] = {"diff", "-c", a, b, NULL};
        char *ave[] = {"diff", "-e", a, b, NULL};
        char *avi[] = {"diff", "-i", "-q", a, b, NULL};

        EXPECT(run_io(xu_cmd_diff, 4, avc, NULL, 0, root, out, sizeof(out)) == 1);
        EXPECT(strstr(out, "***************\n") != NULL && strstr(out, "! two\n") != NULL);
        EXPECT(run_io(xu_cmd_diff, 4, ave, NULL, 0, root, out, sizeof(out)) == 1);
        EXPECT(strstr(out, "4a\nfive\n.\n2c\nTWO\n.\n") != NULL);
        EXPECT(run_io(xu_cmd_diff, 5, avi, NULL, 0, root, out, sizeof(out)) == 1);
        EXPECT(strstr(out, "differ\n") != NULL);
    }
    /* Identical with -b -i */
    EXPECT(write_text(a, "Hello   World  \n"));
    EXPECT(write_text(b, "hello world\n"));
    {
        char *av[] = {"diff", "-bi", a, b, NULL};

        EXPECT(run_io(xu_cmd_diff, 4, av, NULL, 0, root, out, sizeof(out)) == 0 && out[0] == '\0');
    }
    /* Recursive directory diff -r */
    (void)snprintf(da, sizeof(da), "%s/dir_a", root);
    (void)snprintf(db, sizeof(db), "%s/dir_b", root);
    EXPECT(mkdir(da, 0755) == 0 && mkdir(db, 0755) == 0);
    (void)snprintf(f1, sizeof(f1), "%s/same", da);
    (void)snprintf(f2, sizeof(f2), "%s/same", db);
    (void)snprintf(f3, sizeof(f3), "%s/only_a", da);
    EXPECT(write_text(f1, "x\n") && write_text(f2, "x\n") && write_text(f3, "y\n"));
    {
        char *av[] = {"diff", "-r", da, db, NULL};

        EXPECT(run_io(xu_cmd_diff, 4, av, NULL, 0, root, out, sizeof(out)) == 1);
        EXPECT(strstr(out, "Only in ") != NULL && strstr(out, "only_a\n") != NULL);
    }
    /* Randomized Myers SES property test */
    {
        uint64_t seed = UINT64_C(0x444946464d595231);
        uint64_t rng = seed;
        struct xu_buf ba;
        struct xu_buf bb;

        xu_buf_init(&ba);
        xu_buf_init(&bb);
        for (size_t iter = 0; iter < 80; ++iter) {
            size_t na;
            size_t nb;
            bool same;
            int rc;
            char *av[] = {"diff", "-u", a, b, NULL};

            xu_buf_clear(&ba);
            xu_buf_clear(&bb);
            rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
            na = (size_t)((rng >> 32) % 24U);
            rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
            nb = (size_t)((rng >> 32) % 24U);
            for (size_t i = 0; i < na; ++i) {
                char ln[8];

                rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
                (void)snprintf(ln, sizeof(ln), "v%u\n", (unsigned)((rng >> 32) % 5U));
                EXPECT(xu_buf_append_str(&ba, ln));
            }
            for (size_t i = 0; i < nb; ++i) {
                char ln[8];

                rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
                (void)snprintf(ln, sizeof(ln), "v%u\n", (unsigned)((rng >> 32) % 5U));
                EXPECT(xu_buf_append_str(&bb, ln));
            }
            EXPECT(write_file(a, ba.data != NULL ? ba.data : "", ba.len));
            EXPECT(write_file(b, bb.data != NULL ? bb.data : "", bb.len));
            same = (ba.len == bb.len) && (ba.len == 0 || memcmp(ba.data, bb.data, ba.len) == 0);
            rc = run_io(xu_cmd_diff, 4, av, NULL, 0, root, out, sizeof(out));
            if (rc != (same ? 0 : 1)) {
                fprintf(stderr, "DIFF FUZZ FAIL seed=0x%" PRIx64 " iter=%zu rc=%d same=%d\n", seed, iter, rc, same);
                xu_buf_free(&ba);
                xu_buf_free(&bb);
                return false;
            }
        }
        xu_buf_free(&ba);
        xu_buf_free(&bb);
    }
    return true;
}

static bool test_pax(const char *root)
{
    char old_cwd[512];
    char src[512];
    char ext1[512];
    char ext2[512];
    char cpdir[512];
    char tarf[512];
    char cpiof[512];
    char badtar[512];
    char p[512];
    char out[4096];
    char buf[256];

    EXPECT(getcwd(old_cwd, sizeof(old_cwd)) != NULL);
    (void)snprintf(src, sizeof(src), "%s/pax_src", root);
    (void)snprintf(ext1, sizeof(ext1), "%s/pax_ext1", root);
    (void)snprintf(ext2, sizeof(ext2), "%s/pax_ext2", root);
    (void)snprintf(cpdir, sizeof(cpdir), "%s/pax_cp", root);
    (void)snprintf(tarf, sizeof(tarf), "%s/test.tar", root);
    (void)snprintf(cpiof, sizeof(cpiof), "%s/test.cpio", root);
    (void)snprintf(badtar, sizeof(badtar), "%s/bad.tar", root);

    EXPECT(mkdir(src, 0755) == 0 && mkdir(ext1, 0755) == 0 && mkdir(ext2, 0755) == 0 && mkdir(cpdir, 0755) == 0);
    (void)snprintf(p, sizeof(p), "%s/pkg", src);
    EXPECT(mkdir(p, 0755) == 0);
    (void)snprintf(p, sizeof(p), "%s/pkg/hello.txt", src);
    EXPECT(write_text(p, "pax-ustar-payload\n") && chmod(p, 0750) == 0);
    (void)snprintf(p, sizeof(p), "%s/pkg/sym", src);
    EXPECT(symlink("hello.txt", p) == 0);

    /* Write ustar archive from src */
    EXPECT(chdir(src) == 0);
    {
        char *av_w[] = {"pax", "-w", "-f", tarf, "pkg", NULL};
        char *av_l[] = {"pax", "-f", tarf, NULL};

        EXPECT(run_io(xu_cmd_pax, 5, av_w, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(run_io(xu_cmd_pax, 3, av_l, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(strstr(out, "pkg/hello.txt\n") != NULL && strstr(out, "pkg/sym\n") != NULL);
    }
    /* Extract ustar with -s rename and -p p mode preservation */
    EXPECT(chdir(ext1) == 0);
    {
        char *av_r[] = {"pax", "-r", "-p", "p", "-s", "/^pkg/out/", "-f", tarf, NULL};
        struct stat st;
        ssize_t rlen;

        EXPECT(run_io(xu_cmd_pax, 8, av_r, NULL, 0, root, out, sizeof(out)) == 0);
        (void)snprintf(p, sizeof(p), "%s/out/hello.txt", ext1);
        EXPECT(read_text(p, buf, sizeof(buf)) && strcmp(buf, "pax-ustar-payload\n") == 0);
        EXPECT(stat(p, &st) == 0 && (st.st_mode & 0777) == 0750);
        (void)snprintf(p, sizeof(p), "%s/out/sym", ext1);
        rlen = readlink(p, buf, sizeof(buf) - 1U);
        EXPECT(rlen > 0);
        buf[rlen] = '\0';
        EXPECT(strcmp(buf, "hello.txt") == 0);
    }
    /* Write cpio archive, auto-detect list & extract */
    EXPECT(chdir(src) == 0);
    {
        char *av_wc[] = {"pax", "-w", "-x", "cpio", "-f", cpiof, "pkg", NULL};
        char *av_lc[] = {"pax", "-f", cpiof, NULL};

        EXPECT(run_io(xu_cmd_pax, 7, av_wc, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(run_io(xu_cmd_pax, 3, av_lc, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(strstr(out, "pkg/hello.txt\n") != NULL);
    }
    EXPECT(chdir(ext2) == 0);
    {
        char *av_rc[] = {"pax", "-r", "-f", cpiof, NULL};

        EXPECT(run_io(xu_cmd_pax, 4, av_rc, NULL, 0, root, out, sizeof(out)) == 0);
        (void)snprintf(p, sizeof(p), "%s/pkg/hello.txt", ext2);
        EXPECT(read_text(p, buf, sizeof(buf)) && strcmp(buf, "pax-ustar-payload\n") == 0);
    }
    /* Copy mode -rw */
    EXPECT(chdir(src) == 0);
    {
        char *av_rw[] = {"pax", "-r", "-w", "pkg", cpdir, NULL};

        EXPECT(run_io(xu_cmd_pax, 5, av_rw, NULL, 0, root, out, sizeof(out)) == 0);
        (void)snprintf(p, sizeof(p), "%s/pkg/hello.txt", cpdir);
        EXPECT(read_text(p, buf, sizeof(buf)) && strcmp(buf, "pax-ustar-payload\n") == 0);
    }
    /* Path traversal archive must be refused */
    {
        unsigned char hdr[1536];
        uint32_t sum = 0;
        char *av_bad[] = {"pax", "-r", "-f", badtar, NULL};
        struct stat st;

        memset(hdr, 0, sizeof(hdr));
        memcpy(hdr, "../evil_escape.txt", 18);
        memcpy(hdr + 100, "0000644", 7);
        memcpy(hdr + 108, "0000000", 7);
        memcpy(hdr + 116, "0000000", 7);
        memcpy(hdr + 124, "00000000000", 11);
        memcpy(hdr + 136, "00000000000", 11);
        memset(hdr + 148, ' ', 8);
        hdr[156] = '0';
        memcpy(hdr + 257, "ustar", 6);
        hdr[263] = '0';
        hdr[264] = '0';
        for (size_t i = 0; i < 512U; ++i) sum += hdr[i];
        (void)snprintf((char *)(hdr + 148), 7, "%06o", sum);
        hdr[155] = ' ';
        EXPECT(write_file(badtar, (const char *)hdr, sizeof(hdr)));
        EXPECT(chdir(ext2) == 0);
        EXPECT(run_io(xu_cmd_pax, 4, av_bad, NULL, 0, root, out, sizeof(out)) != 0);
        (void)snprintf(p, sizeof(p), "%s/evil_escape.txt", root);
        EXPECT(stat(p, &st) != 0);
    }
    EXPECT(chdir(old_cwd) == 0);
    return true;
}

static bool test_sed_awk_fuzz(const char *root)
{
    static const char *const sed_toks[] = {
        "s/a/b/g", "s/x/y/", "d", "p", "q", "h", "g", "x", "y/ab/ba/",
        "1,2", "$", "/a/", "!", "{", "}", ";", "\n", "n", "N", "P", "D", "="
    };
    static const char *const awk_toks[] = {
        "BEGIN", "END", "{", "}", "print", "if", "(", ")", "$1", "$0", "NR", "NF",
        "+", "-", "*", "/", "==", "~", "/a/", "\"x\"", "1", "2", "a", ";", ","
    };
    uint64_t seed = UINT64_C(0x585546555a5a3031);
    uint64_t rng = seed;
    char script[160];
    char out[512];

    for (size_t iter = 0; iter < 150; ++iter) {
        size_t pos = 0;
        size_t cnt;

        rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        cnt = 1U + (size_t)((rng >> 32) % 8U);
        for (size_t j = 0; j < cnt; ++j) {
            const char *t;
            size_t tl;

            rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
            t = sed_toks[(rng >> 32) % (sizeof(sed_toks) / sizeof(sed_toks[0]))];
            tl = strlen(t);
            if (pos + tl + 2U >= sizeof(script)) break;
            memcpy(script + pos, t, tl);
            pos += tl;
            script[pos++] = ' ';
        }
        script[pos] = '\0';
        {
            char *av[] = {"sed", script, NULL};

            (void)run_io(xu_cmd_sed, 2, av, "ab\nxy\n", 6, root, out, sizeof(out));
        }

        pos = 0;
        rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        cnt = 1U + (size_t)((rng >> 32) % 10U);
        for (size_t j = 0; j < cnt; ++j) {
            const char *t;
            size_t tl;

            rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
            t = awk_toks[(rng >> 32) % (sizeof(awk_toks) / sizeof(awk_toks[0]))];
            tl = strlen(t);
            if (pos + tl + 2U >= sizeof(script)) break;
            memcpy(script + pos, t, tl);
            pos += tl;
            script[pos++] = ' ';
        }
        script[pos] = '\0';
        {
            char *av[] = {"awk", script, NULL};

            (void)run_io(xu_cmd_awk, 2, av, "a 1\nb 2\n", 8, root, out, sizeof(out));
        }
    }
    return true;
}

static void rm_rf_host(const char *path)
{
    char cmd[640];

    (void)snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
    (void)system(cmd);
}

static void make_ustar_hdr(unsigned char hdr[512], const char *name, char type, const char *linkname, size_t size)
{
    uint32_t sum = 0;

    memset(hdr, 0, 512U);
    memcpy(hdr, name, strlen(name));
    memcpy(hdr + 100, "0000644", 7);
    memcpy(hdr + 108, "0000000", 7);
    memcpy(hdr + 116, "0000000", 7);
    (void)snprintf((char *)(hdr + 124), 12, "%011zo", size);
    memcpy(hdr + 136, "00000000000", 11);
    memset(hdr + 148, ' ', 8);
    hdr[156] = (unsigned char)type;
    if (linkname != NULL) {
        memcpy(hdr + 157, linkname, strlen(linkname));
    }
    memcpy(hdr + 257, "ustar", 6);
    hdr[263] = '0';
    hdr[264] = '0';
    for (size_t i = 0; i < 512U; ++i) sum += hdr[i];
    (void)snprintf((char *)(hdr + 148), 7, "%06o", sum);
    hdr[155] = ' ';
}

static bool test_review_regressions(const char *root)
{
    char out[4096];
    char buf[512];
    char old_cwd[512];

    /* Finding 1: AWK rt->vars reallocation UAF during subscript / split / delete evaluation */
    {
        char *av[] = {
            "awk",
            "BEGIN { x=1; a[b[1]=2]=3; n=split(\"p,q\", sp, (nv=\",\")); delete a[c[1]=2]; print n, sp[2], b[1], c[1], (2 in a) }",
            NULL
        };

        EXPECT(run_io(xu_cmd_awk, 2, av, "", 0, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "2 q 2 2 0\n") == 0);
    }
    /* Finding 3: AWK two simultaneous output pipes must not deadlock */
    {
        char f1[512];
        char f2[512];
        char prog[1200];

        (void)snprintf(f1, sizeof(f1), "%s/awk_p1", root);
        (void)snprintf(f2, sizeof(f2), "%s/awk_p2", root);
        (void)snprintf(prog, sizeof(prog), "BEGIN { print \"one\" | \"cat > '%s'\"; print \"two\" | \"cat > '%s'\" }", f1, f2);
        {
            char *av[] = {"awk", prog, NULL};

            EXPECT(run_io(xu_cmd_awk, 2, av, "", 0, root, out, sizeof(out)) == 0);
        }
        EXPECT(read_text(f1, buf, sizeof(buf)) && strcmp(buf, "one\n") == 0);
        EXPECT(read_text(f2, buf, sizeof(buf)) && strcmp(buf, "two\n") == 0);
    }
    /* Finding 4, 5, 6, 7, 8, 9, 10: AWK syntax/semantics regressions */
    {
        char *av_pp[] = {"awk", "BEGIN { printf(\"%05d %+05d\\n\", -3, 3); print(1, 2); print (1 + 2) * 3; print 9223372036850 }", NULL};
        char *av_ns[] = {"awk", "-v", "flag=0", "BEGIN { if (flag) print \"BUG\" } $1 { print \"BUG2\" }", NULL};
        char *av_finc[] = {"awk", "{ $1++; print $0, length }", NULL};
        char *av_se[] = {"awk", "BEGIN { i=0; a[1]=10; a[++i]++; print i, a[1], (\"abc\" ~ /b/ == 1) }", NULL};
        char *av_end[] = {"awk", "END { print NR }", NULL};
        char *av_arr[] = {
            "awk",
            "function fill(a) { a[1]=42; a[\"k\"]=7 } "
            "function copy(dst, src) { dst[1]=src[1] } "
            "function swap_fill(a, b) { a[1]=10; b[1]=20 } "
            "function sum_arr(a, n) { if (n<=0) return 0; return a[n] + sum_arr(a, n-1) } "
            "BEGIN {"
            "  fill(arr);"
            "  dst[1]=99; copy(out, dst);"
            "  a[1]=1; b[1]=2; swap_fill(b, a);"
            "  v[1]=3; v[2]=4; v[3]=5;"
            "  print arr[1], arr[\"k\"], out[1], dst[1], a[1], b[1], sum_arr(v, 3), (9223372036854.999999 > 0);"
            "}",
            NULL
        };
        char *av_semi[] = {"awk", "BEGIN { if (0) ; print \"ok\" }", NULL};
        char *av_fnr[] = {"awk", "{ getline; print NR, FNR }", NULL};

        EXPECT(run_io(xu_cmd_awk, 2, av_pp, "", 0, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "-0003 +0003\n1 2\n9\n9223372036850\n") == 0);
        EXPECT(run_io(xu_cmd_awk, 4, av_ns, "0\n", 2, root, out, sizeof(out)) == 0 && out[0] == '\0');
        EXPECT(run_io(xu_cmd_awk, 2, av_finc, "10 20\n", 6, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "11 20 5\n") == 0);
        EXPECT(run_io(xu_cmd_awk, 2, av_se, "", 0, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "1 11 1\n") == 0);
        EXPECT(run_io(xu_cmd_awk, 2, av_end, "a\nb\n", 4, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "2\n") == 0);
        EXPECT(run_io(xu_cmd_awk, 2, av_arr, "", 0, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "42 7 99 99 20 10 12 1\n") == 0);
        EXPECT(run_io(xu_cmd_awk, 2, av_semi, "", 0, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "ok\n") == 0);
        EXPECT(run_io(xu_cmd_awk, 2, av_fnr, "1\n2\n3\n", 6, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "2 2\n3 3\n") == 0);
    }
    /* Finding 11: SED \n in regex, y/\\/, 2,5c at EOF, s///2g, s&a&\&&, N at EOF queue order */
    {
        char *av1[] = {"sed", "N; s/\\n/ /", NULL};
        char *av2[] = {"sed", "y/\\\\/X/", NULL};
        char *av3[] = {"sed", "2,5c\\\nEND", NULL};
        char *av4[] = {"sed", "s/a/X/2g", NULL};
        char *av5[] = {"sed", "s&a&\\&&", NULL};
        char *av6[] = {"sed", "a\\\nAFTER\nN", NULL};

        EXPECT(run_io(xu_cmd_sed, 2, av1, "a\nb\n", 4, root, out, sizeof(out)) == 0 && strcmp(out, "a b\n") == 0);
        EXPECT(run_io(xu_cmd_sed, 2, av2, "a\\b\n", 4, root, out, sizeof(out)) == 0 && strcmp(out, "aXb\n") == 0);
        EXPECT(run_io(xu_cmd_sed, 2, av3, "1\n2\n", 4, root, out, sizeof(out)) == 0 && strcmp(out, "1\nEND\n") == 0);
        EXPECT(run_io(xu_cmd_sed, 2, av4, "a a a\n", 6, root, out, sizeof(out)) == 0 && strcmp(out, "a X X\n") == 0);
        EXPECT(run_io(xu_cmd_sed, 2, av5, "a\n", 2, root, out, sizeof(out)) == 0 && strcmp(out, "&\n") == 0);
        EXPECT(run_io(xu_cmd_sed, 2, av6, "ONLY\n", 5, root, out, sizeof(out)) == 0 && strcmp(out, "ONLY\nAFTER\n") == 0);
    }
    /* Finding 2 & 12: PAX symlink-ancestor escape blocked, pattern before -s, truncated cpio error */
    EXPECT(getcwd(old_cwd, sizeof(old_cwd)) != NULL);
    {
        char pdir[512];
        char outside[512];
        char symtar[512];
        char trunc_cpio[512];
        char pwned[512];
        unsigned char tar_bytes[512 * 5];
        struct stat st;

        (void)snprintf(pdir, sizeof(pdir), "%s/pax_sec", root);
        (void)snprintf(outside, sizeof(outside), "%s/pax_out", root);
        (void)snprintf(symtar, sizeof(symtar), "%s/sym_escape.tar", root);
        (void)snprintf(trunc_cpio, sizeof(trunc_cpio), "%s/trunc.cpio", root);
        (void)snprintf(pwned, sizeof(pwned), "%s/pwned", outside);
        EXPECT(mkdir(pdir, 0755) == 0 && mkdir(outside, 0755) == 0);

        memset(tar_bytes, 0, sizeof(tar_bytes));
        make_ustar_hdr(tar_bytes, "sub", '2', outside, 0);
        make_ustar_hdr(tar_bytes + 512, "sub/pwned", '0', NULL, 4);
        memcpy(tar_bytes + 1024, "evil", 4);
        EXPECT(write_file(symtar, (const char *)tar_bytes, sizeof(tar_bytes)));
        EXPECT(chdir(pdir) == 0);
        {
            char *av[] = {"pax", "-r", "-f", symtar, NULL};

            EXPECT(run_io(xu_cmd_pax, 4, av, NULL, 0, root, out, sizeof(out)) != 0);
            EXPECT(stat(pwned, &st) != 0);
        }
        /* Pre-existing symlink ancestor must also be refused */
        {
            char pre_sym[512];
            unsigned char tar2[512 * 4];
            char symtar2[512];

            (void)snprintf(pre_sym, sizeof(pre_sym), "%s/presym", pdir);
            (void)snprintf(symtar2, sizeof(symtar2), "%s/presym.tar", root);
            EXPECT(symlink(outside, pre_sym) == 0);
            memset(tar2, 0, sizeof(tar2));
            make_ustar_hdr(tar2, "presym/pwned", '0', NULL, 4);
            memcpy(tar2 + 512, "evil", 4);
            EXPECT(write_file(symtar2, (const char *)tar2, sizeof(tar2)));
            {
                char *av[] = {"pax", "-r", "-f", symtar2, NULL};

                EXPECT(run_io(xu_cmd_pax, 4, av, NULL, 0, root, out, sizeof(out)) != 0);
                EXPECT(stat(pwned, &st) != 0);
            }
        }
        /* Pattern matches pre-substitution name */
        {
            char tarf[512];
            char *av_pat[] = {"pax", "-r", "-s", "/^pkg/patout/", "-f", tarf, "pkg", NULL};
            char chk[512];

            (void)snprintf(tarf, sizeof(tarf), "%s/test.tar", root);
            EXPECT(run_io(xu_cmd_pax, 7, av_pat, NULL, 0, root, out, sizeof(out)) == 0);
            (void)snprintf(chk, sizeof(chk), "%s/patout/hello.txt", pdir);
            EXPECT(read_text(chk, buf, sizeof(buf)) && strcmp(buf, "pax-ustar-payload\n") == 0);
        }
        /* Truncated cpio without TRAILER!!! must return non-zero */
        {
            const char *short_cpio = "0707070000000000011006440000000000000000010000000000000000000000200000000000a";
            char *av_tc[] = {"pax", "-f", trunc_cpio, NULL};

            EXPECT(write_file(trunc_cpio, short_cpio, strlen(short_cpio) + 1U));
            EXPECT(run_io(xu_cmd_pax, 3, av_tc, NULL, 0, root, out, sizeof(out)) != 0);
        }
        EXPECT(chdir(old_cwd) == 0);
    }
    /* Finding 13: xargs -0 -I {} and -L trailing blank continuation */
    {
        char *av_0i[] = {"xargs", "-0", "-I", "{}", "/bin/echo", "[{}]", NULL};
        const char in0[] = "a b\0c d\0";
        char *av_l1[] = {"xargs", "-L", "1", "/bin/echo", "L:", NULL};
        const char *in_l = "one \ntwo\nthree\n";

        EXPECT(run_io(xu_cmd_xargs, 6, av_0i, in0, sizeof(in0) - 1U, root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "[a b]\n[c d]\n") == 0);
        EXPECT(run_io(xu_cmd_xargs, 5, av_l1, in_l, strlen(in_l), root, out, sizeof(out)) == 0);
        EXPECT(strcmp(out, "L: one two\nL: three\n") == 0);
    }
    /* Finding 14: diff detects missing trailing newline and -C 0 emits valid range */
    {
        char fa[512];
        char fb[512];
        char *av_nl[] = {"diff", fa, fb, NULL};
        char *av_c0[] = {"diff", "-C", "0", fa, fb, NULL};

        (void)snprintf(fa, sizeof(fa), "%s/nl_a", root);
        (void)snprintf(fb, sizeof(fb), "%s/nl_b", root);
        EXPECT(write_file(fa, "foo\n", 4) && write_file(fb, "foo", 3));
        EXPECT(run_io(xu_cmd_diff, 3, av_nl, NULL, 0, root, out, sizeof(out)) == 1);
        EXPECT(strstr(out, "No newline at end of file") != NULL);

        EXPECT(write_text(fa, "a\nb\n") && write_text(fb, "a\nx\nb\n"));
        EXPECT(run_io(xu_cmd_diff, 5, av_c0, NULL, 0, root, out, sizeof(out)) == 1);
        EXPECT(strstr(out, "*** 1 ****\n") != NULL && strstr(out, "--- 2 ----\n") != NULL);
    }
    /* Finding 15: find -name with trailing slash */
    {
        char fdir_slash[512];
        char *av_fn[] = {"find", fdir_slash, "-maxdepth", "0", "-name", "ftree", NULL};

        (void)snprintf(fdir_slash, sizeof(fdir_slash), "%s/ftree/", root);
        EXPECT(run_io(xu_cmd_find, 6, av_fn, NULL, 0, root, out, sizeof(out)) == 0);
        EXPECT(strstr(out, "ftree/") != NULL);
    }
    return true;
}

int main(void)
{
    const char *tmp_base = getenv("TMPDIR");
    char tmpl[256];
    char *root;
    bool ok;

    setvbuf(stdin, NULL, _IONBF, 0);
    if (tmp_base == NULL || tmp_base[0] == '\0') {
        tmp_base = "/tmp";
    }
    (void)snprintf(tmpl, sizeof(tmpl), "%s/micros_xu_XXXXXX", tmp_base);
    root = mkdtemp(tmpl);
    if (root == NULL) {
        perror("mkdtemp");
        return 1;
    }
    ok = test_sed(root)
        && test_awk(root)
        && test_find_and_xargs(root)
        && test_diff(root)
        && test_pax(root)
        && test_review_regressions(root)
        && test_sed_awk_fuzz(root);
    rm_rf_host(root);
    if (!ok) {
        return 1;
    }
    puts("POSIX extended utilities tests passed");
    return 0;
}
