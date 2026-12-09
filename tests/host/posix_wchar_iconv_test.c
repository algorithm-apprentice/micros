#include "lib/posix/posix_core.h"
#include "lib/posix/posix_iconv_core.h"
#include "lib/posix/posix_wchar_core.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                    \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

static void test_utf8_mbrtowc_wcrtomb(void)
{
    struct micros_mbstate st = {0};
    int32_t wc = -1;
    int err = 0;
    char out[8];

    EXPECT_TRUE(micros_mbsinit_core(NULL));
    EXPECT_TRUE(micros_mbsinit_core(&st));

    /* ASCII + NUL + n==0 */
    EXPECT_TRUE(micros_mbrtowc_core(&wc, "A", 1, &st, true, &err) == 1U && wc == 'A');
    EXPECT_TRUE(micros_mbrtowc_core(&wc, "", 1, &st, true, &err) == 0U && wc == 0);
    EXPECT_TRUE(micros_mbrtowc_core(&wc, "A", 0, &st, true, &err) == (size_t)-2);

    /* 2-byte U+00E9 (e-acute: C3 A9), 3-byte U+20AC (Euro: E2 82 AC), 4-byte U+1F600 (F0 9F 98 80) */
    const char utf8_seq[] = "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
    EXPECT_TRUE(micros_mbrtowc_core(&wc, utf8_seq, 9, &st, true, &err) == 2U && wc == 0x00E9);
    EXPECT_TRUE(micros_mbrtowc_core(&wc, utf8_seq + 2, 7, &st, true, &err) == 3U && wc == 0x20AC);
    EXPECT_TRUE(micros_mbrtowc_core(&wc, utf8_seq + 5, 4, &st, true, &err) == 4U && wc == 0x1F600);
    EXPECT_TRUE(micros_mbsinit_core(&st));

    /* Incremental byte-by-byte feeding of 4-byte U+1F600 */
    EXPECT_TRUE(micros_mbrtowc_core(&wc, utf8_seq + 5, 1, &st, true, &err) == (size_t)-2);
    EXPECT_TRUE(!micros_mbsinit_core(&st));
    EXPECT_TRUE(micros_mbrtowc_core(&wc, utf8_seq + 6, 1, &st, true, &err) == (size_t)-2);
    EXPECT_TRUE(micros_mbrtowc_core(&wc, utf8_seq + 7, 1, &st, true, &err) == (size_t)-2);
    EXPECT_TRUE(micros_mbrtowc_core(&wc, utf8_seq + 8, 1, &st, true, &err) == 1U && wc == 0x1F600);
    EXPECT_TRUE(micros_mbsinit_core(&st));

    /* s == NULL while incomplete -> EILSEQ and reset */
    err = 0;
    EXPECT_TRUE(micros_mbrtowc_core(&wc, "\xE2", 1, &st, true, &err) == (size_t)-2);
    EXPECT_TRUE(micros_mbrtowc_core(NULL, NULL, 0, &st, true, &err) == (size_t)-1);
    EXPECT_TRUE(err == MICROS_POSIX_EILSEQ && micros_mbsinit_core(&st));

    /* Invalid sequences: lone continuation, overlong 2/3/4-byte, UTF-16 surrogate, > U+10FFFF */
    const char *bad_seqs[] = {
        "\x80",
        "\xC0\xAF",             /* overlong '/' */
        "\xC1\xBF",             /* overlong 0x7F */
        "\xE0\x9F\xBF",         /* overlong 3-byte (U+07FF) */
        "\xED\xA0\x80",         /* surrogate U+D800 */
        "\xED\xBF\xBF",         /* surrogate U+DFFF */
        "\xF0\x8F\xBF\xBF",     /* overlong 4-byte (U+FFFF) */
        "\xF4\x90\x80\x80",     /* U+110000 > U+10FFFF */
        "\xF5\x80\x80\x80",     /* invalid lead > F4 */
        "\xE2\x28\xA1",         /* invalid 2nd byte */
    };
    for (size_t i = 0; i < sizeof(bad_seqs) / sizeof(bad_seqs[0]); ++i) {
        st = (struct micros_mbstate){0};
        err = 0;
        EXPECT_TRUE(
            micros_mbrtowc_core(&wc, bad_seqs[i], strlen(bad_seqs[i]), &st, true, &err)
                == (size_t)-1
        );
        EXPECT_TRUE(err == MICROS_POSIX_EILSEQ && micros_mbsinit_core(&st));
    }

    /* wcrtomb round-trip and invalid code points */
    EXPECT_TRUE(micros_wcrtomb_core(NULL, 0, &st, true, &err) == 1U);
    EXPECT_TRUE(micros_wcrtomb_core(out, 0x00E9, &st, true, &err) == 2U
                && memcmp(out, "\xC3\xA9", 2) == 0);
    EXPECT_TRUE(micros_wcrtomb_core(out, 0x20AC, &st, true, &err) == 3U
                && memcmp(out, "\xE2\x82\xAC", 3) == 0);
    EXPECT_TRUE(micros_wcrtomb_core(out, 0x1F600, &st, true, &err) == 4U
                && memcmp(out, "\xF0\x9F\x98\x80", 4) == 0);
    err = 0;
    EXPECT_TRUE(micros_wcrtomb_core(out, 0xD800, &st, true, &err) == (size_t)-1
                && err == MICROS_POSIX_EILSEQ);
    err = 0;
    EXPECT_TRUE(micros_wcrtomb_core(out, 0x110000, &st, true, &err) == (size_t)-1
                && err == MICROS_POSIX_EILSEQ);
    err = 0;
    EXPECT_TRUE(micros_wcrtomb_core(out, -1, &st, true, &err) == (size_t)-1
                && err == MICROS_POSIX_EILSEQ);

    /* Single-byte C locale */
    EXPECT_TRUE(micros_mbrtowc_core(&wc, "\xFF", 1, &st, false, &err) == 1U && wc == 0xFF);
    EXPECT_TRUE(micros_wcrtomb_core(out, 0xFF, &st, false, &err) == 1U && (uint8_t)out[0] == 0xFFU);
    err = 0;
    EXPECT_TRUE(micros_wcrtomb_core(out, 0x100, &st, false, &err) == (size_t)-1
                && err == MICROS_POSIX_EILSEQ);
}

static void test_mbsnrtowcs_wcsnrtombs(void)
{
    const char *utf8 = "hi\xC3\xA9\xE2\x82\xAC!";
    const char *src = utf8;
    int32_t wbuf[16];
    char mbuf[32];
    struct micros_mbstate st = {0};
    int err = 0;

    /* Count with dst == NULL does not advance src */
    EXPECT_TRUE(micros_mbsnrtowcs_core(NULL, &src, SIZE_MAX, 0, &st, true, &err) == 5U);
    EXPECT_TRUE(src == utf8);

    /* Full conversion */
    EXPECT_TRUE(micros_mbsnrtowcs_core(wbuf, &src, SIZE_MAX, 16, &st, true, &err) == 5U);
    EXPECT_TRUE(src == NULL && wbuf[0] == 'h' && wbuf[1] == 'i'
                && wbuf[2] == 0x00E9 && wbuf[3] == 0x20AC && wbuf[4] == '!' && wbuf[5] == 0);

    /* Convert back with short buffer (must stop cleanly before 3-byte Euro that won't fit!) */
    const int32_t *wsrc = wbuf;
    EXPECT_TRUE(micros_wcsnrtombs_core(mbuf, &wsrc, SIZE_MAX, 5, &st, true, &err) == 4U);
    EXPECT_TRUE(wsrc == &wbuf[3] && memcmp(mbuf, "hi\xC3\xA9", 4) == 0);

    /* Finish remaining characters */
    EXPECT_TRUE(micros_wcsnrtombs_core(mbuf, &wsrc, SIZE_MAX, sizeof(mbuf), &st, true, &err) == 4U);
    EXPECT_TRUE(wsrc == NULL && strcmp(mbuf, "\xE2\x82\xAC!") == 0);

    /* Regression: len == 0 and exact-fit must NOT dereference past len or trigger spurious EILSEQ */
    {
        const int32_t with_bad[3] = {'A', 0xD800, 0};
        const int32_t *s0 = with_bad;

        err = 0;
        EXPECT_TRUE(micros_wcsnrtombs_core(mbuf, &s0, 3, 0, &st, true, &err) == 0U);
        EXPECT_TRUE(err == 0 && s0 == with_bad);

        s0 = with_bad;
        EXPECT_TRUE(micros_wcsnrtombs_core(mbuf, &s0, 3, 1, &st, true, &err) == 1U);
        EXPECT_TRUE(err == 0 && mbuf[0] == 'A' && s0 == &with_bad[1]);

        /* Exact-fit 1-element heap buffer under ASan: must not read element [1]! */
        int32_t *one = (int32_t *)malloc(sizeof(int32_t));
        EXPECT_TRUE(one != NULL);
        if (one != NULL) {
            const int32_t *sp = one;

            one[0] = 'Z';
            EXPECT_TRUE(micros_wcsnrtombs_core(mbuf, &sp, SIZE_MAX, 1, &st, true, &err) == 1U);
            EXPECT_TRUE(mbuf[0] == 'Z' && sp == one + 1);
            free(one);
        }
    }
}

static void test_wctype_and_wcwidth(void)
{
    EXPECT_TRUE(micros_wctype_lookup_core("alpha") == MICROS_WCTYPE_ALPHA);
    EXPECT_TRUE(micros_wctype_lookup_core("xdigit") == MICROS_WCTYPE_XDIGIT);
    EXPECT_TRUE(micros_wctype_lookup_core("bogus") == MICROS_WCTYPE_NONE);
    EXPECT_TRUE(micros_wctrans_lookup_core("tolower") == MICROS_WCTRANS_TOLOWER);
    EXPECT_TRUE(micros_wctrans_lookup_core("toupper") == MICROS_WCTRANS_TOUPPER);
    EXPECT_TRUE(micros_wctrans_lookup_core("bogus") == MICROS_WCTRANS_NONE);

    /* ASCII in C & UTF-8 */
    EXPECT_TRUE(micros_iswctype_core('A', MICROS_WCTYPE_UPPER, false) == 1);
    EXPECT_TRUE(micros_iswctype_core('a', MICROS_WCTYPE_LOWER, false) == 1);
    EXPECT_TRUE(micros_iswctype_core('9', MICROS_WCTYPE_DIGIT, false) == 1);
    EXPECT_TRUE(micros_iswctype_core(MICROS_WEOF_U32, MICROS_WCTYPE_PRINT, true) == 0);

    /* Latin-1 in UTF-8 vs C locale */
    EXPECT_TRUE(micros_iswctype_core(0x00C9U, MICROS_WCTYPE_UPPER, true) == 1);
    EXPECT_TRUE(micros_iswctype_core(0x00C9U, MICROS_WCTYPE_UPPER, false) == 0);
    EXPECT_TRUE(micros_towctrans_core(0x00C9U, MICROS_WCTRANS_TOLOWER, true) == 0x00E9U);
    EXPECT_TRUE(micros_towctrans_core(0x00E9U, MICROS_WCTRANS_TOUPPER, true) == 0x00C9U);
    EXPECT_TRUE(micros_towctrans_core(0x00FFU, MICROS_WCTRANS_TOUPPER, true) == 0x0178U);
    EXPECT_TRUE(micros_towctrans_core(0x0178U, MICROS_WCTRANS_TOLOWER, true) == 0x00FFU);

    /* wcwidth & wcswidth */
    EXPECT_TRUE(micros_wcwidth_core(0, true) == 0);
    EXPECT_TRUE(micros_wcwidth_core('\n', true) == -1);
    EXPECT_TRUE(micros_wcwidth_core('A', true) == 1);
    EXPECT_TRUE(micros_wcwidth_core(0x0301, true) == 0); /* combining acute accent */
    EXPECT_TRUE(micros_wcwidth_core(0x4E2D, true) == 2); /* CJK ideograph */
    const int32_t wide_str[] = {'A', 0x0301, 0x4E2D, '!', 0};
    EXPECT_TRUE(micros_wcswidth_core(wide_str, 10, true) == 4);
}

static void test_iconv_core_all_encodings_and_errors(void)
{
    struct micros_iconv_state st;
    int err = 0;

    /* Invalid codeset -> EINVAL */
    EXPECT_TRUE(micros_iconv_open_core("NO-SUCH-ENC", "UTF-8", &st) == MICROS_POSIX_EINVAL);
    EXPECT_TRUE(micros_iconv_open_core("UTF-8", "NO-SUCH-ENC", &st) == MICROS_POSIX_EINVAL);

    /* 1. UTF-8 -> UTF-16LE (including 4-byte surrogate pair U+1F600!) -> UTF-8 round-trip */
    {
        const char src_utf8[] = "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
        char u16buf[32];
        char back[32];
        char *in = (char *)src_utf8;
        size_t inleft = sizeof(src_utf8) - 1U;
        char *out = u16buf;
        size_t outleft = sizeof(u16buf);

        EXPECT_TRUE(micros_iconv_open_core("UTF-16LE", "utf_8", &st) == 0);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 0U);
        EXPECT_TRUE(inleft == 0U && (size_t)(out - u16buf) == 10U);
        /* Verify exact UTF-16LE bytes: 0041, 00E9, 20AC, D83D DE00 */
        const uint8_t expect_le[10] = {
            0x41, 0x00, 0xE9, 0x00, 0xAC, 0x20, 0x3D, 0xD8, 0x00, 0xDE,
        };
        EXPECT_TRUE(memcmp(u16buf, expect_le, 10) == 0);

        /* Convert UTF-16LE back to UTF-8 */
        EXPECT_TRUE(micros_iconv_open_core("UTF-8", "UTF-16LE", &st) == 0);
        in = u16buf;
        inleft = 10U;
        out = back;
        outleft = sizeof(back);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 0U);
        EXPECT_TRUE((size_t)(out - back) == sizeof(src_utf8) - 1U
                    && memcmp(back, src_utf8, sizeof(src_utf8) - 1U) == 0);
    }

    /* 2. UTF-16 BOM emission and LE BOM detection + UTF-32 round-trip */
    {
        const char src[] = "Hi\xF0\x9F\x98\x80";
        char bom_u16[32];
        char bom_u32[32];
        char back[32];
        char *in = (char *)src;
        size_t inleft = sizeof(src) - 1U;
        char *out = bom_u16;
        size_t outleft = sizeof(bom_u16);

        EXPECT_TRUE(micros_iconv_open_core("UTF-16", "UTF-8", &st) == 0);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 0U);
        EXPECT_TRUE((size_t)(out - bom_u16) == 10U
                    && (uint8_t)bom_u16[0] == 0xFEU && (uint8_t)bom_u16[1] == 0xFFU);

        /* Feed BE-BOM UTF-16 -> UTF-32 -> UTF-8 */
        EXPECT_TRUE(micros_iconv_open_core("UTF-32", "UTF-16", &st) == 0);
        in = bom_u16;
        inleft = 10U;
        out = bom_u32;
        outleft = sizeof(bom_u32);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 0U);
        EXPECT_TRUE((size_t)(out - bom_u32) == 16U); /* 4B BOM + 3*4B chars */

        EXPECT_TRUE(micros_iconv_open_core("UTF-8", "UTF-32", &st) == 0);
        in = bom_u32;
        inleft = 16U;
        out = back;
        outleft = sizeof(back);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 0U);
        EXPECT_TRUE((size_t)(out - back) == sizeof(src) - 1U
                    && memcmp(back, src, sizeof(src) - 1U) == 0);

        /* LE BOM in UTF-16 input */
        const uint8_t le_bom_hi[6] = {0xFF, 0xFE, 'H', 0x00, 'i', 0x00};
        EXPECT_TRUE(micros_iconv_open_core("UTF-8", "UTF-16", &st) == 0);
        in = (char *)le_bom_hi;
        inleft = 6U;
        out = back;
        outleft = sizeof(back);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 0U);
        EXPECT_TRUE((size_t)(out - back) == 2U && memcmp(back, "Hi", 2) == 0);
    }

    /* 3. ISO-8859-15 Euro + Latin-9 delta characters & rejection of replaced Latin-1 code points */
    {
        const char euro_utf8[] = "\xE2\x82\xAC\xC5\x92\xC3\xA9"; /* Euro, OE, e-acute */
        char l9[16];
        char back[16];
        char *in = (char *)euro_utf8;
        size_t inleft = sizeof(euro_utf8) - 1U;
        char *out = l9;
        size_t outleft = sizeof(l9);

        EXPECT_TRUE(micros_iconv_open_core("ISO-8859-15", "UTF-8", &st) == 0);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 0U);
        EXPECT_TRUE((size_t)(out - l9) == 3U
                    && (uint8_t)l9[0] == 0xA4U && (uint8_t)l9[1] == 0xBCU && (uint8_t)l9[2] == 0xE9U);

        EXPECT_TRUE(micros_iconv_open_core("UTF-8", "LATIN9", &st) == 0);
        in = l9;
        inleft = 3U;
        out = back;
        outleft = sizeof(back);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 0U);
        EXPECT_TRUE((size_t)(out - back) == sizeof(euro_utf8) - 1U
                    && memcmp(back, euro_utf8, sizeof(euro_utf8) - 1U) == 0);

        /* U+00A4 (currency sign) is NOT in ISO-8859-15 -> EILSEQ */
        const char curr[] = "\xC2\xA4";
        EXPECT_TRUE(micros_iconv_open_core("ISO-8859-15", "UTF-8", &st) == 0);
        in = (char *)curr;
        inleft = 2U;
        out = l9;
        outleft = sizeof(l9);
        err = 0;
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == (size_t)-1
                    && err == MICROS_POSIX_EILSEQ);
    }

    /* 4. //IGNORE, //TRANSLIT, EILSEQ, EINVAL (truncated), E2BIG, and reset */
    {
        const char src[] = "a\xE2\x82\xAC" "b";
        char outbuf[8];
        char *in;
        size_t inleft;
        char *out;
        size_t outleft;

        /* Strict UTF-8 -> ASCII fails on Euro with EILSEQ after emitting 'a' */
        EXPECT_TRUE(micros_iconv_open_core("ASCII", "UTF-8", &st) == 0);
        in = (char *)src;
        inleft = 5U;
        out = outbuf;
        outleft = sizeof(outbuf);
        err = 0;
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == (size_t)-1
                    && err == MICROS_POSIX_EILSEQ && (size_t)(out - outbuf) == 1U && inleft == 4U);

        /* //IGNORE skips Euro and returns nonrev == 1 */
        EXPECT_TRUE(micros_iconv_open_core("ASCII//IGNORE", "UTF-8", &st) == 0);
        in = (char *)src;
        inleft = 5U;
        out = outbuf;
        outleft = sizeof(outbuf);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 1U
                    && (size_t)(out - outbuf) == 2U && memcmp(outbuf, "ab", 2) == 0);

        /* //TRANSLIT substitutes '?' and returns nonrev == 1 */
        EXPECT_TRUE(micros_iconv_open_core("ASCII//TRANSLIT", "UTF-8", &st) == 0);
        in = (char *)src;
        inleft = 5U;
        out = outbuf;
        outleft = sizeof(outbuf);
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == 1U
                    && (size_t)(out - outbuf) == 3U && memcmp(outbuf, "a?b", 3) == 0);

        /* Truncated UTF-8 -> EINVAL */
        EXPECT_TRUE(micros_iconv_open_core("UTF-8", "UTF-8", &st) == 0);
        in = (char *)"a\xE2\x82";
        inleft = 3U;
        out = outbuf;
        outleft = sizeof(outbuf);
        err = 0;
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == (size_t)-1
                    && err == MICROS_POSIX_EINVAL && (size_t)(out - outbuf) == 1U && inleft == 2U);

        /* Output too small -> E2BIG without consuming the pending character */
        EXPECT_TRUE(micros_iconv_open_core("UTF-8", "UTF-8", &st) == 0);
        in = (char *)"a\xE2\x82\xAC";
        inleft = 4U;
        out = outbuf;
        outleft = 2U; /* fits 'a' (1B), not Euro (3B) */
        err = 0;
        EXPECT_TRUE(micros_iconv_core(&st, &in, &inleft, &out, &outleft, &err) == (size_t)-1
                    && err == MICROS_POSIX_E2BIG && (size_t)(out - outbuf) == 1U && inleft == 3U);

        /* State reset call (inbuf == NULL) */
        EXPECT_TRUE(micros_iconv_core(&st, NULL, NULL, NULL, NULL, &err) == 0U);
    }
}

int main(void)
{
    test_utf8_mbrtowc_wcrtomb();
    test_mbsnrtowcs_wcsnrtombs();
    test_wctype_and_wcwidth();
    test_iconv_core_all_encodings_and_errors();

    if (g_failures != 0) {
        fprintf(stderr, "posix_wchar_iconv_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("posix_wchar_iconv_test: all assertions passed\n");
    return 0;
}
