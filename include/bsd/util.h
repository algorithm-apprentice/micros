#ifndef _MICROS_BSD_UTIL_H
#define _MICROS_BSD_UTIL_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>

void (*esetfunc(void (*efunc)(int, const char *, ...)))(int, const char *, ...);
void *emalloc(size_t n);
void *ecalloc(size_t nmemb, size_t size);
void *erealloc(void *ptr, size_t n);
char *estrdup(const char *s);
char *estrndup(const char *s, size_t n);
FILE *efopen(const char *path, const char *mode);
int easprintf(char **ret, const char *fmt, ...);
int evasprintf(char **ret, const char *fmt, va_list ap);
time_t parsedate(const char *datestr, const time_t *timep, const int *tzoff);
int raise_default_signal(int sig);
void logwtmp(const char *line, const char *name, const char *host);
char *strpct(char *buf, size_t bufsiz, uintmax_t numerator, uintmax_t denominator, size_t digits);
char *strspct(char *buf, size_t bufsiz, intmax_t numerator, intmax_t denominator, size_t digits);

struct termios;
struct winsize;
int openpty(
    int *amaster,
    int *aslave,
    char *name,
    const struct termios *termp,
    const struct winsize *winp
);

#endif
