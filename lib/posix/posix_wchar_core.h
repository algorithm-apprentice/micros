#ifndef PLIBC_LIB_POSIX_WCHAR_CORE_H
#define PLIBC_LIB_POSIX_WCHAR_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PLIBC_WEOF_U32 UINT32_C(0xffffffff)

enum {
    PLIBC_WCTYPE_NONE = 0,
    PLIBC_WCTYPE_ALNUM = 1,
    PLIBC_WCTYPE_ALPHA = 2,
    PLIBC_WCTYPE_BLANK = 3,
    PLIBC_WCTYPE_CNTRL = 4,
    PLIBC_WCTYPE_DIGIT = 5,
    PLIBC_WCTYPE_GRAPH = 6,
    PLIBC_WCTYPE_LOWER = 7,
    PLIBC_WCTYPE_PRINT = 8,
    PLIBC_WCTYPE_PUNCT = 9,
    PLIBC_WCTYPE_SPACE = 10,
    PLIBC_WCTYPE_UPPER = 11,
    PLIBC_WCTYPE_XDIGIT = 12,

    PLIBC_WCTRANS_NONE = 0,
    PLIBC_WCTRANS_TOLOWER = 1,
    PLIBC_WCTRANS_TOUPPER = 2,
};

struct plibc_mbstate {
    uint32_t codepoint;
    uint8_t expected;
    uint8_t seen;
    uint8_t min_bytes;
    uint8_t reserved;
};

bool plibc_mbsinit_core(const struct plibc_mbstate *ps);

size_t plibc_mbrtowc_core(
    int32_t *pwc,
    const char *s,
    size_t n,
    struct plibc_mbstate *ps,
    bool utf8,
    int *err_out
);

size_t plibc_wcrtomb_core(
    char *s,
    int32_t wc,
    struct plibc_mbstate *ps,
    bool utf8,
    int *err_out
);

size_t plibc_mbsnrtowcs_core(
    int32_t *dst,
    const char **src,
    size_t nms,
    size_t len,
    struct plibc_mbstate *ps,
    bool utf8,
    int *err_out
);

size_t plibc_wcsnrtombs_core(
    char *dst,
    const int32_t **src,
    size_t nwc,
    size_t len,
    struct plibc_mbstate *ps,
    bool utf8,
    int *err_out
);

uint32_t plibc_wctype_lookup_core(const char *property);
uint32_t plibc_wctrans_lookup_core(const char *charclass);
int plibc_iswctype_core(uint32_t wc, uint32_t desc, bool utf8);
uint32_t plibc_towctrans_core(uint32_t wc, uint32_t desc, bool utf8);
int plibc_wcwidth_core(int32_t wc, bool utf8);
int plibc_wcswidth_core(const int32_t *pwcs, size_t n, bool utf8);

#endif
