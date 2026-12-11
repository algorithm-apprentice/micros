#ifndef _MICROS_POSIX_STRINGS_H
#define _MICROS_POSIX_STRINGS_H

#include <stddef.h>

#ifndef _MICROS_LOCALE_T_DEFINED
#define _MICROS_LOCALE_T_DEFINED
typedef struct __micros_locale *locale_t;
#endif

int strcasecmp(const char *a, const char *b);
int strcasecmp_l(const char *a, const char *b, locale_t locale);
int strncasecmp(const char *a, const char *b, size_t n);
int strncasecmp_l(const char *a, const char *b, size_t n, locale_t locale);
int ffs(int value);
int ffsl(long value);
int ffsll(long long value);

#endif
