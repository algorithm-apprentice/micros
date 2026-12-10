#include "lib/posix/posix_wchar_core.h"

#include "lib/posix/posix_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static bool pw_str_eq(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == *b;
}

bool micros_mbsinit_core(const struct micros_mbstate *ps)
{
    return ps == NULL || (ps->expected == 0 && ps->reserved == 0);
}

size_t micros_mbrtowc_core(
    int32_t *pwc,
    const char *s,
    size_t n,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
)
{
    struct micros_mbstate dummy = {0};

    if (ps == NULL) {
        ps = &dummy;
    }
    if (s == NULL) {
        if (ps->expected != 0) {
            *ps = (struct micros_mbstate){0};
            if (err_out != NULL) {
                *err_out = MICROS_POSIX_EILSEQ;
            }
            return (size_t)-1;
        }
        return 0;
    }
    if (n == 0) {
        return (size_t)-2;
    }
    if (!utf8) {
        uint8_t b = (uint8_t)s[0];

        *ps = (struct micros_mbstate){0};
        if (pwc != NULL) {
            *pwc = (int32_t)b;
        }
        return b == 0 ? 0U : 1U;
    }

    for (size_t i = 0; i < n; ++i) {
        uint8_t b = (uint8_t)s[i];

        if (ps->expected == 0) {
            if (b < 0x80U) {
                if (pwc != NULL) {
                    *pwc = (int32_t)b;
                }
                return b == 0 ? 0U : 1U;
            }
            if (b >= 0xC2U && b <= 0xDFU) {
                ps->codepoint = (uint32_t)(b & 0x1FU);
                ps->expected = 2U;
                ps->seen = 1U;
                ps->min_bytes = 2U;
            } else if (b >= 0xE0U && b <= 0xEFU) {
                ps->codepoint = (uint32_t)(b & 0x0FU);
                ps->expected = 3U;
                ps->seen = 1U;
                ps->min_bytes = 3U;
            } else if (b >= 0xF0U && b <= 0xF4U) {
                ps->codepoint = (uint32_t)(b & 0x07U);
                ps->expected = 4U;
                ps->seen = 1U;
                ps->min_bytes = 4U;
            } else {
                *ps = (struct micros_mbstate){0};
                if (err_out != NULL) {
                    *err_out = MICROS_POSIX_EILSEQ;
                }
                return (size_t)-1;
            }
        } else {
            if ((b & 0xC0U) != 0x80U) {
                *ps = (struct micros_mbstate){0};
                if (err_out != NULL) {
                    *err_out = MICROS_POSIX_EILSEQ;
                }
                return (size_t)-1;
            }
            if (ps->seen == 1U) {
                if (ps->expected == 3U) {
                    if ((ps->codepoint == 0U && b < 0xA0U) || (ps->codepoint == 0x0DU && b >= 0xA0U)) {
                        *ps = (struct micros_mbstate){0};
                        if (err_out != NULL) {
                            *err_out = MICROS_POSIX_EILSEQ;
                        }
                        return (size_t)-1;
                    }
                } else if (ps->expected == 4U) {
                    if ((ps->codepoint == 0U && b < 0x90U) || (ps->codepoint == 4U && b >= 0x90U)) {
                        *ps = (struct micros_mbstate){0};
                        if (err_out != NULL) {
                            *err_out = MICROS_POSIX_EILSEQ;
                        }
                        return (size_t)-1;
                    }
                }
            }
            ps->codepoint = (ps->codepoint << 6) | (uint32_t)(b & 0x3FU);
            ++ps->seen;
            if (ps->seen == ps->expected) {
                uint32_t cp = ps->codepoint;

                *ps = (struct micros_mbstate){0};
                if (pwc != NULL) {
                    *pwc = (int32_t)cp;
                }
                return i + 1U;
            }
        }
    }
    return (size_t)-2;
}

size_t micros_wcrtomb_core(
    char *s,
    int32_t wc,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
)
{
    if (ps != NULL) {
        *ps = (struct micros_mbstate){0};
    }
    if (s == NULL) {
        return 1U;
    }
    if (!utf8) {
        if (wc < 0 || wc > 0xFF) {
            if (err_out != NULL) {
                *err_out = MICROS_POSIX_EILSEQ;
            }
            return (size_t)-1;
        }
        s[0] = (char)(uint8_t)wc;
        return 1U;
    }
    if (wc < 0 || wc > 0x10FFFF || (wc >= 0xD800 && wc <= 0xDFFF)) {
        if (err_out != NULL) {
            *err_out = MICROS_POSIX_EILSEQ;
        }
        return (size_t)-1;
    }
    {
        uint32_t cp = (uint32_t)wc;

        if (cp <= 0x7FU) {
            s[0] = (char)cp;
            return 1U;
        }
        if (cp <= 0x7FFU) {
            s[0] = (char)(0xC0U | (cp >> 6));
            s[1] = (char)(0x80U | (cp & 0x3FU));
            return 2U;
        }
        if (cp <= 0xFFFFU) {
            s[0] = (char)(0xE0U | (cp >> 12));
            s[1] = (char)(0x80U | ((cp >> 6) & 0x3FU));
            s[2] = (char)(0x80U | (cp & 0x3FU));
            return 3U;
        }
        s[0] = (char)(0xF0U | (cp >> 18));
        s[1] = (char)(0x80U | ((cp >> 12) & 0x3FU));
        s[2] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        s[3] = (char)(0x80U | (cp & 0x3FU));
        return 4U;
    }
}

size_t micros_mbsnrtowcs_core(
    int32_t *dst,
    const char **src,
    size_t nms,
    size_t len,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
)
{
    const char *p;
    size_t rem = nms;
    size_t written = 0;
    struct micros_mbstate local_state;
    struct micros_mbstate *st;

    if (src == NULL || *src == NULL) {
        return 0;
    }
    p = *src;
    if (dst == NULL) {
        local_state = ps != NULL ? *ps : (struct micros_mbstate){0};
        st = &local_state;
    } else {
        st = ps;
    }
    while (rem > 0 && (dst == NULL || written < len)) {
        int32_t wc = 0;
        size_t step = rem < 4U ? rem : 4U;
        size_t rc = micros_mbrtowc_core(&wc, p, step, st, utf8, err_out);

        if (rc == (size_t)-1) {
            if (dst != NULL) {
                *src = p;
            }
            return (size_t)-1;
        }
        if (rc == (size_t)-2) {
            p += step;
            rem -= step;
            if (rem == 0) {
                if (dst != NULL) {
                    *src = p;
                }
                return written;
            }
            continue;
        }
        if (rc == 0) {
            if (dst != NULL) {
                dst[written] = 0;
                *src = NULL;
            }
            return written;
        }
        if (dst != NULL) {
            dst[written] = wc;
        }
        ++written;
        p += rc;
        rem -= rc;
    }
    if (dst != NULL) {
        *src = p;
    }
    return written;
}

size_t micros_wcsnrtombs_core(
    char *dst,
    const int32_t **src,
    size_t nwc,
    size_t len,
    struct micros_mbstate *ps,
    bool utf8,
    int *err_out
)
{
    const int32_t *p;
    size_t rem = nwc;
    size_t written = 0;

    if (src == NULL || *src == NULL) {
        return 0;
    }
    p = *src;
    while (rem > 0 && (dst == NULL || written < len)) {
        char tmp[4];
        struct micros_mbstate probe = ps != NULL ? *ps : (struct micros_mbstate){0};
        size_t k = micros_wcrtomb_core(tmp, *p, &probe, utf8, err_out);

        if (k == (size_t)-1) {
            if (dst != NULL) {
                *src = p;
            }
            return (size_t)-1;
        }
        if (*p == 0) {
            if (dst != NULL) {
                if (k > len - written) {
                    *src = p;
                    return written;
                }
                dst[written] = '\0';
                if (ps != NULL) {
                    *ps = probe;
                }
                *src = NULL;
            }
            return written;
        }
        if (dst != NULL) {
            if (k > len - written) {
                *src = p;
                return written;
            }
            for (size_t i = 0; i < k; ++i) {
                dst[written + i] = tmp[i];
            }
            if (ps != NULL) {
                *ps = probe;
            }
        }
        written += k;
        ++p;
        --rem;
    }
    if (dst != NULL) {
        *src = p;
    }
    return written;
}

uint32_t micros_wctype_lookup_core(const char *property)
{
    static const struct {
        const char *name;
        uint32_t id;
    } table[] = {
        {"alnum", MICROS_WCTYPE_ALNUM},
        {"alpha", MICROS_WCTYPE_ALPHA},
        {"blank", MICROS_WCTYPE_BLANK},
        {"cntrl", MICROS_WCTYPE_CNTRL},
        {"digit", MICROS_WCTYPE_DIGIT},
        {"graph", MICROS_WCTYPE_GRAPH},
        {"lower", MICROS_WCTYPE_LOWER},
        {"print", MICROS_WCTYPE_PRINT},
        {"punct", MICROS_WCTYPE_PUNCT},
        {"space", MICROS_WCTYPE_SPACE},
        {"upper", MICROS_WCTYPE_UPPER},
        {"xdigit", MICROS_WCTYPE_XDIGIT},
    };

    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (pw_str_eq(property, table[i].name)) {
            return table[i].id;
        }
    }
    return MICROS_WCTYPE_NONE;
}

uint32_t micros_wctrans_lookup_core(const char *charclass)
{
    if (pw_str_eq(charclass, "tolower")) {
        return MICROS_WCTRANS_TOLOWER;
    }
    if (pw_str_eq(charclass, "toupper")) {
        return MICROS_WCTRANS_TOUPPER;
    }
    return MICROS_WCTRANS_NONE;
}

static bool pw_is_combining(uint32_t wc)
{
    return (wc >= 0x0300U && wc <= 0x036FU)
        || (wc >= 0x1AB0U && wc <= 0x1AFFU)
        || (wc >= 0x1DC0U && wc <= 0x1DFFU)
        || (wc >= 0x20D0U && wc <= 0x20FFU)
        || (wc >= 0xFE20U && wc <= 0xFE2FU);
}

static bool pw_is_wide_cp(uint32_t wc)
{
    return (wc >= 0x1100U && wc <= 0x115FU)
        || (wc >= 0x2E80U && wc <= 0xA4CFU && wc != 0x303FU)
        || (wc >= 0xAC00U && wc <= 0xD7A3U)
        || (wc >= 0xF900U && wc <= 0xFAFFU)
        || (wc >= 0xFE10U && wc <= 0xFE19U)
        || (wc >= 0xFE30U && wc <= 0xFE6FU)
        || (wc >= 0xFF00U && wc <= 0xFF60U)
        || (wc >= 0xFFE0U && wc <= 0xFFE6U)
        || (wc >= 0x1F300U && wc <= 0x1FAFFU)
        || (wc >= 0x20000U && wc <= 0x3FFFDU);
}

static bool pw_is_valid_unicode(uint32_t wc)
{
    if (wc > 0x10FFFFU) {
        return false;
    }
    if (wc >= 0xD800U && wc <= 0xDFFFU) {
        return false;
    }
    if ((wc & 0xFFFEU) == 0xFFFEU) {
        return false;
    }
    return true;
}

static bool pw_is_upper_u(uint32_t wc, bool utf8)
{
    if (wc >= 'A' && wc <= 'Z') {
        return true;
    }
    if (!utf8) {
        return false;
    }
    if ((wc >= 0x00C0U && wc <= 0x00D6U) || (wc >= 0x00D8U && wc <= 0x00DEU)) {
        return true;
    }
    return wc == 0x0178U || wc == 0x0160U || wc == 0x017DU || wc == 0x0152U;
}

static bool pw_is_lower_u(uint32_t wc, bool utf8)
{
    if (wc >= 'a' && wc <= 'z') {
        return true;
    }
    if (!utf8) {
        return false;
    }
    if ((wc >= 0x00DFU && wc <= 0x00F6U) || (wc >= 0x00F8U && wc <= 0x00FFU)) {
        return true;
    }
    return wc == 0x00B5U || wc == 0x0161U || wc == 0x017EU || wc == 0x0153U;
}

static bool pw_is_alpha_u(uint32_t wc, bool utf8)
{
    if (pw_is_upper_u(wc, utf8) || pw_is_lower_u(wc, utf8)) {
        return true;
    }
    if (!utf8) {
        return false;
    }
    return wc == 0x00AAU || wc == 0x00BAU
        || (wc >= 0x0100U && wc <= 0x024FU)
        || (wc >= 0x0370U && wc <= 0x03FFU && wc != 0x037EU && wc != 0x0387U)
        || (wc >= 0x0400U && wc <= 0x04FFU)
        || (wc >= 0x3041U && wc <= 0x30FFU)
        || (wc >= 0x4E00U && wc <= 0x9FFFU)
        || (wc >= 0xAC00U && wc <= 0xD7A3U);
}

static bool pw_is_space_u(uint32_t wc, bool utf8)
{
    if (wc == ' ' || (wc >= '\t' && wc <= '\r')) {
        return true;
    }
    if (!utf8) {
        return false;
    }
    return wc == 0x00A0U || wc == 0x1680U || (wc >= 0x2000U && wc <= 0x200AU)
        || wc == 0x2028U || wc == 0x2029U || wc == 0x202FU || wc == 0x205FU || wc == 0x3000U;
}

static bool pw_is_cntrl_u(uint32_t wc, bool utf8)
{
    if (wc <= 0x1FU || wc == 0x7FU) {
        return true;
    }
    if (!utf8) {
        return false;
    }
    return wc >= 0x80U && wc <= 0x9FU;
}

static bool pw_is_print_u(uint32_t wc, bool utf8)
{
    if (wc >= 0x20U && wc <= 0x7EU) {
        return true;
    }
    if (!utf8) {
        return false;
    }
    return wc >= 0xA0U && pw_is_valid_unicode(wc);
}

int micros_iswctype_core(uint32_t wc, uint32_t desc, bool utf8)
{
    if (wc == MICROS_WEOF_U32) {
        return 0;
    }
    switch (desc) {
    case MICROS_WCTYPE_ALNUM:
        return (pw_is_alpha_u(wc, utf8) || (wc >= '0' && wc <= '9')) ? 1 : 0;
    case MICROS_WCTYPE_ALPHA:
        return pw_is_alpha_u(wc, utf8) ? 1 : 0;
    case MICROS_WCTYPE_BLANK:
        return (wc == ' ' || wc == '\t' || (utf8 && (wc == 0x00A0U || wc == 0x3000U))) ? 1 : 0;
    case MICROS_WCTYPE_CNTRL:
        return pw_is_cntrl_u(wc, utf8) ? 1 : 0;
    case MICROS_WCTYPE_DIGIT:
        return (wc >= '0' && wc <= '9') ? 1 : 0;
    case MICROS_WCTYPE_GRAPH:
        return (pw_is_print_u(wc, utf8) && !pw_is_space_u(wc, utf8)) ? 1 : 0;
    case MICROS_WCTYPE_LOWER:
        return pw_is_lower_u(wc, utf8) ? 1 : 0;
    case MICROS_WCTYPE_PRINT:
        return pw_is_print_u(wc, utf8) ? 1 : 0;
    case MICROS_WCTYPE_PUNCT:
        return (
            pw_is_print_u(wc, utf8)
            && !pw_is_space_u(wc, utf8)
            && !pw_is_alpha_u(wc, utf8)
            && !(wc >= '0' && wc <= '9')
        ) ? 1 : 0;
    case MICROS_WCTYPE_SPACE:
        return pw_is_space_u(wc, utf8) ? 1 : 0;
    case MICROS_WCTYPE_UPPER:
        return pw_is_upper_u(wc, utf8) ? 1 : 0;
    case MICROS_WCTYPE_XDIGIT:
        return (
            (wc >= '0' && wc <= '9')
            || (wc >= 'a' && wc <= 'f')
            || (wc >= 'A' && wc <= 'F')
        ) ? 1 : 0;
    default:
        return 0;
    }
}

uint32_t micros_towctrans_core(uint32_t wc, uint32_t desc, bool utf8)
{
    if (wc == MICROS_WEOF_U32) {
        return MICROS_WEOF_U32;
    }
    if (desc == MICROS_WCTRANS_TOLOWER) {
        if (wc >= 'A' && wc <= 'Z') {
            return wc + 0x20U;
        }
        if (utf8) {
            if ((wc >= 0x00C0U && wc <= 0x00D6U) || (wc >= 0x00D8U && wc <= 0x00DEU)) {
                return wc + 0x20U;
            }
            if (wc == 0x0178U) return 0x00FFU;
            if (wc == 0x0160U) return 0x0161U;
            if (wc == 0x017DU) return 0x017EU;
            if (wc == 0x0152U) return 0x0153U;
        }
        return wc;
    }
    if (desc == MICROS_WCTRANS_TOUPPER) {
        if (wc >= 'a' && wc <= 'z') {
            return wc - 0x20U;
        }
        if (utf8) {
            if ((wc >= 0x00E0U && wc <= 0x00F6U) || (wc >= 0x00F8U && wc <= 0x00FEU)) {
                return wc - 0x20U;
            }
            if (wc == 0x00FFU) return 0x0178U;
            if (wc == 0x0161U) return 0x0160U;
            if (wc == 0x017EU) return 0x017DU;
            if (wc == 0x0153U) return 0x0152U;
        }
        return wc;
    }
    return wc;
}

int micros_wcwidth_core(int32_t wc, bool utf8)
{
    uint32_t u;

    if (wc == 0) {
        return 0;
    }
    if (wc < 0) {
        return -1;
    }
    u = (uint32_t)wc;
    if (pw_is_cntrl_u(u, utf8) || !pw_is_print_u(u, utf8)) {
        return -1;
    }
    if (utf8 && pw_is_combining(u)) {
        return 0;
    }
    if (utf8 && pw_is_wide_cp(u)) {
        return 2;
    }
    return 1;
}

int micros_wcswidth_core(const int32_t *pwcs, size_t n, bool utf8)
{
    int total = 0;

    if (pwcs == NULL) {
        return 0;
    }
    for (size_t i = 0; i < n && pwcs[i] != 0; ++i) {
        int w = micros_wcwidth_core(pwcs[i], utf8);

        if (w < 0) {
            return -1;
        }
        if (total > INT32_MAX - w) {
            return INT32_MAX;
        }
        total += w;
    }
    return total;
}
