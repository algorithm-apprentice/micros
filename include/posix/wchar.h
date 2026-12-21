#ifndef _MICROS_POSIX_WCHAR_H
#define _MICROS_POSIX_WCHAR_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifndef __STDC_ISO_10646__
#define __STDC_ISO_10646__ 201706L
#endif

#ifndef _MICROS_LOCALE_T_DEFINED
#define _MICROS_LOCALE_T_DEFINED
typedef struct __micros_locale *locale_t;
#endif

#ifndef _MICROS_WINT_T_DEFINED
#define _MICROS_WINT_T_DEFINED
typedef __WINT_TYPE__ wint_t;
#endif

#ifndef WEOF
#define WEOF ((wint_t)-1)
#endif

#ifndef WCHAR_MIN
#define WCHAR_MIN (-2147483647 - 1)
#endif
#ifndef WCHAR_MAX
#define WCHAR_MAX 2147483647
#endif

typedef struct __micros_mbstate {
    uint32_t __codepoint;
    uint8_t __expected;
    uint8_t __seen;
    uint8_t __min_bytes;
    uint8_t __reserved;
} mbstate_t;

struct tm;

int mbsinit(const mbstate_t *ps);
wint_t btowc(int c);
int wctob(wint_t c);
size_t mbrlen(const char *restrict s, size_t n, mbstate_t *restrict ps);
size_t mbrtowc(
    wchar_t *restrict pwc,
    const char *restrict s,
    size_t n,
    mbstate_t *restrict ps
);
size_t wcrtomb(char *restrict s, wchar_t wc, mbstate_t *restrict ps);
size_t mbsrtowcs(
    wchar_t *restrict dst,
    const char **restrict src,
    size_t len,
    mbstate_t *restrict ps
);
size_t mbsnrtowcs(
    wchar_t *restrict dst,
    const char **restrict src,
    size_t nms,
    size_t len,
    mbstate_t *restrict ps
);
size_t wcsrtombs(
    char *restrict dst,
    const wchar_t **restrict src,
    size_t len,
    mbstate_t *restrict ps
);
size_t wcsnrtombs(
    char *restrict dst,
    const wchar_t **restrict src,
    size_t nwc,
    size_t len,
    mbstate_t *restrict ps
);

size_t wcslen(const wchar_t *ws);
size_t wcsnlen(const wchar_t *ws, size_t maxlen);
wchar_t *wcscpy(wchar_t *restrict ws1, const wchar_t *restrict ws2);
wchar_t *wcsncpy(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n);
wchar_t *wcpcpy(wchar_t *restrict ws1, const wchar_t *restrict ws2);
wchar_t *wcpncpy(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n);
wchar_t *wcscat(wchar_t *restrict ws1, const wchar_t *restrict ws2);
wchar_t *wcsncat(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n);
int wcscmp(const wchar_t *ws1, const wchar_t *ws2);
int wcsncmp(const wchar_t *ws1, const wchar_t *ws2, size_t n);
int wcscoll(const wchar_t *ws1, const wchar_t *ws2);
int wcscoll_l(const wchar_t *ws1, const wchar_t *ws2, locale_t locale);
size_t wcsxfrm(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n);
size_t wcsxfrm_l(
    wchar_t *restrict ws1,
    const wchar_t *restrict ws2,
    size_t n,
    locale_t locale
);
int wcscasecmp(const wchar_t *ws1, const wchar_t *ws2);
int wcscasecmp_l(const wchar_t *ws1, const wchar_t *ws2, locale_t locale);
int wcsncasecmp(const wchar_t *ws1, const wchar_t *ws2, size_t n);
int wcsncasecmp_l(const wchar_t *ws1, const wchar_t *ws2, size_t n, locale_t locale);
wchar_t *wcschr(const wchar_t *ws, wchar_t wc);
wchar_t *wcsrchr(const wchar_t *ws, wchar_t wc);
wchar_t *wcsstr(const wchar_t *restrict ws1, const wchar_t *restrict ws2);
wchar_t *wcspbrk(const wchar_t *ws1, const wchar_t *ws2);
size_t wcsspn(const wchar_t *ws1, const wchar_t *ws2);
size_t wcscspn(const wchar_t *ws1, const wchar_t *ws2);
wchar_t *wcstok(
    wchar_t *restrict ws1,
    const wchar_t *restrict ws2,
    wchar_t **restrict ptr
);
wchar_t *wcsdup(const wchar_t *string);

wchar_t *wmemcpy(wchar_t *restrict ws1, const wchar_t *restrict ws2, size_t n);
wchar_t *wmemmove(wchar_t *ws1, const wchar_t *ws2, size_t n);
wchar_t *wmemset(wchar_t *ws, wchar_t wc, size_t n);
int wmemcmp(const wchar_t *ws1, const wchar_t *ws2, size_t n);
wchar_t *wmemchr(const wchar_t *ws, wchar_t wc, size_t n);

long wcstol(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base);
unsigned long wcstoul(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base);
long long wcstoll(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base);
unsigned long long wcstoull(const wchar_t *restrict nptr, wchar_t **restrict endptr, int base);
double wcstod(const wchar_t *restrict nptr, wchar_t **restrict endptr);
float wcstof(const wchar_t *restrict nptr, wchar_t **restrict endptr);
long double wcstold(const wchar_t *restrict nptr, wchar_t **restrict endptr);

int wcwidth(wchar_t wc);
int wcswidth(const wchar_t *pwcs, size_t n);

int vswprintf(
    wchar_t *restrict ws,
    size_t n,
    const wchar_t *restrict format,
    va_list arg
);
int swprintf(
    wchar_t *restrict ws,
    size_t n,
    const wchar_t *restrict format,
    ...
);
int vfwprintf(
    FILE *restrict stream,
    const wchar_t *restrict format,
    va_list arg
);
int fwprintf(
    FILE *restrict stream,
    const wchar_t *restrict format,
    ...
);
int vwprintf(const wchar_t *restrict format, va_list arg);
int wprintf(const wchar_t *restrict format, ...);
int vfwscanf(
    FILE *restrict stream,
    const wchar_t *restrict format,
    va_list arg
);
int fwscanf(
    FILE *restrict stream,
    const wchar_t *restrict format,
    ...
);
int vwscanf(const wchar_t *restrict format, va_list arg);
int wscanf(const wchar_t *restrict format, ...);
int vswscanf(
    const wchar_t *restrict ws,
    const wchar_t *restrict format,
    va_list arg
);
int swscanf(
    const wchar_t *restrict ws,
    const wchar_t *restrict format,
    ...
);
FILE *open_wmemstream(wchar_t **bufp, size_t *sizep);
size_t wcsftime(
    wchar_t *restrict wcs,
    size_t maxsize,
    const wchar_t *restrict format,
    const struct tm *restrict timeptr
);

int fwide(FILE *stream, int mode);
wint_t fgetwc(FILE *stream);
wint_t getwc(FILE *stream);
wint_t getwchar(void);
wint_t fputwc(wchar_t wc, FILE *stream);
wint_t putwc(wchar_t wc, FILE *stream);
wint_t putwchar(wchar_t wc);
wint_t ungetwc(wint_t wc, FILE *stream);
wchar_t *fgetws(wchar_t *restrict ws, int n, FILE *restrict stream);
int fputws(const wchar_t *restrict ws, FILE *restrict stream);
wchar_t *fgetwln(FILE *restrict stream, size_t *restrict len);

#endif
