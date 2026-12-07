#include "user/posix_utils/pu_core.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum pua_atom_kind {
    PUA_ATOM_CHAR = 1,
    PUA_ATOM_ANY,
    PUA_ATOM_CLASS,
};

struct pua_atom {
    enum pua_atom_kind kind;
    unsigned char ch;
    bool star;
    uint8_t bitmap[32];
};

static void pua_bitmap_set(uint8_t bm[32], unsigned char c, bool icase)
{
    bm[c >> 3] |= (uint8_t)(1U << (c & 7U));
    if (icase) {
        unsigned char lo = (unsigned char)tolower(c);
        unsigned char hi = (unsigned char)toupper(c);

        bm[lo >> 3] |= (uint8_t)(1U << (lo & 7U));
        bm[hi >> 3] |= (uint8_t)(1U << (hi & 7U));
    }
}

static bool pua_atom_matches(const struct pua_atom *a, unsigned char c, bool icase)
{
    if (a->kind == PUA_ATOM_ANY) {
        return true;
    }
    if (a->kind == PUA_ATOM_CHAR) {
        if (icase) {
            return tolower(a->ch) == tolower(c);
        }
        return a->ch == c;
    }
    return (a->bitmap[c >> 3] & (uint8_t)(1U << (c & 7U))) != 0;
}

static uint64_t pua_epsilon_closure(uint64_t states, const struct pua_atom *atoms, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if ((states & (UINT64_C(1) << i)) != 0 && atoms[i].star) {
            states |= UINT64_C(1) << (i + 1U);
        }
    }
    return states;
}

int pu_bre_match(const char *pattern, const char *line, bool icase)
{
    struct pua_atom *atoms;
    size_t count = 0;
    bool anchor_start = false;
    bool anchor_end = false;
    const char *p;
    size_t line_len;
    int matched = 0;

    if (pattern == NULL || line == NULL) {
        return -1;
    }
    atoms = (struct pua_atom *)calloc(PU_BRE_ATOM_MAX, sizeof(*atoms));
    if (atoms == NULL) {
        return -1;
    }
    p = pattern;
    if (*p == '^') {
        anchor_start = true;
        ++p;
    }
    while (*p != '\0') {
        struct pua_atom a;

        if (*p == '$' && p[1] == '\0') {
            anchor_end = true;
            ++p;
            break;
        }
        if (count >= PU_BRE_ATOM_MAX) {
            free(atoms);
            return -1;
        }
        memset(&a, 0, sizeof(a));
        if (*p == '\\') {
            if (p[1] == '\0') {
                free(atoms);
                return -1;
            }
            a.kind = PUA_ATOM_CHAR;
            a.ch = (unsigned char)p[1];
            p += 2;
        } else if (*p == '.') {
            a.kind = PUA_ATOM_ANY;
            ++p;
        } else if (*p == '[') {
            bool negate = false;
            bool first = true;

            a.kind = PUA_ATOM_CLASS;
            ++p;
            if (*p == '^') {
                negate = true;
                ++p;
            }
            while (*p != '\0' && (first || *p != ']')) {
                unsigned char lo = (unsigned char)*p++;

                first = false;
                if (*p == '-' && p[1] != '\0' && p[1] != ']') {
                    unsigned char hi = (unsigned char)p[1];

                    p += 2;
                    if (lo > hi) {
                        free(atoms);
                        return -1;
                    }
                    for (unsigned int c = lo; c <= hi; ++c) {
                        pua_bitmap_set(a.bitmap, (unsigned char)c, icase);
                    }
                } else {
                    pua_bitmap_set(a.bitmap, lo, icase);
                }
            }
            if (*p != ']') {
                free(atoms);
                return -1;
            }
            ++p;
            if (negate) {
                for (size_t i = 0; i < 32; ++i) {
                    a.bitmap[i] = (uint8_t)~a.bitmap[i];
                }
            }
        } else {
            a.kind = PUA_ATOM_CHAR;
            a.ch = (unsigned char)*p++;
        }
        if (*p == '*') {
            a.star = true;
            while (*p == '*') {
                ++p;
            }
        }
        atoms[count++] = a;
    }

    line_len = strlen(line);
    {
        uint64_t accept = UINT64_C(1) << count;
        uint64_t states = pua_epsilon_closure(UINT64_C(1), atoms, count);

        if ((states & accept) != 0 && (!anchor_end || line_len == 0)) {
            matched = 1;
        }
        for (
            size_t pos = 0;
            !matched && pos < line_len && (states != 0 || !anchor_start);
            ++pos
        ) {
            unsigned char ch = (unsigned char)line[pos];
            uint64_t next = 0;

            if (!anchor_start) {
                states |= pua_epsilon_closure(UINT64_C(1), atoms, count);
            }
            for (size_t i = 0; i < count; ++i) {
                if ((states & (UINT64_C(1) << i)) != 0 && pua_atom_matches(&atoms[i], ch, icase)) {
                    next |= atoms[i].star ? (UINT64_C(1) << i) : (UINT64_C(1) << (i + 1U));
                }
            }
            states = pua_epsilon_closure(next, atoms, count);
            if ((states & accept) != 0 && (!anchor_end || pos + 1U == line_len)) {
                matched = 1;
            }
        }
        if (!matched && !anchor_start) {
            states = pua_epsilon_closure(UINT64_C(1), atoms, count);
            if ((states & accept) != 0) {
                matched = 1;
            }
        }
    }
    free(atoms);
    return matched;
}

bool pu_parse_mode(
    const char *spec,
    unsigned int cur_mode,
    unsigned int umask_val,
    unsigned int *out_mode
)
{
    const char *p = spec;
    unsigned int mode;

    if (spec == NULL || spec[0] == '\0' || out_mode == NULL) {
        return false;
    }
    /* Check pure octal first. */
    if (p[0] >= '0' && p[0] <= '7') {
        unsigned int val = 0;
        size_t digits = 0;

        while (*p != '\0') {
            if (*p < '0' || *p > '7' || digits >= 5U) {
                return false;
            }
            val = (val << 3) | (unsigned int)(*p - '0');
            ++digits;
            ++p;
        }
        if (val > 07777U) {
            return false;
        }
        *out_mode = val;
        return true;
    }
    mode = cur_mode & 07777U;
    for (;;) {
        unsigned int who = 0;
        bool who_specified = false;
        unsigned int eff_mask = 0;
        bool had_op = false;

        while (*p == 'u' || *p == 'g' || *p == 'o' || *p == 'a') {
            who_specified = true;
            if (*p == 'u') who |= 1U;
            else if (*p == 'g') who |= 2U;
            else if (*p == 'o') who |= 4U;
            else who |= 7U;
            ++p;
        }
        if (!who_specified) {
            who = 7U;
            eff_mask = umask_val & 0777U;
        }
        while (*p == '+' || *p == '-' || *p == '=') {
            char op = *p++;
            unsigned int bits = 0;
            unsigned int clear_mask = 0;

            had_op = true;
            while (*p == 'r' || *p == 'w' || *p == 'x' || *p == 'X' || *p == 's' || *p == 't') {
                char perm = *p++;

                if (perm == 'r') {
                    if ((who & 1U) != 0) bits |= 0400U;
                    if ((who & 2U) != 0) bits |= 0040U;
                    if ((who & 4U) != 0) bits |= 0004U;
                } else if (perm == 'w') {
                    if ((who & 1U) != 0) bits |= 0200U;
                    if ((who & 2U) != 0) bits |= 0020U;
                    if ((who & 4U) != 0) bits |= 0002U;
                } else if (perm == 'x' || (perm == 'X' && ((cur_mode & 0111U) != 0 || S_ISDIR(cur_mode)))) {
                    if ((who & 1U) != 0) bits |= 0100U;
                    if ((who & 2U) != 0) bits |= 0010U;
                    if ((who & 4U) != 0) bits |= 0001U;
                } else if (perm == 's') {
                    if ((who & 1U) != 0) bits |= 04000U;
                    if ((who & 2U) != 0) bits |= 02000U;
                } else if (perm == 't') {
                    bits |= 01000U;
                }
            }
            bits &= ~eff_mask;
            if ((who & 1U) != 0) clear_mask |= 04700U;
            if ((who & 2U) != 0) clear_mask |= 02070U;
            if ((who & 4U) != 0) clear_mask |= 00007U;
            if (who == 7U) clear_mask |= 01000U;
            if (op == '+') {
                mode |= bits;
            } else if (op == '-') {
                mode &= ~bits;
            } else {
                mode = (mode & ~clear_mask) | bits;
            }
        }
        if (!had_op) {
            return false;
        }
        if (*p == ',') {
            ++p;
            continue;
        }
        if (*p == '\0') {
            *out_mode = mode;
            return true;
        }
        return false;
    }
}

bool pu_basename(const char *path, const char *suffix, char *out, size_t cap)
{
    size_t len;
    size_t start;
    size_t blen;

    if (out == NULL || cap < 2U) {
        return false;
    }
    if (path == NULL || path[0] == '\0') {
        out[0] = '.';
        out[1] = '\0';
        return true;
    }
    len = strlen(path);
    while (len > 1U && path[len - 1U] == '/') {
        --len;
    }
    if (len == 1U && path[0] == '/') {
        out[0] = '/';
        out[1] = '\0';
        return true;
    }
    start = len;
    while (start > 0 && path[start - 1U] != '/') {
        --start;
    }
    blen = len - start;
    if (suffix != NULL) {
        size_t slen = strlen(suffix);

        if (slen > 0 && slen < blen && memcmp(path + start + blen - slen, suffix, slen) == 0) {
            blen -= slen;
        }
    }
    if (blen + 1U > cap) {
        return false;
    }
    memcpy(out, path + start, blen);
    out[blen] = '\0';
    return true;
}

bool pu_dirname(const char *path, char *out, size_t cap)
{
    size_t len;

    if (out == NULL || cap < 2U) {
        return false;
    }
    if (path == NULL || path[0] == '\0') {
        out[0] = '.';
        out[1] = '\0';
        return true;
    }
    len = strlen(path);
    while (len > 1U && path[len - 1U] == '/') {
        --len;
    }
    if (len == 1U && path[0] == '/') {
        out[0] = '/';
        out[1] = '\0';
        return true;
    }
    while (len > 0 && path[len - 1U] != '/') {
        --len;
    }
    if (len == 0) {
        out[0] = '.';
        out[1] = '\0';
        return true;
    }
    while (len > 1U && path[len - 1U] == '/') {
        --len;
    }
    if (len + 1U > cap) {
        return false;
    }
    memcpy(out, path, len);
    out[len] = '\0';
    return true;
}

static unsigned char pua_parse_tr_char(const char **pp)
{
    const char *p = *pp;

    if (*p != '\\' || p[1] == '\0') {
        *pp = p + 1;
        return (unsigned char)*p;
    }
    ++p;
    if (*p == 'n') { *pp = p + 1; return '\n'; }
    if (*p == 't') { *pp = p + 1; return '\t'; }
    if (*p == 'r') { *pp = p + 1; return '\r'; }
    if (*p == 'a') { *pp = p + 1; return '\a'; }
    if (*p == 'b') { *pp = p + 1; return '\b'; }
    if (*p == 'f') { *pp = p + 1; return '\f'; }
    if (*p == 'v') { *pp = p + 1; return '\v'; }
    if (*p >= '0' && *p <= '7') {
        unsigned int val = 0;

        for (int k = 0; k < 3 && *p >= '0' && *p <= '7'; ++k) {
            val = (val << 3) | (unsigned int)(*p++ - '0');
        }
        *pp = p;
        return (unsigned char)(val & 0xffU);
    }
    *pp = p + 1;
    return (unsigned char)*p;
}

bool pu_expand_tr_set(
    const char *spec,
    unsigned char *out,
    size_t cap,
    size_t *out_len
)
{
    const char *p = spec;
    size_t len = 0;

    if (spec == NULL || out == NULL || out_len == NULL) {
        return false;
    }
    while (*p != '\0') {
        unsigned char c1 = pua_parse_tr_char(&p);

        if (*p == '-' && p[1] != '\0') {
            unsigned char c2;

            ++p;
            c2 = pua_parse_tr_char(&p);
            if (c1 > c2) {
                return false;
            }
            for (unsigned int c = c1; c <= c2; ++c) {
                if (len >= cap) {
                    return false;
                }
                out[len++] = (unsigned char)c;
            }
        } else {
            if (len >= cap) {
                return false;
            }
            out[len++] = c1;
        }
    }
    *out_len = len;
    return true;
}

bool pu_parse_cut_ranges(
    const char *spec,
    struct pu_range *ranges,
    size_t max_ranges,
    size_t *count_out
)
{
    const char *p = spec;
    size_t count = 0;

    if (spec == NULL || spec[0] == '\0' || ranges == NULL || count_out == NULL) {
        return false;
    }
    for (;;) {
        size_t start = 1;
        size_t end = SIZE_MAX;
        bool has_start = false;
        bool has_dash = false;

        if (count >= max_ranges) {
            return false;
        }
        if (isdigit((unsigned char)*p)) {
            char *ep = NULL;
            unsigned long v;

            errno = 0;
            v = strtoul(p, &ep, 10);
            if (errno != 0 || ep == p || v == 0) {
                return false;
            }
            start = (size_t)v;
            p = ep;
            has_start = true;
        }
        if (*p == '-') {
            has_dash = true;
            ++p;
            if (isdigit((unsigned char)*p)) {
                char *ep = NULL;
                unsigned long v;

                errno = 0;
                v = strtoul(p, &ep, 10);
                if (errno != 0 || ep == p || v == 0) {
                    return false;
                }
                end = (size_t)v;
                p = ep;
            } else if (!has_start) {
                return false;
            }
        } else {
            if (!has_start) {
                return false;
            }
            end = start;
        }
        if (has_dash && end < start) {
            return false;
        }
        ranges[count].start = start;
        ranges[count].end = end;
        ++count;
        if (*p == ',') {
            ++p;
            if (*p == '\0') {
                return false;
            }
            continue;
        }
        if (*p == '\0') {
            *count_out = count;
            return true;
        }
        return false;
    }
}

bool pu_in_ranges(size_t index1, const struct pu_range *ranges, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (index1 >= ranges[i].start && index1 <= ranges[i].end) {
            return true;
        }
    }
    return false;
}

void pu_format_ls_mode(unsigned int mode, char out[11])
{
    if (S_ISDIR(mode)) out[0] = 'd';
    else if (S_ISFIFO(mode)) out[0] = 'p';
    else if (S_ISCHR(mode)) out[0] = 'c';
    else if (S_ISLNK(mode)) out[0] = 'l';
    else out[0] = '-';

    out[1] = (mode & 0400U) != 0 ? 'r' : '-';
    out[2] = (mode & 0200U) != 0 ? 'w' : '-';
    if ((mode & 04000U) != 0) {
        out[3] = (mode & 0100U) != 0 ? 's' : 'S';
    } else {
        out[3] = (mode & 0100U) != 0 ? 'x' : '-';
    }
    out[4] = (mode & 0040U) != 0 ? 'r' : '-';
    out[5] = (mode & 0020U) != 0 ? 'w' : '-';
    if ((mode & 02000U) != 0) {
        out[6] = (mode & 0010U) != 0 ? 's' : 'S';
    } else {
        out[6] = (mode & 0010U) != 0 ? 'x' : '-';
    }
    out[7] = (mode & 0004U) != 0 ? 'r' : '-';
    out[8] = (mode & 0002U) != 0 ? 'w' : '-';
    if ((mode & 01000U) != 0) {
        out[9] = (mode & 0001U) != 0 ? 't' : 'T';
    } else {
        out[9] = (mode & 0001U) != 0 ? 'x' : '-';
    }
    out[10] = '\0';
}

int pu_compare_lines(const char *a, const char *b, bool numeric, bool icase, bool reverse)
{
    int cmp = 0;

    if (numeric) {
        long long va = strtoll(a, NULL, 10);
        long long vb = strtoll(b, NULL, 10);

        if (va < vb) cmp = -1;
        else if (va > vb) cmp = 1;
    }
    if (cmp == 0) {
        if (icase) {
            const unsigned char *pa = (const unsigned char *)a;
            const unsigned char *pb = (const unsigned char *)b;

            while (*pa != '\0' && tolower(*pa) == tolower(*pb)) {
                ++pa;
                ++pb;
            }
            cmp = tolower(*pa) - tolower(*pb);
        } else {
            cmp = strcmp(a, b);
        }
    }
    return reverse ? -cmp : cmp;
}
