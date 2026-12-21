#include <ctype.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef MICROS_BSD_HOST_TEST
#include "include/bsd/vis.h"
#else
#include <vis.h>
#endif

static int bsd_is_extra(unsigned char ch, const char *extra)
{
    if (extra == NULL) {
        return 0;
    }
    while (*extra != '\0') {
        if ((unsigned char)*extra == ch) {
            return 1;
        }
        ++extra;
    }
    return 0;
}

static int bsd_needs_vis(unsigned char ch, int flag, const char *extra)
{
    if (bsd_is_extra(ch, extra)) {
        return 1;
    }
    if ((flag & VIS_ALL) != 0) {
        return 1;
    }
    if ((flag & VIS_DQ) != 0 && ch == '"') {
        return 1;
    }
    if ((flag & VIS_GLOB) != 0
        && (ch == '*' || ch == '?' || ch == '[' || ch == '#')) {
        return 1;
    }
    if ((flag & VIS_SHELL) != 0
        && strchr("'`\";&<>()|$~{}[]*?\\#", (int)ch) != NULL) {
        return 1;
    }
    if (ch == '\\' && (flag & VIS_NOSLASH) == 0) {
        return 1;
    }
    if (ch == ' ') {
        return (flag & VIS_SP) != 0;
    }
    if (ch == '\t') {
        return (flag & VIS_TAB) != 0;
    }
    if (ch == '\n') {
        return (flag & VIS_NL) != 0;
    }
    if ((flag & VIS_SAFE) != 0
        && (ch == '\b' || ch == '\007' || ch == '\r' || ch == '\t' || ch == '\n')) {
        return 0;
    }
    if (ch >= 0x20U && ch < 0x7fU) {
        return 0;
    }
    return 1;
}

static size_t bsd_vis_encode_one(
    char out[8],
    unsigned char ch,
    int flag,
    int nextc,
    const char *extra
)
{
    if (!bsd_needs_vis(ch, flag, extra)) {
        out[0] = (char)ch;
        return 1U;
    }
    if (ch == '\\' && (flag & VIS_NOSLASH) == 0) {
        out[0] = '\\';
        out[1] = '\\';
        return 2U;
    }
    if ((flag & VIS_CSTYLE) != 0) {
        char esc = '\0';

        switch (ch) {
        case '\n': esc = 'n'; break;
        case '\r': esc = 'r'; break;
        case '\b': esc = 'b'; break;
        case '\007': esc = 'a'; break;
        case '\v': esc = 'v'; break;
        case '\t': esc = 't'; break;
        case '\f': esc = 'f'; break;
        case ' ': esc = 's'; break;
        case '\0':
            if (nextc < '0' || nextc > '7') {
                esc = '0';
            }
            break;
        default:
            break;
        }
        if (esc != '\0') {
            out[0] = '\\';
            out[1] = esc;
            return 2U;
        }
    }
    if ((flag & VIS_OCTAL) != 0 || bsd_is_extra(ch, extra)
        || ch == ' ' || ch == '\t' || ch == '\n'
        || ((flag & (VIS_GLOB | VIS_SHELL | VIS_DQ | VIS_ALL)) != 0
            && ch >= 0x20U && ch < 0x7fU)) {
        out[0] = '\\';
        out[1] = (char)('0' + ((ch >> 6) & 7U));
        out[2] = (char)('0' + ((ch >> 3) & 7U));
        out[3] = (char)('0' + (ch & 7U));
        return 4U;
    }
    if (ch < 0x20U || ch == 0x7fU) {
        out[0] = '\\';
        out[1] = '^';
        out[2] = (ch == 0x7fU) ? '?' : (char)(ch + '@');
        return 3U;
    }
    out[0] = '\\';
    out[1] = 'M';
    if ((ch & 0x7fU) < 0x20U || (ch & 0x7fU) == 0x7fU) {
        out[2] = '^';
        out[3] = ((ch & 0x7fU) == 0x7fU) ? '?' : (char)((ch & 0x7fU) + '@');
    } else {
        out[2] = '-';
        out[3] = (char)(ch & 0x7fU);
    }
    return 4U;
}

char *snvis(char *dst, size_t dlen, int c, int flag, int nextc, const char *extra)
{
    char tmp[8];
    size_t n = bsd_vis_encode_one(tmp, (unsigned char)c, flag, nextc, extra);

    if (dst == NULL || dlen <= n) {
        errno = ENOSPC;
        return NULL;
    }
    memcpy(dst, tmp, n);
    dst[n] = '\0';
    return dst + n;
}

char *svis(char *dst, int c, int flag, int nextc, const char *extra)
{
    return snvis(dst, 8U, c, flag, nextc, extra);
}

char *nvis(char *dst, size_t dlen, int c, int flag, int nextc)
{
    return snvis(dst, dlen, c, flag, nextc, NULL);
}

char *vis(char *dst, int c, int flag, int nextc)
{
    return snvis(dst, 8U, c, flag, nextc, NULL);
}

int strnvisx(char *dst, size_t dlen, const char *src, size_t len, int flag)
{
    size_t pos = 0U;

    if (dst == NULL || src == NULL || dlen == 0U) {
        errno = EINVAL;
        return -1;
    }
    for (size_t i = 0U; i < len; ++i) {
        char tmp[8];
        int nextc = (i + 1U < len) ? (unsigned char)src[i + 1U] : 0;
        size_t n = bsd_vis_encode_one(tmp, (unsigned char)src[i], flag, nextc, NULL);

        if (pos + n >= dlen) {
            dst[pos] = '\0';
            errno = ENOSPC;
            return -1;
        }
        memcpy(dst + pos, tmp, n);
        pos += n;
    }
    dst[pos] = '\0';
    return (int)pos;
}

int strsnvis(char *dst, size_t dlen, const char *src, int flag, const char *extra)
{
    size_t pos = 0U;

    if (dst == NULL || src == NULL || dlen == 0U) {
        errno = EINVAL;
        return -1;
    }
    for (size_t i = 0U; src[i] != '\0'; ++i) {
        char tmp[8];
        int nextc = (unsigned char)src[i + 1U];
        size_t n = bsd_vis_encode_one(tmp, (unsigned char)src[i], flag, nextc, extra);

        if (pos + n >= dlen) {
            dst[pos] = '\0';
            errno = ENOSPC;
            return -1;
        }
        memcpy(dst + pos, tmp, n);
        pos += n;
    }
    dst[pos] = '\0';
    return (int)pos;
}

int strnvis(char *dst, size_t dlen, const char *src, int flag)
{
    return strsnvis(dst, dlen, src, flag, NULL);
}

int strvis(char *dst, const char *src, int flag)
{
    if (src == NULL) {
        return -1;
    }
    return strsnvis(dst, strlen(src) * 4U + 1U, src, flag, NULL);
}

int strsvis(char *dst, const char *src, int flag, const char *extra)
{
    if (src == NULL) {
        return -1;
    }
    return strsnvis(dst, strlen(src) * 4U + 1U, src, flag, extra);
}

int strvisx(char *dst, const char *src, size_t len, int flag)
{
    return strnvisx(dst, len * 4U + 1U, src, len, flag);
}

int stravis(char **dst, const char *src, int flag)
{
    size_t cap;
    char *buf;
    int rc;

    if (dst == NULL || src == NULL) {
        errno = EINVAL;
        return -1;
    }
    cap = strlen(src) * 4U + 1U;
    buf = (char *)malloc(cap);
    if (buf == NULL) {
        return -1;
    }
    rc = strnvis(buf, cap, src, flag);
    if (rc < 0) {
        free(buf);
        return -1;
    }
    *dst = buf;
    return rc;
}

int unvis(char *cp, int c, int *astate, int flag)
{
    int state;

    if (cp == NULL || astate == NULL) {
        return UNVIS_SYNBAD;
    }
    state = *astate;
    if ((flag & UNVIS_END) != 0) {
        if (state == 0) {
            return UNVIS_NOCHAR;
        }
        if (state >= 10 && state <= 12) {
            *astate = 0;
            return UNVIS_VALID;
        }
        *astate = 0;
        return UNVIS_SYNBAD;
    }
    if (state == 0) {
        if (c == '\\') {
            *astate = 1;
            return UNVIS_NOCHAR;
        }
        *cp = (char)c;
        return UNVIS_VALID;
    }
    if (state == 1) {
        *astate = 0;
        switch (c) {
        case '\\': *cp = '\\'; return UNVIS_VALID;
        case 'a':  *cp = '\007'; return UNVIS_VALID;
        case 'b':  *cp = '\b'; return UNVIS_VALID;
        case 'f':  *cp = '\f'; return UNVIS_VALID;
        case 'n':  *cp = '\n'; return UNVIS_VALID;
        case 'r':  *cp = '\r'; return UNVIS_VALID;
        case 's':  *cp = ' '; return UNVIS_VALID;
        case 't':  *cp = '\t'; return UNVIS_VALID;
        case 'v':  *cp = '\v'; return UNVIS_VALID;
        case '^':  *astate = 2; return UNVIS_NOCHAR;
        case 'M':  *astate = 3; return UNVIS_NOCHAR;
        case '\n': return UNVIS_NOCHAR;
        default:
            if (c >= '0' && c <= '7') {
                *cp = (char)(c - '0');
                *astate = 10;
                return UNVIS_NOCHAR;
            }
            return UNVIS_SYNBAD;
        }
    }
    if (state == 2) {
        *astate = 0;
        *cp = (c == '?') ? 0x7f : (char)(c & 0x1f);
        return UNVIS_VALID;
    }
    if (state == 3) {
        if (c == '-') {
            *astate = 4;
            return UNVIS_NOCHAR;
        }
        if (c == '^') {
            *astate = 5;
            return UNVIS_NOCHAR;
        }
        *astate = 0;
        return UNVIS_SYNBAD;
    }
    if (state == 4) {
        *astate = 0;
        *cp = (char)((unsigned char)c | 0x80U);
        return UNVIS_VALID;
    }
    if (state == 5) {
        *astate = 0;
        *cp = (char)(((c == '?') ? 0x7fU : ((unsigned char)c & 0x1fU)) | 0x80U);
        return UNVIS_VALID;
    }
    if (state == 10 || state == 11) {
        if (c >= '0' && c <= '7') {
            *cp = (char)((((unsigned char)*cp) << 3) | (unsigned char)(c - '0'));
            if (state == 11) {
                *astate = 0;
                return UNVIS_VALID;
            }
            *astate = 11;
            return UNVIS_NOCHAR;
        }
        *astate = 0;
        return UNVIS_VALIDPUSH;
    }
    *astate = 0;
    return UNVIS_SYNBAD;
}

int strnunvis(char *dst, size_t dlen, const char *src)
{
    size_t pos = 0U;
    int state = 0;
    char ch = '\0';

    if (dst == NULL || src == NULL || dlen == 0U) {
        errno = EINVAL;
        return -1;
    }
    while (*src != '\0') {
        int rc = unvis(&ch, (unsigned char)*src, &state, 0);

        if (rc == UNVIS_VALID || rc == UNVIS_VALIDPUSH) {
            if (pos + 1U >= dlen) {
                dst[pos] = '\0';
                errno = ENOSPC;
                return -1;
            }
            dst[pos++] = ch;
            if (rc == UNVIS_VALID) {
                ++src;
            }
        } else if (rc == UNVIS_NOCHAR) {
            ++src;
        } else {
            dst[pos] = '\0';
            errno = EINVAL;
            return -1;
        }
    }
    {
        int rc = unvis(&ch, 0, &state, UNVIS_END);

        if (rc == UNVIS_VALID) {
            if (pos + 1U >= dlen) {
                dst[pos] = '\0';
                errno = ENOSPC;
                return -1;
            }
            dst[pos++] = ch;
        } else if (rc == UNVIS_SYNBAD) {
            dst[pos] = '\0';
            errno = EINVAL;
            return -1;
        }
    }
    dst[pos] = '\0';
    return (int)pos;
}

int strunvis(char *dst, const char *src)
{
    if (src == NULL) {
        return -1;
    }
    return strnunvis(dst, strlen(src) + 1U, src);
}
