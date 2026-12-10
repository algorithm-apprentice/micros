#ifndef _MICROS_POSIX_MONETARY_H
#define _MICROS_POSIX_MONETARY_H

#include <locale.h>
#include <stddef.h>
#include <sys/types.h>

ssize_t strfmon(char *restrict s, size_t maxsize, const char *restrict format, ...);
ssize_t strfmon_l(
    char *restrict s,
    size_t maxsize,
    locale_t locale,
    const char *restrict format,
    ...
);

#endif
