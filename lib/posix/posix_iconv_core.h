#ifndef PLIBC_LIB_POSIX_ICONV_CORE_H
#define PLIBC_LIB_POSIX_ICONV_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum plibc_iconv_encoding {
    PLIBC_ICONV_ENC_NONE = 0,
    PLIBC_ICONV_ENC_UTF8 = 1,
    PLIBC_ICONV_ENC_ASCII = 2,
    PLIBC_ICONV_ENC_ISO8859_1 = 3,
    PLIBC_ICONV_ENC_ISO8859_15 = 4,
    PLIBC_ICONV_ENC_UTF16 = 5,
    PLIBC_ICONV_ENC_UTF16BE = 6,
    PLIBC_ICONV_ENC_UTF16LE = 7,
    PLIBC_ICONV_ENC_UTF32 = 8,
    PLIBC_ICONV_ENC_UTF32BE = 9,
    PLIBC_ICONV_ENC_UTF32LE = 10,
    PLIBC_ICONV_ENC_UCS2 = 11,
    PLIBC_ICONV_ENC_UCS2BE = 12,
    PLIBC_ICONV_ENC_UCS2LE = 13,
};

enum {
    PLIBC_ICONV_FLAG_IGNORE = 1U << 0,
    PLIBC_ICONV_FLAG_TRANSLIT = 1U << 1,
    PLIBC_ICONV_BOM_UNDECIDED = 0,
    PLIBC_ICONV_BOM_BE = 1,
    PLIBC_ICONV_BOM_LE = 2,
};

struct plibc_iconv_state {
    enum plibc_iconv_encoding from_enc;
    enum plibc_iconv_encoding to_enc;
    uint32_t flags;
    uint8_t in_bom_state;
    bool out_bom_emitted;
};

int plibc_iconv_open_core(
    const char *tocode,
    const char *fromcode,
    struct plibc_iconv_state *out
);

size_t plibc_iconv_core(
    struct plibc_iconv_state *state,
    char **inbuf,
    size_t *inbytesleft,
    char **outbuf,
    size_t *outbytesleft,
    int *err_out
);

#endif
