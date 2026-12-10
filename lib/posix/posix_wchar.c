#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_wchar_core.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>

_Static_assert(sizeof(wchar_t) == sizeof(int32_t), "wchar_t must be 32-bit");
_Static_assert(sizeof(wint_t) == sizeof(uint32_t), "wint_t must be 32-bit");
_Static_assert(sizeof(mbstate_t) == sizeof(struct micros_mbstate), "mbstate_t layout");

static mbstate_t pw_internal_mbrtowc_state;
static mbstate_t pw_internal_wcrtomb_state;
static mbstate_t pw_internal_mbrlen_state;
static mbstate_t pw_internal_mbsrtowcs_state;
static mbstate_t pw_internal_mbsnrtowcs_state;
static mbstate_t pw_internal_wcsrtombs_state;
static mbstate_t pw_internal_wcsnrtombs_state;

static void pw_state_to_core(const mbstate_t *src, struct micros_mbstate *dst)
{
    if (src == NULL) {
        *dst = (struct micros_mbstate){0};
        return;
    }
    dst->codepoint = src->__codepoint;
    dst->expected = src->__expected;
    dst->seen = src->__seen;
    dst->min_bytes = src->__min_bytes;
    dst->reserved = src->__reserved;
}

static void pw_state_from_core(const struct micros_mbstate *src, mbstate_t *dst)
{
    if (dst == NULL) {
        return;
    }
    dst->__codepoint = src->codepoint;
    dst->__expected = src->expected;
    dst->__seen = src->seen;
    dst->__min_bytes = src->min_bytes;
    dst->__reserved = src->reserved;
}

int mbsinit(const mbstate_t *ps)
{
    struct micros_mbstate core;

    if (ps == NULL) {
        return 1;
    }
    pw_state_to_core(ps, &core);
    return micros_mbsinit_core(&core) ? 1 : 0;
}

wint_t btowc(int c)
{
    if (c == EOF) {
        return WEOF;
    }
    if (micros_posix_locale_is_utf8()) {
        return (unsigned char)c < 0x80U ? (wint_t)(unsigned char)c : WEOF;
    }
    return (wint_t)(unsigned char)c;
}

int wctob(wint_t c)
{
    if (c == WEOF) {
        return EOF;
    }
    if (micros_posix_locale_is_utf8()) {
        return c < 0x80U ? (int)c : EOF;
    }
    return c <= 0xFFU ? (int)c : EOF;
}

size_t mbrtowc(
    wchar_t *restrict pwc,
    const char *restrict s,
    size_t n,
    mbstate_t *restrict ps
)
{
    struct micros_mbstate core;
    int32_t wc = 0;
    int err = 0;
    size_t rc;

    if (ps == NULL) {
        ps = &pw_internal_mbrtowc_state;
    }
    pw_state_to_core(ps, &core);
    rc = micros_mbrtowc_core(&wc, s, n, &core, micros_posix_locale_is_utf8(), &err);
    pw_state_from_core(&core, ps);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
        return (size_t)-1;
    }
    if (rc != (size_t)-2 && s != NULL && pwc != NULL) {
        *pwc = (wchar_t)wc;
    }
    return rc;
}

size_t mbrlen(const char *restrict s, size_t n, mbstate_t *restrict ps)
{
    return mbrtowc(NULL, s, n, ps != NULL ? ps : &pw_internal_mbrlen_state);
}

size_t wcrtomb(char *restrict s, wchar_t wc, mbstate_t *restrict ps)
{
    struct micros_mbstate core;
    int err = 0;
    size_t rc;

    if (ps == NULL) {
        ps = &pw_internal_wcrtomb_state;
    }
    pw_state_to_core(ps, &core);
    rc = micros_wcrtomb_core(s, (int32_t)wc, &core, micros_posix_locale_is_utf8(), &err);
    pw_state_from_core(&core, ps);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
    }
    return rc;
}

size_t mbsnrtowcs(
    wchar_t *restrict dst,
    const char **restrict src,
    size_t nms,
    size_t len,
    mbstate_t *restrict ps
)
{
    struct micros_mbstate core;
    int err = 0;
    size_t rc;

    if (ps == NULL) {
        ps = &pw_internal_mbsnrtowcs_state;
    }
    pw_state_to_core(ps, &core);
    rc = micros_mbsnrtowcs_core(
        (int32_t *)dst, src, nms, len, &core, micros_posix_locale_is_utf8(), &err
    );
    pw_state_from_core(&core, ps);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
    }
    return rc;
}

size_t mbsrtowcs(
    wchar_t *restrict dst,
    const char **restrict src,
    size_t len,
    mbstate_t *restrict ps
)
{
    return mbsnrtowcs(
        dst, src, SIZE_MAX, len, ps != NULL ? ps : &pw_internal_mbsrtowcs_state
    );
}

size_t wcsnrtombs(
    char *restrict dst,
    const wchar_t **restrict src,
    size_t nwc,
    size_t len,
    mbstate_t *restrict ps
)
{
    struct micros_mbstate core;
    int err = 0;
    size_t rc;

    if (ps == NULL) {
        ps = &pw_internal_wcsnrtombs_state;
    }
    pw_state_to_core(ps, &core);
    rc = micros_wcsnrtombs_core(
        dst, (const int32_t **)src, nwc, len, &core, micros_posix_locale_is_utf8(), &err
    );
    pw_state_from_core(&core, ps);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
    }
    return rc;
}

size_t wcsrtombs(
    char *restrict dst,
    const wchar_t **restrict src,
    size_t len,
    mbstate_t *restrict ps
)
{
    return wcsnrtombs(
        dst, src, SIZE_MAX, len, ps != NULL ? ps : &pw_internal_wcsrtombs_state
    );
}

/* ---- <stdlib.h> stateless multibyte conversions ---- */

int mbtowc(wchar_t *restrict pwc, const char *restrict s, size_t n)
{
    struct micros_mbstate st = {0};
    int32_t wc = 0;
    int err = 0;
    size_t rc;

    if (s == NULL) {
        return 0; /* UTF-8 and C locales are stateless */
    }
    rc = micros_mbrtowc_core(&wc, s, n, &st, micros_posix_locale_is_utf8(), &err);
    if (rc == (size_t)-1 || rc == (size_t)-2) {
        errno = EILSEQ;
        return -1;
    }
    if (pwc != NULL) {
        *pwc = (wchar_t)wc;
    }
    return (int)rc;
}

int mblen(const char *s, size_t n)
{
    return mbtowc(NULL, s, n);
}

int wctomb(char *s, wchar_t wc)
{
    struct micros_mbstate st = {0};
    int err = 0;
    size_t rc;

    if (s == NULL) {
        return 0; /* stateless */
    }
    rc = micros_wcrtomb_core(s, (int32_t)wc, &st, micros_posix_locale_is_utf8(), &err);
    if (rc == (size_t)-1) {
        errno = err != 0 ? err : EILSEQ;
        return -1;
    }
    return (int)rc;
}

size_t mbstowcs(wchar_t *restrict pwcs, const char *restrict s, size_t n)
{
    mbstate_t st = {0};
    const char *src = s;

    return mbsrtowcs(pwcs, &src, n, &st);
}

size_t wcstombs(char *restrict s, const wchar_t *restrict pwcs, size_t n)
{
    mbstate_t st = {0};
    const wchar_t *src = pwcs;

    return wcsrtombs(s, &src, n, &st);
}

/* ---- Wide string & memory operations ---- */

size_t wcslen(const wchar_t *ws)
{
    size_t len = 0;

    while (ws[len] != L'\0') {
        ++len;
    }
    return len;
}

size_t wcsnlen(const wchar_t *ws, size_t maxlen)
{
    size_t len = 0;

    while (len < maxlen && ws[len] != L'\0') {
        ++len;
    }
    return len;
}

wchar_t *wcpcpy(wchar_t *restrict ws1, const wchar_t *restrict ws2)
{
    while ((*ws1 = *ws2) != L'\0') {
        ++ws1;
        ++ws2;
    }
    return ws1;
}

wchar_t *wcscpy(wchar_t *restrict ws1, const wchar_t *restrict ws2)
{
    (void)wcpcpy(ws1, ws2);
    return ws1;
}

wchar_t *wcpncpy(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n)
{
    size_t i = 0;

    while (i < n && ws2[i] != L'\0') {
        ws1[i] = ws2[i];
        ++i;
    }
    {
        wchar_t *end = ws1 + i;

        while (i < n) {
            ws1[i++] = L'\0';
        }
        return end;
    }
}

wchar_t *wcsncpy(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n)
{
    (void)wcpncpy(ws1, ws2, n);
    return ws1;
}

wchar_t *wcscat(wchar_t *restrict ws1, const wchar_t *restrict ws2)
{
    (void)wcpcpy(ws1 + wcslen(ws1), ws2);
    return ws1;
}

wchar_t *wcsncat(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n)
{
    wchar_t *dst = ws1 + wcslen(ws1);
    size_t i = 0;

    while (i < n && ws2[i] != L'\0') {
        dst[i] = ws2[i];
        ++i;
    }
    dst[i] = L'\0';
    return ws1;
}

int wcscmp(const wchar_t *ws1, const wchar_t *ws2)
{
    while (*ws1 != L'\0' && *ws1 == *ws2) {
        ++ws1;
        ++ws2;
    }
    if (*ws1 < *ws2) return -1;
    if (*ws1 > *ws2) return 1;
    return 0;
}

int wcsncmp(const wchar_t *ws1, const wchar_t *ws2, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (ws1[i] != ws2[i]) {
            return ws1[i] < ws2[i] ? -1 : 1;
        }
        if (ws1[i] == L'\0') {
            return 0;
        }
    }
    return 0;
}

int wcscoll(const wchar_t *ws1, const wchar_t *ws2)
{
    return wcscmp(ws1, ws2);
}

int wcscoll_l(const wchar_t *ws1, const wchar_t *ws2, locale_t locale)
{
    (void)locale;
    return wcscmp(ws1, ws2);
}

size_t wcsxfrm(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n)
{
    size_t len = wcslen(ws2);

    if (ws1 != NULL && n > 0) {
        size_t copy = len < n - 1U ? len : n - 1U;

        (void)wmemcpy(ws1, ws2, copy);
        ws1[copy] = L'\0';
    }
    return len;
}

size_t wcsxfrm_l(
    wchar_t *restrict ws1,
    const wchar_t *restrict ws2,
    size_t n,
    locale_t locale
)
{
    (void)locale;
    return wcsxfrm(ws1, ws2, n);
}

int wcscasecmp(const wchar_t *ws1, const wchar_t *ws2)
{
    for (;;) {
        wint_t c1 = towlower((wint_t)*ws1);
        wint_t c2 = towlower((wint_t)*ws2);

        if (c1 != c2) {
            return c1 < c2 ? -1 : 1;
        }
        if (c1 == 0) {
            return 0;
        }
        ++ws1;
        ++ws2;
    }
}

int wcscasecmp_l(const wchar_t *ws1, const wchar_t *ws2, locale_t locale)
{
    for (;;) {
        wint_t c1 = towlower_l((wint_t)*ws1, locale);
        wint_t c2 = towlower_l((wint_t)*ws2, locale);

        if (c1 != c2) {
            return c1 < c2 ? -1 : 1;
        }
        if (c1 == 0) {
            return 0;
        }
        ++ws1;
        ++ws2;
    }
}

int wcsncasecmp(const wchar_t *ws1, const wchar_t *ws2, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        wint_t c1 = towlower((wint_t)ws1[i]);
        wint_t c2 = towlower((wint_t)ws2[i]);

        if (c1 != c2) {
            return c1 < c2 ? -1 : 1;
        }
        if (c1 == 0) {
            return 0;
        }
    }
    return 0;
}

int wcsncasecmp_l(const wchar_t *ws1, const wchar_t *ws2, size_t n, locale_t locale)
{
    for (size_t i = 0; i < n; ++i) {
        wint_t c1 = towlower_l((wint_t)ws1[i], locale);
        wint_t c2 = towlower_l((wint_t)ws2[i], locale);

        if (c1 != c2) {
            return c1 < c2 ? -1 : 1;
        }
        if (c1 == 0) {
            return 0;
        }
    }
    return 0;
}

wchar_t *wcschr(const wchar_t *ws, wchar_t wc)
{
    for (;;) {
        if (*ws == wc) {
            return (wchar_t *)ws;
        }
        if (*ws == L'\0') {
            return NULL;
        }
        ++ws;
    }
}

wchar_t *wcsrchr(const wchar_t *ws, wchar_t wc)
{
    const wchar_t *found = NULL;

    for (;;) {
        if (*ws == wc) {
            found = ws;
        }
        if (*ws == L'\0') {
            return (wchar_t *)found;
        }
        ++ws;
    }
}

wchar_t *wcsstr(const wchar_t *restrict ws1, const wchar_t *restrict ws2)
{
    size_t nlen;

    if (*ws2 == L'\0') {
        return (wchar_t *)ws1;
    }
    nlen = wcslen(ws2);
    for (const wchar_t *p = ws1; *p != L'\0'; ++p) {
        if (*p == *ws2 && wcsncmp(p, ws2, nlen) == 0) {
            return (wchar_t *)p;
        }
    }
    return NULL;
}

size_t wcsspn(const wchar_t *ws1, const wchar_t *ws2)
{
    size_t n = 0;

    while (ws1[n] != L'\0' && wcschr(ws2, ws1[n]) != NULL) {
        ++n;
    }
    return n;
}

size_t wcscspn(const wchar_t *ws1, const wchar_t *ws2)
{
    size_t n = 0;

    while (ws1[n] != L'\0' && wcschr(ws2, ws1[n]) == NULL) {
        ++n;
    }
    return n;
}

wchar_t *wcspbrk(const wchar_t *ws1, const wchar_t *ws2)
{
    const wchar_t *p = ws1 + wcscspn(ws1, ws2);

    return *p != L'\0' ? (wchar_t *)p : NULL;
}

wchar_t *wcstok(
    wchar_t *restrict ws1,
    const wchar_t *restrict ws2,
    wchar_t **restrict ptr
)
{
    wchar_t *tok;

    if (ptr == NULL) {
        return NULL;
    }
    if (ws1 == NULL) {
        ws1 = *ptr;
    }
    if (ws1 == NULL) {
        return NULL;
    }
    ws1 += wcsspn(ws1, ws2);
    if (*ws1 == L'\0') {
        *ptr = NULL;
        return NULL;
    }
    tok = ws1;
    ws1 += wcscspn(ws1, ws2);
    if (*ws1 != L'\0') {
        *ws1 = L'\0';
        *ptr = ws1 + 1;
    } else {
        *ptr = NULL;
    }
    return tok;
}

wchar_t *wcsdup(const wchar_t *string)
{
    size_t len;
    wchar_t *copy;

    if (string == NULL) {
        errno = EINVAL;
        return NULL;
    }
    len = wcslen(string);
    if (len >= SIZE_MAX / sizeof(wchar_t)) {
        errno = ENOMEM;
        return NULL;
    }
    copy = (wchar_t *)malloc((len + 1U) * sizeof(wchar_t));
    if (copy == NULL) {
        return NULL;
    }
    return wmemcpy(copy, string, len + 1U);
}

wchar_t *wmemcpy(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        ws1[i] = ws2[i];
    }
    return ws1;
}

wchar_t *wmemmove(wchar_t *ws1, const wchar_t *ws2, size_t n)
{
    if ((uintptr_t)ws1 < (uintptr_t)ws2) {
        for (size_t i = 0; i < n; ++i) {
            ws1[i] = ws2[i];
        }
    } else if ((uintptr_t)ws1 > (uintptr_t)ws2) {
        for (size_t i = n; i > 0; --i) {
            ws1[i - 1U] = ws2[i - 1U];
        }
    }
    return ws1;
}

wchar_t *wmemset(wchar_t *ws, wchar_t wc, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        ws[i] = wc;
    }
    return ws;
}

int wmemcmp(const wchar_t *ws1, const wchar_t *ws2, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (ws1[i] != ws2[i]) {
            return ws1[i] < ws2[i] ? -1 : 1;
        }
    }
    return 0;
}

wchar_t *wmemchr(const wchar_t *ws, wchar_t wc, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (ws[i] == wc) {
            return (wchar_t *)(ws + i);
        }
    }
    return NULL;
}

/* ---- Wide numeric conversions ---- */

static int pw_digit_val(wchar_t wc)
{
    if (wc >= L'0' && wc <= L'9') return (int)(wc - L'0');
    if (wc >= L'a' && wc <= L'z') return (int)(wc - L'a') + 10;
    if (wc >= L'A' && wc <= L'Z') return (int)(wc - L'A') + 10;
    return -1;
}

static bool pw_parse_uint64(
    const wchar_t *nptr,
    wchar_t **endptr,
    int base,
    uint64_t *val_out,
    bool *neg_out,
    bool *overflow_out
)
{
    const wchar_t *p = nptr;
    bool neg = false;
    bool overflow = false;
    uint64_t acc = 0;
    size_t digits = 0;

    *val_out = 0;
    *neg_out = false;
    *overflow_out = false;
    if (base != 0 && (base < 2 || base > 36)) {
        errno = EINVAL;
        if (endptr != NULL) {
            *endptr = (wchar_t *)nptr;
        }
        return false;
    }
    while (iswspace((wint_t)*p)) {
        ++p;
    }
    if (*p == L'+') {
        ++p;
    } else if (*p == L'-') {
        neg = true;
        ++p;
    }
    if ((base == 0 || base == 16) && p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) {
        int d = pw_digit_val(p[2]);

        if (d >= 0 && d < 16) {
            base = 16;
            p += 2;
        }
    }
    if (base == 0) {
        base = (*p == L'0') ? 8 : 10;
    }
    {
        uint64_t ubase = (uint64_t)(unsigned int)base;
        uint64_t lim_q = UINT64_MAX / ubase;
        uint64_t lim_r = UINT64_MAX % ubase;

        for (;;) {
            int d = pw_digit_val(*p);

            if (d < 0 || d >= base) {
                break;
            }
            if (acc > lim_q || (acc == lim_q && (uint64_t)d > lim_r)) {
                overflow = true;
            } else {
                acc = acc * ubase + (uint64_t)d;
            }
            ++digits;
            ++p;
        }
    }
    if (digits == 0) {
        if (endptr != NULL) {
            *endptr = (wchar_t *)nptr;
        }
        return false;
    }
    if (endptr != NULL) {
        *endptr = (wchar_t *)p;
    }
    *val_out = acc;
    *neg_out = neg;
    *overflow_out = overflow;
    return true;
}

long long wcstoll(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    uint64_t acc = 0;
    bool neg = false;
    bool overflow = false;

    if (!pw_parse_uint64(nptr, endptr, base, &acc, &neg, &overflow)) {
        return 0;
    }
    if (neg) {
        uint64_t max_neg = (uint64_t)LLONG_MAX + UINT64_C(1);

        if (overflow || acc > max_neg) {
            errno = ERANGE;
            return LLONG_MIN;
        }
        return acc == max_neg ? LLONG_MIN : -(long long)acc;
    }
    if (overflow || acc > (uint64_t)LLONG_MAX) {
        errno = ERANGE;
        return LLONG_MAX;
    }
    return (long long)acc;
}

unsigned long long wcstoull(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    uint64_t acc = 0;
    bool neg = false;
    bool overflow = false;

    if (!pw_parse_uint64(nptr, endptr, base, &acc, &neg, &overflow)) {
        return 0;
    }
    if (overflow) {
        errno = ERANGE;
        return ULLONG_MAX;
    }
    return neg ? (unsigned long long)(UINT64_C(0) - acc) : (unsigned long long)acc;
}

long wcstol(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    return (long)wcstoll(nptr, endptr, base);
}

unsigned long wcstoul(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    return (unsigned long)wcstoull(nptr, endptr, base);
}

static const char *pw_extract_fp_ascii(
    const wchar_t *nptr,
    char *stack_buf,
    size_t stack_cap,
    char **heap_out,
    const wchar_t **start_out
)
{
    const wchar_t *p = nptr;
    size_t len = 0;
    char *dst;

    *heap_out = NULL;
    while (iswspace((wint_t)*p)) {
        ++p;
    }
    *start_out = p;
    while (p[len] >= 0x21 && p[len] <= 0x7E) {
        ++len;
    }
    if (len < stack_cap) {
        dst = stack_buf;
    } else {
        dst = (char *)malloc(len + 1U);
        if (dst == NULL) {
            len = stack_cap - 1U;
            dst = stack_buf;
        } else {
            *heap_out = dst;
        }
    }
    for (size_t i = 0; i < len; ++i) {
        dst[i] = (char)p[i];
    }
    dst[len] = '\0';
    return dst;
}

double wcstod(const wchar_t *restrict nptr, wchar_t **restrict endptr)
{
    char sbuf[128];
    char *heap = NULL;
    const wchar_t *start = nptr;
    const char *buf = pw_extract_fp_ascii(nptr, sbuf, sizeof(sbuf), &heap, &start);
    char *cend = NULL;
    double v = strtod(buf, &cend);
    int saved = errno;

    if (endptr != NULL) {
        *endptr = (cend == buf) ? (wchar_t *)nptr : (wchar_t *)(start + (size_t)(cend - buf));
    }
    free(heap);
    errno = saved;
    return v;
}

float wcstof(const wchar_t *restrict nptr, wchar_t **restrict endptr)
{
    char sbuf[128];
    char *heap = NULL;
    const wchar_t *start = nptr;
    const char *buf = pw_extract_fp_ascii(nptr, sbuf, sizeof(sbuf), &heap, &start);
    char *cend = NULL;
    float v = strtof(buf, &cend);
    int saved = errno;

    if (endptr != NULL) {
        *endptr = (cend == buf) ? (wchar_t *)nptr : (wchar_t *)(start + (size_t)(cend - buf));
    }
    free(heap);
    errno = saved;
    return v;
}

long double wcstold(const wchar_t *restrict nptr, wchar_t **restrict endptr)
{
    char sbuf[128];
    char *heap = NULL;
    const wchar_t *start = nptr;
    const char *buf = pw_extract_fp_ascii(nptr, sbuf, sizeof(sbuf), &heap, &start);
    char *cend = NULL;
    long double v = strtold(buf, &cend);
    int saved = errno;

    if (endptr != NULL) {
        *endptr = (cend == buf) ? (wchar_t *)nptr : (wchar_t *)(start + (size_t)(cend - buf));
    }
    free(heap);
    errno = saved;
    return v;
}

/* ---- Display widths ---- */

int wcwidth(wchar_t wc)
{
    return micros_wcwidth_core((int32_t)wc, micros_posix_locale_is_utf8());
}

int wcswidth(const wchar_t *pwcs, size_t n)
{
    return micros_wcswidth_core((const int32_t *)pwcs, n, micros_posix_locale_is_utf8());
}

/* ---- Wide formatting (vswprintf / swprintf / wcsftime) ---- */

struct pw_out {
    wchar_t *dst;
    size_t cap;
    size_t len;
    bool overflow;
};

static void pw_out_putc(struct pw_out *o, wchar_t wc)
{
    if (o->overflow || o->cap == 0 || o->len + 1U >= o->cap) {
        o->overflow = true;
        return;
    }
    o->dst[o->len++] = wc;
}

static void pw_out_rep(struct pw_out *o, wchar_t wc, size_t count)
{
    for (size_t i = 0; i < count && !o->overflow; ++i) {
        pw_out_putc(o, wc);
    }
}

static void pw_out_wstr(struct pw_out *o, const wchar_t *s, size_t len)
{
    for (size_t i = 0; i < len && !o->overflow; ++i) {
        pw_out_putc(o, s[i]);
    }
}

static void pw_out_cstr_padded(
    struct pw_out *o,
    const char *s,
    size_t len,
    int width,
    bool left_align
)
{
    size_t pad = (width > 0 && (size_t)width > len) ? ((size_t)width - len) : 0U;

    if (!left_align) {
        pw_out_rep(o, L' ', pad);
    }
    for (size_t i = 0; i < len && !o->overflow; ++i) {
        pw_out_putc(o, (wchar_t)(unsigned char)s[i]);
    }
    if (left_align) {
        pw_out_rep(o, L' ', pad);
    }
}

int vswprintf(
    wchar_t *restrict ws,
    size_t n,
    const wchar_t *restrict format,
    va_list arg
)
{
    struct pw_out o = {.dst = ws, .cap = n, .len = 0, .overflow = false};
    const wchar_t *p = format;

    if (ws == NULL || n == 0 || format == NULL) {
        errno = EINVAL;
        return -1;
    }
    while (*p != L'\0' && !o.overflow) {
        if (*p != L'%') {
            pw_out_putc(&o, *p++);
            continue;
        }
        ++p;
        if (*p == L'%') {
            pw_out_putc(&o, L'%');
            ++p;
            continue;
        }

        bool flag_left = false;
        bool flag_plus = false;
        bool flag_space = false;
        bool flag_alt = false;
        bool flag_zero = false;
        int width = 0;
        int prec = -1;
        int lmod = 0; /* 1=l, 2=ll, 3=z/j/t, 4=L, -1=h, -2=hh */

        for (;;) {
            if (*p == L'-') flag_left = true;
            else if (*p == L'+') flag_plus = true;
            else if (*p == L' ') flag_space = true;
            else if (*p == L'#') flag_alt = true;
            else if (*p == L'0') flag_zero = true;
            else break;
            ++p;
        }
        if (*p == L'*') {
            width = va_arg(arg, int);
            if (width < 0) {
                flag_left = true;
                width = (width == INT_MIN) ? 0 : -width;
            }
            ++p;
        } else {
            while (*p >= L'0' && *p <= L'9') {
                if (width < 100000) {
                    width = width * 10 + (int)(*p - L'0');
                }
                ++p;
            }
        }
        if (*p == L'.') {
            ++p;
            prec = 0;
            if (*p == L'*') {
                prec = va_arg(arg, int);
                if (prec < 0) {
                    prec = -1;
                }
                ++p;
            } else {
                while (*p >= L'0' && *p <= L'9') {
                    if (prec < 100000) {
                        prec = prec * 10 + (int)(*p - L'0');
                    }
                    ++p;
                }
            }
        }
        if (*p == L'l') {
            lmod = 1;
            ++p;
            if (*p == L'l') {
                lmod = 2;
                ++p;
            }
        } else if (*p == L'h') {
            lmod = -1;
            ++p;
            if (*p == L'h') {
                lmod = -2;
                ++p;
            }
        } else if (*p == L'z' || *p == L'j' || *p == L't') {
            lmod = 3;
            ++p;
        } else if (*p == L'L') {
            lmod = 4;
            ++p;
        }

        wchar_t spec = *p;
        if (spec == L'\0') {
            break;
        }
        ++p;

        if (spec == L'c') {
            wchar_t ch;

            if (lmod == 1) {
                ch = (wchar_t)va_arg(arg, wint_t);
            } else {
                wint_t wc = btowc((unsigned char)va_arg(arg, int));

                if (wc == WEOF) {
                    errno = EILSEQ;
                    ws[o.len < n ? o.len : n - 1U] = L'\0';
                    return -1;
                }
                ch = (wchar_t)wc;
            }
            size_t pad = width > 1 ? (size_t)(width - 1) : 0U;

            if (!flag_left) pw_out_rep(&o, L' ', pad);
            pw_out_putc(&o, ch);
            if (flag_left) pw_out_rep(&o, L' ', pad);
            continue;
        }
        if (spec == L's') {
            if (lmod == 1) {
                const wchar_t *ws_arg = va_arg(arg, const wchar_t *);
                if (ws_arg == NULL) {
                    ws_arg = L"(null)";
                }
                size_t slen = prec >= 0 ? wcsnlen(ws_arg, (size_t)prec) : wcslen(ws_arg);
                size_t pad = (width > 0 && (size_t)width > slen) ? ((size_t)width - slen) : 0U;

                if (!flag_left) pw_out_rep(&o, L' ', pad);
                pw_out_wstr(&o, ws_arg, slen);
                if (flag_left) pw_out_rep(&o, L' ', pad);
            } else {
                const char *cs_arg = va_arg(arg, const char *);
                mbstate_t st = {0};
                wchar_t wtmp[64];
                size_t wlen = 0;

                if (cs_arg == NULL) {
                    cs_arg = "(null)";
                }
                {
                    const char *cp = cs_arg;
                    size_t limit = prec >= 0 ? (size_t)prec : SIZE_MAX;

                    while (*cp != '\0' && wlen < limit) {
                        wchar_t wc = 0;
                        size_t r = mbrtowc(&wc, cp, 4U, &st);

                        if (r == (size_t)-1 || r == (size_t)-2) {
                            errno = EILSEQ;
                            ws[o.len < n ? o.len : n - 1U] = L'\0';
                            return -1;
                        }
                        if (r == 0) {
                            break;
                        }
                        if (wlen < sizeof(wtmp) / sizeof(wtmp[0])) {
                            wtmp[wlen] = wc;
                        }
                        ++wlen;
                        cp += r;
                    }
                    size_t pad = (width > 0 && (size_t)width > wlen) ? ((size_t)width - wlen) : 0U;

                    if (!flag_left) pw_out_rep(&o, L' ', pad);
                    if (wlen <= sizeof(wtmp) / sizeof(wtmp[0])) {
                        pw_out_wstr(&o, wtmp, wlen);
                    } else {
                        const char *cp2 = cs_arg;
                        mbstate_t st2 = {0};
                        for (size_t i = 0; i < wlen && !o.overflow; ++i) {
                            wchar_t wc = 0;
                            size_t r = mbrtowc(&wc, cp2, 4U, &st2);
                            pw_out_putc(&o, wc);
                            cp2 += r;
                        }
                    }
                    if (flag_left) pw_out_rep(&o, L' ', pad);
                }
            }
            continue;
        }

        /* Numeric / pointer / float conversion via snprintf */
        {
            char numbuf[96];
            char fmt2[40];
            size_t f2 = 0;
            int nwritten = -1;
            long long s_val = 0;
            unsigned long long u_val = 0;
            void *p_val = NULL;
            double d_val = 0.0;
            long double ld_val = 0.0L;
            int kind = 0; /* 1=signed, 2=unsigned, 3=ptr, 4=double, 5=long double */

            fmt2[f2++] = '%';
            if (flag_left) fmt2[f2++] = '-';
            if (flag_plus) fmt2[f2++] = '+';
            if (flag_space) fmt2[f2++] = ' ';
            if (flag_alt) fmt2[f2++] = '#';
            if (flag_zero && !flag_left) fmt2[f2++] = '0';
            if (width > 0) {
                int wl = snprintf(fmt2 + f2, sizeof(fmt2) - f2 - 16U, "%d", width);
                if (wl > 0 && (size_t)wl < sizeof(fmt2) - f2 - 16U) {
                    f2 += (size_t)wl;
                }
            }
            if (prec >= 0) {
                int pl = snprintf(fmt2 + f2, sizeof(fmt2) - f2 - 5U, ".%d", prec);
                if (pl > 0 && (size_t)pl < sizeof(fmt2) - f2 - 5U) {
                    f2 += (size_t)pl;
                }
            }
            if (spec == L'd' || spec == L'i') {
                kind = 1;
                if (lmod == 2) s_val = va_arg(arg, long long);
                else if (lmod == 1) s_val = va_arg(arg, long);
                else if (lmod == 3) s_val = (long long)va_arg(arg, ptrdiff_t);
                else if (lmod == -1) s_val = (short)va_arg(arg, int);
                else if (lmod == -2) s_val = (signed char)va_arg(arg, int);
                else s_val = va_arg(arg, int);
                fmt2[f2++] = 'l';
                fmt2[f2++] = 'l';
                fmt2[f2++] = 'd';
                fmt2[f2] = '\0';
                nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, s_val);
            } else if (spec == L'u' || spec == L'o' || spec == L'x' || spec == L'X') {
                kind = 2;
                if (lmod == 2) u_val = va_arg(arg, unsigned long long);
                else if (lmod == 1) u_val = va_arg(arg, unsigned long);
                else if (lmod == 3) u_val = (unsigned long long)va_arg(arg, size_t);
                else if (lmod == -1) u_val = (unsigned short)va_arg(arg, unsigned int);
                else if (lmod == -2) u_val = (unsigned char)va_arg(arg, unsigned int);
                else u_val = va_arg(arg, unsigned int);
                fmt2[f2++] = 'l';
                fmt2[f2++] = 'l';
                fmt2[f2++] = (char)spec;
                fmt2[f2] = '\0';
                nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, u_val);
            } else if (spec == L'p') {
                kind = 3;
                p_val = va_arg(arg, void *);
                fmt2[f2++] = 'p';
                fmt2[f2] = '\0';
                nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, p_val);
            } else if (
                spec == L'f' || spec == L'F' || spec == L'e' || spec == L'E'
                || spec == L'g' || spec == L'G' || spec == L'a' || spec == L'A'
            ) {
                if (lmod == 4) {
                    kind = 5;
                    ld_val = va_arg(arg, long double);
                    fmt2[f2++] = 'L';
                    fmt2[f2++] = (char)spec;
                    fmt2[f2] = '\0';
                    nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, ld_val);
                } else {
                    kind = 4;
                    d_val = va_arg(arg, double);
                    fmt2[f2++] = (char)spec;
                    fmt2[f2] = '\0';
                    nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, d_val);
                }
            }
            if (nwritten < 0) {
                o.overflow = true;
            } else if ((size_t)nwritten >= o.cap - o.len) {
                o.overflow = true;
            } else if ((size_t)nwritten < sizeof(numbuf)) {
                pw_out_cstr_padded(&o, numbuf, (size_t)nwritten, 0, false);
            } else {
                char *heap = (char *)malloc((size_t)nwritten + 1U);

                if (heap == NULL) {
                    errno = ENOMEM;
                    o.overflow = true;
                } else {
                    if (kind == 1) (void)snprintf(heap, (size_t)nwritten + 1U, fmt2, s_val);
                    else if (kind == 2) (void)snprintf(heap, (size_t)nwritten + 1U, fmt2, u_val);
                    else if (kind == 3) (void)snprintf(heap, (size_t)nwritten + 1U, fmt2, p_val);
                    else if (kind == 4) (void)snprintf(heap, (size_t)nwritten + 1U, fmt2, d_val);
                    else if (kind == 5) (void)snprintf(heap, (size_t)nwritten + 1U, fmt2, ld_val);
                    pw_out_cstr_padded(&o, heap, (size_t)nwritten, 0, false);
                    free(heap);
                }
            }
        }
    }
    if (o.overflow) {
        ws[n - 1U] = L'\0';
        return -1;
    }
    ws[o.len] = L'\0';
    return (int)o.len;
}

int swprintf(wchar_t *restrict ws, size_t n, const wchar_t *restrict format, ...)
{
    va_list ap;
    int rc;

    va_start(ap, format);
    rc = vswprintf(ws, n, format, ap);
    va_end(ap);
    return rc;
}

size_t wcsftime(
    wchar_t *restrict wcs,
    size_t maxsize,
    const wchar_t *restrict format,
    const struct tm *restrict timeptr
)
{
    char sfmt[128];
    char sout[256];
    char *hfmt = NULL;
    char *hout = NULL;
    char *cfmt = sfmt;
    char *cout = sout;
    size_t cout_cap = sizeof(sout);
    size_t flen;
    size_t clen;
    size_t wlen = 0;

    if (wcs == NULL || maxsize == 0 || format == NULL || timeptr == NULL) {
        return 0;
    }
    flen = wcstombs(NULL, format, 0);
    if (flen == (size_t)-1) {
        return 0;
    }
    if (flen >= sizeof(sfmt)) {
        hfmt = (char *)malloc(flen + 1U);
        if (hfmt == NULL) {
            return 0;
        }
        cfmt = hfmt;
    }
    (void)wcstombs(cfmt, format, flen + 1U);
    if (maxsize > sizeof(sout) / 4U && maxsize <= SIZE_MAX / 4U) {
        size_t need = maxsize * 4U;

        if (need > sizeof(sout)) {
            hout = (char *)malloc(need);
            if (hout != NULL) {
                cout = hout;
                cout_cap = need;
            }
        }
    }
    clen = strftime(cout, cout_cap, cfmt, timeptr);
    if (clen == 0) {
        if (cfmt[0] == '\0') {
            wcs[0] = L'\0';
        }
    } else {
        size_t r = mbstowcs(wcs, cout, maxsize);

        if (r != (size_t)-1 && r < maxsize) {
            wlen = r;
        }
    }
    free(hout);
    free(hfmt);
    return wlen;
}

/* ---- Wide stdio (cancellation-safe via stdio lock guards) ---- */

int fwide(FILE *stream, int mode)
{
    struct __micros_pthread_cleanup_node guard;
    int8_t *orient = NULL;
    int res = 0;

    if (stream == NULL) {
        return 0;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    if (micros_posix_stdio_wide_state(stream, &orient, NULL, NULL, NULL, NULL, NULL, NULL)) {
        if (*orient == 0 && mode != 0) {
            *orient = mode > 0 ? 1 : -1;
        }
        res = (int)*orient;
    }
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return res;
}

uint32_t micros_posix_fgetwc_unlocked(struct __micros_file *stream)
{
    int8_t *orient = NULL;
    uint32_t *unget_wc = NULL;
    uint32_t *flags = NULL;
    uint32_t unget_flag = 0;
    uint32_t err_flag = 0;
    struct micros_mbstate st = {0};
    bool utf8 = micros_posix_locale_is_utf8();

    if (!micros_posix_stdio_wide_state(
            stream, &orient, &unget_wc, &flags, &unget_flag, &err_flag, NULL, NULL
        )) {
        return WEOF;
    }
    if (!micros_posix_stdio_is_readable_unlocked(stream)) {
        *flags |= err_flag;
        errno = EBADF;
        return WEOF;
    }
    if (*orient == 0) {
        *orient = 1;
    }
    if ((*flags & unget_flag) != 0) {
        *flags &= ~unget_flag;
        return (wint_t)*unget_wc;
    }
    for (;;) {
        int ch = getc_unlocked(stream);

        if (ch == EOF) {
            if (!micros_mbsinit_core(&st) && (*flags & err_flag) == 0) {
                *flags |= err_flag;
                errno = EILSEQ;
            }
            return WEOF;
        }
        char byte = (char)(unsigned char)ch;
        int32_t wc = 0;
        int err = 0;
        size_t rc = micros_mbrtowc_core(&wc, &byte, 1U, &st, utf8, &err);

        if (rc == (size_t)-2) {
            continue;
        }
        if (rc == (size_t)-1) {
            *flags |= err_flag;
            errno = err != 0 ? err : EILSEQ;
            return WEOF;
        }
        return (wint_t)wc;
    }
}

wint_t fgetwc(FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    wint_t rc;

    if (stream == NULL) {
        return WEOF;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    rc = (wint_t)micros_posix_fgetwc_unlocked(stream);
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return rc;
}

wint_t getwc(FILE *stream) { return fgetwc(stream); }
wint_t getwchar(void) { return fgetwc(stdin); }

uint32_t micros_posix_fputwc_unlocked(int32_t wc, struct __micros_file *stream)
{
    int8_t *orient = NULL;
    uint32_t *flags = NULL;
    uint32_t err_flag = 0;
    uint32_t write_flag = 0;
    char mb[4];
    struct micros_mbstate st = {0};
    int err = 0;
    size_t len;
    int direct;

    if (!micros_posix_stdio_wide_state(
            stream, &orient, NULL, &flags, NULL, &err_flag, NULL, &write_flag
        )) {
        return WEOF;
    }
    if ((*flags & write_flag) == 0) {
        *flags |= err_flag;
        errno = EBADF;
        return WEOF;
    }
    if (*orient == 0) {
        *orient = 1;
    }
    direct = micros_posix_stdio_backend_putwc_unlocked(stream, wc);
    if (direct != 0) {
        return direct > 0 ? (uint32_t)(wint_t)wc : (uint32_t)WEOF;
    }
    len = micros_wcrtomb_core(mb, wc, &st, micros_posix_locale_is_utf8(), &err);
    if (len == (size_t)-1) {
        *flags |= err_flag;
        errno = err != 0 ? err : EILSEQ;
        return WEOF;
    }
    for (size_t i = 0; i < len; ++i) {
        if (putc_unlocked((unsigned char)mb[i], stream) == EOF) {
            return WEOF;
        }
    }
    return (uint32_t)(wint_t)wc;
}

wint_t fputwc(wchar_t wc, FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    wint_t rc;

    if (stream == NULL) {
        return WEOF;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    rc = (wint_t)micros_posix_fputwc_unlocked((int32_t)wc, stream);
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return rc;
}

wint_t putwc(wchar_t wc, FILE *stream) { return fputwc(wc, stream); }
wint_t putwchar(wchar_t wc) { return fputwc(wc, stdout); }

uint32_t micros_posix_ungetwc_unlocked(uint32_t wc, struct __micros_file *stream)
{
    int8_t *orient = NULL;
    uint32_t *unget_wc = NULL;
    uint32_t *flags = NULL;
    uint32_t unget_flag = 0;
    uint32_t eof_flag = 0;

    if (stream == NULL || wc == (uint32_t)WEOF) {
        return (uint32_t)WEOF;
    }
    if (micros_posix_stdio_wide_state(
            stream, &orient, &unget_wc, &flags, &unget_flag, NULL, &eof_flag, NULL
        )) {
        if (*orient == 0) {
            *orient = 1;
        }
        if ((*flags & unget_flag) == 0) {
            *unget_wc = wc;
            *flags |= unget_flag;
            *flags &= ~eof_flag;
            return wc;
        }
    }
    return (uint32_t)WEOF;
}

wint_t ungetwc(wint_t wc, FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    wint_t rc;

    if (stream == NULL || wc == WEOF) {
        return WEOF;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    rc = (wint_t)micros_posix_ungetwc_unlocked((uint32_t)wc, stream);
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return rc;
}

wchar_t *fgetws(wchar_t *restrict ws, int n, FILE *restrict stream)
{
    struct __micros_pthread_cleanup_node guard;
    int pos = 0;

    if (ws == NULL || n <= 0 || stream == NULL) {
        return NULL;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    while (pos + 1 < n) {
        wint_t wc = (wint_t)micros_posix_fgetwc_unlocked(stream);

        if (wc == WEOF) {
            if (pos == 0 || ferror(stream)) {
                micros_posix_stdio_lock_leave(stream, &guard, true);
                return NULL;
            }
            break;
        }
        ws[pos++] = (wchar_t)wc;
        if (wc == L'\n') {
            break;
        }
    }
    ws[pos] = L'\0';
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return ws;
}

int fputws(const wchar_t *restrict ws, FILE *restrict stream)
{
    struct __micros_pthread_cleanup_node guard;
    int8_t *orient = NULL;
    uint32_t *flags = NULL;
    uint32_t err_flag = 0;
    uint32_t write_flag = 0;

    if (ws == NULL || stream == NULL) {
        errno = EBADF;
        return -1;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    if (
        !micros_posix_stdio_wide_state(
            stream, &orient, NULL, &flags, NULL, &err_flag, NULL, &write_flag
        )
        || (*flags & write_flag) == 0
    ) {
        if (flags != NULL) {
            *flags |= err_flag;
        }
        micros_posix_stdio_lock_leave(stream, &guard, true);
        errno = EBADF;
        return -1;
    }
    if (*orient == 0) {
        *orient = 1;
    }
    for (size_t i = 0; ws[i] != L'\0'; ++i) {
        if (micros_posix_fputwc_unlocked((int32_t)ws[i], stream) == (uint32_t)WEOF) {
            micros_posix_stdio_lock_leave(stream, &guard, true);
            return -1;
        }
    }
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return 0;
}
