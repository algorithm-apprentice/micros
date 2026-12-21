#include "lib/posix/posix_sysdb_core.h"

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifndef MICROS_HOST_TEST
#include <fnmatch.h>
#endif

static int pfn_isblank(int c)
{
    return c == ' ' || c == '\t';
}

static bool pfn_match_posix_class(const char *name, size_t len, unsigned char c)
{
    static const struct {
        const char name[7];
        int (*fn)(int);
    } classes[] = {
        {"alnum", isalnum}, {"alpha", isalpha}, {"blank", pfn_isblank},
        {"cntrl", iscntrl}, {"digit", isdigit}, {"graph", isgraph},
        {"lower", islower}, {"print", isprint}, {"punct", ispunct},
        {"space", isspace}, {"upper", isupper}, {"xdigit", isxdigit},
    };

    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); ++i) {
        if (strlen(classes[i].name) == len && memcmp(name, classes[i].name, len) == 0) {
            return classes[i].fn((int)c) != 0;
        }
    }
    return false;
}

/*
 * Parses a bracket expression starting right after '['.
 * Returns:
 *   1 if closed and matched `ch` (*after_out points past ']'),
 *   0 if closed and did not match `ch` (*after_out points past ']'),
 *  -1 if unclosed (caller should treat '[' as a literal character).
 */
static unsigned char pfn_fold(unsigned char c, bool casefold)
{
    return casefold ? (unsigned char)tolower((int)c) : c;
}

static int pfn_match_bracket(
    const char *p,
    unsigned char ch,
    bool noescape,
    bool casefold,
    const char **after_out
)
{
    bool negate = false;
    bool matched = false;
    bool first = true;
    unsigned char fch = pfn_fold(ch, casefold);

    if (*p == '!' || *p == '^') {
        negate = true;
        ++p;
    }
    while (*p != '\0' && (first || *p != ']')) {
        first = false;
        if (p[0] == '[' && p[1] == ':') {
            const char *cls_start = p + 2;
            const char *cls_end = cls_start;

            while (*cls_end != '\0' && !(cls_end[0] == ':' && cls_end[1] == ']')) {
                ++cls_end;
            }
            if (cls_end[0] == ':' && cls_end[1] == ']') {
                size_t clen = (size_t)(cls_end - cls_start);

                if (
                    pfn_match_posix_class(cls_start, clen, ch)
                    || (
                        casefold
                        && (
                            pfn_match_posix_class(cls_start, clen, (unsigned char)tolower((int)ch))
                            || pfn_match_posix_class(cls_start, clen, (unsigned char)toupper((int)ch))
                        )
                    )
                ) {
                    matched = true;
                }
                p = cls_end + 2;
                continue;
            }
        }
        {
            unsigned char lo;

            if (!noescape && *p == '\\' && p[1] != '\0') {
                ++p;
            }
            lo = (unsigned char)*p++;
            if (*p == '-' && p[1] != '\0' && p[1] != ']') {
                unsigned char hi;

                ++p;
                if (!noescape && *p == '\\' && p[1] != '\0') {
                    ++p;
                }
                hi = (unsigned char)*p++;
                if (lo <= hi) {
                    unsigned char lo_ch = (unsigned char)tolower((int)ch);
                    unsigned char hi_ch = (unsigned char)toupper((int)ch);

                    if (
                        (ch >= lo && ch <= hi)
                        || (casefold && ((lo_ch >= lo && lo_ch <= hi) || (hi_ch >= lo && hi_ch <= hi)))
                    ) {
                        matched = true;
                    }
                }
            } else if (fch == pfn_fold(lo, casefold)) {
                matched = true;
            }
        }
    }
    if (*p != ']') {
        return -1;
    }
    *after_out = p + 1;
    return (negate ? !matched : matched) ? 1 : 0;
}

static bool pfn_is_leading_period(const char *str_start, const char *s, int flags)
{
    if ((flags & PLIBC_FNM_PERIOD) == 0 || *s != '.') {
        return false;
    }
    if (s == str_start) {
        return true;
    }
    if ((flags & PLIBC_FNM_PATHNAME) != 0 && s[-1] == '/') {
        return true;
    }
    return false;
}

int plibc_fnmatch(const char *pattern, const char *string, int flags)
{
    const char *p = pattern;
    const char *s = string;
    const char *star_p = NULL;
    const char *star_s = NULL;
    bool pathname = (flags & PLIBC_FNM_PATHNAME) != 0;
    bool noescape = (flags & PLIBC_FNM_NOESCAPE) != 0;
    bool casefold = (flags & PLIBC_FNM_CASEFOLD) != 0;

    if (pattern == NULL || string == NULL) {
        return PLIBC_FNM_NOMATCH;
    }
    for (;;) {
        if (*p == '*') {
            if (pfn_is_leading_period(string, s, flags)) {
                return PLIBC_FNM_NOMATCH;
            }
            while (*p == '*') {
                ++p;
            }
            star_p = p;
            star_s = s;
            continue;
        }
        if (*s == '\0') {
            return *p == '\0' ? 0 : PLIBC_FNM_NOMATCH;
        }
        if (*p == '?') {
            if ((pathname && *s == '/') || pfn_is_leading_period(string, s, flags)) {
                goto backtrack;
            }
            ++p;
            ++s;
            continue;
        }
        if (*p == '[') {
            const char *after = NULL;
            int br;

            if ((pathname && *s == '/') || pfn_is_leading_period(string, s, flags)) {
                /* Even an unclosed '[' cannot match '/' or '.'. */
                goto backtrack;
            }
            br = pfn_match_bracket(p + 1, (unsigned char)*s, noescape, casefold, &after);
            if (br == 1) {
                p = after;
                ++s;
                continue;
            }
            if (br == 0) {
                goto backtrack;
            }
            /* Unclosed '[': fall through to literal '[' match. */
        }
        if (!noescape && *p == '\\') {
            if (p[1] == '\0') {
                goto backtrack;
            }
            ++p;
        }
        if (*p != '\0' && pfn_fold((unsigned char)*p, casefold) == pfn_fold((unsigned char)*s, casefold)) {
            if (pathname && *s == '/') {
                /* Do not let an earlier '*' backtrack across a '/' boundary. */
                star_p = NULL;
                star_s = NULL;
            }
            ++p;
            ++s;
            continue;
        }
backtrack:
        if (star_p != NULL) {
            if (pathname && *star_s == '/') {
                return PLIBC_FNM_NOMATCH;
            }
            if (*star_s == '\0') {
                return PLIBC_FNM_NOMATCH;
            }
            ++star_s;
            p = star_p;
            s = star_s;
            continue;
        }
        return PLIBC_FNM_NOMATCH;
    }
}

#ifndef MICROS_HOST_TEST
_Static_assert(PLIBC_FNM_NOMATCH == FNM_NOMATCH, "FNM_NOMATCH mismatch");
_Static_assert(PLIBC_FNM_PATHNAME == FNM_PATHNAME, "FNM_PATHNAME mismatch");
_Static_assert(PLIBC_FNM_PERIOD == FNM_PERIOD, "FNM_PERIOD mismatch");
_Static_assert(PLIBC_FNM_NOESCAPE == FNM_NOESCAPE, "FNM_NOESCAPE mismatch");
_Static_assert(PLIBC_FNM_CASEFOLD == FNM_CASEFOLD, "FNM_CASEFOLD mismatch");

int fnmatch(const char *pattern, const char *string, int flags)
{
    return plibc_fnmatch(pattern, string, flags);
}
#endif
