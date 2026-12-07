#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "user/posix_utils/pu_core.h"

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
    EXPECT_TRUE(pu_bre_match("*abc", "*abc", false) == 1);
    EXPECT_TRUE(pu_bre_match("a$b", "a$b", false) == 1);
    EXPECT_TRUE(pu_bre_match("a^b", "a^b", false) == 1);
    EXPECT_TRUE(pu_bre_match("[unclosed", "abc", false) == -1);
    EXPECT_TRUE(pu_bre_match("bad\\", "abc", false) == -1);
    EXPECT_TRUE(pu_bre_match("[z-a]", "m", false) == -1);
    /* Pathological repeated-star input must finish instantaneously via Thompson NFA bitset. */
    EXPECT_TRUE(pu_bre_match("a*a*a*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaac", false) == 0);
    return true;
}

static bool test_mode_and_ls_format(void)
{
    unsigned int m = 0;
    char ls_str[11];

    EXPECT_TRUE(pu_parse_mode("0755", 0644, &m) && m == 0755);
    EXPECT_TRUE(pu_parse_mode("600", 0644, &m) && m == 0600);
    EXPECT_TRUE(!pu_parse_mode("0888", 0644, &m));
    EXPECT_TRUE(pu_parse_mode("u+x,go-w", 0666, &m) && m == 0744);
    EXPECT_TRUE(pu_parse_mode("a=rx", 0644, &m) && m == 0555);
    EXPECT_TRUE(pu_parse_mode("+t", 0755, &m) && m == 01755);
    EXPECT_TRUE(pu_parse_mode("u+s", 0755, &m) && m == 04755);
    EXPECT_TRUE(pu_parse_mode("a+X", S_IFDIR | 0644, &m) && m == 0755);
    EXPECT_TRUE(!pu_parse_mode("u?", 0644, &m));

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
            unsigned int out = 0;

            for (size_t i = 0; i < slen; ++i) {
                spec[i] = mode_alpha[(next_rng(&rng) >> 32) % (sizeof(mode_alpha) - 1U)];
            }
            spec[slen] = '\0';
            if (pu_parse_mode(spec, cur, &out) && (out & ~07777U) != 0) {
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

int main(void)
{
    if (
        !test_bre_matcher()
        || !test_mode_and_ls_format()
        || !test_paths_tr_cut_sort()
        || !test_randomized_algo_stress()
    ) {
        return 1;
    }
    puts("POSIX utilities algorithm tests passed");
    return 0;
}
