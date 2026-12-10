#include "lib/posix/posix_fpfmt_core.h"
#include "lib/posix/posix_memstream_core.h"
#include "lib/posix/posix_scanf_core.h"
#include "lib/posix/posix_softfp_core.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            return false;                                                                          \
        }                                                                                          \
    } while (0)

struct test_cursor {
    const char *src;
    size_t len;
    size_t pos;
    uint8_t pushback[4];
    size_t pushback_len;
    size_t max_pushback;
    bool pushback_violation;
};

static int tc_getc(void *ctx)
{
    struct test_cursor *c = (struct test_cursor *)ctx;

    if (c->pushback_len > 0) {
        return (int)c->pushback[--c->pushback_len];
    }
    if (c->pos >= c->len) {
        return -1;
    }
    return (unsigned char)c->src[c->pos++];
}

static int tc_ungetc(void *ctx, int ch)
{
    struct test_cursor *c = (struct test_cursor *)ctx;

    if (ch < 0) {
        return -1;
    }
    if (c->pushback_len >= c->max_pushback || c->pushback_len >= sizeof(c->pushback)) {
        c->pushback_violation = true;
        return -1;
    }
    c->pushback[c->pushback_len++] = (uint8_t)(unsigned char)ch;
    return (unsigned char)ch;
}

static int run_scan_ex(
    const char *input,
    size_t input_len,
    bool utf8,
    size_t max_pushback,
    struct test_cursor *cur_out,
    int *err_out,
    const char *fmt,
    ...
)
{
    struct test_cursor cur = {
        .src = input,
        .len = input_len,
        .pos = 0,
        .pushback_len = 0,
        .max_pushback = max_pushback,
        .pushback_violation = false,
    };
    struct micros_fenv_state fenv = {0};
    struct micros_scanf_ops ops = {
        .ctx = &cur,
        .getc_fn = tc_getc,
        .ungetc_fn = tc_ungetc,
        .utf8 = utf8,
        .fenv = &fenv,
    };
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = micros_scanf_run(&ops, fmt, ap, err_out);
    va_end(ap);
    if (cur_out != NULL) {
        *cur_out = cur;
    }
    return rc;
}

static int run_scan(const char *input, int *err_out, const char *fmt, ...)
{
    struct test_cursor cur = {
        .src = input,
        .len = strlen(input),
        .pos = 0,
        .pushback_len = 0,
        .max_pushback = 1U,
        .pushback_violation = false,
    };
    struct micros_fenv_state fenv = {0};
    struct micros_scanf_ops ops = {
        .ctx = &cur,
        .getc_fn = tc_getc,
        .ungetc_fn = tc_ungetc,
        .utf8 = true,
        .fenv = &fenv,
    };
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = micros_scanf_run(&ops, fmt, ap, err_out);
    va_end(ap);
    if (cur.pushback_violation) {
        fprintf(stderr, "FAIL: pushback limit violation on input='%s' fmt='%s'\n", input, fmt);
        return -999;
    }
    return rc;
}

static bool test_scanf_integers_and_pointers(void)
{
    int err = 0;
    signed char sc = 0;
    short sh = 0;
    int i = 0;
    long l = 0;
    long long ll = 0;
    intmax_t jm = 0;
    ptrdiff_t td = 0;
    unsigned char uc = 0;
    unsigned short us = 0;
    unsigned int ui = 0;
    unsigned long ul = 0;
    unsigned long long ull = 0;
    uintmax_t ujm = 0;
    size_t sz = 0;
    void *ptr1 = (void *)0x1;
    void *ptr2 = NULL;

    CHECK(run_scan(
        " -12 +345 077 0x1aF -9223372036854775808 12345 -678 ",
        &err, "%hhd %hd %i %i %lld %jd %td", &sc, &sh, &i, &l, &ll, &jm, &td
    ) == 7 && err == 0);
    CHECK(sc == -12 && sh == 345 && i == 63 && l == 0x1af && ll == INT64_MIN
          && jm == 12345 && td == -678);

    CHECK(run_scan(
        "255 65535 42 0xdeadbeef 18446744073709551615 77 1024",
        &err, "%hhu %hu %u %lx %llu %jo %zu", &uc, &us, &ui, &ul, &ull, &ujm, &sz
    ) == 7 && err == 0);
    CHECK(uc == 255 && us == 65535 && ui == 42 && ul == 0xdeadbeefUL
          && ull == UINT64_MAX && ujm == 077 && sz == 1024);

    /* Negative unsigned wraps modulo 2^N without ERANGE */
    ui = 0;
    CHECK(run_scan("-1", &err, "%u", &ui) == 1 && err == 0 && ui == UINT_MAX);

    /* Overflow sets ERANGE and clamps */
    ll = 0;
    CHECK(run_scan("99999999999999999999999999", &err, "%lld", &ll) == 1
          && err == ERANGE && ll == LLONG_MAX);
    ull = 0;
    CHECK(run_scan("99999999999999999999999999", &err, "%llu", &ull) == 1
          && err == ERANGE && ull == ULLONG_MAX);

    /* Pointers: (nil) and 0x... */
    CHECK(run_scan("  (NIL)   0x1234abcd", &err, "%p %p", &ptr1, &ptr2) == 2
          && ptr1 == NULL && ptr2 == (void *)(uintptr_t)0x1234abcd);

    /* Field widths & C17 partial-prefix matching failures */
    {
        struct test_cursor cur;
        int a = 99;
        int b = 99;

        CHECK(run_scan_ex("0x12", 4, true, 1U, &cur, &err, "%1x", &a) == 1
              && a == 0 && !cur.pushback_violation && tc_getc(&cur) == 'x');
        CHECK(run_scan_ex("0x12", 4, true, 1U, &cur, &err, "%2x", &a) == 0
              && !cur.pushback_violation && tc_getc(&cur) == '1');
        CHECK(run_scan_ex("0xZZ", 4, true, 1U, &cur, &err, "%i", &a) == 0
              && !cur.pushback_violation && tc_getc(&cur) == 'Z');
        CHECK(run_scan_ex("08", 2, true, 1U, &cur, &err, "%i %d", &a, &b) == 2
              && a == 0 && b == 8 && !cur.pushback_violation);
        CHECK(run_scan_ex("+abc", 4, true, 1U, &cur, &err, "%d", &a) == 0
              && !cur.pushback_violation && tc_getc(&cur) == 'a');
        CHECK(run_scan_ex("+", 1, true, 1U, &cur, &err, "%d", &a) == 0
              && !cur.pushback_violation);
    }
    return true;
}

static bool test_scanf_floats(void)
{
    int err = 0;
    float f = 0.0f;
    double d = 0.0;
    long double ld = 0.0L;
    double d2 = 0.0;
    double d3 = 0.0;

    CHECK(run_scan(
        " -3.5 1.25e+2 0x1.8p+1 .5 0x10 ",
        &err, "%f %lf %Lf %lg %la", &f, &d, &ld, &d2, &d3
    ) == 5 && err == 0);
    CHECK(f == -3.5f && d == 125.0 && ld == 3.0L && d2 == 0.5 && d3 == 16.0);

    /* Special values: inf, -infinity, nan, nan(payload) */
    {
        double v_inf = 0.0;
        double v_ninf = 0.0;
        double v_nan1 = 0.0;
        double v_nan2 = 0.0;

        CHECK(run_scan(
            "INF -Infinity NaN nan(0x1_ab)",
            &err, "%lf %lf %lf %lf", &v_inf, &v_ninf, &v_nan1, &v_nan2
        ) == 4 && err == 0);
        CHECK(isinf(v_inf) && v_inf > 0.0);
        CHECK(isinf(v_ninf) && v_ninf < 0.0);
        CHECK(isnan(v_nan1) && isnan(v_nan2));
    }

    /* Partial float prefix failures must push back strictly 1 char */
    {
        struct test_cursor cur;
        double x = 99.0;

        CHECK(run_scan_ex("1e+Z", 4, true, 1U, &cur, &err, "%lf", &x) == 0
              && !cur.pushback_violation && tc_getc(&cur) == 'Z');
        CHECK(run_scan_ex("0x.p1", 5, true, 1U, &cur, &err, "%lf", &x) == 0
              && !cur.pushback_violation && tc_getc(&cur) == 'p');
        CHECK(run_scan_ex("infinX", 6, true, 1U, &cur, &err, "%lf", &x) == 0
              && !cur.pushback_violation && tc_getc(&cur) == 'X');
        CHECK(run_scan_ex("nan(abc!", 8, true, 1U, &cur, &err, "%lf", &x) == 0
              && !cur.pushback_violation && tc_getc(&cur) == '!');
        CHECK(run_scan_ex("12.345", 6, true, 1U, &cur, &err, "%4lf", &x) == 1
              && fabs(x - 12.3) < 1e-9 && tc_getc(&cur) == '4');
    }
    return true;
}

static bool test_scanf_strings_scansets_m_wide_and_pos(void)
{
    int err = 0;
    char c3[4] = {0};
    char word[32] = {0};
    char set1[32] = {0};
    char set2[32] = {0};
    int n1 = -1;
    int n2 = -1;

    /* %c does not skip spaces; %s skips spaces; %[] and %[^] rules; %% skips spaces; %n */
    {
        int dval = 0;

        CHECK(run_scan(
            " ab  hello  ]a-z!  %99",
            &err, "%3c %s %n%[]a-z-]%[^%] %%%d%n",
            c3, word, &n1, set1, set2, &dval, &n2
        ) == 5 && err == 0);
        CHECK(memcmp(c3, " ab", 3) == 0 && strcmp(word, "hello") == 0
              && n1 == 12 && strcmp(set1, "]a-z") == 0 && strcmp(set2, "!  ") == 0
              && dval == 99 && n2 == 22);
    }

    /* Literal %% skip leading spaces + %n value */
    {
        int val = 0;
        int pos = -1;

        CHECK(run_scan("   %42", &err, "%%%d%n", &val, &pos) == 1 && val == 42 && pos == 6);
    }

    /* POSIX %m dynamic allocation (%ms, %mc, %m[...], suppressed %*ms, failure no leak) */
    {
        char *ms = NULL;
        char *mc = NULL;
        char *mb = NULL;
        char *untouched = (char *)(uintptr_t)0x1234;

        CHECK(run_scan(
            "  skipme  alpha XY 12345z",
            &err, "%*ms %ms %2mc %m[0-9]", &ms, &mc, &mb
        ) == 3 && err == 0);
        CHECK(ms != NULL && strcmp(ms, "alpha") == 0);
        CHECK(mc != NULL && memcmp(mc, "XY", 2) == 0);
        CHECK(mb != NULL && strcmp(mb, "12345") == 0);
        free(ms);
        free(mc);
        free(mb);
        ms = mc = mb = NULL;
        CHECK(run_scan("alpha XY", &err, "%ms%2mc", &ms, &mc) == 2 && err == 0);
        CHECK(ms != NULL && strcmp(ms, "alpha") == 0);
        CHECK(mc != NULL && memcmp(mc, " X", 2) == 0);
        free(ms);
        free(mc);

        /* Huge %mc width on short input must fail with EOF, not ENOMEM */
        CHECK(run_scan("abc", &err, "%1000000000mc", &untouched) == -1
              && err == 0 && untouched == (char *)(uintptr_t)0x1234);

        /* Failed %m[...] leaves output pointer untouched and frees temp buffer */
        CHECK(run_scan("zzz", &err, "%m[0-9]", &untouched) == 0
              && untouched == (char *)(uintptr_t)0x1234);
    }

    /* Wide conversions %lc, %ls, %l[...], %mls with UTF-8 */
    {
        wchar_t wc[3] = {0};
        wchar_t ws[16] = {0};
        wchar_t *mw = NULL;
        /* "éa café,end" in UTF-8: \xc3\xa9 = U+00E9 */
        const char *u8 = "\xc3\xa9" "a caf\xc3\xa9,end";

        CHECK(run_scan(u8, &err, "%2lc %ls", wc, ws) == 2 && err == 0);
        CHECK(wc[0] == 0x00E9 && wc[1] == L'a' && wcscmp(ws, L"caf\x00e9,end") == 0);

        CHECK(run_scan(u8, &err, "%*s %ml[^,]", &mw) == 1 && err == 0);
        CHECK(mw != NULL && wcscmp(mw, L"caf\x00e9") == 0);
        free(mw);

        /* Invalid UTF-8 triggers EILSEQ */
        CHECK(run_scan("\xff\xfe", &err, "%ls", ws) == -1 && err == EILSEQ);
    }

    /* POSIX numbered positional arguments %n$ */
    {
        int second = 0;
        char *first = NULL;
        double third = 0.0;
        int npos = 0;

        CHECK(run_scan(
            "hello 42 2.5",
            &err, "%2$ms %1$d %3$lf%4$n", &second, &first, &third, &npos
        ) == 3 && err == 0);
        CHECK(second == 42 && first != NULL && strcmp(first, "hello") == 0
              && third == 2.5 && npos == 12);
        free(first);

        /* Mixed positional/sequential or gaps rejected with EINVAL */
        CHECK(run_scan("1 2", &err, "%2$d %d", &second, &npos) == -1 && err == EINVAL);
        CHECK(run_scan("1", &err, "%2$d", &second) == -1 && err == EINVAL);
    }

    /* Exact ISO C17 EOF vs 0 return semantics */
    {
        int x = 77;
        int pos = -1;

        CHECK(run_scan("", &err, "%d", &x) == -1 && x == 77);
        CHECK(run_scan("   \t\n", &err, "%d", &x) == -1 && x == 77);
        CHECK(run_scan("abc", &err, "%d", &x) == 0 && x == 77);
        CHECK(run_scan("123", &err, "%*d %d", &x) == 0 && x == 77);
        CHECK(run_scan("", &err, "%n", &pos) == 0 && pos == 0);
        CHECK(run_scan("", &err, "%n%d", &pos, &x) == -1 && pos == 0 && x == 77);
        CHECK(run_scan("", &err, "a") == -1);
        CHECK(run_scan("b", &err, "a") == 0);
    }
    return true;
}

static bool test_memstream_core(void)
{
    int err = 0;

    /* 1. fmemopen: caller buffer in r, w, w+, a+, rb, size == 0, ENOSPC, EINVAL */
    {
        char buf[16] = "hello\0world";
        uint8_t out[16] = {0};
        struct micros_fmem_state *st;

        /* Invalid modes and buf==NULL without '+' */
        CHECK(micros_fmem_create(buf, sizeof(buf), "x", &err) == NULL && err == EINVAL);
        CHECK(micros_fmem_create(buf, sizeof(buf), "r++", &err) == NULL && err == EINVAL);
        CHECK(micros_fmem_create(NULL, 16, "r", &err) == NULL && err == EINVAL);
        CHECK(micros_fmem_create(NULL, 16, "w", &err) == NULL && err == EINVAL);

        /* Mode "r" reads past embedded NUL up to full size */
        st = micros_fmem_create(buf, 11, "r", &err);
        CHECK(st != NULL && err == 0);
        CHECK(micros_fmem_seek(st, 0, MICROS_MEM_SEEK_END, &err) == 11);
        CHECK(micros_fmem_seek(st, 0, MICROS_MEM_SEEK_SET, &err) == 0);
        CHECK(micros_fmem_read(st, out, 16) == 11 && memcmp(out, "hello\0world", 11) == 0);
        CHECK(micros_fmem_read(st, out, 4) == 0);
        CHECK(micros_fmem_seek(st, -1, MICROS_MEM_SEEK_SET, &err) == -1 && err == EINVAL);
        CHECK(micros_fmem_seek(st, 12, MICROS_MEM_SEEK_SET, &err) == -1 && err == EINVAL);
        CHECK(micros_fmem_close(st) == 0);

        /* Mode "a+" starts at first NUL byte, appends even after seek */
        memset(buf, 'X', sizeof(buf));
        memcpy(buf, "hi\0zzz", 6);
        st = micros_fmem_create(buf, 8, "a+", &err);
        CHECK(st != NULL && micros_fmem_seek(st, 0, MICROS_MEM_SEEK_CUR, &err) == 2);
        CHECK(micros_fmem_seek(st, 0, MICROS_MEM_SEEK_SET, &err) == 0);
        CHECK(micros_fmem_write(st, (const uint8_t *)"!?", 2, &err) == 2);
        CHECK(micros_fmem_flush(st) == 0 && strcmp(buf, "hi!?") == 0);
        /* Fill to cap and hit ENOSPC */
        CHECK(micros_fmem_write(st, (const uint8_t *)"123456", 6, &err) == 4);
        CHECK(micros_fmem_write(st, (const uint8_t *)"56", 2, &err) == -1 && err == ENOSPC);
        CHECK(micros_fmem_close(st) == 0);

        /* Mode "w+" with buf == NULL auto-allocates and starts with len=0 */
        st = micros_fmem_create(NULL, 10, "w+", &err);
        CHECK(st != NULL && micros_fmem_read(st, out, 4) == 0);
        CHECK(micros_fmem_write(st, (const uint8_t *)"abcde", 5, &err) == 5);
        CHECK(micros_fmem_seek(st, 1, MICROS_MEM_SEEK_SET, &err) == 1);
        CHECK(micros_fmem_write(st, (const uint8_t *)"Z", 1, &err) == 1);
        CHECK(micros_fmem_flush(st) == 0);
        CHECK(micros_fmem_seek(st, 0, MICROS_MEM_SEEK_SET, &err) == 0);
        CHECK(micros_fmem_read(st, out, 10) == 5 && memcmp(out, "aZcde", 5) == 0);
        CHECK(micros_fmem_close(st) == 0);

        /* size == 0 is allowed by POSIX.1-2024 */
        st = micros_fmem_create(NULL, 0, "r+", &err);
        CHECK(st != NULL && micros_fmem_read(st, out, 1) == 0);
        CHECK(micros_fmem_write(st, (const uint8_t *)"a", 1, &err) == -1 && err == ENOSPC);
        CHECK(micros_fmem_seek(st, 0, MICROS_MEM_SEEK_SET, &err) == 0);
        CHECK(micros_fmem_close(st) == 0);
    }

    /* 2. open_memstream: growth, backward seek + flush NUL + restore, forward seek zero-fill */
    {
        char *mbuf = NULL;
        size_t msz = 99;
        struct micros_mstream_state *ms;

        CHECK(micros_mstream_create(NULL, &msz, &err) == NULL && err == EINVAL);
        /* Create does not mutate outputs until flush; destroy frees buffer without leak */
        ms = micros_mstream_create(&mbuf, &msz, &err);
        CHECK(ms != NULL && mbuf == NULL && msz == 99);
        micros_mstream_destroy(ms);
        CHECK(mbuf == NULL && msz == 99);

        ms = micros_mstream_create(&mbuf, &msz, &err);
        CHECK(ms != NULL && micros_mstream_flush(ms) == 0 && mbuf != NULL && msz == 0);

        CHECK(micros_mstream_write(ms, (const uint8_t *)"hello world", 11, &err) == 11);
        CHECK(micros_mstream_flush(ms) == 0 && msz == 11 && strcmp(mbuf, "hello world") == 0);

        /* Backward seek + flush NUL-terminates; ftell (seek CUR 0) & invalid seek preserve NUL */
        CHECK(micros_mstream_seek(ms, 5, MICROS_MEM_SEEK_SET, &err) == 5);
        CHECK(micros_mstream_flush(ms) == 0 && msz == 5 && strcmp(mbuf, "hello") == 0);
        CHECK(micros_mstream_seek(ms, 0, MICROS_MEM_SEEK_CUR, &err) == 5
              && mbuf[5] == '\0' && strcmp(mbuf, "hello") == 0);
        CHECK(micros_mstream_seek(ms, -1, MICROS_MEM_SEEK_SET, &err) == -1 && err == EINVAL
              && mbuf[5] == '\0' && strcmp(mbuf, "hello") == 0);
        CHECK(micros_mstream_seek(ms, 0, MICROS_MEM_SEEK_END, &err) == 11);
        CHECK(micros_mstream_flush(ms) == 0 && msz == 11 && strcmp(mbuf, "hello world") == 0);

        /* Forward seek past len + flush without write keeps *sizep == len */
        CHECK(micros_mstream_seek(ms, 20, MICROS_MEM_SEEK_SET, &err) == 20);
        CHECK(micros_mstream_flush(ms) == 0 && msz == 11 && strcmp(mbuf, "hello world") == 0);

        /* Writing at pos > len zero-fills [11..19] */
        CHECK(micros_mstream_write(ms, (const uint8_t *)"XY", 2, &err) == 2);
        CHECK(micros_mstream_flush(ms) == 0 && msz == 22);
        CHECK(memcmp(mbuf, "hello world", 11) == 0);
        for (size_t k = 11; k < 20; ++k) {
            CHECK(mbuf[k] == '\0');
        }
        CHECK(mbuf[20] == 'X' && mbuf[21] == 'Y' && mbuf[22] == '\0');

        /* Grow well past initial 64-byte capacity */
        {
            uint8_t chunk[200];

            memset(chunk, 'A', sizeof(chunk));
            CHECK(micros_mstream_write(ms, chunk, sizeof(chunk), &err) == 200);
        }
        CHECK(micros_mstream_close(ms) == 0);
        CHECK(msz == 222 && mbuf[22] == 'A' && mbuf[221] == 'A' && mbuf[222] == '\0');
        free(mbuf);
    }
    return true;
}

static bool test_review_regressions(void)
{
    int err = 0;

    /* Finding 3: %% does not count as a completed conversion before subsequent EOF */
    {
        int x = 55;

        CHECK(run_scan("%", &err, "%%%d", &x) == -1 && x == 55);
        CHECK(run_scan("%", &err, "%%") == 0);
        CHECK(run_scan("x", &err, "%%") == 0);
    }

    /* Finding 4: UTF-8 wide field widths (%4ls, %3ls) and non-ASCII %l[...] scansets */
    {
        struct test_cursor cur;
        wchar_t ws[16] = {0};

        CHECK(run_scan("caf\xc3\xa9", &err, "%4ls", ws) == 1 && err == 0
              && wcscmp(ws, L"caf\x00e9") == 0);
        CHECK(run_scan_ex("caf\xc3\xa9", 5, true, 1U, &cur, &err, "%3ls", ws) == 1 && err == 0
              && wcscmp(ws, L"caf") == 0 && tc_getc(&cur) == 0xc3 && tc_getc(&cur) == 0xa9);

        /* Non-ASCII positive scanset [café] must reject è (0xc3 0xa8) and leave both bytes unread */
        CHECK(run_scan_ex("caf\xc3\xa8", 5, true, 4U, &cur, &err, "%l[caf\xc3\xa9]", ws) == 1
              && err == 0 && !cur.pushback_violation && wcscmp(ws, L"caf") == 0
              && tc_getc(&cur) == 0xc3 && tc_getc(&cur) == 0xa8);

        /* Non-ASCII negated scanset [^é] must accept è and stop before é */
        CHECK(run_scan_ex("\xc3\xa8\xc3\xa9", 4, true, 4U, &cur, &err, "%l[^\xc3\xa9]", ws) == 1
              && err == 0 && !cur.pushback_violation && wcscmp(ws, L"\x00e8") == 0
              && tc_getc(&cur) == 0xc3 && tc_getc(&cur) == 0xa9);
    }

    /* Finding 5: narrow signed/unsigned integer overflow clamping + ERANGE, float ERANGE */
    {
        signed char sc = 0;
        short sh = 0;
        int iv = 0;
        unsigned char uc = 0;
        unsigned short us = 0;
        unsigned int uv = 0;
        float fv = 0.0f;
        double dv = 0.0;

        CHECK(run_scan("999", &err, "%hhd", &sc) == 1 && err == ERANGE && sc == SCHAR_MAX);
        CHECK(run_scan("-999", &err, "%hhd", &sc) == 1 && err == ERANGE && sc == SCHAR_MIN);
        CHECK(run_scan("-128", &err, "%hhd", &sc) == 1 && err == 0 && sc == SCHAR_MIN);
        CHECK(run_scan("99999", &err, "%hd", &sh) == 1 && err == ERANGE && sh == SHRT_MAX);
        CHECK(run_scan("-99999", &err, "%hd", &sh) == 1 && err == ERANGE && sh == SHRT_MIN);
        CHECK(run_scan("5000000000", &err, "%d", &iv) == 1 && err == ERANGE && iv == INT_MAX);
        CHECK(run_scan("-5000000000", &err, "%d", &iv) == 1 && err == ERANGE && iv == INT_MIN);
        CHECK(run_scan("99999999999999999999", &err, "%d", &iv) == 1 && err == ERANGE && iv == INT_MAX);
        CHECK(run_scan("-99999999999999999999", &err, "%d", &iv) == 1 && err == ERANGE && iv == INT_MIN);
        CHECK(run_scan("300", &err, "%hhu", &uc) == 1 && err == ERANGE && uc == UCHAR_MAX);
        CHECK(run_scan("-1", &err, "%hhu", &uc) == 1 && err == 0 && uc == UCHAR_MAX);
        CHECK(run_scan("70000", &err, "%hu", &us) == 1 && err == ERANGE && us == USHRT_MAX);
        CHECK(run_scan("5000000000", &err, "%u", &uv) == 1 && err == ERANGE && uv == UINT_MAX);
        CHECK(run_scan("1e50", &err, "%f", &fv) == 1 && err == ERANGE && isinf(fv));
        CHECK(run_scan("1e500", &err, "%lf", &dv) == 1 && err == ERANGE && isinf(dv));
    }

    /* Finding 7: fmemopen forward seek + write zero-fill, non-update w NUL, a without NUL */
    {
        char buf[16];
        uint8_t out[16];
        struct micros_fmem_state *st;

        memset(buf, 'Q', sizeof(buf));
        st = micros_fmem_create(buf, sizeof(buf), "w+", &err);
        CHECK(st != NULL);
        CHECK(micros_fmem_seek(st, 5, MICROS_MEM_SEEK_SET, &err) == 5);
        CHECK(micros_fmem_write(st, (const uint8_t *)"AB", 2, &err) == 2);
        CHECK(micros_fmem_flush(st) == 0);
        CHECK(micros_fmem_seek(st, 0, MICROS_MEM_SEEK_SET, &err) == 0);
        CHECK(micros_fmem_read(st, out, 16) == 7);
        CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0 && out[4] == 0
              && out[5] == 'A' && out[6] == 'B' && buf[7] == '\0');
        CHECK(micros_fmem_close(st) == 0);

        /* Non-update "w" writes NUL at pos on flush */
        memset(buf, 'R', sizeof(buf));
        st = micros_fmem_create(buf, sizeof(buf), "w", &err);
        CHECK(st != NULL && micros_fmem_write(st, (const uint8_t *)"abc", 3, &err) == 3);
        CHECK(micros_fmem_flush(st) == 0 && strcmp(buf, "abc") == 0);
        CHECK(micros_fmem_close(st) == 0);

        /* "a" with no NUL in buffer starts at cap -> write returns ENOSPC */
        memset(buf, 'N', 4);
        st = micros_fmem_create(buf, 4, "a", &err);
        CHECK(st != NULL && micros_fmem_seek(st, 0, MICROS_MEM_SEEK_CUR, &err) == 4);
        CHECK(micros_fmem_write(st, (const uint8_t *)"x", 1, &err) == -1 && err == ENOSPC);
        CHECK(micros_fmem_close(st) == 0);
    }

    /* Finding 10a + Optional 2: reject %1$*d and %hhC / %lS */
    {
        int x = 0;

        CHECK(run_scan("123", &err, "%1$*d", &x) == -1 && err == EINVAL);
        CHECK(run_scan("a", &err, "%hhC", &x) == -1 && err == EINVAL);
        CHECK(run_scan("a", &err, "%lS", &x) == -1 && err == EINVAL);
    }

    /* Dynamic heap growth: sc_tok_push > 64 bytes and %ms/%m[...]/%mls > 32 items */
    {
        char big_float[128];
        char big_word[80];
        double d = 0.0;
        char *ms = NULL;
        char *mb = NULL;
        wchar_t *mw = NULL;

        memset(big_float, '0', 80);
        memcpy(big_float + 80, "1.5", 4);
        CHECK(run_scan(big_float, &err, "%lf", &d) == 1 && err == 0 && d == 1.5);

        memset(big_word, 'a', 60);
        big_word[60] = '\0';
        CHECK(run_scan(big_word, &err, "%ms", &ms) == 1 && ms != NULL && strlen(ms) == 60);
        CHECK(run_scan(big_word, &err, "%m[a-z]", &mb) == 1 && mb != NULL && strlen(mb) == 60);
        CHECK(run_scan(big_word, &err, "%mls", &mw) == 1 && mw != NULL && wcslen(mw) == 60);
        free(ms);
        free(mb);
        free(mw);
    }

    /* Pure-integer IEEE binary64 -> binary128 -> binary64 round-trip for RV64 %Lf */
    {
        static const uint64_t samples[] = {
            UINT64_C(0x0000000000000000), /* +0.0 */
            UINT64_C(0x8000000000000000), /* -0.0 */
            UINT64_C(0x0000000000000001), /* smallest subnormal 2^-1074 */
            UINT64_C(0x800fffffffffffff), /* largest negative subnormal */
            UINT64_C(0x3ff8000000000000), /* 1.5 */
            UINT64_C(0x4008000000000000), /* 3.0 */
            UINT64_C(0xc00921fb54442d18), /* -pi */
            UINT64_C(0x7ff0000000000000), /* +inf */
            UINT64_C(0xfff0000000000000), /* -inf */
            UINT64_C(0x7ff8000000000000), /* qNaN */
        };

        for (size_t k = 0; k < sizeof(samples) / sizeof(samples[0]); ++k) {
            uint64_t lo = 0;
            uint64_t hi = 0;
            uint64_t back;

            micros_fpfmt_f64_to_f128_bits(samples[k], &lo, &hi);
            back = micros_fpfmt_f128_to_f64_bits(lo, hi);
            CHECK(back == samples[k]);
        }
    }
    return true;
}

int main(void)
{
    if (!test_scanf_integers_and_pointers()
        || !test_scanf_floats()
        || !test_scanf_strings_scansets_m_wide_and_pos()
        || !test_memstream_core()
        || !test_review_regressions()) {
        return 1;
    }
    return 0;
}
