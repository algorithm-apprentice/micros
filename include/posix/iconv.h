#ifndef _MICROS_POSIX_ICONV_H
#define _MICROS_POSIX_ICONV_H

#include <stddef.h>

typedef void *iconv_t;

iconv_t iconv_open(const char *tocode, const char *fromcode);
size_t iconv(
    iconv_t cd,
    char **restrict inbuf,
    size_t *restrict inbytesleft,
    char **restrict outbuf,
    size_t *restrict outbytesleft
);
int iconv_close(iconv_t cd);

#endif
