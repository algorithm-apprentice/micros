#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

#include "lib/posix/posix_sysdb_core.h"

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

static bool test_fnmatch(void)
{
    EXPECT_TRUE(micros_posix_fnmatch("*.c", "hello.c", 0) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("*.c", "hello.h", 0) == MICROS_POSIX_FNM_NOMATCH);
    EXPECT_TRUE(micros_posix_fnmatch("a?c", "abc", 0) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("a?c", "a/c", MICROS_POSIX_FNM_PATHNAME) == MICROS_POSIX_FNM_NOMATCH);
    EXPECT_TRUE(micros_posix_fnmatch("a*c", "a/b/c", 0) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("a*c", "a/b/c", MICROS_POSIX_FNM_PATHNAME) == MICROS_POSIX_FNM_NOMATCH);
    EXPECT_TRUE(micros_posix_fnmatch("a*b/c", "abxb/c", MICROS_POSIX_FNM_PATHNAME) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("a*b/c", "ab/d/c", MICROS_POSIX_FNM_PATHNAME) == MICROS_POSIX_FNM_NOMATCH);
    EXPECT_TRUE(micros_posix_fnmatch("*foo", ".foo", MICROS_POSIX_FNM_PERIOD) == MICROS_POSIX_FNM_NOMATCH);
    EXPECT_TRUE(micros_posix_fnmatch(".*foo", ".foo", MICROS_POSIX_FNM_PERIOD) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("*/*", "a/.b", MICROS_POSIX_FNM_PATHNAME | MICROS_POSIX_FNM_PERIOD) == MICROS_POSIX_FNM_NOMATCH);
    EXPECT_TRUE(micros_posix_fnmatch("*/.*", "a/.b", MICROS_POSIX_FNM_PATHNAME | MICROS_POSIX_FNM_PERIOD) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("a\\*b", "a*b", 0) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("a\\*b", "axb", 0) == MICROS_POSIX_FNM_NOMATCH);
    EXPECT_TRUE(micros_posix_fnmatch("a\\*b", "a\\xxb", MICROS_POSIX_FNM_NOESCAPE) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("[[:alpha:]][[:digit:]][!0-9]", "x7z", 0) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("[[:alpha:]][[:digit:]][!0-9]", "x79", 0) == MICROS_POSIX_FNM_NOMATCH);
    EXPECT_TRUE(micros_posix_fnmatch("[[:xdigit:]]", "F", 0) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("[]a]", "]", 0) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("[a-", "[a-", 0) == 0);
    EXPECT_TRUE(micros_posix_fnmatch("a*b*c*d", "aaaaaaaaaaaaaaaaaaaaaaaaaaaa", 0) == MICROS_POSIX_FNM_NOMATCH);
    return true;
}

static bool write_file(const char *path, const char *data)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t n = strlen(data);
    ssize_t w;

    if (fd < 0) return false;
    w = write(fd, data, n);
    (void)close(fd);
    return w == (ssize_t)n;
}

static int g_errfunc_calls;

static int test_glob_errfunc(const char *epath, int eerrno)
{
    (void)epath;
    (void)eerrno;
    ++g_errfunc_calls;
    return 1;
}

static bool test_glob(void)
{
    const char *tmp_base = getenv("TMPDIR");
    char dir_tmpl[256];
    char *root;
    char pat[384];
    char p[384];
    struct micros_posix_glob g = {0};
    bool ok = false;

    if (tmp_base == NULL || tmp_base[0] == '\0') tmp_base = "/tmp";
    (void)snprintf(dir_tmpl, sizeof(dir_tmpl), "%s/gl_test_XXXXXX", tmp_base);
    root = mkdtemp(dir_tmpl);
    if (root == NULL) return false;

    (void)snprintf(p, sizeof(p), "%s/b_dir", root);
    if (mkdir(p, 0755) != 0) goto cleanup;
    (void)snprintf(p, sizeof(p), "%s/a_dir", root);
    if (mkdir(p, 0755) != 0) goto cleanup;
    (void)snprintf(p, sizeof(p), "%s/a_dir/1.txt", root);
    if (!write_file(p, "1\n")) goto cleanup;
    (void)snprintf(p, sizeof(p), "%s/b_dir/2.txt", root);
    if (!write_file(p, "2\n")) goto cleanup;
    (void)snprintf(p, sizeof(p), "%s/z.txt", root);
    if (!write_file(p, "z\n")) goto cleanup;
    (void)snprintf(p, sizeof(p), "%s/.hidden", root);
    if (!write_file(p, "h\n")) goto cleanup;

    /* Sorted + GLOB_MARK + hidden dot skipped by '*' */
    (void)snprintf(pat, sizeof(pat), "%s/*", root);
    if (micros_posix_glob(pat, MICROS_POSIX_GLOB_MARK, NULL, &g) != 0) goto cleanup;
    if (g.gl_pathc != 3) goto cleanup;
    if (
        strstr(g.gl_pathv[0], "/a_dir/") == NULL
        || strstr(g.gl_pathv[1], "/b_dir/") == NULL
        || strstr(g.gl_pathv[2], "/z.txt") == NULL
    ) {
        goto cleanup;
    }
    micros_posix_globfree(&g);

    /* Multi-segment wildcard */
    (void)snprintf(pat, sizeof(pat), "%s/*_dir/?.txt", root);
    if (micros_posix_glob(pat, 0, NULL, &g) != 0 || g.gl_pathc != 2) goto cleanup;
    if (strstr(g.gl_pathv[0], "a_dir/1.txt") == NULL || strstr(g.gl_pathv[1], "b_dir/2.txt") == NULL) {
        goto cleanup;
    }
    micros_posix_globfree(&g);

    /* GLOB_DOOFFS + GLOB_APPEND */
    g.gl_offs = 2;
    (void)snprintf(pat, sizeof(pat), "%s/z.*", root);
    if (micros_posix_glob(pat, MICROS_POSIX_GLOB_DOOFFS, NULL, &g) != 0) goto cleanup;
    (void)snprintf(pat, sizeof(pat), "%s/.*", root);
    if (micros_posix_glob(pat, MICROS_POSIX_GLOB_DOOFFS | MICROS_POSIX_GLOB_APPEND, NULL, &g) != 0) goto cleanup;
    if (g.gl_pathv[0] != NULL || g.gl_pathv[1] != NULL || g.gl_pathc < 2) goto cleanup;
    micros_posix_globfree(&g);

    /* GLOB_NOMATCH vs GLOB_NOCHECK */
    (void)snprintf(pat, sizeof(pat), "%s/no_such_*.xyz", root);
    if (micros_posix_glob(pat, 0, NULL, &g) != MICROS_POSIX_GLOB_NOMATCH) goto cleanup;
    if (micros_posix_glob(pat, MICROS_POSIX_GLOB_NOCHECK, NULL, &g) != 0 || g.gl_pathc != 1) goto cleanup;
    if (strcmp(g.gl_pathv[0], pat) != 0) goto cleanup;
    micros_posix_globfree(&g);

    /* Finding 2: NULL pglob with GLOB_DOOFFS must not dereference NULL */
    if (micros_posix_glob("*", MICROS_POSIX_GLOB_DOOFFS, NULL, NULL) != MICROS_POSIX_GLOB_NOMATCH) goto cleanup;

    /* Finding 3: GLOB_DOOFFS with SIZE_MAX must fail cleanly with GLOB_NOSPACE */
    g.gl_offs = SIZE_MAX;
    (void)snprintf(pat, sizeof(pat), "%s/z.*", root);
    if (micros_posix_glob(pat, MICROS_POSIX_GLOB_DOOFFS, NULL, &g) != MICROS_POSIX_GLOB_NOSPACE) goto cleanup;
    g.gl_offs = 0;

    /* Trailing slash must only match directories, not regular files */
    (void)snprintf(pat, sizeof(pat), "%s/*/", root);
    if (micros_posix_glob(pat, 0, NULL, &g) != 0 || g.gl_pathc != 2) goto cleanup;
    micros_posix_globfree(&g);

    /* GLOB_NOSORT & GLOB_NOESCAPE */
    (void)snprintf(pat, sizeof(pat), "%s/*", root);
    if (micros_posix_glob(pat, MICROS_POSIX_GLOB_NOSORT, NULL, &g) != 0 || g.gl_pathc != 3) goto cleanup;
    micros_posix_globfree(&g);
    (void)snprintf(pat, sizeof(pat), "%s/\\z.txt", root);
    if (micros_posix_glob(pat, 0, NULL, &g) != 0 || g.gl_pathc != 1) goto cleanup;
    micros_posix_globfree(&g);
    if (micros_posix_glob(pat, MICROS_POSIX_GLOB_NOESCAPE, NULL, &g) != MICROS_POSIX_GLOB_NOMATCH) goto cleanup;

    /* GLOB_ERR and errfunc returning non-zero -> GLOB_ABORTED on unreadable directory */
    (void)snprintf(p, sizeof(p), "%s/noaccess", root);
    if (mkdir(p, 0000) == 0) {
        g_errfunc_calls = 0;
        (void)snprintf(pat, sizeof(pat), "%s/noaccess/*", root);
        if (geteuid() != 0) {
            if (
                micros_posix_glob(pat, 0, test_glob_errfunc, &g) != MICROS_POSIX_GLOB_ABORTED
                || g_errfunc_calls != 1
            ) {
                (void)chmod(p, 0755);
                (void)rmdir(p);
                goto cleanup;
            }
            if (micros_posix_glob(pat, MICROS_POSIX_GLOB_ERR, NULL, &g) != MICROS_POSIX_GLOB_ABORTED) {
                (void)chmod(p, 0755);
                (void)rmdir(p);
                goto cleanup;
            }
        }
        (void)chmod(p, 0755);
        (void)rmdir(p);
    }

    ok = true;
cleanup:
    micros_posix_globfree(&g);
    (void)snprintf(p, sizeof(p), "%s/a_dir/1.txt", root); (void)unlink(p);
    (void)snprintf(p, sizeof(p), "%s/b_dir/2.txt", root); (void)unlink(p);
    (void)snprintf(p, sizeof(p), "%s/z.txt", root); (void)unlink(p);
    (void)snprintf(p, sizeof(p), "%s/.hidden", root); (void)unlink(p);
    (void)snprintf(p, sizeof(p), "%s/a_dir", root); (void)rmdir(p);
    (void)snprintf(p, sizeof(p), "%s/b_dir", root); (void)rmdir(p);
    (void)rmdir(root);
    return ok;
}

static bool test_regex_bre_and_ere(void)
{
    struct micros_posix_regex re;
    struct micros_posix_regmatch pm[6];
    char errbuf[64];

    /* ERE leftmost-longest & captures */
    EXPECT_TRUE(micros_posix_regcomp(&re, "a|ab", MICROS_POSIX_REG_EXTENDED) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "ab", 2, pm, 0) == 0);
    EXPECT_TRUE(pm[0].rm_so == 0 && pm[0].rm_eo == 2);
    micros_posix_regfree(&re);

    EXPECT_TRUE(micros_posix_regcomp(&re, "(a|ab)(b|c)", MICROS_POSIX_REG_EXTENDED) == 0);
    EXPECT_TRUE(re.re_nsub == 2);
    EXPECT_TRUE(micros_posix_regexec(&re, "xxabcyy", 4, pm, 0) == 0);
    EXPECT_TRUE(pm[0].rm_so == 2 && pm[0].rm_eo == 5);
    EXPECT_TRUE(pm[1].rm_so == 2 && pm[1].rm_eo == 4);
    EXPECT_TRUE(pm[2].rm_so == 4 && pm[2].rm_eo == 5);
    EXPECT_TRUE(pm[3].rm_so == -1 && pm[3].rm_eo == -1);
    micros_posix_regfree(&re);

    /* ERE quantifiers +, ?, {m,n} and POSIX classes */
    EXPECT_TRUE(micros_posix_regcomp(&re, "^([[:alpha:]]+)=([[:digit:]]{2,4})$", MICROS_POSIX_REG_EXTENDED) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "port=8080", 3, pm, 0) == 0);
    EXPECT_TRUE(pm[1].rm_so == 0 && pm[1].rm_eo == 4);
    EXPECT_TRUE(pm[2].rm_so == 5 && pm[2].rm_eo == 9);
    EXPECT_TRUE(micros_posix_regexec(&re, "port=1", 3, pm, 0) == MICROS_POSIX_REG_NOMATCH);
    EXPECT_TRUE(micros_posix_regexec(&re, "port=12345", 3, pm, 0) == MICROS_POSIX_REG_NOMATCH);
    micros_posix_regfree(&re);

    /* ERE 3-way alternation + group repetition */
    EXPECT_TRUE(micros_posix_regcomp(&re, "^(ab|cd|ef){2,3}$", MICROS_POSIX_REG_EXTENDED) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "cdef", 2, pm, 0) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "abcdef", 2, pm, 0) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "ab", 2, pm, 0) == MICROS_POSIX_REG_NOMATCH);
    micros_posix_regfree(&re);

    /* BRE groups \(...\) and \{m,n\} and literal + ? | ( ) */
    EXPECT_TRUE(micros_posix_regcomp(&re, "^\\([a-z]\\{2,3\\}\\)+\\([0-9]*\\)$", 0) == 0);
    EXPECT_TRUE(re.re_nsub == 2);
    EXPECT_TRUE(micros_posix_regexec(&re, "ab+42", 3, pm, 0) == 0);
    EXPECT_TRUE(pm[1].rm_so == 0 && pm[1].rm_eo == 2);
    EXPECT_TRUE(pm[2].rm_so == 3 && pm[2].rm_eo == 5);
    micros_posix_regfree(&re);

    /* BRE leading * is literal */
    EXPECT_TRUE(micros_posix_regcomp(&re, "^*foo", 0) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "*foo", 1, pm, 0) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "foo", 1, pm, 0) == MICROS_POSIX_REG_NOMATCH);
    micros_posix_regfree(&re);

    /* REG_ICASE + REG_NEWLINE + REG_NOTBOL/REG_NOTEOL + REG_NOSUB */
    EXPECT_TRUE(micros_posix_regcomp(&re, "^hello$", MICROS_POSIX_REG_EXTENDED | MICROS_POSIX_REG_ICASE | MICROS_POSIX_REG_NEWLINE) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "abc\nHeLLo\ndef", 1, pm, 0) == 0);
    EXPECT_TRUE(pm[0].rm_so == 4 && pm[0].rm_eo == 9);
    EXPECT_TRUE(micros_posix_regexec(&re, "hello", 1, pm, MICROS_POSIX_REG_NOTBOL) == MICROS_POSIX_REG_NOMATCH);
    EXPECT_TRUE(micros_posix_regexec(&re, "hello", 1, pm, MICROS_POSIX_REG_NOTEOL) == MICROS_POSIX_REG_NOMATCH);
    micros_posix_regfree(&re);

    EXPECT_TRUE(micros_posix_regcomp(&re, "a.b", MICROS_POSIX_REG_NEWLINE) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "a\nb", 0, NULL, 0) == MICROS_POSIX_REG_NOMATCH);
    micros_posix_regfree(&re);

    EXPECT_TRUE(micros_posix_regcomp(&re, "([^a])", MICROS_POSIX_REG_EXTENDED | MICROS_POSIX_REG_NEWLINE) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "\n", 1, pm, 0) == MICROS_POSIX_REG_NOMATCH);
    micros_posix_regfree(&re);

    pm[0].rm_so = 77;
    pm[0].rm_eo = 88;
    EXPECT_TRUE(micros_posix_regcomp(&re, "(abc)", MICROS_POSIX_REG_EXTENDED | MICROS_POSIX_REG_NOSUB) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "xxabcyy", 1, pm, 0) == 0);
    EXPECT_TRUE(pm[0].rm_so == 77 && pm[0].rm_eo == 88);
    micros_posix_regfree(&re);

    /* Zero-width star & catastrophic backtracking immunity */
    EXPECT_TRUE(micros_posix_regcomp(&re, "(a*)*b", MICROS_POSIX_REG_EXTENDED) == 0);
    EXPECT_TRUE(micros_posix_regexec(&re, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaac", 1, pm, 0) == MICROS_POSIX_REG_NOMATCH);
    micros_posix_regfree(&re);

    /* Error diagnostics */
    EXPECT_TRUE(micros_posix_regcomp(&re, "[unclosed", 0) == MICROS_POSIX_REG_EBRACK);
    EXPECT_TRUE(micros_posix_regcomp(&re, "(unclosed", MICROS_POSIX_REG_EXTENDED) == MICROS_POSIX_REG_EPAREN);
    EXPECT_TRUE(micros_posix_regcomp(&re, "bad\\", 0) == MICROS_POSIX_REG_EESCAPE);
    EXPECT_TRUE(micros_posix_regcomp(&re, "[[:bogus:]]", 0) == MICROS_POSIX_REG_ECTYPE);
    EXPECT_TRUE(micros_posix_regcomp(&re, "[z-a]", 0) == MICROS_POSIX_REG_ERANGE);
    EXPECT_TRUE(micros_posix_regcomp(&re, "a{5,2}", MICROS_POSIX_REG_EXTENDED) == MICROS_POSIX_REG_BADBR);
    EXPECT_TRUE(micros_posix_regcomp(&re, "+abc", MICROS_POSIX_REG_EXTENDED) == MICROS_POSIX_REG_BADRPT);
    /* Finding 7: BRE post-quantifier * must fail with REG_BADRPT */
    EXPECT_TRUE(micros_posix_regcomp(&re, "a**", 0) == MICROS_POSIX_REG_BADRPT);
    EXPECT_TRUE(micros_posix_regcomp(&re, "a\\{1\\}*", 0) == MICROS_POSIX_REG_BADRPT);
    /* Finding 4: >= PRG_MAX_GROUPS (16 subexpressions) must fail explicitly with REG_ESPACE */
    EXPECT_TRUE(
        micros_posix_regcomp(&re, "()()()()()()()()()()()()()()()()", MICROS_POSIX_REG_EXTENDED)
        == MICROS_POSIX_REG_ESPACE
    );
    /* Finding 1: 15 nested groups must compile and match cleanly with O(1) C stack */
    EXPECT_TRUE(
        micros_posix_regcomp(&re, "(((((((((((((((a)))))))))))))))", MICROS_POSIX_REG_EXTENDED) == 0
    );
    EXPECT_TRUE(re.re_nsub == 15);
    EXPECT_TRUE(micros_posix_regexec(&re, "a", 2, pm, 0) == 0 && pm[0].rm_so == 0 && pm[0].rm_eo == 1);
    micros_posix_regfree(&re);
    EXPECT_TRUE(micros_posix_regcomp(&re, "\\1", 0) == MICROS_POSIX_REG_ESUBREG);
    EXPECT_TRUE(micros_posix_regerror(MICROS_POSIX_REG_NOMATCH, NULL, errbuf, sizeof(errbuf)) == 9);
    EXPECT_TRUE(strcmp(errbuf, "No match") == 0);
    EXPECT_TRUE(micros_posix_regerror(MICROS_POSIX_REG_NOMATCH, NULL, errbuf, 4) == 9);
    EXPECT_TRUE(strcmp(errbuf, "No ") == 0);
    /* Double regfree is safe */
    micros_posix_regfree(&re);
    micros_posix_regfree(&re);
    return true;
}

static bool test_pwdgrp_parsers(void)
{
    char buf[256];
    struct micros_posix_passwd_fields pw;
    struct micros_posix_group_fields gr;

    EXPECT_TRUE(
        micros_posix_parse_passwd_line("alice:x:1000:100:Alice User:/home/alice:/bin/sh\r\n", buf, sizeof(buf), &pw) == 0
    );
    EXPECT_TRUE(strcmp(pw.pw_name, "alice") == 0);
    EXPECT_TRUE(strcmp(pw.pw_passwd, "x") == 0);
    EXPECT_TRUE(pw.pw_uid == 1000 && pw.pw_gid == 100);
    EXPECT_TRUE(strcmp(pw.pw_gecos, "Alice User") == 0);
    EXPECT_TRUE(strcmp(pw.pw_dir, "/home/alice") == 0);
    EXPECT_TRUE(strcmp(pw.pw_shell, "/bin/sh") == 0);
    /* ERANGE on too-small buffer */
    EXPECT_TRUE(micros_posix_parse_passwd_line("alice:x:1000:100:Alice:/home/alice:/bin/sh", buf, 10, &pw) == ERANGE);
    /* Malformed lines rejected */
    EXPECT_TRUE(micros_posix_parse_passwd_line("# comment", buf, sizeof(buf), &pw) == EINVAL);
    EXPECT_TRUE(micros_posix_parse_passwd_line("missing:fields:0:0", buf, sizeof(buf), &pw) == EINVAL);
    EXPECT_TRUE(micros_posix_parse_passwd_line("baduid:x:-1:0:g:/:/bin/sh", buf, sizeof(buf), &pw) == EINVAL);
    EXPECT_TRUE(micros_posix_parse_passwd_line(":x:0:0:g:/:/bin/sh", buf, sizeof(buf), &pw) == EINVAL);

    /* Group parser on deliberately unaligned buffer (buf + 1) */
    EXPECT_TRUE(
        micros_posix_parse_group_line("wheel:x:10:root,alice,,bob\n", buf + 1, sizeof(buf) - 1, &gr) == 0
    );
    EXPECT_TRUE(strcmp(gr.gr_name, "wheel") == 0);
    EXPECT_TRUE(strcmp(gr.gr_passwd, "x") == 0);
    EXPECT_TRUE(gr.gr_gid == 10);
    EXPECT_TRUE(gr.gr_mem[0] != NULL && strcmp(gr.gr_mem[0], "root") == 0);
    EXPECT_TRUE(gr.gr_mem[1] != NULL && strcmp(gr.gr_mem[1], "alice") == 0);
    EXPECT_TRUE(gr.gr_mem[2] != NULL && strcmp(gr.gr_mem[2], "bob") == 0);
    EXPECT_TRUE(gr.gr_mem[3] == NULL);

    /* Empty member list */
    EXPECT_TRUE(micros_posix_parse_group_line("nogroup:x:65534:", buf, sizeof(buf), &gr) == 0);
    EXPECT_TRUE(gr.gr_gid == 65534 && gr.gr_mem[0] == NULL);
    EXPECT_TRUE(micros_posix_parse_group_line("wheel:x:10:root,alice", buf, 8, &gr) == ERANGE);
    EXPECT_TRUE(micros_posix_parse_group_line("bad:x:notnum:root", buf, sizeof(buf), &gr) == EINVAL);

    /* Finding 5 & 6: file-backed lookup with 55-member group (>512B expanded), overlong line, and errno==0 fallback */
    {
        const char *tmp_base = getenv("TMPDIR");
        char tmpl[256];
        char *dir;
        char gr_path[320];
        char pw_path[320];
        char big_line[1024];
        char big_buf[2048];
        bool found = false;
        size_t pos;
        FILE *fp;

        if (tmp_base == NULL || tmp_base[0] == '\0') tmp_base = "/tmp";
        (void)snprintf(tmpl, sizeof(tmpl), "%s/pg_test_XXXXXX", tmp_base);
        dir = mkdtemp(tmpl);
        EXPECT_TRUE(dir != NULL);

        /* Missing file fallback must preserve errno == 0 */
        (void)snprintf(pw_path, sizeof(pw_path), "%s/missing_passwd", dir);
        errno = 0;
        EXPECT_TRUE(
            micros_posix_lookup_passwd_file(pw_path, true, "nobody", 0, big_buf, sizeof(big_buf), &pw, &found) == 0
            && !found
            && errno == 0
        );
        errno = 0;
        EXPECT_TRUE(
            micros_posix_lookup_passwd_file(pw_path, true, "root", 0, big_buf, sizeof(big_buf), &pw, &found) == 0
            && found && pw.pw_uid == 0 && errno == 0
        );

        /* 55-member group (>512 bytes expanded in gr_mem pointers + strings) + overlong line (>2048B) */
        (void)snprintf(gr_path, sizeof(gr_path), "%s/group", dir);
        pos = (size_t)snprintf(big_line, sizeof(big_line), "biggrp:x:42:");
        for (int i = 0; i < 55; ++i) {
            pos += (size_t)snprintf(big_line + pos, sizeof(big_line) - pos, "%su%d", i > 0 ? "," : "", i);
        }
        fp = fopen(gr_path, "w");
        EXPECT_TRUE(fp != NULL);
        /* First write an overlong >2048-byte line for 'overlong' which must be skipped, not truncated */
        (void)fputs("overlong:x:99:", fp);
        for (int i = 0; i < 400; ++i) {
            (void)fputs("abcdef,", fp);
        }
        (void)fputs("z\n", fp);
        (void)fprintf(fp, "%s\n", big_line);
        (void)fclose(fp);

        EXPECT_TRUE(
            micros_posix_lookup_group_file(gr_path, true, "overlong", 0, big_buf, sizeof(big_buf), &gr, &found) == 0
            && !found
        );
        EXPECT_TRUE(
            micros_posix_lookup_group_file(gr_path, true, "biggrp", 0, big_buf, sizeof(big_buf), &gr, &found) == 0
            && found && gr.gr_gid == 42
            && gr.gr_mem[0] != NULL && strcmp(gr.gr_mem[0], "u0") == 0
            && gr.gr_mem[54] != NULL && strcmp(gr.gr_mem[54], "u54") == 0
            && gr.gr_mem[55] == NULL
        );
        EXPECT_TRUE(
            micros_posix_lookup_group_file(gr_path, true, "biggrp", 0, big_buf, 128, &gr, &found) == ERANGE
            && !found
        );
        (void)unlink(gr_path);
        (void)rmdir(dir);
    }
    return true;
}

static uint64_t sysdb_rng(uint64_t *state)
{
    *state = *state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return *state;
}

static bool test_randomized_stress(void)
{
    static const char fnm_alpha[] = "ab/.?*[]!-\\";
    static const char re_alpha[] = "ab01.^$*+?()|[]{}-\\,";
    static const char db_alpha[] = "a0:,#\n";
    uint64_t seed = UINT64_C(0x5359534442535452);
    uint64_t rng = seed;

    for (size_t iter = 0; iter < 1000; ++iter) {
        char pat[20];
        char str[20];
        size_t plen = (size_t)((sysdb_rng(&rng) >> 32) % 14U);
        size_t slen = (size_t)((sysdb_rng(&rng) >> 32) % 14U);

        for (size_t i = 0; i < plen; ++i) {
            pat[i] = fnm_alpha[(sysdb_rng(&rng) >> 32) % (sizeof(fnm_alpha) - 1U)];
        }
        pat[plen] = '\0';
        for (size_t i = 0; i < slen; ++i) {
            str[i] = (char)('a' + ((sysdb_rng(&rng) >> 32) % 3U));
            if ((sysdb_rng(&rng) & 7U) == 0) str[i] = '/';
            else if ((sysdb_rng(&rng) & 7U) == 1) str[i] = '.';
        }
        str[slen] = '\0';
        {
            int rc = micros_posix_fnmatch(pat, str, (int)(iter & 7U));

            if (rc != 0 && rc != MICROS_POSIX_FNM_NOMATCH) {
                fprintf(stderr, "FNM FUZZ FAIL seed=0x%" PRIx64 " iter=%zu rc=%d\n", seed, iter, rc);
                return false;
            }
        }

        /* Regex BRE/ERE compile+exec stress */
        plen = (size_t)((sysdb_rng(&rng) >> 32) % 14U);
        for (size_t i = 0; i < plen; ++i) {
            pat[i] = re_alpha[(sysdb_rng(&rng) >> 32) % (sizeof(re_alpha) - 1U)];
        }
        pat[plen] = '\0';
        {
            struct micros_posix_regex re;
            int cflags = (int)(iter & 15U);
            int crc = micros_posix_regcomp(&re, pat, cflags);

            if (crc == 0) {
                struct micros_posix_regmatch pm[4];
                int erc = micros_posix_regexec(&re, str, 4, pm, (int)((iter >> 4) & 3U));

                if (erc == 0 && (cflags & MICROS_POSIX_REG_NOSUB) == 0) {
                    if (pm[0].rm_so < 0 || pm[0].rm_eo < pm[0].rm_so || (size_t)pm[0].rm_eo > slen) {
                        fprintf(stderr, "RE FUZZ FAIL seed=0x%" PRIx64 " iter=%zu pat=[%s] str=[%s]\n",
                                seed, iter, pat, str);
                        micros_posix_regfree(&re);
                        return false;
                    }
                }
                micros_posix_regfree(&re);
            }
        }

        if (iter < 500) {
            char line[32];
            char buf[64];
            struct micros_posix_passwd_fields pw;
            struct micros_posix_group_fields gr;
            size_t llen = (size_t)((sysdb_rng(&rng) >> 32) % 28U);
            size_t bsz = (size_t)((sysdb_rng(&rng) >> 32) % 64U);

            for (size_t i = 0; i < llen; ++i) {
                line[i] = db_alpha[(sysdb_rng(&rng) >> 32) % (sizeof(db_alpha) - 1U)];
            }
            line[llen] = '\0';
            (void)micros_posix_parse_passwd_line(line, buf, bsz, &pw);
            (void)micros_posix_parse_group_line(line, buf, bsz, &gr);
        }
    }
    return true;
}

int main(void)
{
    if (
        !test_fnmatch()
        || !test_glob()
        || !test_regex_bre_and_ere()
        || !test_pwdgrp_parsers()
        || !test_randomized_stress()
    ) {
        return 1;
    }
    puts("POSIX sysdb (fnmatch/glob/regex/pwd/grp) tests passed");
    return 0;
}
