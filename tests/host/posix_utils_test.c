#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "user/posix_utils/pu_core.h"

#if defined(__APPLE__) || defined(__FreeBSD__)
extern int optreset;
static void reset_getopt(void)
{
    optind = 1;
    optreset = 1;
}
#else
static void reset_getopt(void)
{
    optind = 1;
}
#endif

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

static bool test_bre_matcher(void)
{
    EXPECT_TRUE(pu_bre_match("abc", "xxabcyy", false) == 1);
    EXPECT_TRUE(pu_bre_match("^abc", "xxabcyy", false) == 0);
    EXPECT_TRUE(pu_bre_match("^abc", "abcyy", false) == 1);
    EXPECT_TRUE(pu_bre_match("abc$", "xxabc", false) == 1);
    EXPECT_TRUE(pu_bre_match("abc$", "xxabcy", false) == 0);
    EXPECT_TRUE(pu_bre_match("^a.*z$", "a12345z", false) == 1);
    EXPECT_TRUE(pu_bre_match("^a.*z$", "az", false) == 1);
    EXPECT_TRUE(pu_bre_match("^[0-9][0-9]*:[a-z][^0-9]$", "42:aX", false) == 1);
    EXPECT_TRUE(pu_bre_match("^[0-9][0-9]*:[a-z][^0-9]$", "42:a9", false) == 0);
    EXPECT_TRUE(pu_bre_match("hello", "XXHeLLoYY", true) == 1);
    EXPECT_TRUE(pu_bre_match("hello", "XXHeLLoYY", false) == 0);
    EXPECT_TRUE(pu_bre_match("\\^a\\.b\\$", "^a.b$", false) == 1);
    EXPECT_TRUE(pu_bre_match("\\^a\\.b\\$", "XaxbY", false) == 0);
    EXPECT_TRUE(pu_bre_match("[]a]", "]", false) == 1);
    EXPECT_TRUE(pu_bre_match("[^]a]", "]", false) == 0);
    EXPECT_TRUE(pu_bre_match("[^]a]", "b", false) == 1);
    EXPECT_TRUE(pu_bre_match("[a-]", "-", false) == 1);
    EXPECT_TRUE(pu_bre_match("^$", "", false) == 1);
    EXPECT_TRUE(pu_bre_match("^$", "x", false) == 0);
    EXPECT_TRUE(pu_bre_match("$", "abc", false) == 1);
    EXPECT_TRUE(pu_bre_match("a*", "bbb", false) == 1);
    EXPECT_TRUE(pu_bre_match("*abc", "*abc", false) == 1);
    EXPECT_TRUE(pu_bre_match("a$b", "a$b", false) == 1);
    EXPECT_TRUE(pu_bre_match("a^b", "a^b", false) == 1);
    EXPECT_TRUE(pu_bre_match("[unclosed", "abc", false) == -1);
    EXPECT_TRUE(pu_bre_match("bad\\", "abc", false) == -1);
    EXPECT_TRUE(pu_bre_match("[z-a]", "m", false) == -1);
    /* Pathological repeated-star input finishes in O(N*M) via single-pass Thompson NFA. */
    EXPECT_TRUE(pu_bre_match("a*a*a*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaac", false) == 0);
    return true;
}

static bool test_mode_and_ls_format(void)
{
    unsigned int m = 0;
    char ls_str[11];

    EXPECT_TRUE(pu_parse_mode("0755", 0644, 0022, &m) && m == 0755);
    EXPECT_TRUE(pu_parse_mode("600", 0644, 0022, &m) && m == 0600);
    EXPECT_TRUE(!pu_parse_mode("0888", 0644, 0022, &m));
    EXPECT_TRUE(pu_parse_mode("u+x,go-w", 0666, 0022, &m) && m == 0744);
    EXPECT_TRUE(pu_parse_mode("a=rx", 0644, 0022, &m) && m == 0555);
    EXPECT_TRUE(pu_parse_mode("+t", 0755, 0022, &m) && m == 01755);
    EXPECT_TRUE(pu_parse_mode("u+s", 0755, 0022, &m) && m == 04755);
    EXPECT_TRUE(pu_parse_mode("a+X", S_IFDIR | 0644, 0022, &m) && m == 0755);
    /* Regression (Finding 4): o=rx preserves sticky bit; omitted who honors umask. */
    EXPECT_TRUE(pu_parse_mode("o=rx", 01777, 0022, &m) && m == 01775);
    EXPECT_TRUE(pu_parse_mode("a=rx", 01777, 0022, &m) && m == 00555);
    EXPECT_TRUE(pu_parse_mode("+w", 0644, 0022, &m) && m == 0644);
    EXPECT_TRUE(pu_parse_mode("a+w", 0644, 0022, &m) && m == 0666);
    EXPECT_TRUE(pu_parse_mode("=rw", 0777, 0022, &m) && m == 0644);
    EXPECT_TRUE(!pu_parse_mode("u?", 0644, 0022, &m));

    pu_format_ls_mode(S_IFREG | 04755, ls_str);
    EXPECT_TRUE(strcmp(ls_str, "-rwsr-xr-x") == 0);
    pu_format_ls_mode(S_IFDIR | 01777, ls_str);
    EXPECT_TRUE(strcmp(ls_str, "drwxrwxrwt") == 0);
    pu_format_ls_mode(S_IFIFO | 0640, ls_str);
    EXPECT_TRUE(strcmp(ls_str, "prw-r-----") == 0);
    return true;
}

static bool test_paths_tr_cut_sort(void)
{
    char buf[64];
    unsigned char tr_out[64];
    size_t tr_len = 0;
    struct pu_range ranges[PU_CUT_RANGE_MAX];
    size_t rcount = 0;

    EXPECT_TRUE(pu_basename("/usr/bin/sort/", NULL, buf, sizeof(buf)) && strcmp(buf, "sort") == 0);
    EXPECT_TRUE(pu_basename("/a/file.txt", ".txt", buf, sizeof(buf)) && strcmp(buf, "file") == 0);
    EXPECT_TRUE(pu_basename(".txt", ".txt", buf, sizeof(buf)) && strcmp(buf, ".txt") == 0);
    EXPECT_TRUE(pu_basename("///", NULL, buf, sizeof(buf)) && strcmp(buf, "/") == 0);
    EXPECT_TRUE(pu_basename("", NULL, buf, sizeof(buf)) && strcmp(buf, ".") == 0);

    EXPECT_TRUE(pu_dirname("/usr/bin/sort/", buf, sizeof(buf)) && strcmp(buf, "/usr/bin") == 0);
    EXPECT_TRUE(pu_dirname("/foo", buf, sizeof(buf)) && strcmp(buf, "/") == 0);
    EXPECT_TRUE(pu_dirname("foo", buf, sizeof(buf)) && strcmp(buf, ".") == 0);
    EXPECT_TRUE(pu_dirname("///", buf, sizeof(buf)) && strcmp(buf, "/") == 0);

    EXPECT_TRUE(pu_expand_tr_set("a-e\\n\\t\\101", tr_out, sizeof(tr_out), &tr_len));
    EXPECT_TRUE(tr_len == 8 && memcmp(tr_out, "abcde\n\tA", 8) == 0);
    EXPECT_TRUE(!pu_expand_tr_set("z-a", tr_out, sizeof(tr_out), &tr_len));

    EXPECT_TRUE(pu_parse_cut_ranges("-2,4,6-8,10-", ranges, PU_CUT_RANGE_MAX, &rcount) && rcount == 4);
    EXPECT_TRUE(
        pu_in_ranges(1, ranges, rcount)
        && pu_in_ranges(2, ranges, rcount)
        && !pu_in_ranges(3, ranges, rcount)
        && pu_in_ranges(4, ranges, rcount)
        && !pu_in_ranges(5, ranges, rcount)
        && pu_in_ranges(7, ranges, rcount)
        && !pu_in_ranges(9, ranges, rcount)
        && pu_in_ranges(99, ranges, rcount)
    );
    EXPECT_TRUE(!pu_parse_cut_ranges("0", ranges, PU_CUT_RANGE_MAX, &rcount));
    EXPECT_TRUE(!pu_parse_cut_ranges("5-2", ranges, PU_CUT_RANGE_MAX, &rcount));
    EXPECT_TRUE(!pu_parse_cut_ranges("-", ranges, PU_CUT_RANGE_MAX, &rcount));

    EXPECT_TRUE(pu_compare_lines("2", "10", true, false, false) < 0);
    EXPECT_TRUE(pu_compare_lines("2", "10", true, false, true) > 0);
    EXPECT_TRUE(pu_compare_lines("Beta", "alpha", false, true, false) > 0);
    EXPECT_TRUE(pu_compare_lines("Beta", "alpha", false, false, false) < 0);
    return true;
}

static uint64_t next_rng(uint64_t *state)
{
    *state = *state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return *state;
}

static bool test_randomized_algo_stress(void)
{
    static const char bre_alpha[] = "ab01.^$*[]-\\";
    static const char mode_alpha[] = "ugoa+-=rwxXst,0178?";
    static const char tr_alpha[] = "abc01-\\nt";
    static const char cut_alpha[] = "01239,-x";
    static const char sort_alpha[] = "-0129aAbB:";
    uint64_t seed = UINT64_C(0x505554494c534655);
    uint64_t rng = seed;

    for (size_t iter = 0; iter < 1000; ++iter) {
        char pat[24];
        char txt[24];
        size_t plen = 1U + (size_t)((next_rng(&rng) >> 32) % 16U);
        size_t tlen = (size_t)((next_rng(&rng) >> 32) % 16U);
        int rc;

        for (size_t i = 0; i < plen; ++i) {
            pat[i] = bre_alpha[(next_rng(&rng) >> 32) % (sizeof(bre_alpha) - 1U)];
        }
        pat[plen] = '\0';
        for (size_t i = 0; i < tlen; ++i) {
            txt[i] = (char)('a' + ((next_rng(&rng) >> 32) % 4U));
        }
        txt[tlen] = '\0';
        rc = pu_bre_match(pat, txt, (iter & 1U) != 0);
        if (rc != -1 && rc != 0 && rc != 1) {
            fprintf(stderr, "BRE FUZZ FAIL seed=0x%" PRIx64 " iter=%zu pat=[%s] txt=[%s] rc=%d\n",
                    seed, iter, pat, txt, rc);
            return false;
        }

        /* Mode parser stress: valid outputs always stay within 07777. */
        {
            char spec[16];
            size_t slen = (size_t)((next_rng(&rng) >> 32) % 12U);
            unsigned int cur = (unsigned int)(next_rng(&rng) & 07777U);
            unsigned int um = (unsigned int)(next_rng(&rng) & 0777U);
            unsigned int out = 0;

            for (size_t i = 0; i < slen; ++i) {
                spec[i] = mode_alpha[(next_rng(&rng) >> 32) % (sizeof(mode_alpha) - 1U)];
            }
            spec[slen] = '\0';
            if (pu_parse_mode(spec, cur, um, &out) && (out & ~07777U) != 0) {
                fprintf(stderr, "MODE FUZZ FAIL seed=0x%" PRIx64 " iter=%zu spec=[%s] out=0%o\n",
                        seed, iter, spec, out);
                return false;
            }
        }

        /* tr set expansion stress */
        {
            char spec[16];
            unsigned char out[256];
            size_t slen = (size_t)((next_rng(&rng) >> 32) % 12U);
            size_t olen = 0;

            for (size_t i = 0; i < slen; ++i) {
                spec[i] = tr_alpha[(next_rng(&rng) >> 32) % (sizeof(tr_alpha) - 1U)];
            }
            spec[slen] = '\0';
            if (pu_expand_tr_set(spec, out, sizeof(out), &olen) && olen > sizeof(out)) {
                fprintf(stderr, "TR FUZZ FAIL seed=0x%" PRIx64 " iter=%zu spec=[%s] olen=%zu\n",
                        seed, iter, spec, olen);
                return false;
            }
        }

        /* cut range parser stress: parsed ranges always satisfy 1 <= start <= end */
        {
            char spec[16];
            struct pu_range ranges[PU_CUT_RANGE_MAX];
            size_t slen = (size_t)((next_rng(&rng) >> 32) % 12U);
            size_t rcount = 0;

            for (size_t i = 0; i < slen; ++i) {
                spec[i] = cut_alpha[(next_rng(&rng) >> 32) % (sizeof(cut_alpha) - 1U)];
            }
            spec[slen] = '\0';
            if (pu_parse_cut_ranges(spec, ranges, PU_CUT_RANGE_MAX, &rcount)) {
                for (size_t k = 0; k < rcount; ++k) {
                    if (ranges[k].start == 0 || ranges[k].start > ranges[k].end) {
                        fprintf(stderr, "CUT FUZZ FAIL seed=0x%" PRIx64 " iter=%zu spec=[%s]\n",
                                seed, iter, spec);
                        return false;
                    }
                }
            }
        }

        /* sort comparator antisymmetry and transitivity check */
        {
            char s[3][12];
            bool num = (iter & 1U) != 0;
            bool icase = (iter & 2U) != 0;
            bool rev = (iter & 4U) != 0;
            int c01, c10, c12, c02;

            for (int k = 0; k < 3; ++k) {
                size_t len = (size_t)((next_rng(&rng) >> 32) % 8U);

                for (size_t i = 0; i < len; ++i) {
                    s[k][i] = sort_alpha[(next_rng(&rng) >> 32) % (sizeof(sort_alpha) - 1U)];
                }
                s[k][len] = '\0';
            }
            c01 = pu_compare_lines(s[0], s[1], num, icase, rev);
            c10 = pu_compare_lines(s[1], s[0], num, icase, rev);
            c12 = pu_compare_lines(s[1], s[2], num, icase, rev);
            c02 = pu_compare_lines(s[0], s[2], num, icase, rev);
            if (
                pu_compare_lines(s[0], s[0], num, icase, rev) != 0
                || ((c01 < 0) != (c10 > 0))
                || ((c01 > 0) != (c10 < 0))
                || (c01 < 0 && c12 < 0 && !(c02 < 0))
                || (c01 > 0 && c12 > 0 && !(c02 > 0))
            ) {
                fprintf(
                    stderr,
                    "SORT FUZZ FAIL seed=0x%" PRIx64 " iter=%zu a=[%s] b=[%s] c=[%s]\n",
                    seed, iter, s[0], s[1], s[2]
                );
                return false;
            }
        }
    }
    return true;
}

static bool write_text_file(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t len = strlen(text);
    ssize_t w;

    if (fd < 0) {
        return false;
    }
    w = write(fd, text, len);
    (void)close(fd);
    return w == (ssize_t)len;
}

static int run_capturing_stdout(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    const char *out_path,
    char *buf,
    size_t cap
)
{
    int saved_out = dup(STDOUT_FILENO);
    int fd = open(out_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    int rc;

    if (saved_out < 0 || fd < 0) {
        if (saved_out >= 0) (void)close(saved_out);
        if (fd >= 0) (void)close(fd);
        return -999;
    }
    (void)fflush(stdout);
    (void)dup2(fd, STDOUT_FILENO);
    clearerr(stdout);
    reset_getopt();
    rc = fn(argc, argv);
    (void)fflush(stdout);
    (void)dup2(saved_out, STDOUT_FILENO);
    (void)close(saved_out);
    if (buf != NULL && cap > 0) {
        ssize_t n;

        (void)lseek(fd, 0, SEEK_SET);
        n = read(fd, buf, cap - 1U);
        buf[n > 0 ? (size_t)n : 0U] = '\0';
    }
    (void)close(fd);
    return rc;
}

static bool test_applet_regressions(void)
{
    const char *tmp_base = getenv("TMPDIR");
    char dir_tmpl[256];
    char *root;
    char p1[512];
    char p2[512];
    char p3[512];
    char out_file[512];
    char captured[256];
    struct stat st;
    int saved_err;
    int devnull;
    bool ok = false;

    if (tmp_base == NULL || tmp_base[0] == '\0') {
        tmp_base = "/tmp";
    }
    (void)snprintf(dir_tmpl, sizeof(dir_tmpl), "%s/pu_test_XXXXXX", tmp_base);
    root = mkdtemp(dir_tmpl);
    if (root == NULL) {
        return false;
    }
    (void)snprintf(out_file, sizeof(out_file), "%s/_capture", root);
    saved_err = dup(STDERR_FILENO);
    devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        (void)dup2(devnull, STDERR_FILENO);
    }

    /* Finding 1: iterative cp -r and rm -rf on a 20-level deep directory tree. */
    {
        char deep[512];
        size_t pos = (size_t)snprintf(deep, sizeof(deep), "%s/deep", root);

        for (int i = 0; i < 20; ++i) {
            pos += (size_t)snprintf(deep + pos, sizeof(deep) - pos, "/d%d", i);
        }
        {
            char *av_mk[] = {"mkdir", "-p", deep, NULL};

            reset_getopt();
            if (pu_cmd_mkdir(3, av_mk) != 0) goto fail_log;
        }
        (void)snprintf(p1, sizeof(p1), "%s/leaf", deep);
        if (!write_text_file(p1, "leaf\n")) goto fail_log;
        (void)snprintf(p1, sizeof(p1), "%s/deep", root);
        (void)snprintf(p2, sizeof(p2), "%s/deep_copy", root);
        {
            char *av_cp[] = {"cp", "-r", p1, p2, NULL};
            char *av_rm[] = {"rm", "-rf", p1, p2, NULL};

            reset_getopt();
            if (pu_cmd_cp(4, av_cp) != 0) goto fail_log;
            reset_getopt();
            if (pu_cmd_rm(4, av_rm) != 0) goto fail_log;
            if (stat(p1, &st) == 0 || stat(p2, &st) == 0) goto fail_log;
        }
    }

    /* Finding 2: ln -f same-file & missing-source safety + real hard-link creation. */
    (void)snprintf(p1, sizeof(p1), "%s/same", root);
    (void)snprintf(p2, sizeof(p2), "%s/missing", root);
    (void)snprintf(p3, sizeof(p3), "%s/keep", root);
    if (!write_text_file(p1, "keep1\n") || !write_text_file(p3, "keep2\n")) {
        goto cleanup;
    }
    {
        char *av1[] = {"ln", "-f", p1, p1, NULL};
        char *av2[] = {"ln", "-f", p2, p3, NULL};
        char *av3[] = {"ln", "-f", p1, p3, NULL};
        struct stat st1, st3;

        reset_getopt();
        if (pu_cmd_ln(4, av1) == 0 || stat(p1, &st) != 0) goto fail_log;
        reset_getopt();
        if (pu_cmd_ln(4, av2) == 0 || stat(p3, &st) != 0) goto fail_log;
        reset_getopt();
        if (pu_cmd_ln(4, av3) != 0) goto fail_log;
        if (stat(p1, &st1) != 0 || stat(p3, &st3) != 0 || st1.st_ino != st3.st_ino) goto fail_log;
        /* Existing hard link to same inode must also NOT be destroyed by ln -f! */
        reset_getopt();
        if (pu_cmd_ln(4, av3) == 0 || stat(p1, &st1) != 0 || stat(p3, &st3) != 0) goto fail_log;
    }

    /* Finding 3: cp -rp empty_dir regfile must fail & preserve mode; self-copy rejected; ro dir copied. */
    (void)snprintf(p1, sizeof(p1), "%s/emptydir", root);
    (void)snprintf(p2, sizeof(p2), "%s/regfile", root);
    if (mkdir(p1, 0755) != 0 || !write_text_file(p2, "data\n") || chmod(p2, 0600) != 0) {
        goto cleanup;
    }
    {
        char *av[] = {"cp", "-rp", p1, p2, NULL};

        reset_getopt();
        if (pu_cmd_cp(4, av) == 0 || stat(p2, &st) != 0 || (st.st_mode & 0777) != 0600) {
            goto fail_log;
        }
    }
    (void)snprintf(p1, sizeof(p1), "%s/selfsrc", root);
    (void)snprintf(p2, sizeof(p2), "%s/selfsrc/sub", root);
    if (mkdir(p1, 0755) != 0) goto cleanup;
    {
        char *av[] = {"cp", "-r", p1, p2, NULL};

        reset_getopt();
        if (pu_cmd_cp(4, av) == 0 || stat(p2, &st) == 0) goto fail_log;
    }
    /* Read-only source directory copy succeeds and restores permissions. */
    (void)snprintf(p1, sizeof(p1), "%s/rodir", root);
    (void)snprintf(p2, sizeof(p2), "%s/rodir/file", root);
    (void)snprintf(p3, sizeof(p3), "%s/rodir_dst", root);
    if (mkdir(p1, 0755) != 0 || !write_text_file(p2, "ro\n") || chmod(p1, 0555) != 0) {
        goto cleanup;
    }
    {
        char *av[] = {"cp", "-rp", p1, p3, NULL};

        reset_getopt();
        if (pu_cmd_cp(4, av) != 0) {
            (void)chmod(p1, 0755);
            goto fail_log;
        }
        (void)chmod(p1, 0755);
        (void)chmod(p3, 0755);
    }

    /* Finding 4: mkdir -p -m 0700 existing_dir preserves mode; new_dir gets 0700. */
    (void)snprintf(p1, sizeof(p1), "%s/exdir", root);
    (void)snprintf(p2, sizeof(p2), "%s/newdir/leaf", root);
    if (mkdir(p1, 0755) != 0 || chmod(p1, 0755) != 0) goto cleanup;
    {
        char *av1[] = {"mkdir", "-p", "-m", "0700", p1, NULL};
        char *av2[] = {"mkdir", "-p", "-m", "0700", p2, NULL};

        reset_getopt();
        if (pu_cmd_mkdir(5, av1) != 0 || stat(p1, &st) != 0 || (st.st_mode & 0777) != 0755) {
            goto fail_log;
        }
        reset_getopt();
        if (pu_cmd_mkdir(5, av2) != 0 || stat(p2, &st) != 0 || (st.st_mode & 0777) != 0700) {
            goto fail_log;
        }
    }

    /* Finding 5 & 6: rm -rf dir/., wc <dir>, sort missing, tail -n -2 & huge count, grep -e -e, cmp - -, id, env, pwd, touch -c, tr, uniq. */
    (void)snprintf(p1, sizeof(p1), "%s/rmguard", root);
    (void)snprintf(p2, sizeof(p2), "%s/rmguard/keep", root);
    (void)snprintf(p3, sizeof(p3), "%s/rmguard/.", root);
    if (mkdir(p1, 0755) != 0 || !write_text_file(p2, "alpha\nbeta\ngamma\n")) goto cleanup;
    {
        char *av_rm_dot[] = {"rm", "-rf", p3, NULL};
        char *av_cmp[] = {"cmp", "-", "-", NULL};
        char *av_id[] = {"id", "nobody", NULL};
        char *av_env_bad[] = {"env", "-z", NULL};
        char *av_pwd_bad[] = {"pwd", "-z", NULL};
        char *av_wc_dir[] = {"wc", root, NULL};
        char *av_tr_extra[] = {"tr", "-d", "a", "b", NULL};
        char *av_uniq_extra[] = {"uniq", p2, out_file, "extra", NULL};
        char *av_tail_neg[] = {"tail", "-n", "-2", p2, NULL};
        char *av_tail_ov[] = {"tail", "-n", "+2", "-n", "1", p2, NULL};
        char *av_tail_big[] = {"tail", "-n", "1000000", p2, NULL};
        char *av_grep_e[] = {"grep", "-e", "alpha", "-e", "gamma", p2, NULL};
        char *av_sort_err[] = {"sort", p2, "/nonexistent_pu_sort_file", NULL};

        reset_getopt();
        if (pu_cmd_rm(3, av_rm_dot) == 0 || stat(p2, &st) != 0) goto fail_log;
        reset_getopt();
        if (pu_cmd_cmp(3, av_cmp) != 0) goto fail_log;
        reset_getopt();
        if (pu_cmd_id(2, av_id) == 0) goto fail_log;
        {
            char *av_id_n[] = {"id", "-n", NULL};
            char *av_id_un[] = {"id", "-un", NULL};
            char *av_id_gn[] = {"id", "-gn", NULL};

            reset_getopt();
            if (pu_cmd_id(2, av_id_n) == 0) goto fail_log;
            reset_getopt();
            if (pu_cmd_id(2, av_id_un) != 0) goto fail_log;
            reset_getopt();
            if (pu_cmd_id(2, av_id_gn) != 0) goto fail_log;
        }
        reset_getopt();
        if (pu_cmd_env(2, av_env_bad) != 125) goto fail_log;
        reset_getopt();
        if (pu_cmd_pwd(2, av_pwd_bad) == 0) goto fail_log;
        reset_getopt();
        if (pu_cmd_wc(2, av_wc_dir) == 0) goto fail_log;
        reset_getopt();
        if (pu_cmd_tr(4, av_tr_extra) == 0) goto fail_log;
        reset_getopt();
        if (pu_cmd_uniq(4, av_uniq_extra) == 0) goto fail_log;

        /* touch -c on path through regular file (ENOTDIR) must fail */
        (void)snprintf(p3, sizeof(p3), "%s/child", p2);
        {
            char *av_touch_c[] = {"touch", "-c", p3, NULL};

            reset_getopt();
            if (pu_cmd_touch(3, av_touch_c) == 0) goto fail_log;
        }

        /* tr -s with 2 operands (translate + squeeze) must work; excess operands rejected. */
        {
            char *av_tr_s2[] = {"tr", "-s", "a-z", "A-Z", NULL};
            char *av_tr_s3[] = {"tr", "-s", "a", "b", "c", NULL};
            int saved_in = dup(STDIN_FILENO);
            int in_fd;

            (void)snprintf(p3, sizeof(p3), "%s/tr_in", root);
            if (!write_text_file(p3, "aaabbb\n")) {
                if (saved_in >= 0) (void)close(saved_in);
                goto fail_log;
            }
            in_fd = open(p3, O_RDONLY);
            if (saved_in < 0 || in_fd < 0) {
                if (saved_in >= 0) (void)close(saved_in);
                if (in_fd >= 0) (void)close(in_fd);
                goto fail_log;
            }
            (void)dup2(in_fd, STDIN_FILENO);
            (void)close(in_fd);
            clearerr(stdin);
            if (
                run_capturing_stdout(pu_cmd_tr, 4, av_tr_s2, out_file, captured, sizeof(captured)) != 0
                || strcmp(captured, "AB\n") != 0
            ) {
                (void)dup2(saved_in, STDIN_FILENO);
                (void)close(saved_in);
                goto fail_log;
            }
            (void)dup2(saved_in, STDIN_FILENO);
            (void)close(saved_in);
            reset_getopt();
            if (pu_cmd_tr(5, av_tr_s3) == 0) goto fail_log;
        }

        /* ln -s and ln -sf symlink creation and replacement */
        {
            char ln_path[512];
            char ln_target[256];
            ssize_t rlen;
            char *av_lns[] = {"ln", "-s", p2, ln_path, NULL};
            char *av_lnsf[] = {"ln", "-sf", "/bin/putils", ln_path, NULL};

            (void)snprintf(ln_path, sizeof(ln_path), "%s/sym_link", root);
            reset_getopt();
            if (pu_cmd_ln(4, av_lns) != 0) goto fail_log;
            rlen = readlink(ln_path, ln_target, sizeof(ln_target) - 1U);
            if (rlen < 0) goto fail_log;
            ln_target[rlen] = '\0';
            if (strcmp(ln_target, p2) != 0) goto fail_log;
            reset_getopt();
            if (pu_cmd_ln(4, av_lnsf) != 0) goto fail_log;
            rlen = readlink(ln_path, ln_target, sizeof(ln_target) - 1U);
            if (rlen < 0) goto fail_log;
            ln_target[rlen] = '\0';
            if (strcmp(ln_target, "/bin/putils") != 0) goto fail_log;
            (void)unlink(ln_path);
        }

        if (
            run_capturing_stdout(pu_cmd_tail, 4, av_tail_neg, out_file, captured, sizeof(captured)) != 0
            || strcmp(captured, "beta\ngamma\n") != 0
        ) {
            goto fail_log;
        }
        if (
            run_capturing_stdout(pu_cmd_tail, 6, av_tail_ov, out_file, captured, sizeof(captured)) != 0
            || strcmp(captured, "gamma\n") != 0
        ) {
            goto fail_log;
        }
        if (
            run_capturing_stdout(pu_cmd_tail, 4, av_tail_big, out_file, captured, sizeof(captured)) != 0
            || strcmp(captured, "alpha\nbeta\ngamma\n") != 0
        ) {
            goto fail_log;
        }
        if (
            run_capturing_stdout(pu_cmd_grep, 6, av_grep_e, out_file, captured, sizeof(captured)) != 0
            || strcmp(captured, "alpha\ngamma\n") != 0
        ) {
            goto fail_log;
        }
        if (
            run_capturing_stdout(pu_cmd_sort, 3, av_sort_err, out_file, captured, sizeof(captured)) != 2
            || captured[0] != '\0'
        ) {
            goto fail_log;
        }
        /* SOM-21: uptime applet formats load average and rejects extra operands */
        {
            char *av_up[] = {"uptime", NULL};
            char *av_up_bad[] = {"uptime", "extra", NULL};

            if (
                run_capturing_stdout(pu_cmd_uptime, 1, av_up, out_file, captured, sizeof(captured)) != 0
                || strncmp(captured, "up ", 3) != 0
                || strstr(captured, "load average:") == NULL
            ) {
                goto fail_log;
            }
            if (pu_cmd_uptime(2, av_up_bad) == 0) {
                goto fail_log;
            }
        }
    }

    ok = true;
    goto cleanup;

fail_log:
    if (saved_err >= 0) {
        (void)dup2(saved_err, STDERR_FILENO);
    }
    fprintf(stderr, "FAIL applet regression check in %s\n", root);

cleanup:
    if (saved_err >= 0) {
        (void)dup2(saved_err, STDERR_FILENO);
        (void)close(saved_err);
    }
    if (devnull >= 0) {
        (void)close(devnull);
    }
    {
        char *av_rm[] = {"rm", "-rf", root, NULL};

        reset_getopt();
        (void)pu_cmd_rm(3, av_rm);
    }
    return ok;
}

int main(void)
{
    if (
        !test_bre_matcher()
        || !test_mode_and_ls_format()
        || !test_paths_tr_cut_sort()
        || !test_randomized_algo_stress()
        || !test_applet_regressions()
    ) {
        return 1;
    }
    puts("POSIX utilities algorithm and applet regression tests passed");
    return 0;
}
