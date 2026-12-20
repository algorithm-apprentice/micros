#ifndef _MICROS_BSD_UTIL_H
#define _MICROS_BSD_UTIL_H

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

void (*esetfunc(void (*efunc)(int, const char *, ...)))(int, const char *, ...);
void *emalloc(size_t n);
void *ecalloc(size_t nmemb, size_t size);
void *erealloc(void *ptr, size_t n);
char *estrdup(const char *s);
char *estrndup(const char *s, size_t n);
FILE *efopen(const char *path, const char *mode);

#endif
