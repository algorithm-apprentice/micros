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
    if (ws1 < ws2) {
        for (size_t i = 0; i < n; ++i) {
            ws1[i] = ws2[i];
        }
    } else if (ws1 > ws2) {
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

static size_t pw_extract_ascii_num(
    const wchar_t *nptr,
    char *buf,
    size_t cap,
    const wchar_t **start_out
)
{
    const wchar_t *p = nptr;
    size_t len = 0;

    while (iswspace((wint_t)*p)) {
        ++p;
    }
    *start_out = p;
    while (len + 1U < cap && p[len] >= 0x20 && p[len] <= 0x7E) {
        buf[len] = (char)p[len];
        ++len;
    }
    buf[len] = '\0';
    return len;
}

long long wcstoll(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    char buf[128];
    const wchar_t *start = nptr;
    char *cend = NULL;
    long long v;

    (void)pw_extract_ascii_num(nptr, buf, sizeof(buf), &start);
    v = strtoll(buf, &cend, base);
    if (endptr != NULL) {
        *endptr = (cend == buf) ? (wchar_t *)nptr : (wchar_t *)(start + (size_t)(cend - buf));
    }
    return v;
}

unsigned long long wcstoull(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    char buf[128];
    const wchar_t *start = nptr;
    char *cend = NULL;
    unsigned long long v;

    (void)pw_extract_ascii_num(nptr, buf, sizeof(buf), &start);
    v = strtoull(buf, &cend, base);
    if (endptr != NULL) {
        *endptr = (cend == buf) ? (wchar_t *)nptr : (wchar_t *)(start + (size_t)(cend - buf));
    }
    return v;
}

long wcstol(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    return (long)wcstoll(nptr, endptr, base);
}

unsigned long wcstoul(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base)
{
    return (unsigned long)wcstoull(nptr, endptr, base);
}

double wcstod(const wchar_t *restrict nptr, wchar_t **restrict endptr)
{
    char buf[128];
    const wchar_t *start = nptr;
    char *cend = NULL;
    double v;

    (void)pw_extract_ascii_num(nptr, buf, sizeof(buf), &start);
    v = strtod(buf, &cend);
    if (endptr != NULL) {
        *endptr = (cend == buf) ? (wchar_t *)nptr : (wchar_t *)(start + (size_t)(cend - buf));
    }
    return v;
}

float wcstof(const wchar_t *restrict nptr, wchar_t **restrict endptr)
{
    return (float)wcstod(nptr, endptr);
}

long double wcstold(const wchar_t *restrict nptr, wchar_t **restrict endptr)
{
    return (long double)wcstod(nptr, endptr);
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

        char cfmt[32];
        size_t fi = 0;
        bool left = false;
        int width = 0;
        int prec = -1;
        int lmod = 0; /* 1=l, 2=ll, 3=z, -1=h, -2=hh */

        cfmt[fi++] = '%';
        while (*p == L'-' || *p == L'+' || *p == L' ' || *p == L'#' || *p == L'0') {
            if (*p == L'-') {
                left = true;
            }
            if (fi + 4U < sizeof(cfmt)) {
                cfmt[fi++] = (char)*p;
            }
            ++p;
        }
        if (*p == L'*') {
            width = va_arg(arg, int);
            if (width < 0) {
                left = true;
                width = -width;
            }
            ++p;
        } else {
            while (*p >= L'0' && *p <= L'9') {
                if (width < 100000) {
                    width = width * 10 + (int)(*p - L'0');
                }
                if (fi + 4U < sizeof(cfmt)) {
                    cfmt[fi++] = (char)*p;
                }
                ++p;
            }
        }
        if (*p == L'.') {
            ++p;
            prec = 0;
            if (fi + 4U < sizeof(cfmt)) {
                cfmt[fi++] = '.';
            }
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
                    if (fi + 4U < sizeof(cfmt)) {
                        cfmt[fi++] = (char)*p;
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
        }

        wchar_t spec = *p;
        if (spec == L'\0') {
            break;
        }
        ++p;

        if (spec == L'c') {
            wchar_t ch = (lmod == 1) ? (wchar_t)va_arg(arg, wint_t) : (wchar_t)(unsigned char)va_arg(arg, int);
            size_t pad = width > 1 ? (size_t)(width - 1) : 0U;

            if (!left) pw_out_rep(&o, L' ', pad);
            pw_out_putc(&o, ch);
            if (left) pw_out_rep(&o, L' ', pad);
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

                if (!left) pw_out_rep(&o, L' ', pad);
                pw_out_wstr(&o, ws_arg, slen);
                if (left) pw_out_rep(&o, L' ', pad);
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
                            ws[n - 1U] = L'\0';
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

                    if (!left) pw_out_rep(&o, L' ', pad);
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
                    if (left) pw_out_rep(&o, L' ', pad);
                }
            }
            continue;
        }

        /* Numeric / pointer / float conversion via snprintf */
        {
            char numbuf[96];
            int nwritten = -1;

            /* Rebuild clean cfmt with resolved width/precision when '*' was used or always safe. */
            char fmt2[32];
            size_t f2 = 0;

            fmt2[f2++] = '%';
            for (size_t k = 1; k < fi && f2 + 10U < sizeof(fmt2); ++k) {
                char c = cfmt[k];

                if (c == '-' || c == '+' || c == ' ' || c == '#' || c == '0') {
                    fmt2[f2++] = c;
                }
            }
            if (width > 0) {
                int wl = snprintf(fmt2 + f2, sizeof(fmt2) - f2 - 8U, "%d", width);
                if (wl > 0) f2 += (size_t)wl;
            }
            if (prec >= 0) {
                int pl = snprintf(fmt2 + f2, sizeof(fmt2) - f2 - 6U, ".%d", prec);
                if (pl > 0) f2 += (size_t)pl;
            }
            if (spec == L'd' || spec == L'i') {
                long long val = 0;
                if (lmod == 2) val = va_arg(arg, long long);
                else if (lmod == 1) val = va_arg(arg, long);
                else if (lmod == 3) val = (long long)va_arg(arg, ptrdiff_t);
                else if (lmod == -1) val = (short)va_arg(arg, int);
                else if (lmod == -2) val = (signed char)va_arg(arg, int);
                else val = va_arg(arg, int);
                fmt2[f2++] = 'l';
                fmt2[f2++] = 'l';
                fmt2[f2++] = 'd';
                fmt2[f2] = '\0';
                nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, val);
            } else if (spec == L'u' || spec == L'o' || spec == L'x' || spec == L'X') {
                unsigned long long val = 0;
                if (lmod == 2) val = va_arg(arg, unsigned long long);
                else if (lmod == 1) val = va_arg(arg, unsigned long);
                else if (lmod == 3) val = (unsigned long long)va_arg(arg, size_t);
                else if (lmod == -1) val = (unsigned short)va_arg(arg, unsigned int);
                else if (lmod == -2) val = (unsigned char)va_arg(arg, unsigned int);
                else val = va_arg(arg, unsigned int);
                fmt2[f2++] = 'l';
                fmt2[f2++] = 'l';
                fmt2[f2++] = (char)spec;
                fmt2[f2] = '\0';
                nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, val);
            } else if (spec == L'p') {
                void *ptr_val = va_arg(arg, void *);
                fmt2[f2++] = 'p';
                fmt2[f2] = '\0';
                nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, ptr_val);
            } else if (
                spec == L'f' || spec == L'F' || spec == L'e' || spec == L'E'
                || spec == L'g' || spec == L'G' || spec == L'a' || spec == L'A'
            ) {
                double dval = va_arg(arg, double);
                fmt2[f2++] = (char)spec;
                fmt2[f2] = '\0';
                nwritten = snprintf(numbuf, sizeof(numbuf), fmt2, dval);
            }
            if (nwritten > 0) {
                size_t emit = (size_t)nwritten < sizeof(numbuf) ? (size_t)nwritten : sizeof(numbuf) - 1U;
                pw_out_cstr_padded(&o, numbuf, emit, 0, false);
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
    char cfmt[128];
    char cout[256];
    size_t flen;
    size_t clen;
    size_t wlen;

    if (wcs == NULL || maxsize == 0 || format == NULL || timeptr == NULL) {
        return 0;
    }
    flen = wcstombs(cfmt, format, sizeof(cfmt) - 1U);
    if (flen == (size_t)-1 || flen >= sizeof(cfmt) - 1U) {
        return 0;
    }
    cfmt[flen] = '\0';
    clen = strftime(cout, sizeof(cout), cfmt, timeptr);
    if (clen == 0) {
        if (cfmt[0] == '\0') {
            wcs[0] = L'\0';
        }
        return 0;
    }
    wlen = mbstowcs(wcs, cout, maxsize);
    if (wlen == (size_t)-1 || wlen >= maxsize) {
        return 0;
    }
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
    if (micros_posix_stdio_wide_state(stream, &orient, NULL, NULL, NULL, NULL, NULL)) {
        if (*orient == 0 && mode != 0) {
            *orient = mode > 0 ? 1 : -1;
        }
        res = (int)*orient;
    }
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return res;
}

static wint_t pw_fgetwc_unlocked(FILE *stream)
{
    int8_t *orient = NULL;
    uint32_t *unget_wc = NULL;
    uint32_t *flags = NULL;
    uint32_t unget_flag = 0;
    uint32_t err_flag = 0;
    struct micros_mbstate st = {0};
    bool utf8 = micros_posix_locale_is_utf8();

    if (!micros_posix_stdio_wide_state(
            stream, &orient, &unget_wc, &flags, &unget_flag, &err_flag, NULL
        )) {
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
            if (!micros_mbsinit_core(&st)) {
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
    rc = pw_fgetwc_unlocked(stream);
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return rc;
}

wint_t getwc(FILE *stream) { return fgetwc(stream); }
wint_t getwchar(void) { return fgetwc(stdin); }

static wint_t pw_fputwc_unlocked(wchar_t wc, FILE *stream)
{
    int8_t *orient = NULL;
    uint32_t *flags = NULL;
    uint32_t err_flag = 0;
    char mb[4];
    struct micros_mbstate st = {0};
    int err = 0;
    size_t len;

    if (!micros_posix_stdio_wide_state(
            stream, &orient, NULL, &flags, NULL, &err_flag, NULL
        )) {
        return WEOF;
    }
    if (*orient == 0) {
        *orient = 1;
    }
    len = micros_wcrtomb_core(mb, (int32_t)wc, &st, micros_posix_locale_is_utf8(), &err);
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
    return (wint_t)wc;
}

wint_t fputwc(wchar_t wc, FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    wint_t rc;

    if (stream == NULL) {
        return WEOF;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    rc = pw_fputwc_unlocked(wc, stream);
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return rc;
}

wint_t putwc(wchar_t wc, FILE *stream) { return fputwc(wc, stream); }
wint_t putwchar(wchar_t wc) { return fputwc(wc, stdout); }

wint_t ungetwc(wint_t wc, FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    int8_t *orient = NULL;
    uint32_t *unget_wc = NULL;
    uint32_t *flags = NULL;
    uint32_t unget_flag = 0;
    uint32_t eof_flag = 0;
    wint_t rc = WEOF;

    if (stream == NULL || wc == WEOF) {
        return WEOF;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    if (micros_posix_stdio_wide_state(
            stream, &orient, &unget_wc, &flags, &unget_flag, NULL, &eof_flag
        )) {
        if (*orient == 0) {
            *orient = 1;
        }
        if ((*flags & unget_flag) == 0) {
            *unget_wc = (uint32_t)wc;
            *flags |= unget_flag;
            *flags &= ~eof_flag;
            rc = wc;
        }
    }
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
        wint_t wc = pw_fgetwc_unlocked(stream);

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

    if (ws == NULL || stream == NULL) {
        return -1;
    }
    micros_posix_stdio_lock_enter(stream, &guard);
    for (size_t i = 0; ws[i] != L'\0'; ++i) {
        if (pw_fputwc_unlocked(ws[i], stream) == WEOF) {
            micros_posix_stdio_lock_leave(stream, &guard, true);
            return -1;
        }
    }
    micros_posix_stdio_lock_leave(stream, &guard, true);
    return 0;
}
