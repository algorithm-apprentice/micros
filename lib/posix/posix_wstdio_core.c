#include "lib/posix/posix_wstdio_core.h"

#include "lib/posix/posix_fpfmt_core.h"
#include "lib/posix/posix_memstream_core.h"
#include "lib/posix/posix_wchar_core.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(wchar_t) == sizeof(int32_t), "wchar_t must be 32-bit");

/* ========================================================================== */
/*  1. Wide growing memory stream (open_wmemstream)                           */
/* ========================================================================== */

static void wmstream_restore_saved(struct micros_wmstream_state *st)
{
    if (st->has_saved) {
        st->buf[st->saved_pos] = st->saved_wc;
        st->has_saved = false;
    }
}

struct micros_wmstream_state *micros_wmstream_create(
    wchar_t **bufp,
    size_t *sizep,
    int *err_out
)
{
    struct micros_wmstream_state *st;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (bufp == NULL || sizep == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return NULL;
    }
    st = (struct micros_wmstream_state *)calloc(1U, sizeof(*st));
    if (st == NULL) {
        if (err_out != NULL) {
            *err_out = ENOMEM;
        }
        return NULL;
    }
    st->buf = (wchar_t *)calloc(32U, sizeof(wchar_t));
    if (st->buf == NULL) {
        free(st);
        if (err_out != NULL) {
            *err_out = ENOMEM;
        }
        return NULL;
    }
    st->cap = 32U;
    st->user_bufp = bufp;
    st->user_sizep = sizep;
    return st;
}

int micros_wmstream_putwc(struct micros_wmstream_state *st, wchar_t wc, int *err_out)
{
    size_t end;

    if (st == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    wmstream_restore_saved(st);
    if (st->pos >= (SIZE_MAX / sizeof(wchar_t)) - 2U) {
        if (err_out != NULL) {
            *err_out = ENOMEM;
        }
        return -1;
    }
    end = st->pos + 1U;
    if (end + 1U > st->cap) {
        size_t max_elems = SIZE_MAX / sizeof(wchar_t);
        size_t ncap = st->cap == 0 ? 32U : st->cap;
        wchar_t *grown;

        while (ncap < end + 1U) {
            if (ncap > max_elems / 2U) {
                ncap = end + 1U;
                break;
            }
            ncap *= 2U;
        }
        grown = (wchar_t *)realloc(st->buf, ncap * sizeof(wchar_t));
        if (grown == NULL) {
            if (err_out != NULL) {
                *err_out = ENOMEM;
            }
            return -1;
        }
        st->buf = grown;
        st->cap = ncap;
    }
    if (st->pos > st->len) {
        for (size_t i = st->len; i < st->pos; ++i) {
            st->buf[i] = L'\0';
        }
    }
    st->buf[st->pos] = wc;
    st->pos = end;
    if (st->pos > st->len) {
        st->len = st->pos;
    }
    st->buf[st->len] = L'\0';
    return 0;
}

int64_t micros_wmstream_seek(
    struct micros_wmstream_state *st,
    int64_t offset,
    int whence,
    int *err_out
)
{
    size_t base;
    size_t target;
    size_t max_elems = (SIZE_MAX / sizeof(wchar_t)) - 1U;

    if (st == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    if (whence == MICROS_MEM_SEEK_SET) {
        base = 0;
    } else if (whence == MICROS_MEM_SEEK_CUR) {
        base = st->pos;
    } else if (whence == MICROS_MEM_SEEK_END) {
        base = st->len;
    } else {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    if (offset < 0) {
        uint64_t mag = (uint64_t)(-(offset + 1)) + UINT64_C(1);

        if (mag > (uint64_t)base) {
            if (err_out != NULL) {
                *err_out = EINVAL;
            }
            return -1;
        }
        target = base - (size_t)mag;
    } else {
        uint64_t mag = (uint64_t)offset;

        if (mag > (uint64_t)(max_elems - base) || (uint64_t)(base + (size_t)mag) > (uint64_t)INT64_MAX) {
            if (err_out != NULL) {
                *err_out = EOVERFLOW;
            }
            return -1;
        }
        target = base + (size_t)mag;
    }
    st->pos = target;
    return (int64_t)st->pos;
}

int micros_wmstream_flush(struct micros_wmstream_state *st)
{
    size_t pub_len;

    if (st == NULL) {
        return -1;
    }
    wmstream_restore_saved(st);
    pub_len = st->pos < st->len ? st->pos : st->len;
    if (pub_len < st->len) {
        st->saved_pos = pub_len;
        st->saved_wc = st->buf[pub_len];
        st->has_saved = true;
    }
    st->buf[pub_len] = L'\0';
    *st->user_bufp = st->buf;
    *st->user_sizep = pub_len;
    return 0;
}

int micros_wmstream_close(struct micros_wmstream_state *st)
{
    if (st == NULL) {
        return -1;
    }
    (void)micros_wmstream_flush(st);
    free(st);
    return 0;
}

void micros_wmstream_destroy(struct micros_wmstream_state *st)
{
    if (st != NULL) {
        free(st->buf);
        free(st);
    }
}

/* ========================================================================== */
/*  2. Wide formatted output (vfwprintf / fwprintf / vwprintf / wprintf)      */
/* ========================================================================== */

enum {
    WP_MAX_POS = 32,
};

enum wp_len_mod {
    WP_LEN_NONE = 0,
    WP_LEN_HH,
    WP_LEN_H,
    WP_LEN_L,
    WP_LEN_LL,
    WP_LEN_J,
    WP_LEN_Z,
    WP_LEN_T,
    WP_LEN_CAP_L,
};

enum wp_arg_kind {
    WP_ARG_NONE = 0,
    WP_ARG_INT,
    WP_ARG_LONG,
    WP_ARG_LLONG,
    WP_ARG_INTMAX,
    WP_ARG_SIZE,
    WP_ARG_DOUBLE,
    WP_ARG_LDOUBLE,
    WP_ARG_WINT,
    WP_ARG_CHARP,
    WP_ARG_WCHARP,
    WP_ARG_VOIDP,
};

union wp_arg {
    unsigned int v_uint;
    unsigned long v_ulong;
    unsigned long long v_ullong;
    uintmax_t v_uintmax;
    size_t v_size;
    double v_double;
    long double v_ldouble;
    uint32_t v_wint;
    const char *v_charp;
    const wchar_t *v_wcharp;
    void *v_voidp;
};

struct wp_spec {
    size_t arg_pos;
    unsigned int flags; /* MICROS_FPFMT_* bits */
    bool has_width;
    bool width_star;
    size_t width_pos;
    int width;
    bool has_prec;
    bool prec_star;
    size_t prec_pos;
    int prec;
    enum wp_len_mod len_mod;
    wchar_t conv;
    const wchar_t *next_fmt;
};

struct wp_out {
    const struct micros_wprintf_ops *ops;
    size_t written;
    bool failed;
    int err;
};

static void wp_emit(struct wp_out *out, wchar_t wc)
{
    if (out->failed) {
        return;
    }
    if (out->written >= (size_t)INT_MAX) {
        out->failed = true;
        out->err = EOVERFLOW;
        return;
    }
    if (out->ops->putwc_fn(out->ops->ctx, wc) != 0) {
        out->failed = true;
        return;
    }
    ++out->written;
}

static void wp_emit_rep(struct wp_out *out, wchar_t wc, size_t count)
{
    for (size_t i = 0; i < count && !out->failed; ++i) {
        wp_emit(out, wc);
    }
}

static void wp_fp_emit(void *ctx, char ch)
{
    wp_emit((struct wp_out *)ctx, (wchar_t)(unsigned char)ch);
}

static bool wp_parse_pos_num(const wchar_t **pp, size_t *pos_out)
{
    const wchar_t *p = *pp;
    size_t v = 0;

    if (*p < L'1' || *p > L'9') {
        return false;
    }
    while (*p >= L'0' && *p <= L'9') {
        if (v > WP_MAX_POS) {
            return false;
        }
        v = v * 10U + (size_t)(*p - L'0');
        ++p;
    }
    if (*p != L'$' || v == 0 || v > WP_MAX_POS) {
        return false;
    }
    *pos_out = v;
    *pp = p + 1;
    return true;
}

static bool wp_parse_spec(const wchar_t *p, struct wp_spec *sp)
{
    memset(sp, 0, sizeof(*sp));
    sp->prec = -1;

    if (*p == L'%') {
        sp->conv = L'%';
        sp->next_fmt = p + 1;
        return true;
    }

    {
        const wchar_t *saved = p;
        size_t pos = 0;

        if (wp_parse_pos_num(&saved, &pos)) {
            sp->arg_pos = pos;
            p = saved;
        }
    }

    for (;;) {
        if (*p == L'-') sp->flags |= MICROS_FPFMT_MINUS;
        else if (*p == L'+') sp->flags |= MICROS_FPFMT_PLUS;
        else if (*p == L' ') sp->flags |= MICROS_FPFMT_SPACE;
        else if (*p == L'#') sp->flags |= MICROS_FPFMT_HASH;
        else if (*p == L'0') sp->flags |= MICROS_FPFMT_ZERO;
        else if (*p == L'\'') { /* POSIX [CX] grouping flag (no-op in C/C.UTF-8) */ }
        else break;
        ++p;
    }

    if (*p == L'*') {
        ++p;
        sp->has_width = true;
        sp->width_star = true;
        {
            const wchar_t *saved = p;
            size_t pos = 0;

            if (wp_parse_pos_num(&saved, &pos)) {
                sp->width_pos = pos;
                p = saved;
            }
        }
    } else if (*p >= L'0' && *p <= L'9') {
        int w = 0;

        sp->has_width = true;
        while (*p >= L'0' && *p <= L'9') {
            int d = (int)(*p - L'0');

            w = (w > (INT_MAX - d) / 10) ? INT_MAX : (w * 10 + d);
            ++p;
        }
        sp->width = w;
    }

    if (*p == L'.') {
        ++p;
        sp->has_prec = true;
        sp->prec = 0;
        if (*p == L'*') {
            ++p;
            sp->prec_star = true;
            {
                const wchar_t *saved = p;
                size_t pos = 0;

                if (wp_parse_pos_num(&saved, &pos)) {
                    sp->prec_pos = pos;
                    p = saved;
                }
            }
        } else {
            int pr = 0;

            while (*p >= L'0' && *p <= L'9') {
                int d = (int)(*p - L'0');

                pr = (pr > (INT_MAX - d) / 10) ? INT_MAX : (pr * 10 + d);
                ++p;
            }
            sp->prec = pr;
        }
    }

    if (*p == L'h') {
        ++p;
        if (*p == L'h') {
            sp->len_mod = WP_LEN_HH;
            ++p;
        } else {
            sp->len_mod = WP_LEN_H;
        }
    } else if (*p == L'l') {
        ++p;
        if (*p == L'l') {
            sp->len_mod = WP_LEN_LL;
            ++p;
        } else {
            sp->len_mod = WP_LEN_L;
        }
    } else if (*p == L'j') {
        sp->len_mod = WP_LEN_J;
        ++p;
    } else if (*p == L'z') {
        sp->len_mod = WP_LEN_Z;
        ++p;
    } else if (*p == L't') {
        sp->len_mod = WP_LEN_T;
        ++p;
    } else if (*p == L'L') {
        sp->len_mod = WP_LEN_CAP_L;
        ++p;
    }

    if (*p == L'\0') {
        return false;
    }
    sp->conv = *p++;
    if (sp->conv == L'C') {
        sp->conv = L'c';
        sp->len_mod = WP_LEN_L;
    } else if (sp->conv == L'S') {
        sp->conv = L's';
        sp->len_mod = WP_LEN_L;
    }
    sp->next_fmt = p;
    return true;
}

static enum wp_arg_kind wp_spec_arg_kind(const struct wp_spec *sp)
{
    switch (sp->conv) {
    case L'd':
    case L'i':
    case L'u':
    case L'o':
    case L'x':
    case L'X':
        switch (sp->len_mod) {
        case WP_LEN_L: return WP_ARG_LONG;
        case WP_LEN_LL: return WP_ARG_LLONG;
        case WP_LEN_J: return WP_ARG_INTMAX;
        case WP_LEN_Z:
        case WP_LEN_T: return WP_ARG_SIZE;
        default: return WP_ARG_INT;
        }
    case L'f':
    case L'F':
    case L'e':
    case L'E':
    case L'g':
    case L'G':
    case L'a':
    case L'A':
        return sp->len_mod == WP_LEN_CAP_L ? WP_ARG_LDOUBLE : WP_ARG_DOUBLE;
    case L'c':
        return sp->len_mod == WP_LEN_L ? WP_ARG_WINT : WP_ARG_INT;
    case L's':
        return sp->len_mod == WP_LEN_L ? WP_ARG_WCHARP : WP_ARG_CHARP;
    case L'p':
    case L'n':
        return WP_ARG_VOIDP;
    default:
        return WP_ARG_NONE;
    }
}

static union wp_arg wp_va_read(va_list *ap, enum wp_arg_kind kind)
{
    union wp_arg a;

    memset(&a, 0, sizeof(a));
    switch (kind) {
    case WP_ARG_INT: a.v_uint = va_arg(*ap, unsigned int); break;
    case WP_ARG_LONG: a.v_ulong = va_arg(*ap, unsigned long); break;
    case WP_ARG_LLONG: a.v_ullong = va_arg(*ap, unsigned long long); break;
    case WP_ARG_INTMAX: a.v_uintmax = va_arg(*ap, uintmax_t); break;
    case WP_ARG_SIZE: a.v_size = va_arg(*ap, size_t); break;
    case WP_ARG_DOUBLE: a.v_double = va_arg(*ap, double); break;
    case WP_ARG_LDOUBLE: a.v_ldouble = va_arg(*ap, long double); break;
    case WP_ARG_WINT: a.v_wint = va_arg(*ap, uint32_t); break;
    case WP_ARG_CHARP: a.v_charp = va_arg(*ap, const char *); break;
    case WP_ARG_WCHARP: a.v_wcharp = va_arg(*ap, const wchar_t *); break;
    case WP_ARG_VOIDP: a.v_voidp = va_arg(*ap, void *); break;
    case WP_ARG_NONE: break;
    }
    return a;
}

static bool wp_record_pos(
    uint8_t kinds[WP_MAX_POS],
    size_t pos,
    enum wp_arg_kind k,
    size_t *max_pos
)
{
    if (pos == 0 || pos > WP_MAX_POS || k == WP_ARG_NONE) {
        return false;
    }
    if (kinds[pos - 1U] != WP_ARG_NONE && kinds[pos - 1U] != (uint8_t)k) {
        return false;
    }
    kinds[pos - 1U] = (uint8_t)k;
    if (pos > *max_pos) {
        *max_pos = pos;
    }
    return true;
}

static bool wp_prepare_positional(
    const wchar_t *fmt,
    va_list *ap,
    bool *uses_pos_out,
    union wp_arg **args_out,
    int *err_out
)
{
    uint8_t kinds[WP_MAX_POS];
    bool saw_pos = false;
    bool saw_seq = false;
    size_t max_pos = 0;
    const wchar_t *p = fmt;

    *uses_pos_out = false;
    *args_out = NULL;
    memset(kinds, 0, sizeof(kinds));

    while (*p != L'\0') {
        struct wp_spec sp;
        enum wp_arg_kind k;

        if (*p != L'%') {
            ++p;
            continue;
        }
        ++p;
        if (!wp_parse_spec(p, &sp)) {
            if (err_out != NULL) *err_out = EINVAL;
            return false;
        }
        p = sp.next_fmt;
        if (sp.conv == L'%') {
            continue;
        }
        k = wp_spec_arg_kind(&sp);
        if (k == WP_ARG_NONE) {
            if (err_out != NULL) *err_out = EINVAL;
            return false;
        }
        if (sp.width_star) {
            if (sp.width_pos != 0) {
                saw_pos = true;
                if (!wp_record_pos(kinds, sp.width_pos, WP_ARG_INT, &max_pos)) {
                    if (err_out != NULL) *err_out = EINVAL;
                    return false;
                }
            } else {
                saw_seq = true;
            }
        }
        if (sp.prec_star) {
            if (sp.prec_pos != 0) {
                saw_pos = true;
                if (!wp_record_pos(kinds, sp.prec_pos, WP_ARG_INT, &max_pos)) {
                    if (err_out != NULL) *err_out = EINVAL;
                    return false;
                }
            } else {
                saw_seq = true;
            }
        }
        if (sp.arg_pos != 0) {
            saw_pos = true;
            if (!wp_record_pos(kinds, sp.arg_pos, k, &max_pos)) {
                if (err_out != NULL) *err_out = EINVAL;
                return false;
            }
        } else {
            saw_seq = true;
        }
    }
    if (!saw_pos) {
        return true;
    }
    if (saw_seq) {
        if (err_out != NULL) *err_out = EINVAL;
        return false;
    }
    for (size_t i = 0; i < max_pos; ++i) {
        if (kinds[i] == WP_ARG_NONE) {
            if (err_out != NULL) *err_out = EINVAL;
            return false;
        }
    }
    {
        union wp_arg *table = (union wp_arg *)calloc(max_pos, sizeof(*table));

        if (table == NULL) {
            if (err_out != NULL) *err_out = ENOMEM;
            return false;
        }
        for (size_t i = 0; i < max_pos; ++i) {
            table[i] = wp_va_read(ap, (enum wp_arg_kind)kinds[i]);
        }
        *uses_pos_out = true;
        *args_out = table;
    }
    return true;
}

static void wp_format_int(
    struct wp_out *out,
    const struct wp_spec *sp,
    uint64_t uval,
    bool neg,
    bool is_signed
)
{
    static const char digits_lo[] = "0123456789abcdef";
    static const char digits_hi[] = "0123456789ABCDEF";
    char buf[32];
    size_t dlen = 0;
    unsigned int base = 10U;
    const char *tab = digits_lo;
    wchar_t sign_ch = 0;
    const wchar_t *pfx = L"";
    size_t pfx_len = 0;
    bool left = (sp->flags & MICROS_FPFMT_MINUS) != 0;
    bool alt = (sp->flags & MICROS_FPFMT_HASH) != 0;
    bool zero_pad = (sp->flags & MICROS_FPFMT_ZERO) != 0 && !left && !sp->has_prec;
    size_t zero_prec = 0;
    size_t total;
    size_t pad = 0;

    if (sp->conv == L'o') base = 8U;
    else if (sp->conv == L'x' || sp->conv == L'p') base = 16U;
    else if (sp->conv == L'X') {
        base = 16U;
        tab = digits_hi;
    }

    if (is_signed) {
        if (neg) sign_ch = L'-';
        else if ((sp->flags & MICROS_FPFMT_PLUS) != 0) sign_ch = L'+';
        else if ((sp->flags & MICROS_FPFMT_SPACE) != 0) sign_ch = L' ';
    }

    if (uval == 0) {
        if (!sp->has_prec || sp->prec != 0) {
            buf[dlen++] = '0';
        }
    } else {
        uint64_t v = uval;

        while (v != 0) {
            buf[dlen++] = tab[v % base];
            v /= base;
        }
    }

    if (sp->has_prec && sp->prec >= 0 && (size_t)sp->prec > dlen) {
        zero_prec = (size_t)sp->prec - dlen;
    }
    if (sp->conv == L'p' || (alt && uval != 0 && (sp->conv == L'x' || sp->conv == L'X'))) {
        pfx = sp->conv == L'X' ? L"0X" : L"0x";
        pfx_len = 2U;
    } else if (alt && sp->conv == L'o' && zero_prec == 0 && (dlen == 0 || buf[dlen - 1U] != '0')) {
        pfx = L"0";
        pfx_len = 1U;
    }

    total = (sign_ch != 0 ? 1U : 0U) + pfx_len + zero_prec + dlen;
    if (sp->width > 0 && (size_t)sp->width > total) {
        pad = (size_t)sp->width - total;
    }

    if (!left && !zero_pad) {
        wp_emit_rep(out, L' ', pad);
    }
    if (sign_ch != 0) {
        wp_emit(out, sign_ch);
    }
    for (size_t i = 0; i < pfx_len; ++i) {
        wp_emit(out, pfx[i]);
    }
    if (!left && zero_pad) {
        wp_emit_rep(out, L'0', pad);
    }
    wp_emit_rep(out, L'0', zero_prec);
    while (dlen > 0) {
        wp_emit(out, (wchar_t)(unsigned char)buf[--dlen]);
    }
    if (left) {
        wp_emit_rep(out, L' ', pad);
    }
}

static int wp_next_mb_wc(
    const char **pp,
    struct micros_mbstate *st,
    bool utf8,
    wchar_t *wc_out
)
{
    for (;;) {
        int32_t wc = 0;
        int err = 0;
        size_t r = micros_mbrtowc_core(&wc, *pp, 1U, st, utf8, &err);

        if (r == (size_t)-1) {
            return -1;
        }
        if (r == (size_t)-2) {
            ++(*pp);
            continue;
        }
        if (r == 0) {
            return 0;
        }
        ++(*pp);
        *wc_out = (wchar_t)wc;
        return 1;
    }
}

static void wp_format_cstr(
    struct wp_out *out,
    const struct wp_spec *sp,
    const char *s
)
{
    struct micros_mbstate st = {0};
    const char *p;
    size_t wlen = 0;
    size_t limit = sp->has_prec ? (size_t)sp->prec : SIZE_MAX;
    size_t pad = 0;
    bool left = (sp->flags & MICROS_FPFMT_MINUS) != 0;

    if (s == NULL) {
        s = "(null)";
    }
    p = s;
    while (wlen < limit) {
        wchar_t wc = 0;
        int rc = wp_next_mb_wc(&p, &st, out->ops->utf8, &wc);

        if (rc < 0) {
            out->failed = true;
            out->err = EILSEQ;
            return;
        }
        if (rc == 0) {
            break;
        }
        ++wlen;
    }
    if (sp->width > 0 && (size_t)sp->width > wlen) {
        pad = (size_t)sp->width - wlen;
    }
    if (!left) {
        wp_emit_rep(out, L' ', pad);
    }
    st = (struct micros_mbstate){0};
    p = s;
    for (size_t i = 0; i < wlen && !out->failed; ++i) {
        wchar_t wc = 0;

        (void)wp_next_mb_wc(&p, &st, out->ops->utf8, &wc);
        wp_emit(out, wc);
    }
    if (left) {
        wp_emit_rep(out, L' ', pad);
    }
}

static void wp_format_wstr(
    struct wp_out *out,
    const struct wp_spec *sp,
    const wchar_t *ws
)
{
    size_t limit = sp->has_prec ? (size_t)sp->prec : SIZE_MAX;
    size_t wlen = 0;
    size_t pad = 0;
    bool left = (sp->flags & MICROS_FPFMT_MINUS) != 0;

    if (ws == NULL) {
        ws = L"(null)";
    }
    while (wlen < limit && ws[wlen] != L'\0') {
        ++wlen;
    }
    if (sp->width > 0 && (size_t)sp->width > wlen) {
        pad = (size_t)sp->width - wlen;
    }
    if (!left) {
        wp_emit_rep(out, L' ', pad);
    }
    for (size_t i = 0; i < wlen && !out->failed; ++i) {
        wp_emit(out, ws[i]);
    }
    if (left) {
        wp_emit_rep(out, L' ', pad);
    }
}

int micros_wprintf_run(
    const struct micros_wprintf_ops *ops,
    const wchar_t *fmt,
    va_list ap,
    int *err_out
)
{
    struct wp_out out = {.ops = ops, .written = 0, .failed = false, .err = 0};
    bool uses_pos = false;
    union wp_arg *pos_args = NULL;
    va_list ap_copy;
    const wchar_t *p;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (ops == NULL || ops->putwc_fn == NULL || fmt == NULL) {
        if (err_out != NULL) *err_out = EINVAL;
        return -1;
    }

    va_copy(ap_copy, ap);
    if (!wp_prepare_positional(fmt, &ap_copy, &uses_pos, &pos_args, err_out)) {
        va_end(ap_copy);
        return -1;
    }
    p = fmt;
    while (*p != L'\0' && !out.failed) {
        struct wp_spec sp;
        enum wp_arg_kind k;
        union wp_arg a;

        if (*p != L'%') {
            wp_emit(&out, *p++);
            continue;
        }
        ++p;
        if (!wp_parse_spec(p, &sp)) {
            out.failed = true;
            out.err = EINVAL;
            break;
        }
        p = sp.next_fmt;
        if (sp.conv == L'%') {
            wp_emit(&out, L'%');
            continue;
        }
        if (sp.width_star) {
            int w = uses_pos ? (int)pos_args[sp.width_pos - 1U].v_uint : va_arg(ap_copy, int);

            if (w < 0) {
                sp.flags |= MICROS_FPFMT_MINUS;
                sp.width = (w == INT_MIN) ? INT_MAX : -w;
            } else {
                sp.width = w;
            }
        }
        if (sp.prec_star) {
            int pr = uses_pos ? (int)pos_args[sp.prec_pos - 1U].v_uint : va_arg(ap_copy, int);

            if (pr < 0) {
                sp.has_prec = false;
                sp.prec = -1;
            } else {
                sp.prec = pr;
            }
        }
        k = wp_spec_arg_kind(&sp);
        if (k == WP_ARG_NONE) {
            out.failed = true;
            out.err = EINVAL;
            break;
        }
        a = uses_pos ? pos_args[sp.arg_pos - 1U] : wp_va_read(&ap_copy, k);

        if (sp.conv == L'd' || sp.conv == L'i') {
            int64_t sv;
            uint64_t uv;
            bool neg;

            if (sp.len_mod == WP_LEN_HH) sv = (signed char)a.v_uint;
            else if (sp.len_mod == WP_LEN_H) sv = (short)a.v_uint;
            else if (sp.len_mod == WP_LEN_L) sv = (int64_t)(long)a.v_ulong;
            else if (sp.len_mod == WP_LEN_LL) sv = (int64_t)(long long)a.v_ullong;
            else if (sp.len_mod == WP_LEN_J) sv = (int64_t)(intmax_t)a.v_uintmax;
            else if (sp.len_mod == WP_LEN_Z || sp.len_mod == WP_LEN_T) sv = (int64_t)(ptrdiff_t)a.v_size;
            else sv = (int64_t)(int)a.v_uint;

            neg = sv < 0;
            uv = neg ? ((uint64_t)(-(sv + 1)) + UINT64_C(1)) : (uint64_t)sv;
            wp_format_int(&out, &sp, uv, neg, true);
        } else if (sp.conv == L'u' || sp.conv == L'o' || sp.conv == L'x' || sp.conv == L'X') {
            uint64_t uv;

            if (sp.len_mod == WP_LEN_HH) uv = (unsigned char)a.v_uint;
            else if (sp.len_mod == WP_LEN_H) uv = (unsigned short)a.v_uint;
            else if (sp.len_mod == WP_LEN_L) uv = (uint64_t)a.v_ulong;
            else if (sp.len_mod == WP_LEN_LL) uv = (uint64_t)a.v_ullong;
            else if (sp.len_mod == WP_LEN_J) uv = (uint64_t)a.v_uintmax;
            else if (sp.len_mod == WP_LEN_Z || sp.len_mod == WP_LEN_T) uv = (uint64_t)a.v_size;
            else uv = (uint64_t)a.v_uint;

            wp_format_int(&out, &sp, uv, false, false);
        } else if (sp.conv == L'p') {
            wp_format_int(&out, &sp, (uint64_t)(uintptr_t)a.v_voidp, false, false);
        } else if (
            sp.conv == L'f' || sp.conv == L'F' || sp.conv == L'e' || sp.conv == L'E'
            || sp.conv == L'g' || sp.conv == L'G' || sp.conv == L'a' || sp.conv == L'A'
        ) {
            uint64_t bits = 0;

            if (sp.len_mod == WP_LEN_CAP_L) {
#if defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ == 113
                uint64_t raw128[2];

                memcpy(raw128, &a.v_ldouble, sizeof(raw128));
                bits = micros_fpfmt_f128_to_f64_bits(raw128[0], raw128[1]);
#else
                double dv = (double)a.v_ldouble;

                memcpy(&bits, &dv, sizeof(bits));
#endif
            } else {
                memcpy(&bits, &a.v_double, sizeof(bits));
            }
            micros_fpfmt_format_f64(
                bits, (char)sp.conv, sp.has_prec ? sp.prec : -1,
                sp.flags, sp.width, wp_fp_emit, &out
            );
        } else if (sp.conv == L'c') {
            wchar_t ch;
            size_t pad = sp.width > 1 ? (size_t)(sp.width - 1) : 0U;
            bool left = (sp.flags & MICROS_FPFMT_MINUS) != 0;

            if (sp.len_mod == WP_LEN_L) {
                ch = (wchar_t)a.v_wint;
            } else {
                unsigned char b = (unsigned char)a.v_uint;

                if (ops->utf8 && b >= 0x80U) {
                    out.failed = true;
                    out.err = EILSEQ;
                    break;
                }
                ch = (wchar_t)b;
            }
            if (!left) wp_emit_rep(&out, L' ', pad);
            wp_emit(&out, ch);
            if (left) wp_emit_rep(&out, L' ', pad);
        } else if (sp.conv == L's') {
            if (sp.len_mod == WP_LEN_L) {
                wp_format_wstr(&out, &sp, a.v_wcharp);
            } else {
                wp_format_cstr(&out, &sp, a.v_charp);
            }
        } else if (sp.conv == L'n') {
            if (a.v_voidp != NULL) {
                switch (sp.len_mod) {
                case WP_LEN_HH: *(signed char *)a.v_voidp = (signed char)out.written; break;
                case WP_LEN_H: *(short *)a.v_voidp = (short)out.written; break;
                case WP_LEN_L: *(long *)a.v_voidp = (long)out.written; break;
                case WP_LEN_LL: *(long long *)a.v_voidp = (long long)out.written; break;
                case WP_LEN_J: *(intmax_t *)a.v_voidp = (intmax_t)out.written; break;
                case WP_LEN_Z:
                case WP_LEN_T: *(ptrdiff_t *)a.v_voidp = (ptrdiff_t)out.written; break;
                default: *(int *)a.v_voidp = (int)out.written; break;
                }
            }
        }
    }

    va_end(ap_copy);
    free(pos_args);
    if (out.failed) {
        if (err_out != NULL && out.err != 0) {
            *err_out = out.err;
        }
        return -1;
    }
    return (int)out.written;
}

/* ========================================================================== */
/*  3. Wide formatted input (vfwscanf / fwscanf / vwscanf / wscanf / swscanf) */
/* ========================================================================== */

enum {
    WS_WEOF = -1,
    WS_MAX_POS = 32,
};

enum ws_arg_kind {
    WS_ARG_NONE = 0,
    WS_ARG_SCHAR,
    WS_ARG_SHORT,
    WS_ARG_INT,
    WS_ARG_LONG,
    WS_ARG_LLONG,
    WS_ARG_INTMAX,
    WS_ARG_PTRDIFF,
    WS_ARG_UCHAR,
    WS_ARG_USHORT,
    WS_ARG_UINT,
    WS_ARG_ULONG,
    WS_ARG_ULLONG,
    WS_ARG_UINTMAX,
    WS_ARG_SIZE,
    WS_ARG_FLOAT,
    WS_ARG_DOUBLE,
    WS_ARG_LDOUBLE,
    WS_ARG_CHARP,
    WS_ARG_CHARPP,
    WS_ARG_WCHARP,
    WS_ARG_WCHARPP,
    WS_ARG_VOIDPP,
};

union ws_arg {
    signed char *p_schar;
    short *p_short;
    int *p_int;
    long *p_long;
    long long *p_llong;
    intmax_t *p_intmax;
    ptrdiff_t *p_ptrdiff;
    unsigned char *p_uchar;
    unsigned short *p_ushort;
    unsigned int *p_uint;
    unsigned long *p_ulong;
    unsigned long long *p_ullong;
    uintmax_t *p_uintmax;
    size_t *p_size;
    float *p_float;
    double *p_double;
    long double *p_ldouble;
    char *p_charp;
    char **p_charpp;
    wchar_t *p_wcharp;
    wchar_t **p_wcharpp;
    void **p_voidpp;
};

struct ws_in {
    const struct micros_wscanf_ops *ops;
    size_t consumed;
    bool eof;
};

struct ws_spec {
    size_t pos_index;
    bool suppress;
    bool alloc_m;
    bool has_width;
    size_t width;
    enum wp_len_mod len_mod;
    wchar_t conv;
    const wchar_t *scanset_start;
    const wchar_t *scanset_end;
    const wchar_t *next_fmt;
};

enum ws_status {
    WS_OK = 0,
    WS_MATCH_FAIL,
    WS_INPUT_FAIL,
    WS_MEM_FAIL,
    WS_ILSEQ_FAIL,
};

struct ws_alloc_slot {
    bool is_wide;
    union {
        char **cp;
        wchar_t **wp;
    } slot;
    void *ptr;
};

struct ws_alloc_list {
    struct ws_alloc_slot *items;
    size_t count;
    size_t cap;
};

static bool ws_alloc_record(
    struct ws_alloc_list *allocs,
    bool is_wide,
    char **cp,
    wchar_t **wp,
    void *ptr
)
{
    struct ws_alloc_slot entry;

    if (allocs->count == allocs->cap) {
        size_t ncap = allocs->cap == 0 ? 4U : allocs->cap * 2U;
        struct ws_alloc_slot *ni = (struct ws_alloc_slot *)realloc(
            allocs->items, ncap * sizeof(*ni)
        );

        if (ni == NULL) {
            return false;
        }
        allocs->items = ni;
        allocs->cap = ncap;
    }
    entry.is_wide = is_wide;
    entry.ptr = ptr;
    if (is_wide) {
        entry.slot.wp = wp;
    } else {
        entry.slot.cp = cp;
    }
    allocs->items[allocs->count++] = entry;
    return true;
}

static bool ws_is_space(int64_t wc, bool utf8)
{
    if (wc == WS_WEOF) {
        return false;
    }
    return micros_iswctype_core((uint32_t)wc, MICROS_WCTYPE_SPACE, utf8) != 0;
}

static wchar_t ws_ascii_lower(int64_t wc)
{
    if (wc >= L'A' && wc <= L'Z') {
        return (wchar_t)(wc - L'A' + L'a');
    }
    return (wchar_t)wc;
}

static int64_t ws_getwc(struct ws_in *in)
{
    int64_t wc;

    if (in->eof) {
        return WS_WEOF;
    }
    wc = in->ops->getwc_fn(in->ops->ctx);
    if (wc == WS_WEOF) {
        in->eof = true;
    } else {
        ++in->consumed;
    }
    return wc;
}

static void ws_ungetwc(struct ws_in *in, int64_t wc)
{
    if (wc != WS_WEOF) {
        (void)in->ops->ungetwc_fn(in->ops->ctx, (wchar_t)wc);
        if (in->consumed > 0) {
            --in->consumed;
        }
    }
}

static void ws_skip_ws(struct ws_in *in)
{
    for (;;) {
        int64_t wc = ws_getwc(in);

        if (wc == WS_WEOF) {
            return;
        }
        if (!ws_is_space(wc, in->ops->utf8)) {
            ws_ungetwc(in, wc);
            return;
        }
    }
}

static int ws_digit_val(int64_t wc)
{
    if (wc >= L'0' && wc <= L'9') return (int)(wc - L'0');
    if (wc >= L'a' && wc <= L'f') return (int)(wc - L'a') + 10;
    if (wc >= L'A' && wc <= L'F') return (int)(wc - L'A') + 10;
    return -1;
}

static enum ws_arg_kind ws_conv_arg_kind(wchar_t conv, enum wp_len_mod len_mod, bool alloc_m)
{
    switch (conv) {
    case L'd':
    case L'i':
    case L'n':
        switch (len_mod) {
        case WP_LEN_HH: return WS_ARG_SCHAR;
        case WP_LEN_H: return WS_ARG_SHORT;
        case WP_LEN_NONE: return WS_ARG_INT;
        case WP_LEN_L: return WS_ARG_LONG;
        case WP_LEN_LL: return WS_ARG_LLONG;
        case WP_LEN_J: return WS_ARG_INTMAX;
        case WP_LEN_Z:
        case WP_LEN_T: return WS_ARG_PTRDIFF;
        default: return WS_ARG_NONE;
        }
    case L'u':
    case L'o':
    case L'x':
    case L'X':
        switch (len_mod) {
        case WP_LEN_HH: return WS_ARG_UCHAR;
        case WP_LEN_H: return WS_ARG_USHORT;
        case WP_LEN_NONE: return WS_ARG_UINT;
        case WP_LEN_L: return WS_ARG_ULONG;
        case WP_LEN_LL: return WS_ARG_ULLONG;
        case WP_LEN_J: return WS_ARG_UINTMAX;
        case WP_LEN_Z:
        case WP_LEN_T: return WS_ARG_SIZE;
        default: return WS_ARG_NONE;
        }
    case L'a':
    case L'A':
    case L'e':
    case L'E':
    case L'f':
    case L'F':
    case L'g':
    case L'G':
        if (len_mod == WP_LEN_NONE) return WS_ARG_FLOAT;
        if (len_mod == WP_LEN_L) return WS_ARG_DOUBLE;
        if (len_mod == WP_LEN_CAP_L) return WS_ARG_LDOUBLE;
        return WS_ARG_NONE;
    case L'p':
        return len_mod == WP_LEN_NONE ? WS_ARG_VOIDPP : WS_ARG_NONE;
    case L's':
    case L'c':
    case L'[':
        if (len_mod == WP_LEN_L) {
            return alloc_m ? WS_ARG_WCHARPP : WS_ARG_WCHARP;
        }
        if (len_mod == WP_LEN_NONE) {
            return alloc_m ? WS_ARG_CHARPP : WS_ARG_CHARP;
        }
        return WS_ARG_NONE;
    default:
        return WS_ARG_NONE;
    }
}

static bool ws_parse_spec(const wchar_t *p, struct ws_spec *sp)
{
    memset(sp, 0, sizeof(*sp));
    if (*p == L'%') {
        sp->conv = L'%';
        sp->next_fmt = p + 1;
        return true;
    }
    if (*p == L'*') {
        sp->suppress = true;
        ++p;
    } else if (*p >= L'1' && *p <= L'9') {
        const wchar_t *q = p;
        size_t pos = 0;

        while (*q >= L'0' && *q <= L'9') {
            if (pos > WS_MAX_POS) {
                pos = WS_MAX_POS + 1U;
            } else {
                pos = pos * 10U + (size_t)(*q - L'0');
            }
            ++q;
        }
        if (*q == L'$') {
            if (pos == 0 || pos > WS_MAX_POS) {
                return false;
            }
            sp->pos_index = pos;
            p = q + 1;
        }
    }

    if (*p >= L'0' && *p <= L'9') {
        size_t w = 0;

        while (*p >= L'0' && *p <= L'9') {
            if (w <= (SIZE_MAX - 9U) / 10U) {
                w = w * 10U + (size_t)(*p - L'0');
            }
            ++p;
        }
        if (w == 0) {
            return false;
        }
        sp->has_width = true;
        sp->width = w;
    }

    if (*p == L'm') {
        sp->alloc_m = true;
        ++p;
    }

    if (*p == L'h') {
        ++p;
        if (*p == L'h') {
            sp->len_mod = WP_LEN_HH;
            ++p;
        } else {
            sp->len_mod = WP_LEN_H;
        }
    } else if (*p == L'l') {
        ++p;
        if (*p == L'l') {
            sp->len_mod = WP_LEN_LL;
            ++p;
        } else {
            sp->len_mod = WP_LEN_L;
        }
    } else if (*p == L'j') {
        sp->len_mod = WP_LEN_J;
        ++p;
    } else if (*p == L'z') {
        sp->len_mod = WP_LEN_Z;
        ++p;
    } else if (*p == L't') {
        sp->len_mod = WP_LEN_T;
        ++p;
    } else if (*p == L'L') {
        sp->len_mod = WP_LEN_CAP_L;
        ++p;
    }

    if (*p == L'\0' || *p == L'%') {
        return false;
    }
    sp->conv = *p++;
    if (sp->conv == L'C') {
        if (sp->len_mod != WP_LEN_NONE) {
            return false;
        }
        sp->conv = L'c';
        sp->len_mod = WP_LEN_L;
    } else if (sp->conv == L'S') {
        if (sp->len_mod != WP_LEN_NONE) {
            return false;
        }
        sp->conv = L's';
        sp->len_mod = WP_LEN_L;
    }
    if (sp->alloc_m && sp->conv != L's' && sp->conv != L'c' && sp->conv != L'[') {
        return false;
    }
    if (ws_conv_arg_kind(sp->conv, sp->len_mod, sp->alloc_m) == WS_ARG_NONE) {
        return false;
    }
    if (sp->conv == L'[') {
        sp->scanset_start = p;
        if (*p == L'^') {
            ++p;
        }
        if (*p == L']') {
            ++p;
        }
        while (*p != L'\0' && *p != L']') {
            ++p;
        }
        if (*p != L']') {
            return false;
        }
        sp->scanset_end = p;
        ++p;
    }
    sp->next_fmt = p;
    return true;
}

static enum ws_arg_kind ws_spec_arg_kind(const struct ws_spec *sp)
{
    if (sp->suppress || sp->conv == L'%') {
        return WS_ARG_NONE;
    }
    return ws_conv_arg_kind(sp->conv, sp->len_mod, sp->alloc_m);
}

static union ws_arg ws_va_read(va_list *ap, enum ws_arg_kind kind)
{
    union ws_arg a;

    memset(&a, 0, sizeof(a));
    switch (kind) {
    case WS_ARG_SCHAR: a.p_schar = va_arg(*ap, signed char *); break;
    case WS_ARG_SHORT: a.p_short = va_arg(*ap, short *); break;
    case WS_ARG_INT: a.p_int = va_arg(*ap, int *); break;
    case WS_ARG_LONG: a.p_long = va_arg(*ap, long *); break;
    case WS_ARG_LLONG: a.p_llong = va_arg(*ap, long long *); break;
    case WS_ARG_INTMAX: a.p_intmax = va_arg(*ap, intmax_t *); break;
    case WS_ARG_PTRDIFF: a.p_ptrdiff = va_arg(*ap, ptrdiff_t *); break;
    case WS_ARG_UCHAR: a.p_uchar = va_arg(*ap, unsigned char *); break;
    case WS_ARG_USHORT: a.p_ushort = va_arg(*ap, unsigned short *); break;
    case WS_ARG_UINT: a.p_uint = va_arg(*ap, unsigned int *); break;
    case WS_ARG_ULONG: a.p_ulong = va_arg(*ap, unsigned long *); break;
    case WS_ARG_ULLONG: a.p_ullong = va_arg(*ap, unsigned long long *); break;
    case WS_ARG_UINTMAX: a.p_uintmax = va_arg(*ap, uintmax_t *); break;
    case WS_ARG_SIZE: a.p_size = va_arg(*ap, size_t *); break;
    case WS_ARG_FLOAT: a.p_float = va_arg(*ap, float *); break;
    case WS_ARG_DOUBLE: a.p_double = va_arg(*ap, double *); break;
    case WS_ARG_LDOUBLE: a.p_ldouble = va_arg(*ap, long double *); break;
    case WS_ARG_CHARP: a.p_charp = va_arg(*ap, char *); break;
    case WS_ARG_CHARPP: a.p_charpp = va_arg(*ap, char **); break;
    case WS_ARG_WCHARP: a.p_wcharp = va_arg(*ap, wchar_t *); break;
    case WS_ARG_WCHARPP: a.p_wcharpp = va_arg(*ap, wchar_t **); break;
    case WS_ARG_VOIDPP: a.p_voidpp = va_arg(*ap, void **); break;
    case WS_ARG_NONE: break;
    }
    return a;
}

static bool ws_prepare_positional(
    const wchar_t *fmt,
    va_list *ap,
    bool *uses_pos_out,
    union ws_arg **args_out,
    int *err_out
)
{
    uint8_t kinds[WS_MAX_POS];
    bool saw_pos = false;
    bool saw_seq = false;
    size_t max_pos = 0;
    const wchar_t *p = fmt;

    *uses_pos_out = false;
    *args_out = NULL;
    memset(kinds, 0, sizeof(kinds));

    while (*p != L'\0') {
        struct ws_spec sp;
        enum ws_arg_kind k;

        if (*p != L'%') {
            ++p;
            continue;
        }
        ++p;
        if (!ws_parse_spec(p, &sp)) {
            if (err_out != NULL) *err_out = EINVAL;
            return false;
        }
        p = sp.next_fmt;
        k = ws_spec_arg_kind(&sp);
        if (sp.conv != L'%' && !sp.suppress) {
            if (k == WS_ARG_NONE) {
                if (err_out != NULL) *err_out = EINVAL;
                return false;
            }
            if (sp.pos_index != 0) {
                saw_pos = true;
                if (kinds[sp.pos_index - 1U] != WS_ARG_NONE
                    && kinds[sp.pos_index - 1U] != (uint8_t)k) {
                    if (err_out != NULL) *err_out = EINVAL;
                    return false;
                }
                kinds[sp.pos_index - 1U] = (uint8_t)k;
                if (sp.pos_index > max_pos) {
                    max_pos = sp.pos_index;
                }
            } else {
                saw_seq = true;
            }
        }
    }
    if (!saw_pos) {
        return true;
    }
    if (saw_seq) {
        if (err_out != NULL) *err_out = EINVAL;
        return false;
    }
    for (size_t i = 0; i < max_pos; ++i) {
        if (kinds[i] == WS_ARG_NONE) {
            if (err_out != NULL) *err_out = EINVAL;
            return false;
        }
    }
    {
        union ws_arg *table = (union ws_arg *)calloc(max_pos, sizeof(*table));

        if (table == NULL) {
            if (err_out != NULL) *err_out = ENOMEM;
            return false;
        }
        for (size_t i = 0; i < max_pos; ++i) {
            table[i] = ws_va_read(ap, (enum ws_arg_kind)kinds[i]);
        }
        *uses_pos_out = true;
        *args_out = table;
    }
    return true;
}

static void ws_store_signed(enum ws_arg_kind kind, union ws_arg arg, int64_t val)
{
    switch (kind) {
    case WS_ARG_SCHAR: *arg.p_schar = (signed char)val; break;
    case WS_ARG_SHORT: *arg.p_short = (short)val; break;
    case WS_ARG_INT: *arg.p_int = (int)val; break;
    case WS_ARG_LONG: *arg.p_long = (long)val; break;
    case WS_ARG_LLONG: *arg.p_llong = (long long)val; break;
    case WS_ARG_INTMAX: *arg.p_intmax = (intmax_t)val; break;
    case WS_ARG_PTRDIFF: *arg.p_ptrdiff = (ptrdiff_t)val; break;
    default: break;
    }
}

static void ws_store_unsigned(enum ws_arg_kind kind, union ws_arg arg, uint64_t val)
{
    switch (kind) {
    case WS_ARG_UCHAR: *arg.p_uchar = (unsigned char)val; break;
    case WS_ARG_USHORT: *arg.p_ushort = (unsigned short)val; break;
    case WS_ARG_UINT: *arg.p_uint = (unsigned int)val; break;
    case WS_ARG_ULONG: *arg.p_ulong = (unsigned long)val; break;
    case WS_ARG_ULLONG: *arg.p_ullong = (unsigned long long)val; break;
    case WS_ARG_UINTMAX: *arg.p_uintmax = (uintmax_t)val; break;
    case WS_ARG_SIZE: *arg.p_size = (size_t)val; break;
    case WS_ARG_VOIDPP: *arg.p_voidpp = (void *)(uintptr_t)val; break;
    default: break;
    }
}

static uint64_t ws_unsigned_max(enum ws_arg_kind kind)
{
    switch (kind) {
    case WS_ARG_UCHAR: return (uint64_t)UCHAR_MAX;
    case WS_ARG_USHORT: return (uint64_t)USHRT_MAX;
    case WS_ARG_UINT: return (uint64_t)UINT_MAX;
    case WS_ARG_ULONG: return (uint64_t)ULONG_MAX;
    case WS_ARG_ULLONG: return (uint64_t)ULLONG_MAX;
    case WS_ARG_UINTMAX: return (uint64_t)UINTMAX_MAX;
    case WS_ARG_SIZE: return (uint64_t)SIZE_MAX;
    case WS_ARG_VOIDPP: return (uint64_t)UINTPTR_MAX;
    default: return UINT64_MAX;
    }
}

static void ws_signed_bounds(enum ws_arg_kind kind, int64_t *min_out, int64_t *max_out)
{
    switch (kind) {
    case WS_ARG_SCHAR: *min_out = SCHAR_MIN; *max_out = SCHAR_MAX; break;
    case WS_ARG_SHORT: *min_out = SHRT_MIN; *max_out = SHRT_MAX; break;
    case WS_ARG_INT: *min_out = INT_MIN; *max_out = INT_MAX; break;
    case WS_ARG_LONG: *min_out = LONG_MIN; *max_out = LONG_MAX; break;
    case WS_ARG_PTRDIFF: *min_out = PTRDIFF_MIN; *max_out = PTRDIFF_MAX; break;
    default: *min_out = INT64_MIN; *max_out = INT64_MAX; break;
    }
}

static __attribute__((noinline)) enum ws_status ws_scan_int(
    struct ws_in *in,
    const struct ws_spec *sp,
    enum ws_arg_kind kind,
    union ws_arg arg,
    int *err_out
)
{
    size_t rem = sp->has_width ? sp->width : SIZE_MAX;
    bool is_signed = (sp->conv == L'd' || sp->conv == L'i');
    unsigned int base = 10U;
    bool neg = false;
    bool has_digit = false;
    bool overflow = false;
    uint64_t acc = 0;
    int64_t wc;

    ws_skip_ws(in);
    wc = ws_getwc(in);
    if (wc == WS_WEOF) {
        return WS_INPUT_FAIL;
    }

    if (sp->conv == L'p' && wc == L'(') {
        static const wchar_t nil_tail[] = L"nil)";
        size_t idx = 0;

        --rem;
        while (idx < 4U && rem > 0) {
            int64_t c2 = ws_getwc(in);

            if (c2 == WS_WEOF) {
                return WS_MATCH_FAIL;
            }
            if (ws_ascii_lower(c2) != nil_tail[idx]) {
                ws_ungetwc(in, c2);
                return WS_MATCH_FAIL;
            }
            ++idx;
            --rem;
        }
        if (idx != 4U) {
            return WS_MATCH_FAIL;
        }
        if (!sp->suppress) {
            *arg.p_voidpp = NULL;
        }
        return WS_OK;
    }

    if (sp->conv == L'o') base = 8U;
    else if (sp->conv == L'x' || sp->conv == L'X' || sp->conv == L'p') base = 16U;
    else if (sp->conv == L'i') base = 0U;

    if (sp->conv != L'p' && (wc == L'+' || wc == L'-')) {
        neg = (wc == L'-');
        --rem;
        if (rem == 0) {
            return WS_MATCH_FAIL;
        }
        wc = ws_getwc(in);
        if (wc == WS_WEOF) {
            return WS_MATCH_FAIL;
        }
    }

    if ((base == 0U || base == 16U) && wc == L'0') {
        has_digit = true;
        --rem;
        if (rem > 0) {
            int64_t c2 = ws_getwc(in);

            if (c2 == L'x' || c2 == L'X') {
                base = 16U;
                has_digit = false;
                --rem;
                if (rem > 0) {
                    wc = ws_getwc(in);
                } else {
                    wc = WS_WEOF;
                }
            } else {
                if (base == 0U) {
                    base = 8U;
                }
                wc = c2;
            }
        } else {
            if (base == 0U) {
                base = 8U;
            }
            wc = WS_WEOF;
        }
    } else if (base == 0U) {
        base = 10U;
    }

    while (wc != WS_WEOF && rem > 0) {
        int d = ws_digit_val(wc);

        if (d < 0 || (unsigned int)d >= base) {
            ws_ungetwc(in, wc);
            break;
        }
        has_digit = true;
        if (!overflow) {
            uint64_t lim_q = UINT64_MAX / (uint64_t)base;
            uint64_t lim_r = UINT64_MAX % (uint64_t)base;

            if (acc > lim_q || (acc == lim_q && (uint64_t)d > lim_r)) {
                overflow = true;
            } else {
                acc = acc * (uint64_t)base + (uint64_t)d;
            }
        }
        --rem;
        if (rem == 0) {
            break;
        }
        wc = ws_getwc(in);
    }

    if (!has_digit) {
        return WS_MATCH_FAIL;
    }
    if (!sp->suppress) {
        if (is_signed) {
            int64_t min_v = 0;
            int64_t max_v = 0;
            int64_t sval;

            ws_signed_bounds(kind, &min_v, &max_v);
            if (neg) {
                uint64_t max_mag = (uint64_t)(-(min_v + 1)) + UINT64_C(1);

                if (overflow || acc > max_mag) {
                    if (err_out != NULL) *err_out = ERANGE;
                    sval = min_v;
                } else if (acc == max_mag) {
                    sval = min_v;
                } else {
                    sval = -(int64_t)acc;
                }
            } else {
                if (overflow || acc > (uint64_t)max_v) {
                    if (err_out != NULL) *err_out = ERANGE;
                    sval = max_v;
                } else {
                    sval = (int64_t)acc;
                }
            }
            ws_store_signed(kind, arg, sval);
        } else {
            uint64_t max_u = ws_unsigned_max(kind);
            uint64_t uval;

            if (overflow || acc > max_u) {
                if (err_out != NULL) *err_out = ERANGE;
                uval = max_u;
            } else {
                uval = neg ? ((UINT64_C(0) - acc) & max_u) : acc;
            }
            ws_store_unsigned(kind, arg, uval);
        }
    }
    return WS_OK;
}

struct ws_tok {
    char stack[64];
    char *data;
    size_t len;
    size_t cap;
};

static void ws_tok_init(struct ws_tok *t)
{
    t->data = t->stack;
    t->len = 0;
    t->cap = sizeof(t->stack);
    t->data[0] = '\0';
}

static void ws_tok_free(struct ws_tok *t)
{
    if (t->data != t->stack) {
        free(t->data);
    }
    t->data = t->stack;
    t->len = 0;
    t->cap = sizeof(t->stack);
}

static bool ws_tok_push(struct ws_tok *t, char ch)
{
    if (t->len + 2U > t->cap) {
        size_t ncap;
        char *nb;

        if (t->cap > SIZE_MAX / 2U) {
            return false;
        }
        ncap = t->cap * 2U;
        if (t->data == t->stack) {
            nb = (char *)malloc(ncap);
            if (nb == NULL) {
                return false;
            }
            memcpy(nb, t->stack, t->len);
        } else {
            nb = (char *)realloc(t->data, ncap);
            if (nb == NULL) {
                return false;
            }
        }
        t->data = nb;
        t->cap = ncap;
    }
    t->data[t->len++] = ch;
    t->data[t->len] = '\0';
    return true;
}

static __attribute__((noinline)) enum ws_status ws_scan_float(
    struct ws_in *in,
    const struct ws_spec *sp,
    enum ws_arg_kind kind,
    union ws_arg arg,
    int *err_out
)
{
    struct ws_tok tok;
    size_t rem = sp->has_width ? sp->width : SIZE_MAX;
    bool valid = false;
    int64_t wc;

    ws_skip_ws(in);
    wc = ws_getwc(in);
    if (wc == WS_WEOF) {
        return WS_INPUT_FAIL;
    }
    ws_tok_init(&tok);

    if (wc == L'+' || wc == L'-') {
        if (!ws_tok_push(&tok, (char)wc)) {
            ws_tok_free(&tok);
            return WS_MEM_FAIL;
        }
        --rem;
        if (rem == 0) {
            ws_tok_free(&tok);
            return WS_MATCH_FAIL;
        }
        wc = ws_getwc(in);
        if (wc == WS_WEOF) {
            ws_tok_free(&tok);
            return WS_MATCH_FAIL;
        }
    }

    if (wc == L'i' || wc == L'I') {
        static const wchar_t inf_rest[] = L"nf";
        static const wchar_t inity_rest[] = L"inity";
        bool ok = ws_tok_push(&tok, (char)wc);

        --rem;
        for (size_t i = 0; ok && i < 2U; ++i) {
            if (rem == 0) {
                ok = false;
                break;
            }
            wc = ws_getwc(in);
            if (wc == WS_WEOF) {
                ok = false;
                break;
            }
            if (ws_ascii_lower(wc) != inf_rest[i]) {
                ws_ungetwc(in, wc);
                ok = false;
                break;
            }
            if (!ws_tok_push(&tok, (char)wc)) {
                ws_tok_free(&tok);
                return WS_MEM_FAIL;
            }
            --rem;
        }
        if (ok) {
            valid = true;
            if (rem > 0) {
                wc = ws_getwc(in);
                if (wc == L'i' || wc == L'I') {
                    size_t i = 1U;

                    valid = false;
                    if (!ws_tok_push(&tok, (char)wc)) {
                        ws_tok_free(&tok);
                        return WS_MEM_FAIL;
                    }
                    --rem;
                    for (; i < 5U && rem > 0; ++i) {
                        wc = ws_getwc(in);
                        if (wc == WS_WEOF) {
                            break;
                        }
                        if (ws_ascii_lower(wc) != inity_rest[i]) {
                            ws_ungetwc(in, wc);
                            break;
                        }
                        if (!ws_tok_push(&tok, (char)wc)) {
                            ws_tok_free(&tok);
                            return WS_MEM_FAIL;
                        }
                        --rem;
                    }
                    if (i == 5U) {
                        valid = true;
                    }
                } else {
                    ws_ungetwc(in, wc);
                }
            }
        }
    } else if (wc == L'n' || wc == L'N') {
        static const wchar_t nan_rest[] = L"an";
        bool ok = ws_tok_push(&tok, (char)wc);

        --rem;
        for (size_t i = 0; ok && i < 2U; ++i) {
            if (rem == 0) {
                ok = false;
                break;
            }
            wc = ws_getwc(in);
            if (wc == WS_WEOF) {
                ok = false;
                break;
            }
            if (ws_ascii_lower(wc) != nan_rest[i]) {
                ws_ungetwc(in, wc);
                ok = false;
                break;
            }
            if (!ws_tok_push(&tok, (char)wc)) {
                ws_tok_free(&tok);
                return WS_MEM_FAIL;
            }
            --rem;
        }
        if (ok) {
            valid = true;
            if (rem > 0) {
                wc = ws_getwc(in);
                if (wc == L'(') {
                    valid = false;
                    if (!ws_tok_push(&tok, '(')) {
                        ws_tok_free(&tok);
                        return WS_MEM_FAIL;
                    }
                    --rem;
                    while (rem > 0) {
                        wc = ws_getwc(in);
                        if (wc == WS_WEOF) {
                            break;
                        }
                        if (wc == L')') {
                            if (!ws_tok_push(&tok, ')')) {
                                ws_tok_free(&tok);
                                return WS_MEM_FAIL;
                            }
                            valid = true;
                            break;
                        }
                        if (!((wc >= L'0' && wc <= L'9') || (wc >= L'a' && wc <= L'z')
                              || (wc >= L'A' && wc <= L'Z') || wc == L'_')) {
                            ws_ungetwc(in, wc);
                            break;
                        }
                        if (!ws_tok_push(&tok, (char)wc)) {
                            ws_tok_free(&tok);
                            return WS_MEM_FAIL;
                        }
                        --rem;
                    }
                } else {
                    ws_ungetwc(in, wc);
                }
            }
        }
    } else {
        bool is_hex = false;
        bool has_digits = false;

        if (wc == L'0') {
            if (!ws_tok_push(&tok, '0')) {
                ws_tok_free(&tok);
                return WS_MEM_FAIL;
            }
            has_digits = true;
            --rem;
            if (rem > 0) {
                wc = ws_getwc(in);
                if (wc == L'x' || wc == L'X') {
                    is_hex = true;
                    has_digits = false;
                    if (!ws_tok_push(&tok, (char)wc)) {
                        ws_tok_free(&tok);
                        return WS_MEM_FAIL;
                    }
                    --rem;
                    wc = rem > 0 ? ws_getwc(in) : WS_WEOF;
                }
            } else {
                wc = WS_WEOF;
            }
        }
        while (wc != WS_WEOF && rem > 0) {
            int d = ws_digit_val(wc);

            if (d < 0 || (!is_hex && d >= 10)) {
                break;
            }
            if (!ws_tok_push(&tok, (char)wc)) {
                ws_tok_free(&tok);
                return WS_MEM_FAIL;
            }
            has_digits = true;
            --rem;
            wc = rem > 0 ? ws_getwc(in) : WS_WEOF;
        }
        if (wc == L'.' && rem > 0) {
            if (!ws_tok_push(&tok, '.')) {
                ws_tok_free(&tok);
                return WS_MEM_FAIL;
            }
            --rem;
            wc = rem > 0 ? ws_getwc(in) : WS_WEOF;
            while (wc != WS_WEOF && rem > 0) {
                int d = ws_digit_val(wc);

                if (d < 0 || (!is_hex && d >= 10)) {
                    break;
                }
                if (!ws_tok_push(&tok, (char)wc)) {
                    ws_tok_free(&tok);
                    return WS_MEM_FAIL;
                }
                has_digits = true;
                --rem;
                wc = rem > 0 ? ws_getwc(in) : WS_WEOF;
            }
        }
        if (has_digits) {
            bool exp_ok = true;

            if (wc != WS_WEOF && rem > 0
                && ((!is_hex && (wc == L'e' || wc == L'E'))
                    || (is_hex && (wc == L'p' || wc == L'P')))) {
                bool exp_digits = false;

                if (!ws_tok_push(&tok, (char)wc)) {
                    ws_tok_free(&tok);
                    return WS_MEM_FAIL;
                }
                --rem;
                wc = rem > 0 ? ws_getwc(in) : WS_WEOF;
                if (wc != WS_WEOF && rem > 0 && (wc == L'+' || wc == L'-')) {
                    if (!ws_tok_push(&tok, (char)wc)) {
                        ws_tok_free(&tok);
                        return WS_MEM_FAIL;
                    }
                    --rem;
                    wc = rem > 0 ? ws_getwc(in) : WS_WEOF;
                }
                while (wc != WS_WEOF && rem > 0 && wc >= L'0' && wc <= L'9') {
                    if (!ws_tok_push(&tok, (char)wc)) {
                        ws_tok_free(&tok);
                        return WS_MEM_FAIL;
                    }
                    exp_digits = true;
                    --rem;
                    wc = rem > 0 ? ws_getwc(in) : WS_WEOF;
                }
                if (wc != WS_WEOF) {
                    ws_ungetwc(in, wc);
                }
                exp_ok = exp_digits;
            } else if (wc != WS_WEOF) {
                ws_ungetwc(in, wc);
            }
            valid = exp_ok;
        } else if (wc != WS_WEOF) {
            ws_ungetwc(in, wc);
        }
    }

    if (!valid) {
        ws_tok_free(&tok);
        return WS_MATCH_FAIL;
    }

    if (!sp->suppress) {
        const char *end = NULL;
        bool erange = false;

        if (kind == WS_ARG_FLOAT) {
            uint32_t bits = micros_fpfmt_strtof_bits(tok.data, &end, &erange, in->ops->fenv);
            float fval;

            memcpy(&fval, &bits, sizeof(fval));
            *arg.p_float = fval;
        } else {
            uint64_t bits = micros_fpfmt_strtod_bits(tok.data, &end, &erange, in->ops->fenv);

            if (kind == WS_ARG_LDOUBLE) {
#if defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ == 113
                uint64_t raw128[2];

                micros_fpfmt_f64_to_f128_bits(bits, &raw128[0], &raw128[1]);
                memcpy(arg.p_ldouble, raw128, sizeof(raw128));
#else
                double dval;

                memcpy(&dval, &bits, sizeof(dval));
                *arg.p_ldouble = (long double)dval;
#endif
            } else {
                memcpy(arg.p_double, &bits, sizeof(bits));
            }
        }
        if (erange && err_out != NULL) {
            *err_out = ERANGE;
        }
    }
    ws_tok_free(&tok);
    return WS_OK;
}

static bool ws_scanset_match(const struct ws_spec *sp, wchar_t wc)
{
    const wchar_t *p = sp->scanset_start;
    const wchar_t *end = sp->scanset_end;
    bool invert = false;
    bool hit = false;

    if (p < end && *p == L'^') {
        invert = true;
        ++p;
    }
    if (p < end && *p == L']') {
        if (wc == L']') {
            hit = true;
        }
        ++p;
    }
    while (p < end) {
        if (p + 2 < end && p[1] == L'-' && p[0] <= p[2]) {
            if (wc >= p[0] && wc <= p[2]) {
                hit = true;
            }
            p += 3;
        } else {
            if (wc == *p) {
                hit = true;
            }
            ++p;
        }
    }
    return invert ? !hit : hit;
}

static bool ws_grow_bytes(char **buf, size_t *cap, size_t need)
{
    size_t ncap = *cap == 0 ? 32U : *cap;
    char *nb;

    if (need <= *cap) {
        return true;
    }
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    nb = (char *)realloc(*buf, ncap);
    if (nb == NULL) {
        return false;
    }
    *buf = nb;
    *cap = ncap;
    return true;
}

static bool ws_grow_wchars(wchar_t **buf, size_t *cap, size_t need)
{
    size_t max_elems = SIZE_MAX / sizeof(wchar_t);
    size_t ncap = *cap == 0 ? 32U : *cap;
    wchar_t *nb;

    if (need > max_elems) {
        return false;
    }
    if (need <= *cap) {
        return true;
    }
    while (ncap < need) {
        if (ncap > max_elems / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    nb = (wchar_t *)realloc(*buf, ncap * sizeof(wchar_t));
    if (nb == NULL) {
        return false;
    }
    *buf = nb;
    *cap = ncap;
    return true;
}

static __attribute__((noinline)) enum ws_status ws_scan_chars(
    struct ws_in *in,
    const struct ws_spec *sp,
    union ws_arg arg,
    struct ws_alloc_list *allocs
)
{
    bool wide_dst = (sp->len_mod == WP_LEN_L);
    bool is_c = (sp->conv == L'c');
    size_t rem = sp->has_width ? sp->width : (is_c ? 1U : SIZE_MAX);
    size_t matched = 0;
    char *mb_alloc = NULL;
    size_t mb_cap = 0;
    size_t mb_len = 0;
    wchar_t *wc_alloc = NULL;
    size_t wc_cap = 0;
    size_t wc_len = 0;
    struct micros_mbstate mbst = {0};

    if (sp->conv == L's') {
        ws_skip_ws(in);
    }

    while (matched < rem) {
        int64_t wc = ws_getwc(in);

        if (wc == WS_WEOF) {
            if (matched == 0 || is_c) {
                free(mb_alloc);
                free(wc_alloc);
                return WS_INPUT_FAIL;
            }
            break;
        }
        if (sp->conv == L's' && ws_is_space(wc, in->ops->utf8)) {
            ws_ungetwc(in, wc);
            break;
        }
        if (sp->conv == L'[' && !ws_scanset_match(sp, (wchar_t)wc)) {
            ws_ungetwc(in, wc);
            break;
        }
        if (!sp->suppress) {
            if (wide_dst) {
                if (sp->alloc_m) {
                    if (!ws_grow_wchars(&wc_alloc, &wc_cap, wc_len + 2U)) {
                        free(wc_alloc);
                        return WS_MEM_FAIL;
                    }
                    wc_alloc[wc_len++] = (wchar_t)wc;
                } else {
                    arg.p_wcharp[wc_len++] = (wchar_t)wc;
                }
            } else {
                char enc[4];
                int err = 0;
                size_t elen = micros_wcrtomb_core(enc, (int32_t)wc, &mbst, in->ops->utf8, &err);

                if (elen == (size_t)-1) {
                    free(mb_alloc);
                    return WS_ILSEQ_FAIL;
                }
                if (sp->alloc_m) {
                    if (!ws_grow_bytes(&mb_alloc, &mb_cap, mb_len + elen + 1U)) {
                        free(mb_alloc);
                        return WS_MEM_FAIL;
                    }
                    memcpy(mb_alloc + mb_len, enc, elen);
                } else {
                    memcpy(arg.p_charp + mb_len, enc, elen);
                }
                mb_len += elen;
            }
        }
        ++matched;
    }

    if (matched == 0 || (is_c && matched < rem)) {
        free(mb_alloc);
        free(wc_alloc);
        return WS_MATCH_FAIL;
    }
    if (!sp->suppress) {
        if (wide_dst) {
            if (!is_c) {
                if (sp->alloc_m) {
                    wc_alloc[wc_len] = L'\0';
                } else {
                    arg.p_wcharp[wc_len] = L'\0';
                }
            }
            if (sp->alloc_m) {
                if (!ws_alloc_record(allocs, true, NULL, arg.p_wcharpp, wc_alloc)) {
                    free(wc_alloc);
                    return WS_MEM_FAIL;
                }
                *arg.p_wcharpp = wc_alloc;
            }
        } else {
            if (!is_c) {
                if (sp->alloc_m) {
                    mb_alloc[mb_len] = '\0';
                } else {
                    arg.p_charp[mb_len] = '\0';
                }
            }
            if (sp->alloc_m) {
                if (!ws_alloc_record(allocs, false, arg.p_charpp, NULL, mb_alloc)) {
                    free(mb_alloc);
                    return WS_MEM_FAIL;
                }
                *arg.p_charpp = mb_alloc;
            }
        }
    }
    return WS_OK;
}

static void ws_free_allocs(struct ws_alloc_list *allocs)
{
    for (size_t i = 0; i < allocs->count; ++i) {
        free(allocs->items[i].ptr);
        if (allocs->items[i].is_wide) {
            if (allocs->items[i].slot.wp != NULL) {
                *allocs->items[i].slot.wp = NULL;
            }
        } else if (allocs->items[i].slot.cp != NULL) {
            *allocs->items[i].slot.cp = NULL;
        }
    }
    free(allocs->items);
    allocs->items = NULL;
    allocs->count = 0;
    allocs->cap = 0;
}

int micros_wscanf_run(
    const struct micros_wscanf_ops *ops,
    const wchar_t *fmt,
    va_list ap,
    int *err_out
)
{
    struct ws_in in = {.ops = ops, .consumed = 0};
    struct ws_alloc_list allocs;
    bool uses_pos = false;
    union ws_arg *pos_args = NULL;
    va_list ap_copy;
    int assigned = 0;
    bool any_conversion = false;
    const wchar_t *p;

    memset(&allocs, 0, sizeof(allocs));
    if (err_out != NULL) {
        *err_out = 0;
    }
    if (ops == NULL || ops->getwc_fn == NULL || ops->ungetwc_fn == NULL || fmt == NULL) {
        if (err_out != NULL) *err_out = EINVAL;
        return -1;
    }

    va_copy(ap_copy, ap);
    if (!ws_prepare_positional(fmt, &ap_copy, &uses_pos, &pos_args, err_out)) {
        va_end(ap_copy);
        return -1;
    }
    p = fmt;
    while (*p != L'\0') {
        if (ws_is_space((int64_t)*p, ops->utf8)) {
            while (ws_is_space((int64_t)*p, ops->utf8)) {
                ++p;
            }
            ws_skip_ws(&in);
            continue;
        }
        if (*p != L'%') {
            int64_t wc = ws_getwc(&in);

            if (wc == WS_WEOF) {
                free(allocs.items);
                va_end(ap_copy);
                free(pos_args);
                return any_conversion ? assigned : -1;
            }
            if ((wchar_t)wc != *p) {
                ws_ungetwc(&in, wc);
                break;
            }
            ++p;
            continue;
        }
        ++p;
        {
            struct ws_spec sp;
            enum ws_arg_kind k;
            union ws_arg a;
            enum ws_status st;

            if (!ws_parse_spec(p, &sp)) {
                if (err_out != NULL) *err_out = EINVAL;
                ws_free_allocs(&allocs);
                va_end(ap_copy);
                free(pos_args);
                return -1;
            }
            p = sp.next_fmt;

            if (sp.conv == L'%') {
                int64_t wc;

                ws_skip_ws(&in);
                wc = ws_getwc(&in);
                if (wc == WS_WEOF) {
                    free(allocs.items);
                    va_end(ap_copy);
                    free(pos_args);
                    return any_conversion ? assigned : -1;
                }
                if (wc != L'%') {
                    ws_ungetwc(&in, wc);
                    break;
                }
                continue;
            }

            k = ws_spec_arg_kind(&sp);
            if (!sp.suppress && k == WS_ARG_NONE) {
                if (err_out != NULL) *err_out = EINVAL;
                ws_free_allocs(&allocs);
                va_end(ap_copy);
                free(pos_args);
                return -1;
            }
            memset(&a, 0, sizeof(a));
            if (!sp.suppress) {
                a = uses_pos ? pos_args[sp.pos_index - 1U] : ws_va_read(&ap_copy, k);
            }

            if (sp.conv == L'n') {
                if (!sp.suppress) {
                    ws_store_signed(k, a, (int64_t)in.consumed);
                }
                continue;
            }

            if (sp.conv == L'd' || sp.conv == L'i' || sp.conv == L'u'
                || sp.conv == L'o' || sp.conv == L'x' || sp.conv == L'X'
                || sp.conv == L'p') {
                st = ws_scan_int(&in, &sp, k, a, err_out);
            } else if (sp.conv == L'a' || sp.conv == L'A' || sp.conv == L'e' || sp.conv == L'E'
                       || sp.conv == L'f' || sp.conv == L'F' || sp.conv == L'g' || sp.conv == L'G') {
                st = ws_scan_float(&in, &sp, k, a, err_out);
            } else {
                st = ws_scan_chars(&in, &sp, a, &allocs);
            }

            if (st == WS_OK) {
                any_conversion = true;
                if (!sp.suppress) {
                    ++assigned;
                }
            } else if (st == WS_INPUT_FAIL) {
                free(allocs.items);
                va_end(ap_copy);
                free(pos_args);
                return any_conversion ? assigned : -1;
            } else if (st == WS_MEM_FAIL) {
                if (err_out != NULL) *err_out = ENOMEM;
                ws_free_allocs(&allocs);
                va_end(ap_copy);
                free(pos_args);
                return -1;
            } else if (st == WS_ILSEQ_FAIL) {
                if (err_out != NULL) *err_out = EILSEQ;
                free(allocs.items);
                va_end(ap_copy);
                free(pos_args);
                return any_conversion ? assigned : -1;
            } else {
                break;
            }
        }
    }

    free(allocs.items);
    va_end(ap_copy);
    free(pos_args);
    if (!any_conversion && in.eof && ops->ferror_fn != NULL && ops->ferror_fn(ops->ctx)) {
        return -1;
    }
    return assigned;
}
