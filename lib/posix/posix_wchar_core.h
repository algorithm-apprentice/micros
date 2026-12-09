#ifndef MICROS_LIB_POSIX_WCHAR_CORE_H
#define MICROS_LIB_POSIX_WCHAR_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MICROS_WEOF_U32 UINT32_C(0xffffffff)

enum {
    MICROS_WCTYPE_NONE = 0,
    MICROS_WCTYPE_ALNUM = 1,
    MICROS_WCTYPE_ALPHA = 2,
    MICROS_WCTYPE_BLANK = 3,
    MICROS_WCTYPE_CNTRL = 4,
    MICROS_WCTYPE_DIGIT = 5,
    MICROS_WCTYPE_GRAPH = 6,
    MICROS_WCTYPE_LOWER = 7,
    MICROS_WCTYPE_PRINT = 8,
    MICROS_WCTYPE_PUNCT = 9,
    MICROS_WCTYPE_SPACE = 10,
    MICROS_WCTYPE_UPPER = 11,
    MICROS_WCTYPE_XDIGIT = 12,

    MICROS_WCTRANS_NONE = 0,
    MICROS_WCTRANS_TOLOWER = 1,
    MICROS_WCTRANS_TOUPPER = 2,
};

struct micros_mbstate {
    uint32_t codepoint;
    uint8_t expected;
    uint8_t seen;
    uint8_t min_bytes;
    uint8_t reserved;
};

bool micros_mbsinit_core(const struct micros_mbstate *ps);

size_t micros_mbrtowc_core(
    int32_t *pwc,
    const char *s,
    size_t n,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
);

size_t micros_wcrtomb_core(
    char *s,
    int32_t wc,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
);

size_t micros_mbsnrtowcs_core(
    int32_t *dst,
    const char **src,
    size_t nms,
    size_t len,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
);

size_t micros_wcsnrtombs_core(
    char *dst,
    const int32_t **src,
    size_t nwc,
    size_t len,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
);

uint32_t micros_wctype_lookup_core(const char *property);
uint32_t micros_wctrans_lookup_core(const char *charclass);
int micros_iswctype_core(uint32_t wc, uint32_t desc, bool utf8);
uint32_t micros_towctrans_core(uint32_t wc, uint32_t desc, bool utf8);
int micros_wcwidth_core(int32_t wc, bool utf8);
int micros_wcswidth_core(const int32_t *pwcs, size_t n, bool utf8);

#endif
