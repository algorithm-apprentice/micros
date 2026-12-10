#include "lib/posix/posix_memstream_core.h"
#include "lib/posix/posix_wstdio_core.h"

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

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            return 1;                                                            \
        }                                                                        \
    } while (0)

struct wbuf_sink {
    wchar_t buf[256];
    size_t len;
    size_t cap;
};

static int wbuf_putwc(void *ctx, wchar_t wc)
{
    struct wbuf_sink *s = (struct wbuf_sink *)ctx;

    if (s->len + 1U >= s->cap) {
        return -1;
    }
    s->buf[s->len++] = wc;
    s->buf[s->len] = L'\0';
    return 0;
}

static int run_wprintf_buf(
    struct wbuf_sink *s,
    bool utf8,
    int *err_out,
    const wchar_t *fmt,
    ...
)
{
    struct micros_wprintf_ops ops = {
        .ctx = s, .putwc_fn = wbuf_putwc, .utf8 = utf8, .fenv = NULL,
    };
    va_list ap;
    int rc;

    s->len = 0;
    s->buf[0] = L'\0';
    va_start(ap, fmt);
    rc = micros_wprintf_run(&ops, fmt, ap, err_out);
    va_end(ap);
    return rc;
}

struct wstr_src {
    const wchar_t *start;
    const wchar_t *cur;
};

static int64_t wstr_getwc(void *ctx)
{
    struct wstr_src *src = (struct wstr_src *)ctx;

    if (*src->cur == L'\0') {
        return -1;
    }
    return (int64_t)(uint32_t)(*src->cur++);
}

static int64_t wstr_ungetwc(void *ctx, wchar_t wc)
{
    struct wstr_src *src = (struct wstr_src *)ctx;

    if (src->cur <= src->start) {
        return -1;
    }
    --src->cur;
    return (int64_t)(uint32_t)wc;
}

static int run_wscanf_str(
    struct wstr_src *src,
    bool utf8,
    int *err_out,
    const wchar_t *fmt,
    ...
)
{
    struct micros_fenv_state fenv = {0};
    struct micros_wscanf_ops ops = {
        .ctx = src, .getwc_fn = wstr_getwc, .ungetwc_fn = wstr_ungetwc,
        .utf8 = utf8, .fenv = &fenv,
    };
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = micros_wscanf_run(&ops, fmt, ap, err_out);
    va_end(ap);
    return rc;
}

static int test_wmstream(void)
{
    wchar_t *buf = NULL;
    size_t sz = 99;
    int err = 0;
    struct micros_wmstream_state *st;

    CHECK(micros_wmstream_create(NULL, &sz, &err) == NULL && err == EINVAL);
    CHECK(micros_wmstream_create(&buf, NULL, &err) == NULL && err == EINVAL);

    st = micros_wmstream_create(&buf, &sz, &err);
    CHECK(st != NULL && err == 0);
    CHECK(micros_wmstream_flush(st) == 0 && buf != NULL && sz == 0 && buf[0] == L'\0');

    /* Write > 32 wchars including embedded NUL and non-ASCII codepoints (no multibyte encoding!) */
    for (int i = 0; i < 40; ++i) {
        wchar_t wc = (i == 5) ? L'\0' : (wchar_t)(0x03B1 + i);

        CHECK(micros_wmstream_putwc(st, wc, &err) == 0);
    }
    CHECK(micros_wmstream_flush(st) == 0 && sz == 40 && buf[40] == L'\0');
    CHECK(buf[0] == (wchar_t)0x03B1 && buf[5] == L'\0' && buf[39] == (wchar_t)(0x03B1 + 39));

    /* Seek back to 4, flush -> publishes size 4 and buf[4] == L'\0', preserving original buf[4]! */
    CHECK(micros_wmstream_seek(st, 4, MICROS_MEM_SEEK_SET, &err) == 4);
    CHECK(micros_wmstream_flush(st) == 0 && sz == 4 && buf[4] == L'\0');

    /* Seek forward to END -> restores original buf[4] == 0x03B5! */
    CHECK(micros_wmstream_seek(st, 0, MICROS_MEM_SEEK_END, &err) == 40);
    CHECK(micros_wmstream_flush(st) == 0 && sz == 40 && buf[4] == (wchar_t)(0x03B1 + 4));

    /* Seek past end (hole zero-fill) and write one wchar */
    CHECK(micros_wmstream_seek(st, 3, MICROS_MEM_SEEK_CUR, &err) == 43);
    CHECK(micros_wmstream_putwc(st, L'Z', &err) == 0);
    CHECK(micros_wmstream_flush(st) == 0 && sz == 44);
    CHECK(buf[40] == L'\0' && buf[41] == L'\0' && buf[42] == L'\0' && buf[43] == L'Z' && buf[44] == L'\0');

    /* Negative seek and invalid whence fail cleanly */
    err = 0;
    CHECK(micros_wmstream_seek(st, -50, MICROS_MEM_SEEK_CUR, &err) == -1 && err == EINVAL);
    err = 0;
    CHECK(micros_wmstream_seek(st, 0, 99, &err) == -1 && err == EINVAL);
    err = 0;
    CHECK(micros_wmstream_seek(st, INT64_MAX, MICROS_MEM_SEEK_SET, &err) == -1 && err == EOVERFLOW);

    CHECK(micros_wmstream_close(st) == 0);
    CHECK(sz == 44 && buf[43] == L'Z');
    free(buf);

    /* Destroy path frees buffer cleanly (EMFILE cleanup simulation) */
    st = micros_wmstream_create(&buf, &sz, &err);
    CHECK(st != NULL);
    CHECK(micros_wmstream_putwc(st, L'X', &err) == 0);
    micros_wmstream_destroy(st);
    return 0;
}

static int test_wprintf(void)
{
    struct wbuf_sink s = {.cap = 256};
    int err = 0;
    int n_int = 0;
    long n_long = 0;
    signed char n_sc = 0;

    /* Integers, flags, precision, length modifiers, pointer, %n */
    CHECK(run_wprintf_buf(&s, true, &err, L"%+06d|%#x|%#o|%.0d|%llu|%p|%n",
                          -42, 0x2aU, 075U, 0, (unsigned long long)UINT64_MAX, (void *)0, &n_int) > 0);
    CHECK(err == 0 && n_int == (int)s.len);
    CHECK(wcscmp(s.buf, L"-00042|0x2a|075||18446744073709551615|0x0|") == 0);

    CHECK(run_wprintf_buf(&s, true, &err, L"%hhd %hd %lld %jd %zu%hhn%ln",
                          (int)(signed char)-5, (int)(short)-300, (long long)INT64_MIN,
                          (intmax_t)12345, (size_t)99, &n_sc, &n_long) > 0);
    CHECK(n_sc == (signed char)s.len && n_long == (long)s.len);
    CHECK(wcscmp(s.buf, L"-5 -300 -9223372036854775808 12345 99") == 0);

    /* Floating point (%f, %e, %g, %a, %Lf) */
    CHECK(run_wprintf_buf(&s, true, &err, L"%.2f|%.1e|%g|%.1a|%.2Lf",
                          3.25, 1500.0, 0.5, 1.5, (long double)2.5L) > 0);
    CHECK(wcscmp(s.buf, L"3.25|1.5e+03|0.5|0x1.8p+0|2.50") == 0);

    /* Wide/narrow char & string, UTF-8 decoding, precision stopping before invalid bytes, EILSEQ */
    CHECK(run_wprintf_buf(&s, true, &err, L"[%-4ls][%4.2s][%lc][%c][%C][%S]",
                          L"hi", "a\xCE\xB1\xFF", (uint32_t)0x03B2, 'Z', (uint32_t)0x20AC, L"ok") > 0);
    CHECK(err == 0);
    {
        wchar_t expected[] = {
            L'[', L'h', L'i', L' ', L' ', L']',
            L'[', L' ', L' ', L'a', (wchar_t)0x03B1, L']',
            L'[', (wchar_t)0x03B2, L']',
            L'[', L'Z', L']',
            L'[', (wchar_t)0x20AC, L']',
            L'[', L'o', L'k', L']', L'\0',
        };
        CHECK(wcscmp(s.buf, expected) == 0);
    }

    /* Invalid multibyte %s and non-ASCII narrow %c in UTF-8 fail EILSEQ */
    CHECK(run_wprintf_buf(&s, true, &err, L"%s", "\xFF") == -1 && err == EILSEQ);
    CHECK(run_wprintf_buf(&s, true, &err, L"%c", 0x80) == -1 && err == EILSEQ);
    /* In C locale, narrow %c 0x80 succeeds as raw byte */
    CHECK(run_wprintf_buf(&s, false, &err, L"%c", 0x80) == 1 && s.buf[0] == (wchar_t)0x80);

    /* Positional arguments %m$ and dynamic width/precision *m$ */
    CHECK(run_wprintf_buf(&s, true, &err, L"%2$*1$.*3$d %2$#x %4$ls", 6, 42, 4, L"pos") > 0);
    CHECK(wcscmp(s.buf, L"  0042 0x2a pos") == 0);

    /* Negative dynamic width sets left align; negative dynamic precision disables precision */
    CHECK(run_wprintf_buf(&s, true, &err, L"[%*.*d]", -5, -1, 7) == 7);
    CHECK(wcscmp(s.buf, L"[7    ]") == 0);

    /* Mixed positional + sequential or holes fail EINVAL */
    CHECK(run_wprintf_buf(&s, true, &err, L"%1$d %d", 1, 2) == -1 && err == EINVAL);
    CHECK(run_wprintf_buf(&s, true, &err, L"%2$d", 1, 2) == -1 && err == EINVAL);
    CHECK(run_wprintf_buf(&s, true, &err, L"%1$d %1$ls", 1) == -1 && err == EINVAL);

    /* Overflow sink returns -1 */
    s.cap = 4;
    CHECK(run_wprintf_buf(&s, true, &err, L"abcdef") == -1);
    return 0;
}

static int test_wscanf(void)
{
    int err = 0;

    /* 1. Integers, octal/hex/auto, pointers, %n, suppression, %% */
    {
        struct wstr_src src = {L"  -42 077 0x2a 0x100 (nil) 999 % 12", NULL};
        int d = 0, i_oct = 0, i_hex = 0, consumed = 0, last = 0;
        void *p1 = NULL, *p2 = (void *)0x1;

        src.cur = src.start;
        CHECK(run_wscanf_str(&src, true, &err, L"%d %i %i %p %p %*d %% %n%d",
                             &d, &i_oct, &i_hex, &p1, &p2, &consumed, &last) == 6);
        CHECK(d == -42 && i_oct == 077 && i_hex == 0x2a
              && p1 == (void *)0x100 && p2 == NULL && consumed == 33 && last == 12);
    }

    /* 2. Floating-point (float, double, long double, hex float, inf, nan) */
    {
        struct wstr_src src = {L" -3.5 0x1.8p+2 2.25e+1 -infinity NaN(abc)", NULL};
        float f = 0.0f;
        double d = 0.0;
        long double ld = 0.0L;
        double infv = 0.0, nanv = 0.0;

        src.cur = src.start;
        CHECK(run_wscanf_str(&src, true, &err, L"%f %lf %Lf %lf %lf",
                             &f, &d, &ld, &infv, &nanv) == 5);
        CHECK(f == -3.5f && d == 6.0 && ld == 22.5L && isinf(infv) && infv < 0.0 && isnan(nanv));
    }

    /* 3. Wide & narrow strings, chars, scansets, UTF-8 encoding, %m dynamic alloc */
    {
        wchar_t in_ws[] = {
            L' ', L' ', (wchar_t)0x03B1, (wchar_t)0x03B2, L' ',
            L'x', L'y', L'z', L'1', L'2', L',', L'a', L']', L'b', L'!', L'\0',
        };
        struct wstr_src src = {in_ws, in_ws};
        char mb_s[16] = {0};
        wchar_t *w_m = NULL;
        char *c_m = NULL;
        wchar_t c2[2] = {0};

        CHECK(run_wscanf_str(&src, true, &err, L"%s %ml[a-z] %2lc %m[],0-9a-z]",
                             mb_s, &w_m, c2, &c_m) == 4);
        CHECK(strcmp(mb_s, "\xCE\xB1\xCE\xB2") == 0);
        CHECK(w_m != NULL && wcscmp(w_m, L"xyz") == 0);
        CHECK(c2[0] == L'1' && c2[1] == L'2');
        CHECK(c_m != NULL && strcmp(c_m, ",a]b") == 0);
        CHECK(*src.cur == L'!');
        free(w_m);
        free(c_m);
    }

    /* 4. Positional %m$ in wscanf */
    {
        struct wstr_src src = {L"hello 77", NULL};
        int num = 0;
        wchar_t word[16] = {0};

        src.cur = src.start;
        CHECK(run_wscanf_str(&src, true, &err, L"%2$ls %1$d", &num, word) == 2);
        CHECK(num == 77 && wcscmp(word, L"hello") == 0);
    }

    /* 5. EOF vs 0 matching failure, width limit, EILSEQ in C locale */
    {
        int x = 123;
        struct wstr_src empty = {L"   ", NULL};
        struct wstr_src bad = {L"abc", NULL};
        wchar_t non_ascii[] = {(wchar_t)0x03B1, L'\0'};
        struct wstr_src na = {non_ascii, non_ascii};
        char mb[8];

        empty.cur = empty.start;
        CHECK(run_wscanf_str(&empty, true, &err, L"%d", &x) == -1 && x == 123);
        bad.cur = bad.start;
        CHECK(run_wscanf_str(&bad, true, &err, L"%d", &x) == 0 && *bad.cur == L'a');
        CHECK(run_wscanf_str(&na, false, &err, L"%s", mb) == -1 && err == EILSEQ);
    }

    /* 6. Integer overflow sets ERANGE and saturates */
    {
        struct wstr_src ov = {L"99999999999999999999999999", NULL};
        long long v = 0;

        ov.cur = ov.start;
        err = 0;
        CHECK(run_wscanf_str(&ov, true, &err, L"%lld", &v) == 1 && v == LLONG_MAX && err == ERANGE);
    }
    return 0;
}

int main(void)
{
    if (test_wmstream() != 0) return 1;
    if (test_wprintf() != 0) return 1;
    if (test_wscanf() != 0) return 1;
    return 0;
}
