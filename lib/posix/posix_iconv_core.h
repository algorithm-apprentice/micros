#ifndef MICROS_LIB_POSIX_ICONV_CORE_H
#define MICROS_LIB_POSIX_ICONV_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum micros_iconv_encoding {
    MICROS_ICONV_ENC_NONE = 0,
    MICROS_ICONV_ENC_UTF8 = 1,
    MICROS_ICONV_ENC_ASCII = 2,
    MICROS_ICONV_ENC_ISO8859_1 = 3,
    MICROS_ICONV_ENC_ISO8859_15 = 4,
    MICROS_ICONV_ENC_UTF16 = 5,
    MICROS_ICONV_ENC_UTF16BE = 6,
    MICROS_ICONV_ENC_UTF16LE = 7,
    MICROS_ICONV_ENC_UTF32 = 8,
    MICROS_ICONV_ENC_UTF32BE = 9,
    MICROS_ICONV_ENC_UTF32LE = 10,
    MICROS_ICONV_ENC_UCS2 = 11,
    MICROS_ICONV_ENC_UCS2BE = 12,
    MICROS_ICONV_ENC_UCS2LE = 13,
};

enum {
    MICROS_ICONV_FLAG_IGNORE = 1U << 0,
    MICROS_ICONV_FLAG_TRANSLIT = 1U << 1,
    MICROS_ICONV_BOM_UNDECIDED = 0,
    MICROS_ICONV_BOM_BE = 1,
    MICROS_ICONV_BOM_LE = 2,
};

struct micros_iconv_state {
    enum micros_iconv_encoding from_enc;
    enum micros_iconv_encoding to_enc;
    uint32_t flags;
    uint8_t in_bom_state;
    bool out_bom_emitted;
};

int micros_iconv_open_core(
    const char *tocode,
    const char *fromcode,
    struct micros_iconv_state *out
);

size_t micros_iconv_core(
    struct micros_iconv_state *state,
    char **inbuf,
    size_t *inbytesleft,
    char **outbuf,
    size_t *outbytesleft,
    int *err_out
);

#endif
